#include "MwhSceneDump.h"

#include "Components/LightComponentBase.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SkinnedMeshComponent.h"
#include "ContentStreaming.h"
#include "Dom/JsonObject.h"
#include "Engine/GameViewportClient.h"
#include "Engine/LocalPlayer.h"
#include "Engine/Level.h"
#include "Engine/SubsurfaceProfile.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProperties.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialInterface.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "RHI.h"
#include "SceneView.h"
#include "Serialization/JsonSerializer.h"
#include "UnrealClient.h"

namespace
{
	// (a property's text is cut here: arrays of structs can be long, and only scalar settings are compared)
	constexpr int32 MaxText = 2000;

	TArray<TSharedPtr<FJsonValue>> Vec(const FVector& V)
	{
		return { MakeShared<FJsonValueNumber>(V.X), MakeShared<FJsonValueNumber>(V.Y), MakeShared<FJsonValueNumber>(V.Z) };
	}

	TArray<TSharedPtr<FJsonValue>> Rot(const FRotator& R)
	{
		return { MakeShared<FJsonValueNumber>(R.Pitch), MakeShared<FJsonValueNumber>(R.Yaw), MakeShared<FJsonValueNumber>(R.Roll) };
	}

	/** Every property of a struct or object as its exported text */
	TSharedRef<FJsonObject> Properties(const UStruct* Type, const void* Container)
	{
		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		for (TFieldIterator<FProperty> It(Type); It; ++It)
		{
			FString Text;
			It->ExportTextItem_InContainer(Text, Container, nullptr, nullptr, PPF_None);
			Out->SetStringField(It->GetName(), Text.Left(MaxText));
		}
		return Out;
	}

	TSharedRef<FJsonObject> Texture(const UTexture* Tex)
	{
		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		if (!Tex)
		{
			return Out;
		}
		Out->SetStringField(TEXT("path"), Tex->GetPathName());
		Out->SetStringField(TEXT("class"), Tex->GetClass()->GetName());
		Out->SetBoolField(TEXT("srgb"), Tex->SRGB != 0);
		Out->SetNumberField(TEXT("lod_group"), static_cast<int32>(Tex->LODGroup.GetValue()));
		Out->SetNumberField(TEXT("compression"), static_cast<int32>(Tex->CompressionSettings.GetValue()));
		if (const UTexture2D* T2 = Cast<UTexture2D>(Tex))
		{
			Out->SetNumberField(TEXT("size_x"), T2->GetSizeX());
			Out->SetNumberField(TEXT("size_y"), T2->GetSizeY());
			Out->SetNumberField(TEXT("mips"), T2->GetNumMips());
			Out->SetNumberField(TEXT("resident_mips"), T2->GetNumResidentMips());
			Out->SetStringField(TEXT("pixel_format"), GetPixelFormatString(T2->GetPixelFormat()));
		}
		return Out;
	}

