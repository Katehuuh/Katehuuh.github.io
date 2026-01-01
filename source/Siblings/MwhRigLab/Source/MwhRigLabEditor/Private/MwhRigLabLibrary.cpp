// MetaWebHuman rig lab helpers.
#include "MwhRigLabLibrary.h"

#include "MetaHumanCharacter.h"
#include "MetaHumanCharacterEditorSubsystem.h"
#include "MetaHumanCharacterIdentity.h"
#include "MetaHumanRigEvaluatedState.h"
#include "Cloud/MetaHumanServiceRequest.h"
#include "Cloud/MetaHumanARServiceRequest.h"
#include "DNAReader.h"
#include "DNAUtils.h"
#include "RigInstance.h"
#include "RigLogic.h"
#include "SkelMeshDNAUtils.h"
#include "Engine/SkeletalMesh.h"
#include "dna/BinaryStreamWriter.h"
#include "dna/types/Aliases.h"

#include "Async/TaskGraphInterfaces.h"
#include "Containers/BackgroundableTicker.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HttpManager.h"
#include "HttpModule.h"
#include "Logging/StructuredLog.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

#include <atomic>

#include UE_INLINE_GENERATED_CPP_BY_NAME(MwhRigLabLibrary)

DEFINE_LOG_CATEGORY_STATIC(LogMwhRigLab, Log, All);

namespace MwhRigLab
{
	// DNA LOD0 mesh order of the MetaHuman face archetype (same order as the cloud DNA; checked against captured requests).
	struct FMeshSlot { const TCHAR* File; int32 DnaMeshIndex; int32 NumVertices; };
	static const FMeshSlot MeshSlots[] = {
		{ TEXT("face"),       0, 24049 },
		{ TEXT("teeth"),      1, 4246 },
		{ TEXT("saliva"),     2, 660 },
		{ TEXT("eye_left"),   3, 770 },
		{ TEXT("eye_right"),  4, 770 },
		{ TEXT("eye_shell"),  5, 552 },
		{ TEXT("eye_lashes"), 6, 2144 },
		{ TEXT("eye_edge"),   7, 268 },
		{ TEXT("cartilage"),  8, 386 },
	};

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

	// Same pumping as UE::MetaHuman::WaitForCloudRequests: HTTP, EOS auth, game-thread tasks, backgroundable ticker.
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
			UE_LOGFMT(LogMwhRigLab, Error, "Character is not valid or not added for editing");
			return nullptr;
		}
		return Subsystem;
	}

	static bool SaveBytes(const FString& Path, const void* Data, int64 NumBytes)
	{
		TArray64<uint8> Bytes;
		Bytes.Append(reinterpret_cast<const uint8*>(Data), NumBytes);
		return FFileHelper::SaveArrayToFile(Bytes, *Path);
	}

	template <typename T>
	static bool SaveArray(const FString& Path, TConstArrayView<T> Values)
	{
		return SaveBytes(Path, Values.GetData(), (int64)Values.Num() * (int64)sizeof(T));
	}

	template <typename T>
	static bool SaveArray(const FString& Path, const TArray<T>& Values)
	{
		return SaveBytes(Path, Values.GetData(), (int64)Values.Num() * (int64)sizeof(T));
	}

	static bool LoadFloats(const FString& Path, TArray<float>& Out)
	{
		TArray<uint8> Bytes;
		if (!FFileHelper::LoadFileToArray(Bytes, *Path, FILEREAD_Silent))
		{
			return false;
		}
		Out.SetNumUninitialized(Bytes.Num() / (int32)sizeof(float));
		FMemory::Memcpy(Out.GetData(), Bytes.GetData(), Out.Num() * sizeof(float));
		return true;
	}

	static bool LoadVec3(const FString& Path, TArray<FVector>& Out)
	{
		TArray<float> Flat;
		if (!LoadFloats(Path, Flat) || Flat.Num() % 3 != 0)
		{
			return false;
		}
		Out.Reset(Flat.Num() / 3);
		for (int32 Index = 0; Index < Flat.Num(); Index += 3)
		{
			Out.Add(FVector(Flat[Index], Flat[Index + 1], Flat[Index + 2]));
		}
		return true;
	}

	static TArray<TSharedPtr<FJsonValue>> ToJsonArray(TConstArrayView<uint16> Values)
	{
		TArray<TSharedPtr<FJsonValue>> Out;
		Out.Reserve(Values.Num());
		for (uint16 V : Values)
		{
			Out.Add(MakeShared<FJsonValueNumber>(V));
		}
		return Out;
	}

	// Appends a uint16 array view to a concatenated buffer and returns the offset (in elements).
	template <typename T>
	static int64 Append(TArray64<T>& Buffer, TConstArrayView<T> Values)
	{
		const int64 Offset = Buffer.Num();
		Buffer.Append(Values.GetData(), Values.Num());
		return Offset;
	}

	template <typename T>
	static bool SaveArray64(const FString& Path, const TArray64<T>& Values)
	{
		return SaveBytes(Path, Values.GetData(), Values.Num() * (int64)sizeof(T));
	}
}

FString UMwhRigLabLibrary::CheckCloudLogin(float TimeoutSeconds)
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
		MwhRigLab::PumpCloud();
	}

	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetBoolField(TEXT("logged_in"), Result->bLoggedIn);
	Json->SetBoolField(TEXT("timed_out"), !Result->bDone);
	Json->SetNumberField(TEXT("seconds"), FPlatformTime::Seconds() - Start);
	return MwhRigLab::ToJson(Json);
}

bool UMwhRigLabLibrary::InitializeFromPreset(UMetaHumanCharacter* Character, UMetaHumanCharacter* Preset)
{
	UMetaHumanCharacterEditorSubsystem* Subsystem = MwhRigLab::GetSubsystemFor(Character);
	if (!Subsystem || !IsValid(Preset))
	{
		return false;
	}
	Subsystem->InitializeFromPreset(Character, Preset);
	return true;
}

bool UMwhRigLabLibrary::ResetFace(UMetaHumanCharacter* Character)
{
	UMetaHumanCharacterEditorSubsystem* Subsystem = MwhRigLab::GetSubsystemFor(Character);
	if (!Subsystem)
	{
		return false;
	}
	TSharedRef<FMetaHumanCharacterIdentity::FState> State = Subsystem->CopyFaceState(Character);
	State->Reset();
	Subsystem->CommitFaceState(Character, State);
	return true;
}

