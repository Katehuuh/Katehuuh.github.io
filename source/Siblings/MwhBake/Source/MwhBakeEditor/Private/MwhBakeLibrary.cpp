// MetaWebHuman cloud bake helpers.
#include "MwhBakeLibrary.h"

#include "MetaHumanCharacter.h"
#include "MetaHumanCharacterEditorSubsystem.h"
#include "MetaHumanCharacterIdentity.h"
#include "MetaHumanRigEvaluatedState.h"
#include "MetaHumanTypes.h"
#include "Cloud/MetaHumanServiceRequest.h"
#include "Cloud/MetaHumanTextureSynthesisServiceRequest.h"
#include "DNAReader.h"
#include "DNAUtils.h"

#include "Async/TaskGraphInterfaces.h"
#include "Containers/BackgroundableTicker.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HttpManager.h"
#include "HttpModule.h"
#include "ImageCore.h"
#include "ImageUtils.h"
#include "Logging/StructuredLog.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

#include <atomic>

#include UE_INLINE_GENERATED_CPP_BY_NAME(MwhBakeLibrary)

DEFINE_LOG_CATEGORY_STATIC(LogMwhBake, Log, All);

namespace MwhBake
{
	static FString ToJson(const TSharedRef<FJsonObject>& Obj)
	{
		FString Out;
		TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Out);
		FJsonSerializer::Serialize(Obj, Writer);
		return Out;
	}

	static const TCHAR* ResultName(int32 Result)
	{
		// mirrors EMetaHumanServiceRequestResult
		static const TCHAR* Names[] = { TEXT("Ok"), TEXT("Busy"), TEXT("Unauthorized"), TEXT("EulaNotAccepted"), TEXT("InvalidArguments"),
										TEXT("ServerError"), TEXT("LoginFailed"), TEXT("Timeout"), TEXT("GatewayError") };
		return (Result >= 0 && Result < (int32)UE_ARRAY_COUNT(Names)) ? Names[Result] : TEXT("Unknown");
	}

	// Same pumping as UE::MetaHuman::WaitForCloudRequests (MetaHumanCharacterEditorSubsystem.cpp): lets HTTP, EOS auth,
	// game-thread tasks and the backgroundable ticker (DDC completions) progress while we block the game thread.
	static void PumpCloud(float DeltaTime = 0.1f)
	{
		FHttpModule::Get().GetHttpManager().Tick(DeltaTime);
		UE::MetaHuman::ServiceAuthentication::TickAuthClient();
		FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
		FTSBackgroundableTicker::GetCoreTicker().Tick(DeltaTime);
		FPlatformProcess::Sleep(DeltaTime);
	}

	static UMetaHumanCharacterEditorSubsystem* GetSubsystemFor(const UMetaHumanCharacter* Character)
	{
		UMetaHumanCharacterEditorSubsystem* Subsystem = UMetaHumanCharacterEditorSubsystem::Get();
		if (!Subsystem || !IsValid(Character) || !Subsystem->IsObjectAddedForEditing(Character))
		{
			UE_LOGFMT(LogMwhBake, Error, "Character is not valid or not added for editing");
			return nullptr;
		}
		return Subsystem;
	}

	template <typename T>
	static bool SaveFloats(const FString& Path, const TArray<T>& Values)
	{
		TArray<uint8> Bytes;
		Bytes.Append(reinterpret_cast<const uint8*>(Values.GetData()), Values.Num() * sizeof(T));
		return FFileHelper::SaveArrayToFile(Bytes, *Path);
	}

	static bool SaveVec3(const FString& Path, const TArray<FVector3f>& Values)
	{
		TArray<uint8> Bytes;
		Bytes.Append(reinterpret_cast<const uint8*>(Values.GetData()), Values.Num() * sizeof(FVector3f));
		return FFileHelper::SaveArrayToFile(Bytes, *Path);
	}

	static bool SaveBuffer(const FString& Path, const FSharedBuffer& Buffer)
	{
		TArray<uint8> Bytes;
		Bytes.Append(reinterpret_cast<const uint8*>(Buffer.GetData()), (int64)Buffer.GetSize());
		return FFileHelper::SaveArrayToFile(Bytes, *Path);
	}
}