	/** A material as the Creator export lists it: the parent chain and every parameter as resolved through it */
	TSharedRef<FJsonObject> Material(const UMaterialInterface* Mat, const FString& Slot)
	{
		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		Out->SetStringField(TEXT("slot"), Slot);
		if (!Mat)
		{
			return Out;
		}
		Out->SetStringField(TEXT("name"), Mat->GetName());
		Out->SetStringField(TEXT("path"), Mat->GetPathName());
		Out->SetStringField(TEXT("class"), Mat->GetClass()->GetName());
		TArray<TSharedPtr<FJsonValue>> Chain;
		for (const UMaterialInstance* Mi = Cast<UMaterialInstance>(Mat); Mi && Mi->Parent; Mi = Cast<UMaterialInstance>(Mi->Parent))
		{
			Chain.Add(MakeShared<FJsonValueString>(Mi->Parent->GetPathName()));
		}
		Out->SetArrayField(TEXT("parent_chain"), Chain);
		Out->SetNumberField(TEXT("blend_mode"), static_cast<int32>(Mat->GetBlendMode()));
		Out->SetNumberField(TEXT("shading_models"), Mat->GetShadingModels().GetShadingModelField());
		if (const USubsurfaceProfile* Profile = Mat->GetSubsurfaceProfile_Internal())
		{
			TSharedRef<FJsonObject> P = Properties(USubsurfaceProfile::StaticClass(), Profile);
			P->SetStringField(TEXT("path"), Profile->GetPathName());
			Out->SetObjectField(TEXT("subsurface_profile"), P);
		}
		TArray<FMaterialParameterInfo> Infos;
		TArray<FGuid> Ids;
		TSharedRef<FJsonObject> Scalars = MakeShared<FJsonObject>();
		Mat->GetAllScalarParameterInfo(Infos, Ids);
		for (const FMaterialParameterInfo& Info : Infos)
		{
			float Value = 0.f;
			if (Mat->GetScalarParameterValue(FHashedMaterialParameterInfo(Info), Value))
			{
				Scalars->SetNumberField(Info.Name.ToString(), Value);
			}
		}
		TSharedRef<FJsonObject> Vectors = MakeShared<FJsonObject>();
		Mat->GetAllVectorParameterInfo(Infos, Ids);
		for (const FMaterialParameterInfo& Info : Infos)
		{
			FLinearColor Value;
			if (Mat->GetVectorParameterValue(FHashedMaterialParameterInfo(Info), Value))
			{
				Vectors->SetArrayField(Info.Name.ToString(), { MakeShared<FJsonValueNumber>(Value.R), MakeShared<FJsonValueNumber>(Value.G),
					MakeShared<FJsonValueNumber>(Value.B), MakeShared<FJsonValueNumber>(Value.A) });
			}
		}
		TSharedRef<FJsonObject> Textures = MakeShared<FJsonObject>();
		Mat->GetAllTextureParameterInfo(Infos, Ids);
		// (used: the compiled material samples it, so the streamer can be asked for all of it; a parameter a static switch leaves
		// unused stays at the mips its package carries on every platform)
		TArray<UTexture*> Used;
		Mat->GetUsedTextures(Used);
		for (const FMaterialParameterInfo& Info : Infos)
		{
			UTexture* Value = nullptr;
			if (Mat->GetTextureParameterValue(FHashedMaterialParameterInfo(Info), Value))
			{
				TSharedRef<FJsonObject> T = Texture(Value);
				T->SetBoolField(TEXT("used"), Value && Used.Contains(Value));
				Textures->SetObjectField(Info.Name.ToString(), T);
			}
		}
		Out->SetObjectField(TEXT("scalars"), Scalars);
		Out->SetObjectField(TEXT("vectors"), Vectors);
		Out->SetObjectField(TEXT("textures"), Textures);
		return Out;
	}

	TSharedRef<FJsonObject> Component(const AActor* Actor, const USceneComponent* Comp)
	{
		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		Out->SetStringField(TEXT("actor"), Actor->GetActorNameOrLabel());
		Out->SetStringField(TEXT("actor_class"), Actor->GetClass()->GetName());
		Out->SetStringField(TEXT("level"), Actor->GetLevel() && Actor->GetLevel()->GetOuter() ? Actor->GetLevel()->GetOuter()->GetName() : TEXT(""));
		TArray<TSharedPtr<FJsonValue>> Tags;
		for (const FName& Tag : Actor->Tags)
		{
			Tags.Add(MakeShared<FJsonValueString>(Tag.ToString()));
		}
		Out->SetArrayField(TEXT("tags"), Tags);
		Out->SetStringField(TEXT("name"), Comp->GetName());
		Out->SetStringField(TEXT("class"), Comp->GetClass()->GetName());
		Out->SetBoolField(TEXT("visible"), Comp->IsVisible() && !Actor->IsHidden());
		TSharedRef<FJsonObject> World = MakeShared<FJsonObject>();
		World->SetArrayField(TEXT("location"), Vec(Comp->GetComponentLocation()));
		World->SetArrayField(TEXT("rotation"), Rot(Comp->GetComponentRotation()));
		World->SetArrayField(TEXT("scale"), Vec(Comp->GetComponentScale()));
		Out->SetObjectField(TEXT("world"), World);
		return Out;
	}
}