bool UMwhRigLabLibrary::SetFaceCoefficients(UMetaHumanCharacter* Character, const TArray<float>& Coefficients)
{
	UMetaHumanCharacterEditorSubsystem* Subsystem = MwhRigLab::GetSubsystemFor(Character);
	if (!Subsystem)
	{
		return false;
	}
	TSharedRef<FMetaHumanCharacterIdentity::FState> State = Subsystem->CopyFaceState(Character);
	TArray<float> Current;
	State->GetFaceModelCoefficients(Current);
	if (Current.Num() != Coefficients.Num())
	{
		UE_LOGFMT(LogMwhRigLab, Error, "SetFaceCoefficients: expected {Expected} floats, got {Got}", Current.Num(), Coefficients.Num());
		return false;
	}
	State->SetFaceModelCoefficients(Coefficients);
	Subsystem->CommitFaceState(Character, State);
	return true;
}

bool UMwhRigLabLibrary::SetFaceHighFrequencyVariant(UMetaHumanCharacter* Character, int32 Variant)
{
	UMetaHumanCharacterEditorSubsystem* Subsystem = MwhRigLab::GetSubsystemFor(Character);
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

bool UMwhRigLabLibrary::RandomizeFace(UMetaHumanCharacter* Character, float Magnitude)
{
	UMetaHumanCharacterEditorSubsystem* Subsystem = MwhRigLab::GetSubsystemFor(Character);
	if (!Subsystem)
	{
		return false;
	}
	TSharedRef<FMetaHumanCharacterIdentity::FState> State = Subsystem->CopyFaceState(Character);
	State->Randomize(Magnitude);
	Subsystem->CommitFaceState(Character, State);
	return true;
}

FString UMwhRigLabLibrary::GetFaceStateSummary(UMetaHumanCharacter* Character, const FString& OutDir)
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	UMetaHumanCharacterEditorSubsystem* Subsystem = MwhRigLab::GetSubsystemFor(Character);
	if (!Subsystem)
	{
		Json->SetBoolField(TEXT("ok"), false);
		return MwhRigLab::ToJson(Json);
	}
	TSharedRef<const FMetaHumanCharacterIdentity::FState> State = Subsystem->GetFaceState(Character);
	TArray<float> Coefficients;
	State->GetFaceModelCoefficients(Coefficients);
	if (!OutDir.IsEmpty())
	{
		IFileManager::Get().MakeDirectory(*OutDir, true);
		MwhRigLab::SaveArray(OutDir / TEXT("coefficients.f32"), Coefficients);
	}
	FString ModelId;
	State->GetModelIdentifier(ModelId);
	float GlobalScale = 1.f;
	const bool bHasGlobalScale = State->GetGlobalScale(GlobalScale);
	Json->SetBoolField(TEXT("ok"), true);
	Json->SetNumberField(TEXT("num_coefficients"), Coefficients.Num());
	Json->SetStringField(TEXT("model_id"), ModelId);
	Json->SetNumberField(TEXT("hf_variant"), State->GetHighFrequencyVariant());
	Json->SetNumberField(TEXT("num_hf_variants"), State->GetNumHighFrequencyVariants());
	Json->SetNumberField(TEXT("face_scale"), State->GetFaceScale());
	Json->SetBoolField(TEXT("has_global_scale"), bHasGlobalScale);
	Json->SetNumberField(TEXT("global_scale"), GlobalScale);
	Json->SetNumberField(TEXT("global_high_frequency_scale"), State->GetSettings().GlobalHighFrequencyScale());
	Json->SetNumberField(TEXT("global_vertex_delta_scale"), State->GetSettings().GlobalVertexDeltaScale());
	Json->SetNumberField(TEXT("from_body_vertex_delta_scale"), State->GetFromBodyVertexDeltaScale());
	return MwhRigLab::ToJson(Json);
}

FString UMwhRigLabLibrary::DumpAutorigInputs(UMetaHumanCharacter* Character, const FString& OutDir)
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	UMetaHumanCharacterEditorSubsystem* Subsystem = MwhRigLab::GetSubsystemFor(Character);
	if (!Subsystem)
	{
		Json->SetBoolField(TEXT("ok"), false);
		return MwhRigLab::ToJson(Json);
	}
	IFileManager::Get().MakeDirectory(*OutDir, true);
	TSharedRef<const FMetaHumanCharacterIdentity::FState> State = Subsystem->GetFaceState(Character);

	// Mirrors FMetaHumanCharacterEditorCloudRequests::InitFaceAutoRigParams (MetaHumanCharacterService.cpp)
	const TArray<FVector3f> ConformedVertices = State->Evaluate().Vertices;
	TArray<float> BindPose;
	TArray<float> Coefficients;
	FString ModelId;
	float Scale = 1.0f;
	State->GetRawBindPose(ConformedVertices, BindPose);
	State->GetFaceModelCoefficients(Coefficients);
	State->GetModelIdentifier(ModelId);
	State->GetGlobalScale(Scale);
	int32 HighFrequency = State->GetHighFrequencyVariant();
	if (State->GetSettings().GlobalHighFrequencyScale() <= 0)
	{
		HighFrequency = -1;
	}

	for (const MwhRigLab::FMeshSlot& Slot : MwhRigLab::MeshSlots)
	{
		TArray<FVector3f> Mesh;
		Mesh.Reserve(Slot.NumVertices);
		for (int32 VertexIndex = 0; VertexIndex < Slot.NumVertices; ++VertexIndex)
		{
			Mesh.Add(State->GetRawVertex(ConformedVertices, Slot.DnaMeshIndex, VertexIndex));
		}
		MwhRigLab::SaveArray(OutDir / FString::Printf(TEXT("request_%s.f32"), Slot.File), Mesh);
	}
	MwhRigLab::SaveArray(OutDir / TEXT("request_bind_pose.f32"), BindPose);
	MwhRigLab::SaveArray(OutDir / TEXT("request_solver_coefficients.f32"), Coefficients);
	MwhRigLab::SaveArray(OutDir / TEXT("state_vertices.f32"), ConformedVertices);

	TSharedRef<FJsonObject> Params = MakeShared<FJsonObject>();
	Params->SetNumberField(TEXT("high_frequency_index"), HighFrequency);
	Params->SetNumberField(TEXT("to_target_scale"), Scale);
	Params->SetStringField(TEXT("model_id"), ModelId);
	FFileHelper::SaveStringToFile(MwhRigLab::ToJson(Params), *(OutDir / TEXT("request_params.json")));

	Json->SetBoolField(TEXT("ok"), true);
	Json->SetNumberField(TEXT("high_frequency_index"), HighFrequency);
	Json->SetNumberField(TEXT("to_target_scale"), Scale);
	Json->SetStringField(TEXT("model_id"), ModelId);
	Json->SetNumberField(TEXT("num_coefficients"), Coefficients.Num());
	Json->SetNumberField(TEXT("bind_pose_floats"), BindPose.Num());
	Json->SetNumberField(TEXT("num_state_vertices"), ConformedVertices.Num());
	return MwhRigLab::ToJson(Json);
}