FString UMwhBakeLibrary::CheckCloudLogin(float TimeoutSeconds)
{
	using namespace UE::MetaHuman;

	struct FResult
	{
		std::atomic<bool> bDone{ false };
		std::atomic<bool> bLoggedIn{ false };
	};
	TSharedRef<FResult, ESPMode::ThreadSafe> Result = MakeShared<FResult, ESPMode::ThreadSafe>();

	const double Start = FPlatformTime::Seconds();
	ServiceAuthentication::CheckHasLoggedInUserAsync(ServiceAuthentication::FOnCheckHasLoggedInUserCompleteDelegate::CreateLambda(
		[Result](bool bLoggedIn, FString, FString)
		{
			Result->bLoggedIn = bLoggedIn;
			Result->bDone = true;
		}));

	while (!Result->bDone && FPlatformTime::Seconds() - Start < TimeoutSeconds)
	{
		MwhBake::PumpCloud();
	}

	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetBoolField(TEXT("logged_in"), Result->bLoggedIn);
	Json->SetBoolField(TEXT("timed_out"), !Result->bDone);
	Json->SetNumberField(TEXT("seconds"), FPlatformTime::Seconds() - Start);
	return MwhBake::ToJson(Json);
}

FString UMwhBakeLibrary::DownloadFaceTextureRaw(int32 HighFrequencyIndex, int32 TextureType, int32 Resolution, const FString& OutFile, float TimeoutSeconds)
{
	using namespace UE::MetaHuman;

	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetNumberField(TEXT("hf"), HighFrequencyIndex);
	Json->SetNumberField(TEXT("type"), TextureType);
	Json->SetNumberField(TEXT("resolution"), Resolution);

	if (TextureType < 0 || TextureType >= static_cast<int32>(EFaceTextureType::Count) || (Resolution != 2048 && Resolution != 4096 && Resolution != 8192) || HighFrequencyIndex < 0)
	{
		Json->SetBoolField(TEXT("ok"), false);
		Json->SetStringField(TEXT("error"), TEXT("invalid arguments"));
		return MwhBake::ToJson(Json);
	}

	struct FResult
	{
		std::atomic<bool> bDone{ false };
		std::atomic<bool> bWentToCloud{ false };
		std::atomic<int32> FailCode{ -1 };
		TArray<uint8> Data;
	};
	TSharedRef<FResult, ESPMode::ThreadSafe> Result = MakeShared<FResult, ESPMode::ThreadSafe>();
	const EFaceTextureType Type = static_cast<EFaceTextureType>(TextureType);

	FFaceTextureRequestCreateParams CreateParams;
	CreateParams.HighFrequency = HighFrequencyIndex;
	TSharedRef<FFaceTextureSynthesisServiceRequest> Request = FFaceTextureSynthesisServiceRequest::CreateRequest(CreateParams);

	Request->FaceTextureSynthesisRequestCompleteDelegate.BindLambda([Result, Type](TSharedPtr<FFaceHighFrequencyData> Data)
		{
			if (Data.IsValid())
			{
				TConstArrayView<uint8> View = (*Data)[Type];
				Result->Data = TArray<uint8>(View.GetData(), View.Num());
			}
			Result->bDone = true;
		});
	Request->OnMetaHumanServiceRequestFailedDelegate.BindLambda([Result](EMetaHumanServiceRequestResult Code)
		{
			Result->FailCode = static_cast<int32>(Code);
			Result->bDone = true;
		});
	// Fired by FMetaHumanServiceRequestBase::ExecuteRequestAsync right before the HTTP request is sent, i.e. only on a DDC miss.
	Request->OnMetaHumanServiceRequestBeginDelegate.BindLambda([Result]()
		{
			Result->bWentToCloud = true;
		});

	const FFaceTextureRequestParams Params{ Type, Resolution };
	const double Start = FPlatformTime::Seconds();
	Request->RequestTexturesAsync(MakeConstArrayView(&Params, 1));

	while (!Result->bDone && FPlatformTime::Seconds() - Start < TimeoutSeconds)
	{
		MwhBake::PumpCloud();
	}
	const double Seconds = FPlatformTime::Seconds() - Start;

	Json->SetNumberField(TEXT("seconds"), Seconds);
	Json->SetBoolField(TEXT("went_to_cloud"), Result->bWentToCloud);
	Json->SetBoolField(TEXT("timed_out"), !Result->bDone);

	bool bOk = false;
	if (Result->bDone && Result->FailCode < 0 && Result->Data.Num() > 0)
	{
		const FString PartFile = OutFile + TEXT(".part");
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(OutFile), true);
		if (FFileHelper::SaveArrayToFile(Result->Data, *PartFile))
		{
			IFileManager::Get().Delete(*OutFile, false, true, true);
			bOk = IFileManager::Get().Move(*OutFile, *PartFile, true, true);
		}
		if (!bOk)
		{
			Json->SetStringField(TEXT("error"), TEXT("write failed"));
		}
	}
	else if (Result->FailCode >= 0)
	{
		Json->SetStringField(TEXT("error"), MwhBake::ResultName(Result->FailCode));
		Json->SetNumberField(TEXT("fail_code"), Result->FailCode.load());
	}
	else if (!Result->bDone)
	{
		Json->SetStringField(TEXT("error"), TEXT("timeout"));
	}
	else
	{
		Json->SetStringField(TEXT("error"), TEXT("empty response"));
	}

	Json->SetBoolField(TEXT("ok"), bOk);
	Json->SetNumberField(TEXT("bytes"), Result->Data.Num());
	UE_LOGFMT(LogMwhBake, Display, "DownloadFaceTextureRaw hf={HF} type={Type} res={Res}: ok={Ok} bytes={Bytes} cloud={Cloud} {Sec}s",
		HighFrequencyIndex, TextureType, Resolution, bOk, Result->Data.Num(), Result->bWentToCloud.load(), Seconds);
	return MwhBake::ToJson(Json);
}