bool MwhSceneDump::Write(UWorld* World, APlayerController* Player, const FString& File)
{
	if (!World || !Player)
	{
		return false;
	}
	TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetStringField(TEXT("platform"), FPlatformProperties::IniPlatformName());
	Root->SetStringField(TEXT("rhi"), GDynamicRHI ? GDynamicRHI->GetName() : TEXT(""));
	{
		// the texture streamer's pool: its size, what the textures on screen want, and how far over it is (dropped mips)
		IRenderAssetStreamingManager& Streaming = IStreamingManager::Get().GetRenderAssetStreamingManager();
		TSharedRef<FJsonObject> Pool = MakeShared<FJsonObject>();
		Pool->SetNumberField(TEXT("pool_mb"), double(Streaming.GetPoolSize()) / (1024.0 * 1024.0));
		Pool->SetNumberField(TEXT("required_mb"), double(Streaming.GetRequiredPoolSize()) / (1024.0 * 1024.0));
		Pool->SetNumberField(TEXT("max_ever_required_mb"), double(Streaming.GetMaxEverRequired()) / (1024.0 * 1024.0));
		Pool->SetNumberField(TEXT("over_budget_mb"), double(Streaming.GetMemoryOverBudget()) / (1024.0 * 1024.0));
		Root->SetObjectField(TEXT("streaming"), Pool);
	}

	TArray<TSharedPtr<FJsonValue>> Lights, Primitives;
	for (TActorIterator<AActor> It(World); It; ++It)
	{
		const AActor* Actor = *It;
		TInlineComponentArray<ULightComponentBase*> LightComps(Actor);
		for (const ULightComponentBase* Light : LightComps)
		{
			if (Light->IsRegistered())
			{
				TSharedRef<FJsonObject> L = Component(Actor, Light);
				L->SetObjectField(TEXT("properties"), Properties(Light->GetClass(), Light));
				Lights.Add(MakeShared<FJsonValueObject>(L));
			}
		}
		TInlineComponentArray<UPrimitiveComponent*> PrimComps(Actor);
		for (const UPrimitiveComponent* Prim : PrimComps)
		{
			if (!Prim->IsRegistered() || !Prim->IsVisible() || Actor->IsHidden() || Prim->GetNumMaterials() == 0)
			{
				continue;
			}
			TSharedRef<FJsonObject> P = Component(Actor, Prim);
			const FLightingChannels& Channels = Prim->LightingChannels;
			P->SetStringField(TEXT("lighting_channels"), FString::Printf(TEXT("%d%d%d"), Channels.bChannel0 ? 1 : 0, Channels.bChannel1 ? 1 : 0,
				Channels.bChannel2 ? 1 : 0));
			P->SetBoolField(TEXT("cast_shadow"), Prim->CastShadow != 0);
			TArray<TSharedPtr<FJsonValue>> Mats;
			const TArray<FName> Slots = Prim->GetMaterialSlotNames();
			for (int32 Index = 0; Index < Prim->GetNumMaterials(); ++Index)
			{
				Mats.Add(MakeShared<FJsonValueObject>(Material(Prim->GetMaterial(Index), Slots.IsValidIndex(Index) ? Slots[Index].ToString() : FString())));
			}
			P->SetArrayField(TEXT("materials"), Mats);
			// the parity captures' anchor joints (Saved/Parity/spec.md 3.1), where this mesh has them: placement checks
			if (const USkinnedMeshComponent* Skinned = Cast<USkinnedMeshComponent>(Prim))
			{
				static const TCHAR* Anchors[] = { TEXT("FACIAL_R_Eye"), TEXT("FACIAL_L_Eye"), TEXT("FACIAL_R_CheekInner"), TEXT("FACIAL_R_CheekOuter"),
					TEXT("FACIAL_L_CheekInner"), TEXT("FACIAL_L_CheekOuter"), TEXT("FACIAL_C_LipUpper"), TEXT("FACIAL_C_LipLower"), TEXT("FACIAL_R_Ear"),
					TEXT("FACIAL_L_Ear"), TEXT("FACIAL_C_NoseTip"), TEXT("head"), TEXT("neck_01"), TEXT("pelvis"), TEXT("spine_05") };
				TSharedRef<FJsonObject> Bones = MakeShared<FJsonObject>();
				for (const TCHAR* Bone : Anchors)
				{
					if (Skinned->GetBoneIndex(Bone) != INDEX_NONE)
					{
						Bones->SetArrayField(Bone, Vec(Skinned->GetBoneLocation(Bone)));
					}
				}
				P->SetObjectField(TEXT("anchors"), Bones);
				P->SetNumberField(TEXT("predicted_lod"), Skinned->GetPredictedLODLevel());
			}
			Primitives.Add(MakeShared<FJsonValueObject>(P));
		}
	}
	Root->SetArrayField(TEXT("lights"), Lights);
	Root->SetArrayField(TEXT("primitives"), Primitives);

	// the view as the renderer gets it: its camera and its final post-process settings (every volume and the camera blended)
	ULocalPlayer* LocalPlayer = Player->GetLocalPlayer();
	UGameViewportClient* ViewportClient = World->GetGameViewport();
	if (LocalPlayer && ViewportClient && ViewportClient->Viewport && World->Scene)
	{
		FSceneViewFamilyContext Family(FSceneViewFamily::ConstructionValues(ViewportClient->Viewport, World->Scene, ViewportClient->EngineShowFlags)
			.SetRealtimeUpdate(true));
		FVector Location;
		FRotator Rotation;
		if (const FSceneView* View = LocalPlayer->CalcSceneView(&Family, Location, Rotation, ViewportClient->Viewport))
		{
			TSharedRef<FJsonObject> V = MakeShared<FJsonObject>();
			V->SetArrayField(TEXT("location"), Vec(Location));
			V->SetArrayField(TEXT("rotation"), Rot(Rotation));
			V->SetNumberField(TEXT("fov"), View->FOV);
			V->SetNumberField(TEXT("size_x"), View->UnscaledViewRect.Width());
			V->SetNumberField(TEXT("size_y"), View->UnscaledViewRect.Height());
			V->SetNumberField(TEXT("near_clip"), View->NearClippingDistance);
			Root->SetObjectField(TEXT("view"), V);
			Root->SetObjectField(TEXT("final_post_process_settings"), Properties(FPostProcessSettings::StaticStruct(), &View->FinalPostProcessSettings));
		}
	}

	TSharedRef<FJsonObject> Cvars = MakeShared<FJsonObject>();
	IConsoleManager::Get().ForEachConsoleObjectThatStartsWith(FConsoleObjectVisitor::CreateLambda([&Cvars](const TCHAR* Name, IConsoleObject* Object)
		{
			if (IConsoleVariable* Var = Object ? Object->AsVariable() : nullptr)
			{
				TSharedRef<FJsonObject> C = MakeShared<FJsonObject>();
				C->SetStringField(TEXT("v"), Var->GetString());
				C->SetStringField(TEXT("by"), GetConsoleVariableSetByName(Var->GetFlags()));
				Cvars->SetObjectField(Name, C);
			}
		}), TEXT(""));
	Root->SetObjectField(TEXT("cvars"), Cvars);

	FString Text;
	FJsonSerializer::Serialize(Root, TJsonWriterFactory<>::Create(&Text));
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(File), true);
	return FFileHelper::SaveStringToFile(Text, *File);
}