FString UMwhRigLabLibrary::AutorigRaw(const FString& RequestDir, const FString& OutDnaFile, int32 RigType, int32 Refinement, int32 ExportLayers, float TimeoutSeconds)
{
	using namespace UE::MetaHuman;

	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetBoolField(TEXT("ok"), false);

	FTargetSolveParameters Params;
	TArray<FVector>* Targets[] = {
		&Params.ConformedFaceVertices, &Params.ConformedTeethVertices, &Params.ConformedSalivaVertices,
		&Params.ConformedLeftEyeVertices, &Params.ConformedRightEyeVertices, &Params.ConformedEyeShellVertices,
		&Params.ConformedEyeLashesVertices, &Params.ConformedEyeEdgeVertices, &Params.ConformedCartilageVertices };
	static_assert(UE_ARRAY_COUNT(Targets) == UE_ARRAY_COUNT(MwhRigLab::MeshSlots));
	for (int32 Index = 0; Index < (int32)UE_ARRAY_COUNT(MwhRigLab::MeshSlots); ++Index)
	{
		const FString Path = RequestDir / FString::Printf(TEXT("request_%s.f32"), MwhRigLab::MeshSlots[Index].File);
		if (!MwhRigLab::LoadVec3(Path, *Targets[Index]))
		{
			Json->SetStringField(TEXT("error"), FString::Printf(TEXT("cannot read %s"), *Path));
			return MwhRigLab::ToJson(Json);
		}
	}
	MwhRigLab::LoadFloats(RequestDir / TEXT("request_bind_pose.f32"), Params.BindPose);
	MwhRigLab::LoadFloats(RequestDir / TEXT("request_solver_coefficients.f32"), Params.Coefficients);

	FString ParamsText;
	TSharedPtr<FJsonObject> ParamsJson;
	if (FFileHelper::LoadFileToString(ParamsText, *(RequestDir / TEXT("request_params.json"))))
	{
		FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(ParamsText), ParamsJson);
	}
	if (!ParamsJson.IsValid())
	{
		Json->SetStringField(TEXT("error"), TEXT("cannot read request_params.json"));
		return MwhRigLab::ToJson(Json);
	}
	Params.HighFrequency = (int32)ParamsJson->GetNumberField(TEXT("high_frequency_index"));
	Params.Scale = (float)ParamsJson->GetNumberField(TEXT("to_target_scale"));
	Params.ModelIdentifier = ParamsJson->GetStringField(TEXT("model_id"));
	Params.RigType = RigType == 1 ? ERigType::JointsAndBlendshapes : ERigType::JointsOnly;
	Params.RigRefinementLevel = Refinement == 1 ? ERigRefinementLevel::Medium : ERigRefinementLevel::None;
	Params.ExportLayers = ExportLayers == 1 ? EExportLayers::None : (ExportLayers == 0 ? EExportLayers::Default : EExportLayers::Rbf);

	struct FResult
	{
		std::atomic<bool> bDone{ false };
		std::atomic<bool> bSent{ false };
		std::atomic<int32> FailCode{ -1 };
		std::atomic<bool> bWritten{ false };
		std::atomic<bool> bValid{ false };
	};
	TSharedRef<FResult, ESPMode::ThreadSafe> Result = MakeShared<FResult, ESPMode::ThreadSafe>();

	IFileManager::Get().MakeDirectory(*FPaths::GetPath(OutDnaFile), true);
	TSharedRef<FAutoRigServiceRequest> Request = FAutoRigServiceRequest::CreateRequest(Params);
	Request->AutorigRequestCompleteDelegate.BindLambda([Result, OutDnaFile](const FAutorigResponse& Response)
		{
			if (Response.IsValid() && Response.Dna.IsValid())
			{
				Result->bValid = true;
				const FString PartFile = OutDnaFile + TEXT(".part");
				WriteDNAToFile(Response.Dna.Get(), EDNADataLayer::All, PartFile);
				IFileManager::Get().Delete(*OutDnaFile, false, true, true);
				Result->bWritten = IFileManager::Get().Move(*OutDnaFile, *PartFile, true, true);
			}
			Result->bDone = true;
		});
	Request->OnMetaHumanServiceRequestFailedDelegate.BindLambda([Result](EMetaHumanServiceRequestResult Code)
		{
			Result->FailCode = static_cast<int32>(Code);
			Result->bDone = true;
		});
	Request->OnMetaHumanServiceRequestBeginDelegate.BindLambda([Result]()
		{
			Result->bSent = true;
		});

	const double Start = FPlatformTime::Seconds();
	Request->RequestSolveAsync();
	while (!Result->bDone && FPlatformTime::Seconds() - Start < TimeoutSeconds)
	{
		MwhRigLab::PumpCloud();
	}
	const double Seconds = FPlatformTime::Seconds() - Start;

	Json->SetNumberField(TEXT("seconds"), Seconds);
	Json->SetBoolField(TEXT("sent"), Result->bSent);
	Json->SetBoolField(TEXT("timed_out"), !Result->bDone);
	Json->SetBoolField(TEXT("response_valid"), Result->bValid);
	Json->SetNumberField(TEXT("num_coefficients"), Params.Coefficients.Num());
	Json->SetNumberField(TEXT("bind_pose_floats"), Params.BindPose.Num());
	Json->SetNumberField(TEXT("high_frequency_index"), Params.HighFrequency);
	Json->SetNumberField(TEXT("to_target_scale"), Params.Scale);
	if (Result->FailCode >= 0)
	{
		Json->SetStringField(TEXT("error"), MwhRigLab::ResultName(Result->FailCode));
		Json->SetNumberField(TEXT("fail_code"), Result->FailCode.load());
	}
	else if (!Result->bDone)
	{
		Json->SetStringField(TEXT("error"), TEXT("timeout"));
	}
	else if (!Result->bWritten)
	{
		Json->SetStringField(TEXT("error"), Result->bValid ? TEXT("write failed") : TEXT("invalid response"));
	}
	const bool bOk = Result->bDone && Result->FailCode < 0 && Result->bWritten;
	Json->SetBoolField(TEXT("ok"), bOk);
	if (bOk)
	{
		Json->SetNumberField(TEXT("dna_bytes"), (double)IFileManager::Get().FileSize(*OutDnaFile));
	}
	UE_LOGFMT(LogMwhRigLab, Display, "AutorigRaw {Dir}: ok={Ok} {Sec}s", RequestDir, bOk, Seconds);
	return MwhRigLab::ToJson(Json);
}