bool UMwhBakeLibrary::InitializeFromPreset(UMetaHumanCharacter* Character, UMetaHumanCharacter* Preset)
{
	UMetaHumanCharacterEditorSubsystem* Subsystem = MwhBake::GetSubsystemFor(Character);
	if (!Subsystem || !IsValid(Preset))
	{
		return false;
	}
	Subsystem->InitializeFromPreset(Character, Preset);
	return true;
}

FString UMwhBakeLibrary::ExportFaceState(UMetaHumanCharacter* Character, const FString& OutDir)
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	UMetaHumanCharacterEditorSubsystem* Subsystem = MwhBake::GetSubsystemFor(Character);
	if (!Subsystem)
	{
		Json->SetBoolField(TEXT("ok"), false);
		return MwhBake::ToJson(Json);
	}
	IFileManager::Get().MakeDirectory(*OutDir, true);

	TSharedRef<const FMetaHumanCharacterIdentity::FState> State = Subsystem->GetFaceState(Character);

	FSharedBuffer Serialized;
	State->Serialize(Serialized);
	MwhBake::SaveBuffer(OutDir / TEXT("face_state.bin"), Serialized);

	TArray<float> Coefficients;
	State->GetFaceModelCoefficients(Coefficients);
	MwhBake::SaveFloats(OutDir / TEXT("coefficients.f32"), Coefficients);

	const FMetaHumanRigEvaluatedState Evaluated = State->Evaluate();
	MwhBake::SaveVec3(OutDir / TEXT("state_vertices.f32"), Evaluated.Vertices);
	MwhBake::SaveVec3(OutDir / TEXT("state_normals.f32"), Evaluated.VertexNormals);

	TArray<float> BindPose;
	State->GetRawBindPose(Evaluated.Vertices, BindPose);
	MwhBake::SaveFloats(OutDir / TEXT("bind_pose.f32"), BindPose);

	const TArray<FVector3f> Gizmos = State->EvaluateGizmos(Evaluated.Vertices);
	MwhBake::SaveVec3(OutDir / TEXT("gizmos.f32"), Gizmos);
	const TArray<FVector3f> Landmarks = State->EvaluateLandmarks(Evaluated.Vertices);
	MwhBake::SaveVec3(OutDir / TEXT("landmarks.f32"), Landmarks);

	FString ModelId;
	State->GetModelIdentifier(ModelId);
	float GlobalScale = 1.f;
	const bool bHasGlobalScale = State->GetGlobalScale(GlobalScale);
	const FMetaHumanCharacterIdentity::FSettings Settings = State->GetSettings();

	Json->SetBoolField(TEXT("ok"), true);
	Json->SetNumberField(TEXT("face_state_bytes"), (double)Serialized.GetSize());
	Json->SetNumberField(TEXT("internal_serialization_version"), State->GetInternalSerializationVersion());
	Json->SetNumberField(TEXT("num_coefficients"), Coefficients.Num());
	Json->SetNumberField(TEXT("num_state_vertices"), Evaluated.Vertices.Num());
	Json->SetNumberField(TEXT("bind_pose_floats"), BindPose.Num());
	Json->SetNumberField(TEXT("num_gizmos"), Gizmos.Num());
	Json->SetNumberField(TEXT("num_landmarks"), Landmarks.Num());
	Json->SetStringField(TEXT("model_id"), ModelId);
	Json->SetNumberField(TEXT("hf_variant"), State->GetHighFrequencyVariant());
	Json->SetNumberField(TEXT("num_hf_variants"), State->GetNumHighFrequencyVariants());
	Json->SetNumberField(TEXT("face_scale"), State->GetFaceScale());
	Json->SetBoolField(TEXT("has_global_scale"), bHasGlobalScale);
	Json->SetNumberField(TEXT("global_scale"), GlobalScale);
	Json->SetNumberField(TEXT("global_vertex_delta_scale"), Settings.GlobalVertexDeltaScale());
	Json->SetNumberField(TEXT("global_high_frequency_scale"), Settings.GlobalHighFrequencyScale());
	Json->SetNumberField(TEXT("from_body_vertex_delta_scale"), State->GetFromBodyVertexDeltaScale());
	return MwhBake::ToJson(Json);
}