FString UMwhRigLabLibrary::ExportDnaArrays(const FString& DnaFile, const FString& OutDir, int32 Flags)
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	TSharedPtr<IDNAReader> Reader = ReadDNAFromFile(DnaFile, EDNADataLayer::All);
	if (!Reader.IsValid())
	{
		Json->SetBoolField(TEXT("ok"), false);
		Json->SetStringField(TEXT("error"), TEXT("cannot read dna"));
		return MwhRigLab::ToJson(Json);
	}
	IFileManager::Get().MakeDirectory(*OutDir, true);
	const IDNAReader& R = *Reader;

	auto Names = [](int32 Count, TFunctionRef<FString(int32)> Get)
		{
			TArray<TSharedPtr<FJsonValue>> Out;
			for (int32 Index = 0; Index < Count; ++Index)
			{
				Out.Add(MakeShared<FJsonValueString>(Get(Index)));
			}
			return Out;
		};

	// descriptor
	Json->SetStringField(TEXT("name"), R.GetName());
	Json->SetStringField(TEXT("db_name"), R.GetDBName());
	Json->SetNumberField(TEXT("generation"), R.GetFileFormatGeneration());
	Json->SetNumberField(TEXT("version"), R.GetFileFormatVersion());
	Json->SetNumberField(TEXT("translation_unit"), (int32)R.GetTranslationUnit());
	Json->SetNumberField(TEXT("rotation_unit"), (int32)R.GetRotationUnit());
	Json->SetNumberField(TEXT("rotation_sequence"), (int32)R.GetRotationSequence());
	const FCoordinateSystem Cs = R.GetCoordinateSystem();
	{
		TArray<TSharedPtr<FJsonValue>> Axes;
		Axes.Add(MakeShared<FJsonValueNumber>((int32)Cs.XAxis));
		Axes.Add(MakeShared<FJsonValueNumber>((int32)Cs.YAxis));
		Axes.Add(MakeShared<FJsonValueNumber>((int32)Cs.ZAxis));
		Json->SetArrayField(TEXT("coordinate_system"), Axes);
	}
	Json->SetNumberField(TEXT("lods"), R.GetLODCount());

	// definition
	const int32 NumJoints = R.GetJointCount();
	Json->SetArrayField(TEXT("joint_names"), Names(NumJoints, [&R](int32 I) { return R.GetJointName((uint16)I); }));
	Json->SetArrayField(TEXT("raw_control_names"), Names(R.GetRawControlCount(), [&R](int32 I) { return R.GetRawControlName((uint16)I); }));
	Json->SetArrayField(TEXT("gui_control_names"), Names(R.GetGUIControlCount(), [&R](int32 I) { return R.GetGUIControlName((uint16)I); }));
	Json->SetArrayField(TEXT("blend_shape_channel_names"), Names(R.GetBlendShapeChannelCount(), [&R](int32 I) { return R.GetBlendShapeChannelName((uint16)I); }));
	Json->SetArrayField(TEXT("animated_map_names"), Names(R.GetAnimatedMapCount(), [&R](int32 I) { return R.GetAnimatedMapName((uint16)I); }));
	Json->SetArrayField(TEXT("mesh_names"), Names(R.GetMeshCount(), [&R](int32 I) { return R.GetMeshName((uint16)I); }));
	{
		TArray<TSharedPtr<FJsonValue>> Lods;
		for (uint16 Lod = 0; Lod < R.GetLODCount(); ++Lod)
		{
			TSharedRef<FJsonObject> L = MakeShared<FJsonObject>();
			L->SetArrayField(TEXT("joints"), MwhRigLab::ToJsonArray(R.GetJointIndicesForLOD(Lod)));
			L->SetArrayField(TEXT("meshes"), MwhRigLab::ToJsonArray(R.GetMeshIndicesForLOD(Lod)));
			L->SetNumberField(TEXT("num_blend_shape_channels"), R.GetBlendShapeChannelIndicesForLOD(Lod).Num());
			L->SetNumberField(TEXT("num_joint_variable_attributes"), R.GetJointVariableAttributeIndices(Lod).Num());
			Lods.Add(MakeShared<FJsonValueObject>(L));
		}
		Json->SetArrayField(TEXT("lod_info"), Lods);
	}
	{
		TArray<uint16> Parents;
		TArray<float> T;
		TArray<float> Rot;
		for (int32 J = 0; J < NumJoints; ++J)
		{
			Parents.Add(R.GetJointParentIndex((uint16)J));
			const FVector Tj = R.GetNeutralJointTranslation((uint16)J);
			const FVector Rj = R.GetNeutralJointRotation((uint16)J);
			T.Append({ (float)Tj.X, (float)Tj.Y, (float)Tj.Z });
			Rot.Append({ (float)Rj.X, (float)Rj.Y, (float)Rj.Z });
		}
		MwhRigLab::SaveArray(OutDir / TEXT("joint_parent.u16"), Parents);
		MwhRigLab::SaveArray(OutDir / TEXT("neutral_t.f32"), T);
		MwhRigLab::SaveArray(OutDir / TEXT("neutral_r.f32"), Rot);
	}

	// behavior: joints
	Json->SetNumberField(TEXT("joint_rows"), R.GetJointRowCount());
	Json->SetNumberField(TEXT("joint_cols"), R.GetJointColumnCount());
	{
		TArray64<uint16> Inputs, Outputs, Joints;
		TArray64<float> Values;
		TArray<TSharedPtr<FJsonValue>> Groups;
		for (uint16 G = 0; G < R.GetJointGroupCount(); ++G)
		{
			TSharedRef<FJsonObject> Jg = MakeShared<FJsonObject>();
			const TArrayView<const uint16> In = R.GetJointGroupInputIndices(G);
			const TArrayView<const uint16> Out = R.GetJointGroupOutputIndices(G);
			const TArrayView<const float> Val = R.GetJointGroupValues(G);
			const TArrayView<const uint16> Jn = R.GetJointGroupJointIndices(G);
			Jg->SetArrayField(TEXT("lods"), MwhRigLab::ToJsonArray(R.GetJointGroupLODs(G)));
			Jg->SetNumberField(TEXT("n_in"), In.Num());
			Jg->SetNumberField(TEXT("n_out"), Out.Num());
			Jg->SetNumberField(TEXT("n_val"), Val.Num());
			Jg->SetNumberField(TEXT("n_joints"), Jn.Num());
			Jg->SetNumberField(TEXT("off_in"), (double)MwhRigLab::Append(Inputs, TConstArrayView<uint16>(In)));
			Jg->SetNumberField(TEXT("off_out"), (double)MwhRigLab::Append(Outputs, TConstArrayView<uint16>(Out)));
			Jg->SetNumberField(TEXT("off_val"), (double)MwhRigLab::Append(Values, TConstArrayView<float>(Val)));
			Jg->SetNumberField(TEXT("off_joints"), (double)MwhRigLab::Append(Joints, TConstArrayView<uint16>(Jn)));
			Groups.Add(MakeShared<FJsonValueObject>(Jg));
		}
		Json->SetArrayField(TEXT("joint_groups"), Groups);
		MwhRigLab::SaveArray64(OutDir / TEXT("jg_inputs.u16"), Inputs);
		MwhRigLab::SaveArray64(OutDir / TEXT("jg_outputs.u16"), Outputs);
		MwhRigLab::SaveArray64(OutDir / TEXT("jg_values.f32"), Values);
		MwhRigLab::SaveArray64(OutDir / TEXT("jg_joints.u16"), Joints);
		Json->SetNumberField(TEXT("jg_total_values"), (double)Values.Num());
	}

	// behavior: PSDs, GUI->raw, blend shape channels, animated maps
	Json->SetNumberField(TEXT("psd_count"), R.GetPSDCount());
	MwhRigLab::SaveArray(OutDir / TEXT("psd_rows.u16"), TConstArrayView<uint16>(R.GetPSDRowIndices()));
	MwhRigLab::SaveArray(OutDir / TEXT("psd_cols.u16"), TConstArrayView<uint16>(R.GetPSDColumnIndices()));
	MwhRigLab::SaveArray(OutDir / TEXT("psd_values.f32"), TConstArrayView<float>(R.GetPSDValues()));
	MwhRigLab::SaveArray(OutDir / TEXT("gui2raw_in.u16"), TConstArrayView<uint16>(R.GetGUIToRawInputIndices()));
	MwhRigLab::SaveArray(OutDir / TEXT("gui2raw_out.u16"), TConstArrayView<uint16>(R.GetGUIToRawOutputIndices()));
	MwhRigLab::SaveArray(OutDir / TEXT("gui2raw_from.f32"), TConstArrayView<float>(R.GetGUIToRawFromValues()));
	MwhRigLab::SaveArray(OutDir / TEXT("gui2raw_to.f32"), TConstArrayView<float>(R.GetGUIToRawToValues()));
	MwhRigLab::SaveArray(OutDir / TEXT("gui2raw_slope.f32"), TConstArrayView<float>(R.GetGUIToRawSlopeValues()));
	MwhRigLab::SaveArray(OutDir / TEXT("gui2raw_cut.f32"), TConstArrayView<float>(R.GetGUIToRawCutValues()));
	MwhRigLab::SaveArray(OutDir / TEXT("bsc_lods.u16"), TConstArrayView<uint16>(R.GetBlendShapeChannelLODs()));
	MwhRigLab::SaveArray(OutDir / TEXT("bsc_in.u16"), TConstArrayView<uint16>(R.GetBlendShapeChannelInputIndices()));
	MwhRigLab::SaveArray(OutDir / TEXT("bsc_out.u16"), TConstArrayView<uint16>(R.GetBlendShapeChannelOutputIndices()));
	MwhRigLab::SaveArray(OutDir / TEXT("am_lods.u16"), TConstArrayView<uint16>(R.GetAnimatedMapLODs()));
	MwhRigLab::SaveArray(OutDir / TEXT("am_in.u16"), TConstArrayView<uint16>(R.GetAnimatedMapInputIndices()));
	MwhRigLab::SaveArray(OutDir / TEXT("am_out.u16"), TConstArrayView<uint16>(R.GetAnimatedMapOutputIndices()));
	MwhRigLab::SaveArray(OutDir / TEXT("am_from.f32"), TConstArrayView<float>(R.GetAnimatedMapFromValues()));
	MwhRigLab::SaveArray(OutDir / TEXT("am_to.f32"), TConstArrayView<float>(R.GetAnimatedMapToValues()));
	MwhRigLab::SaveArray(OutDir / TEXT("am_slope.f32"), TConstArrayView<float>(R.GetAnimatedMapSlopeValues()));
	MwhRigLab::SaveArray(OutDir / TEXT("am_cut.f32"), TConstArrayView<float>(R.GetAnimatedMapCutValues()));

	// geometry
	TArray<TSharedPtr<FJsonValue>> Meshes;
	const TArrayView<const uint16> Lod0Meshes = R.GetMeshIndicesForLOD(0);
	for (uint16 M = 0; M < R.GetMeshCount(); ++M)
	{
		TSharedRef<FJsonObject> Mj = MakeShared<FJsonObject>();
		Mj->SetStringField(TEXT("name"), R.GetMeshName(M));
		Mj->SetNumberField(TEXT("vertices"), R.GetVertexPositionCount(M));
		Mj->SetNumberField(TEXT("skin_weights"), R.GetSkinWeightsCount(M));
		Mj->SetNumberField(TEXT("max_influence"), R.GetMaximumInfluencePerVertex(M));
		Mj->SetNumberField(TEXT("blend_shape_targets"), R.GetBlendShapeTargetCount(M));
		const bool bLod0 = Lod0Meshes.Contains(M);
		if (Flags & 1)
		{
			const TArrayView<const float> Xs = R.GetVertexPositionXs(M);
			const TArrayView<const float> Ys = R.GetVertexPositionYs(M);
			const TArrayView<const float> Zs = R.GetVertexPositionZs(M);
			TArray<float> Xyz;
			Xyz.SetNumUninitialized(Xs.Num() * 3);
			for (int32 V = 0; V < Xs.Num(); ++V)
			{
				Xyz[3 * V] = Xs[V];
				Xyz[3 * V + 1] = Ys[V];
				Xyz[3 * V + 2] = Zs[V];
			}
			MwhRigLab::SaveArray(OutDir / FString::Printf(TEXT("mesh_%d.f32"), M), Xyz);
		}
		if ((Flags & 2) && bLod0)
		{
			TArray<uint16> Counts, Joints;
			TArray<float> Weights;
			const uint32 NumSkin = R.GetSkinWeightsCount(M);
			for (uint32 V = 0; V < NumSkin; ++V)
			{
				const TArrayView<const float> W = R.GetSkinWeightsValues(M, V);
				const TArrayView<const uint16> Jw = R.GetSkinWeightsJointIndices(M, V);
				Counts.Add((uint16)W.Num());
				Weights.Append(W.GetData(), W.Num());
				Joints.Append(Jw.GetData(), Jw.Num());
			}
			MwhRigLab::SaveArray(OutDir / FString::Printf(TEXT("skin_%d_n.u16"), M), Counts);
			MwhRigLab::SaveArray(OutDir / FString::Printf(TEXT("skin_%d_j.u16"), M), Joints);
			MwhRigLab::SaveArray(OutDir / FString::Printf(TEXT("skin_%d_w.f32"), M), Weights);
		}
		if ((Flags & 4) && bLod0 && R.GetBlendShapeTargetCount(M) > 0)
		{
			TArray<uint16> Channels;
			TArray<uint32> Counts;
			TArray64<uint32> VertexIndices;
			TArray64<float> Deltas;
			for (uint16 T = 0; T < R.GetBlendShapeTargetCount(M); ++T)
			{
				Channels.Add(R.GetBlendShapeChannelIndex(M, T));
				const TArrayView<const float> Dx = R.GetBlendShapeTargetDeltaXs(M, T);
				const TArrayView<const float> Dy = R.GetBlendShapeTargetDeltaYs(M, T);
				const TArrayView<const float> Dz = R.GetBlendShapeTargetDeltaZs(M, T);
				const TArrayView<const uint32> Vi = R.GetBlendShapeTargetVertexIndices(M, T);
				Counts.Add((uint32)Vi.Num());
				VertexIndices.Append(Vi.GetData(), Vi.Num());
				for (int32 D = 0; D < Dx.Num(); ++D)
				{
					Deltas.Add(Dx[D]);
					Deltas.Add(Dy[D]);
					Deltas.Add(Dz[D]);
				}
			}
			MwhRigLab::SaveArray(OutDir / FString::Printf(TEXT("bs_%d_ch.u16"), M), Channels);
			MwhRigLab::SaveArray(OutDir / FString::Printf(TEXT("bs_%d_n.u32"), M), Counts);
			MwhRigLab::SaveArray64(OutDir / FString::Printf(TEXT("bs_%d_v.u32"), M), VertexIndices);
			MwhRigLab::SaveArray64(OutDir / FString::Printf(TEXT("bs_%d_d.f32"), M), Deltas);
		}
		Meshes.Add(MakeShared<FJsonValueObject>(Mj));
	}
	Json->SetArrayField(TEXT("meshes"), Meshes);

	// RBF poses (joint outputs may depend on the identity) and twist/swing setups
	Json->SetNumberField(TEXT("rbf_pose_count"), R.GetRBFPoseCount());
	Json->SetNumberField(TEXT("rbf_solver_count"), R.GetRBFSolverCount());
	Json->SetNumberField(TEXT("twist_count"), R.GetTwistCount());
	Json->SetNumberField(TEXT("swing_count"), R.GetSwingCount());
	if (Flags & 8)
	{
		TArray64<uint16> OutIdx;
		TArray64<float> OutVal;
		TArray<uint32> Counts;
		TArray<float> Scales;
		for (uint16 P = 0; P < R.GetRBFPoseCount(); ++P)
		{
			const TArrayView<const uint16> I = R.GetRBFPoseJointOutputIndices(P);
			const TArrayView<const float> V = R.GetRBFPoseJointOutputValues(P);
			Counts.Add((uint32)I.Num());
			Counts.Add((uint32)V.Num());
			OutIdx.Append(I.GetData(), I.Num());
			OutVal.Append(V.GetData(), V.Num());
			Scales.Add(R.GetRBFPoseScale(P));
		}
		Json->SetArrayField(TEXT("rbf_pose_names"), Names(R.GetRBFPoseCount(), [&R](int32 I) { return R.GetRBFPoseName((uint16)I); }));
		MwhRigLab::SaveArray(OutDir / TEXT("rbf_pose_counts.u32"), Counts);
		MwhRigLab::SaveArray(OutDir / TEXT("rbf_pose_scale.f32"), Scales);
		MwhRigLab::SaveArray64(OutDir / TEXT("rbf_pose_out.u16"), OutIdx);
		MwhRigLab::SaveArray64(OutDir / TEXT("rbf_pose_val.f32"), OutVal);
		TArray64<float> SolverVals;
		TArray<uint32> SolverCounts;
		for (uint16 S = 0; S < R.GetRBFSolverCount(); ++S)
		{
			const TArrayView<const float> V = R.GetRBFSolverRawControlValues(S);
			SolverCounts.Add((uint32)V.Num());
			SolverVals.Append(V.GetData(), V.Num());
		}
		MwhRigLab::SaveArray(OutDir / TEXT("rbf_solver_counts.u32"), SolverCounts);
		MwhRigLab::SaveArray64(OutDir / TEXT("rbf_solver_vals.f32"), SolverVals);
		TArray64<float> Tw;
		for (uint16 T = 0; T < R.GetTwistCount(); ++T)
		{
			Tw.Append(R.GetTwistBlendWeights(T).GetData(), R.GetTwistBlendWeights(T).Num());
		}
		for (uint16 S = 0; S < R.GetSwingCount(); ++S)
		{
			Tw.Append(R.GetSwingBlendWeights(S).GetData(), R.GetSwingBlendWeights(S).Num());
		}
		MwhRigLab::SaveArray64(OutDir / TEXT("twist_swing_w.f32"), Tw);
	}

	Json->SetBoolField(TEXT("ok"), true);
	const FString Text = MwhRigLab::ToJson(Json);
	FFileHelper::SaveStringToFile(Text, *(OutDir / TEXT("dna.json")));
	TSharedRef<FJsonObject> Summary = MakeShared<FJsonObject>();
	Summary->SetBoolField(TEXT("ok"), true);
	Summary->SetNumberField(TEXT("joints"), NumJoints);
	Summary->SetNumberField(TEXT("joint_groups"), R.GetJointGroupCount());
	Summary->SetNumberField(TEXT("jg_total_values"), Json->GetNumberField(TEXT("jg_total_values")));
	Summary->SetNumberField(TEXT("raw_controls"), R.GetRawControlCount());
	Summary->SetNumberField(TEXT("psds"), R.GetPSDCount());
	Summary->SetNumberField(TEXT("blend_shape_channels"), R.GetBlendShapeChannelCount());
	Summary->SetNumberField(TEXT("rbf_poses"), R.GetRBFPoseCount());
	return MwhRigLab::ToJson(Summary);
}

FString UMwhRigLabLibrary::EvaluateExpression(UMetaHumanCharacter* Character, const FString& ExpressionName, float Activation, const FString& OutFile)
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	UMetaHumanCharacterEditorSubsystem* Subsystem = MwhRigLab::GetSubsystemFor(Character);
	if (!Subsystem)
	{
		Json->SetBoolField(TEXT("ok"), false);
		return MwhRigLab::ToJson(Json);
	}
	TSharedRef<FMetaHumanCharacterIdentity::FState> State = Subsystem->CopyFaceState(Character);
	TMap<FString, float> Activations;
	Activations.Add(ExpressionName, Activation);
	State->SetExpressionActivations(Activations);
	const FMetaHumanRigEvaluatedState Evaluated = State->Evaluate();
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(OutFile), true);
	MwhRigLab::SaveArray(OutFile, Evaluated.Vertices);
	Json->SetBoolField(TEXT("ok"), true);
	Json->SetNumberField(TEXT("num_vertices"), Evaluated.Vertices.Num());
	return MwhRigLab::ToJson(Json);
}

FString UMwhRigLabLibrary::EvaluateRigLogic(const FString& DnaFile, const FString& ControlsFile, const FString& OutFile, int32 LOD)
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetBoolField(TEXT("ok"), false);
	TSharedPtr<IDNAReader> Reader = ReadDNAFromFile(DnaFile, EDNADataLayer::All);
	if (!Reader.IsValid())
	{
		Json->SetStringField(TEXT("error"), TEXT("cannot read dna"));
		return MwhRigLab::ToJson(Json);
	}
	FRigLogicConfiguration Config;
	Config.RotationType = ERigLogicRotationType::EulerAngles;
	Config.LoadBlendShapes = false;
	Config.LoadAnimatedMaps = false;
	Config.LoadMachineLearnedBehavior = false;
	TSharedRef<FRigLogic> RigLogic = MakeShared<FRigLogic>(Reader.Get(), Config);
	TUniquePtr<FRigInstance> Instance = MakeUnique<FRigInstance>(&RigLogic.Get());
	Instance->SetLOD((uint16)LOD);

	TArray<float> Controls;
	const int32 NumRaw = Instance->GetRawControlCount();
	if (!MwhRigLab::LoadFloats(ControlsFile, Controls) || NumRaw == 0 || Controls.Num() % NumRaw != 0)
	{
		Json->SetStringField(TEXT("error"), FString::Printf(TEXT("controls file must hold K x %d floats"), NumRaw));
		return MwhRigLab::ToJson(Json);
	}
	const int32 K = Controls.Num() / NumRaw;
	TArray64<float> Joints;
	TArray64<float> Psd;
	int32 NumJointOutputs = 0;
	for (int32 k = 0; k < K; ++k)
	{
		for (int32 i = 0; i < NumRaw; ++i)
		{
			Instance->SetRawControl((uint16)i, Controls[k * NumRaw + i]);
		}
		RigLogic->Calculate(Instance.Get());
		const TArrayView<const float> Out = Instance->GetJointOutputs();
		NumJointOutputs = Out.Num();
		Joints.Append(Out.GetData(), Out.Num());
		const TArrayView<const float> P = Instance->GetPSDControlValues();
		Psd.Append(P.GetData(), P.Num());
	}
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(OutFile), true);
	MwhRigLab::SaveArray64(OutFile, Joints);
	MwhRigLab::SaveArray64(OutFile + TEXT(".psd.f32"), Psd);
	Json->SetBoolField(TEXT("ok"), true);
	Json->SetNumberField(TEXT("evaluations"), K);
	Json->SetNumberField(TEXT("raw_controls"), NumRaw);
	Json->SetNumberField(TEXT("joint_outputs"), NumJointOutputs);
	Json->SetNumberField(TEXT("psd_controls"), Instance->GetPSDControlCount());
	return MwhRigLab::ToJson(Json);
}