FString UMwhBakeLibrary::ExportStoredBuffers(UMetaHumanCharacter* Character, const FString& OutDir, const FString& Prefix)
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	if (!IsValid(Character))
	{
		Json->SetBoolField(TEXT("ok"), false);
		return MwhBake::ToJson(Json);
	}
	IFileManager::Get().MakeDirectory(*OutDir, true);

	Json->SetBoolField(TEXT("has_face_dna"), Character->HasFaceDNA());
	Json->SetBoolField(TEXT("has_face_dna_blendshapes"), Character->HasFaceDNABlendshapes());
	Json->SetBoolField(TEXT("has_body_dna"), Character->HasBodyDNA());
	if (Character->HasFaceDNA())
	{
		const TArray<uint8> Buffer = Character->GetFaceDNABuffer();
		FFileHelper::SaveArrayToFile(Buffer, *(OutDir / (Prefix + TEXT("face.dna"))));
		Json->SetNumberField(TEXT("face_dna_bytes"), Buffer.Num());
	}
	if (Character->HasBodyDNA())
	{
		const TArray<uint8> Buffer = Character->GetBodyDNABuffer();
		FFileHelper::SaveArrayToFile(Buffer, *(OutDir / (Prefix + TEXT("body.dna"))));
		Json->SetNumberField(TEXT("body_dna_bytes"), Buffer.Num());
	}
	const FSharedBuffer FaceState = Character->GetFaceStateData();
	if (FaceState.GetSize() > 0)
	{
		MwhBake::SaveBuffer(OutDir / (Prefix + TEXT("face_state.bin")), FaceState);
		Json->SetNumberField(TEXT("face_state_bytes"), (double)FaceState.GetSize());
	}
	const FSharedBuffer BodyState = Character->GetBodyStateData();
	if (BodyState.GetSize() > 0)
	{
		MwhBake::SaveBuffer(OutDir / (Prefix + TEXT("body_state.bin")), BodyState);
		Json->SetNumberField(TEXT("body_state_bytes"), (double)BodyState.GetSize());
	}
	Json->SetBoolField(TEXT("ok"), true);
	return MwhBake::ToJson(Json);
}