FString UMwhRigLabLibrary::ExportArchetypeAndStateDna(UMetaHumanCharacter* Character, const FString& OutArchetypeDna, const FString& OutStateDna)
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetBoolField(TEXT("ok"), false);
	USkeletalMesh* Archetype = UMetaHumanCharacterEditorSubsystem::GetFaceArchetypeMesh(EMetaHumanCharacterTemplateType::MetaHuman);
	TSharedPtr<IDNAReader> ArchetypeDna = Archetype ? USkelMeshDNAUtils::GetDNAReader(Archetype) : nullptr;
	if (!ArchetypeDna.IsValid())
	{
		Json->SetStringField(TEXT("error"), TEXT("no archetype face DNA"));
		return MwhRigLab::ToJson(Json);
	}
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(OutArchetypeDna), true);
	WriteDNAToFile(ArchetypeDna.Get(), EDNADataLayer::All, OutArchetypeDna);
	Json->SetNumberField(TEXT("archetype_bytes"), (double)IFileManager::Get().FileSize(*OutArchetypeDna));
	if (IsValid(Character) && !OutStateDna.IsEmpty())
	{
		UMetaHumanCharacterEditorSubsystem* Subsystem = MwhRigLab::GetSubsystemFor(Character);
		if (Subsystem)
		{
			TSharedRef<const FMetaHumanCharacterIdentity::FState> State = Subsystem->GetFaceState(Character);
			TSharedRef<IDNAReader> StateDna = State->StateToDna(ArchetypeDna->Unwrap());
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(OutStateDna), true);
			WriteDNAToFile(&StateDna.Get(), EDNADataLayer::All, OutStateDna);
			Json->SetNumberField(TEXT("state_bytes"), (double)IFileManager::Get().FileSize(*OutStateDna));
		}
	}
	Json->SetBoolField(TEXT("ok"), true);
	return MwhRigLab::ToJson(Json);
}

FString UMwhRigLabLibrary::WriteDnaWithJointBehavior(const FString& BaseDna, const FString& LayoutDna, const FString& ValuesFile, const FString& OutDna)
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetBoolField(TEXT("ok"), false);
	TSharedPtr<IDNAReader> Base = ReadDNAFromFile(BaseDna, EDNADataLayer::All);
	TSharedPtr<IDNAReader> Layout = (LayoutDna.IsEmpty() || LayoutDna == BaseDna) ? Base : ReadDNAFromFile(LayoutDna, EDNADataLayer::All);
	if (!Base.IsValid() || !Layout.IsValid())
	{
		Json->SetStringField(TEXT("error"), TEXT("cannot read base or layout dna"));
		return MwhRigLab::ToJson(Json);
	}
	TArray<float> Values;
	int64 Expected = 0;
	for (uint16 G = 0; G < Layout->GetJointGroupCount(); ++G)
	{
		Expected += Layout->GetJointGroupValues(G).Num();
	}
	if (!MwhRigLab::LoadFloats(ValuesFile, Values) || Values.Num() != Expected)
	{
		Json->SetStringField(TEXT("error"), FString::Printf(TEXT("values file must hold %lld floats"), Expected));
		return MwhRigLab::ToJson(Json);
	}
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(OutDna), true);
	const FString Part = OutDna + TEXT(".part");
	{
		auto Stream = dna::makeScoped<dna::FileStream>(TCHAR_TO_UTF8(*Part), dna::FileStream::AccessMode::Write, dna::FileStream::OpenMode::Binary);
		auto Writer = dna::makeScoped<dna::BinaryStreamWriter>(Stream.get());
		Writer->setFrom(Base->Unwrap(), dna::DataLayer::All, dna::UnknownLayerPolicy::Preserve);
		Writer->setJointRowCount(Layout->GetJointRowCount());
		Writer->setJointColumnCount(Layout->GetJointColumnCount());
		Writer->clearJointGroups();
		int64 Offset = 0;
		for (uint16 G = 0; G < Layout->GetJointGroupCount(); ++G)
		{
			const TArrayView<const uint16> Lods = Layout->GetJointGroupLODs(G);
			const TArrayView<const uint16> In = Layout->GetJointGroupInputIndices(G);
			const TArrayView<const uint16> Out = Layout->GetJointGroupOutputIndices(G);
			const TArrayView<const uint16> Jn = Layout->GetJointGroupJointIndices(G);
			const int32 N = Layout->GetJointGroupValues(G).Num();
			Writer->setJointGroupLODs(G, Lods.GetData(), (uint16)Lods.Num());
			Writer->setJointGroupInputIndices(G, In.GetData(), (uint16)In.Num());
			Writer->setJointGroupOutputIndices(G, Out.GetData(), (uint16)Out.Num());
			Writer->setJointGroupJointIndices(G, Jn.GetData(), (uint16)Jn.Num());
			Writer->setJointGroupValues(G, Values.GetData() + Offset, (uint32)N);
			Offset += N;
		}
		Writer->write();
	}
	IFileManager::Get().Delete(*OutDna, false, true, true);
	const bool bMoved = IFileManager::Get().Move(*OutDna, *Part, true, true);
	Json->SetBoolField(TEXT("ok"), bMoved);
	Json->SetNumberField(TEXT("values"), (double)Expected);
	Json->SetNumberField(TEXT("joint_groups"), Layout->GetJointGroupCount());
	return MwhRigLab::ToJson(Json);
}