bool UMwhBakeLibrary::RandomizeFace(UMetaHumanCharacter* Character, float Magnitude)
{
	UMetaHumanCharacterEditorSubsystem* Subsystem = MwhBake::GetSubsystemFor(Character);
	if (!Subsystem)
	{
		return false;
	}
	TSharedRef<FMetaHumanCharacterIdentity::FState> State = Subsystem->CopyFaceState(Character);
	State->Randomize(Magnitude);
	Subsystem->CommitFaceState(Character, State);
	return true;
}

bool UMwhBakeLibrary::BlendFacePresets(UMetaHumanCharacter* Character, const TArray<UMetaHumanCharacter*>& Presets, const TArray<float>& Weights, int32 BlendOption, int32 RegionIndex, bool bSymmetric)
{
	UMetaHumanCharacterEditorSubsystem* Subsystem = MwhBake::GetSubsystemFor(Character);
	if (!Subsystem || Presets.Num() == 0 || Presets.Num() != Weights.Num())
	{
		return false;
	}

	// Preset states are deserialized into copies of the edited state so they share its identity model.
	TArray<TSharedRef<FMetaHumanCharacterIdentity::FState>> PresetStates;
	TArray<TPair<float, const FMetaHumanCharacterIdentity::FState*>> Pairs;
	for (int32 Index = 0; Index < Presets.Num(); ++Index)
	{
		if (!IsValid(Presets[Index]))
		{
			return false;
		}
		TSharedRef<FMetaHumanCharacterIdentity::FState> PresetState = Subsystem->CopyFaceState(Character);
		if (!PresetState->Deserialize(Presets[Index]->GetFaceStateData()))
		{
			UE_LOGFMT(LogMwhBake, Error, "Failed to deserialize face state of {Preset}", Presets[Index]->GetName());
			return false;
		}
		PresetStates.Add(PresetState);
	}
	for (int32 Index = 0; Index < PresetStates.Num(); ++Index)
	{
		Pairs.Add({ Weights[Index], &PresetStates[Index].Get() });
	}

	const EBlendOptions Option = BlendOption == 0 ? EBlendOptions::Proportions : (BlendOption == 1 ? EBlendOptions::Features : EBlendOptions::Both);
	TSharedRef<FMetaHumanCharacterIdentity::FState> State = Subsystem->CopyFaceState(Character);
	State->BlendPresets(RegionIndex, Pairs, Option, bSymmetric);
	Subsystem->CommitFaceState(Character, State);
	return true;
}

bool UMwhBakeLibrary::SetFaceHighFrequencyVariant(UMetaHumanCharacter* Character, int32 Variant)
{
	UMetaHumanCharacterEditorSubsystem* Subsystem = MwhBake::GetSubsystemFor(Character);
	if (!Subsystem)
	{
		return false;
	}
	TSharedRef<FMetaHumanCharacterIdentity::FState> State = Subsystem->CopyFaceState(Character);
	if (Variant >= State->GetNumHighFrequencyVariants())
	{
		return false;
	}
	State->SetHighFrequencyVariant(Variant);
	Subsystem->CommitFaceState(Character, State);
	return true;
}