FString UMwhRigLabLibrary::CompareRigLogic(const FString& DnaA, const FString& DnaB, const FString& ControlsFile, const FString& OutFile, int32 LOD)
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetBoolField(TEXT("ok"), false);
	TSharedPtr<IDNAReader> RA = ReadDNAFromFile(DnaA, EDNADataLayer::All);
	TSharedPtr<IDNAReader> RB = ReadDNAFromFile(DnaB, EDNADataLayer::All);
	if (!RA.IsValid() || !RB.IsValid())
	{
		Json->SetStringField(TEXT("error"), TEXT("cannot read dna"));
		return MwhRigLab::ToJson(Json);
	}
	FRigLogicConfiguration Config;
	Config.RotationType = ERigLogicRotationType::EulerAngles;
	Config.LoadBlendShapes = false;
	Config.LoadAnimatedMaps = false;
	Config.LoadMachineLearnedBehavior = false;
	TSharedRef<FRigLogic> LA = MakeShared<FRigLogic>(RA.Get(), Config);
	TSharedRef<FRigLogic> LB = MakeShared<FRigLogic>(RB.Get(), Config);
	TUniquePtr<FRigInstance> IA = MakeUnique<FRigInstance>(&LA.Get());
	TUniquePtr<FRigInstance> IB = MakeUnique<FRigInstance>(&LB.Get());
	IA->SetLOD((uint16)LOD);
	IB->SetLOD((uint16)LOD);
	TArray<float> Controls;
	const int32 NumRaw = IA->GetRawControlCount();
	if (!MwhRigLab::LoadFloats(ControlsFile, Controls) || NumRaw == 0 || Controls.Num() % NumRaw != 0 || IB->GetRawControlCount() != NumRaw)
	{
		Json->SetStringField(TEXT("error"), TEXT("bad controls file"));
		return MwhRigLab::ToJson(Json);
	}
	const int32 K = Controls.Num() / NumRaw;
	TArray<float> Result;
	Result.Reserve(K * 6);
	float MaxT = 0.f, MaxR = 0.f, MaxS = 0.f;
	for (int32 k = 0; k < K; ++k)
	{
		for (int32 i = 0; i < NumRaw; ++i)
		{
			IA->SetRawControl((uint16)i, Controls[k * NumRaw + i]);
			IB->SetRawControl((uint16)i, Controls[k * NumRaw + i]);
		}
		LA->Calculate(IA.Get());
		LB->Calculate(IB.Get());
		const TArrayView<const float> A = IA->GetJointOutputs();
		const TArrayView<const float> B = IB->GetJointOutputs();
		float M[3] = { 0.f, 0.f, 0.f };
		int32 Arg[3] = { -1, -1, -1 };
		const int32 N = FMath::Min(A.Num(), B.Num());
		for (int32 o = 0; o < N; ++o)
		{
			const int32 Kind = (o % 9) / 3;  // 0 translation, 1 rotation, 2 scale
			float D = FMath::Abs(A[o] - B[o]);
			if (Kind == 1)
			{
				D = FMath::Abs(FMath::UnwindDegrees(A[o] - B[o]));
			}
			if (D > M[Kind])
			{
				M[Kind] = D;
				Arg[Kind] = o / 9;
			}
		}
		Result.Append({ M[0], M[1], M[2], (float)Arg[0], (float)Arg[1], (float)Arg[2] });
		MaxT = FMath::Max(MaxT, M[0]);
		MaxR = FMath::Max(MaxR, M[1]);
		MaxS = FMath::Max(MaxS, M[2]);
	}
	if (!OutFile.IsEmpty())
	{
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(OutFile), true);
		MwhRigLab::SaveArray(OutFile, Result);
	}
	Json->SetBoolField(TEXT("ok"), true);
	Json->SetNumberField(TEXT("evaluations"), K);
	Json->SetNumberField(TEXT("max_translation"), MaxT);
	Json->SetNumberField(TEXT("max_rotation_deg"), MaxR);
	Json->SetNumberField(TEXT("max_scale"), MaxS);
	return MwhRigLab::ToJson(Json);
}