FString UMwhBakeLibrary::ExportStoredFaceTexture(UMetaHumanCharacter* Character, int32 TextureType, const FString& OutPng)
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetBoolField(TEXT("ok"), false);
	if (!IsValid(Character) || TextureType < 0 || TextureType >= static_cast<int32>(EFaceTextureType::Count))
	{
		return MwhBake::ToJson(Json);
	}
	const EFaceTextureType Type = static_cast<EFaceTextureType>(TextureType);
	const FMetaHumanCharacterTextureInfo* Info = Character->SynthesizedFaceTexturesInfo.Find(Type);
	if (!Info)
	{
		Json->SetStringField(TEXT("error"), TEXT("no texture info"));
		return MwhBake::ToJson(Json);
	}
	const FSharedBuffer Payload = Character->GetSynthesizedFaceTextureDataAsync(Type).Get();
	const FImageInfo ImageInfo = Info->ToImageInfo();
	Json->SetNumberField(TEXT("width"), ImageInfo.SizeX);
	Json->SetNumberField(TEXT("height"), ImageInfo.SizeY);
	Json->SetNumberField(TEXT("format"), (int32)ImageInfo.Format);
	Json->SetNumberField(TEXT("gamma"), (int32)ImageInfo.GammaSpace);
	Json->SetNumberField(TEXT("payload_bytes"), (double)Payload.GetSize());
	if (Payload.GetSize() < (uint64)ImageInfo.GetImageSizeBytes() || ImageInfo.GetImageSizeBytes() <= 0)
	{
		Json->SetStringField(TEXT("error"), TEXT("payload smaller than image"));
		return MwhBake::ToJson(Json);
	}
	const FImageView View(ImageInfo, const_cast<void*>(Payload.GetData()));
	TArray64<uint8> Png;
	if (!FImageUtils::CompressImage(Png, TEXT("png"), View))
	{
		Json->SetStringField(TEXT("error"), TEXT("png compression failed"));
		return MwhBake::ToJson(Json);
	}
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(OutPng), true);
	const bool bOk = FFileHelper::SaveArrayToFile(TArrayView64<const uint8>(Png.GetData(), Png.Num()), *OutPng);
	Json->SetBoolField(TEXT("ok"), bOk);
	Json->SetNumberField(TEXT("png_bytes"), (double)Png.Num());
	return MwhBake::ToJson(Json);
}

FString UMwhBakeLibrary::DescribeDNA(const FString& DnaFile)
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	TSharedPtr<IDNAReader> Reader = ReadDNAFromFile(DnaFile, EDNADataLayer::All);
	if (!Reader.IsValid())
	{
		Json->SetBoolField(TEXT("ok"), false);
		return MwhBake::ToJson(Json);
	}
	Json->SetBoolField(TEXT("ok"), true);
	Json->SetStringField(TEXT("name"), Reader->GetName());
	Json->SetStringField(TEXT("db_name"), Reader->GetDBName());
	Json->SetNumberField(TEXT("lods"), Reader->GetLODCount());
	Json->SetNumberField(TEXT("joints"), Reader->GetJointCount());
	Json->SetNumberField(TEXT("blend_shape_channels"), Reader->GetBlendShapeChannelCount());
	Json->SetNumberField(TEXT("animated_maps"), Reader->GetAnimatedMapCount());
	Json->SetNumberField(TEXT("psds"), Reader->GetPSDCount());
	Json->SetNumberField(TEXT("raw_controls"), Reader->GetRawControlCount());
	Json->SetNumberField(TEXT("gui_controls"), Reader->GetGUIControlCount());
	TArray<TSharedPtr<FJsonValue>> Meshes;
	for (uint16 MeshIndex = 0; MeshIndex < Reader->GetMeshCount(); ++MeshIndex)
	{
		TSharedRef<FJsonObject> Mesh = MakeShared<FJsonObject>();
		Mesh->SetStringField(TEXT("name"), Reader->GetMeshName(MeshIndex));
		Mesh->SetNumberField(TEXT("vertices"), Reader->GetVertexPositionCount(MeshIndex));
		Meshes.Add(MakeShared<FJsonValueObject>(Mesh));
	}
	Json->SetArrayField(TEXT("meshes"), Meshes);
	return MwhBake::ToJson(Json);
}

FString UMwhBakeLibrary::GetFaceStateInfo(UMetaHumanCharacter* Character)
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	UMetaHumanCharacterEditorSubsystem* Subsystem = MwhBake::GetSubsystemFor(Character);
	if (!Subsystem)
	{
		Json->SetBoolField(TEXT("ok"), false);
		return MwhBake::ToJson(Json);
	}
	TSharedRef<const FMetaHumanCharacterIdentity::FState> State = Subsystem->GetFaceState(Character);
	Json->SetBoolField(TEXT("ok"), true);
	Json->SetNumberField(TEXT("num_gizmos"), State->NumGizmos());
	Json->SetNumberField(TEXT("num_landmarks"), State->NumLandmarks());
	Json->SetNumberField(TEXT("num_hf_variants"), State->GetNumHighFrequencyVariants());
	Json->SetNumberField(TEXT("hf_variant"), State->GetHighFrequencyVariant());
	Json->SetNumberField(TEXT("face_scale"), State->GetFaceScale());
	return MwhBake::ToJson(Json);
}
