#include "MwhStage.h"
#include "Engine/StaticMeshActor.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"

#include "Components/LightComponent.h"
#include "Components/PointLightComponent.h"
#include "Components/RectLightComponent.h"
#include "Components/SpotLightComponent.h"
#include "Engine/Level.h"
#include "Engine/LevelStreaming.h"
#include "Engine/LevelStreamingDynamic.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "LocalLightSceneProxy.h"
#include "MwhPage.h"
#include "RenderingThread.h"

DEFINE_LOG_CATEGORY_STATIC(LogMwhStage, Log, All);

namespace
{
	const TCHAR* LevelRoot = TEXT("/Game/MetaWebHuman/Environments/L_Env_");
	/** The pivot of the Creator's orbit-camera light rig (its OrbitCameraYawConstraint actor) */
	const FVector RigPivot(0.0, -0.8027, 0.0);
	const FName RigTag(TEXT("MwhLightRig"));
	const FName RotatorTag(TEXT("MwhLightRotator"));
	/** A textured rect light's texture mean, linear RGB (Tools/editor/make_environments.py) */
	const TCHAR* RectMeanTag = TEXT("MwhRectMean=");

	TAutoConsoleVariable<int32> CVarTexturedRectLights(TEXT("mwh.Stage.TexturedRectLights"), PLATFORM_WASM ? 0 : 1,
		TEXT("1: the environments' rect lights draw the Creator's source textures (natively: the Creator's TextureBooth strobes, "
			"Fireside's and Moonlight's keys). 0: each is drawn untextured, scaled by its texture's mean linear colour (the web "
			"desktop tier, which does not draw textured rect lights). Read when an environment loads"));
	TAutoConsoleVariable<bool> CVarHairDeepShadows(TEXT("mwh.Stage.HairDeepShadows"), false,
		TEXT("1: the environment's shadow-casting lights cast deep shadow maps for hair (bCastDeepShadow): the hair's shadow on skin and "
			"cloth and its own transmittance are then filtered from the light's deep opacity map in each frame. 0 (the Creator's lights): "
			"they are traced through the hair voxels, one jittered sample per pixel and frame that TSR converges at rest, grainy while "
			"the picture moves. Applied to the shown environment whenever it changes"));
	TAutoConsoleVariable<int32> CVarSwapInOneFrame(TEXT("mwh.Stage.SwapInOneFrame"), 1,
		TEXT("1: a new lighting environment takes the old one's place in one frame, with its background colour and its lights already turned to the camera. "
			"0 (before cycle 8): the lights of both are drawn for a frame, over the new one's grey backdrop"));
	TAutoConsoleVariable<float> CVarBackdropLightBounds(TEXT("mwh.Stage.BackdropLightBounds"), 2500.f,
		TEXT("Against the thin black line over the head: the sphere the renderer draws the backdrop's light with reaches at least this far (cm), so that the camera "
			"is always inside it. The light itself, its falloff and its radius, stays as it is. 0: the sphere is as large as the light's radius (900 cm in the Studio)"));
}

const TArray<FString>& UMwhStageSubsystem::EnvironmentNames()
{
	static const TArray<FString> Names = { TEXT("Studio"), TEXT("Split"), TEXT("Fireside"), TEXT("Moonlight"), TEXT("Tungsten"), TEXT("Portrait"),
		TEXT("RedLantern"), TEXT("TextureBooth") };
	return Names;
}

int32 UMwhStageSubsystem::FindEnvironment(const FString& Name)
{
	return EnvironmentNames().IndexOfByPredicate([&Name](const FString& N) { return N.Equals(Name, ESearchCase::IgnoreCase); });
}

bool UMwhStageSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

TStatId UMwhStageSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UMwhStageSubsystem, STATGROUP_Tickables);
}

bool UMwhStageSubsystem::IsLoading() const
{
	return Wanted != INDEX_NONE && Wanted != ShownIndex;
}

void UMwhStageSubsystem::SetEnvironment(int32 Index)
{
	if (!EnvironmentNames().IsValidIndex(Index) || Index == Wanted)
	{
		return;
	}
	Wanted = Index;
	LoadStart = FPlatformTime::Seconds();
	if (Loading)
	{
		Loading->SetIsRequestingUnloadAndRemoval(true);
		Loading = nullptr;
		HeldBack.Reset();
	}
	// (back to the environment on screen while another one loads: letting that load go is all)
	if (Index == ShownIndex)
	{
		UE_LOGF(LogMwhStage, Display, "UE_RUN MWH_ENV_KEPT %ls", *EnvironmentNames()[Index]);
		return;
	}
	bool bOk = false;
	const FString Path = FString(LevelRoot) + EnvironmentNames()[Index];
	const FString Object = Path + TEXT(".L_Env_") + EnvironmentNames()[Index];
	Loading = ULevelStreamingDynamic::LoadLevelInstanceBySoftObjectPtr(GetWorld(), TSoftObjectPtr<UWorld>(FSoftObjectPath(Object)), FTransform::Identity, bOk);
	UE_LOGF(LogMwhStage, Display, "UE_RUN MWH_ENV_LOAD %ls ok=%d", *EnvironmentNames()[Index], bOk ? 1 : 0);
	if (!bOk)
	{
		Loading = nullptr;
		Wanted = ShownIndex;
	}
	else if (CVarSwapInOneFrame.GetValueOnGameThread() != 0)
	{
		// (loaded, but not shown before Tick has held its actors back)
		Loading->SetShouldBeVisible(false);
	}
}

void UMwhStageSubsystem::HoldBack(ULevel* Level)
{
	HeldBack.Reset();
	for (AActor* Actor : Level->Actors)
	{
		if (Actor && !Actor->IsHidden())
		{
			Actor->SetActorHiddenInGame(true);
			HeldBack.Add(Actor);
		}
	}
}

void UMwhStageSubsystem::CollectRig()
{
	Rig.Reset();
	const ULevel* Level = Shown ? Shown->GetLoadedLevel() : nullptr;
	if (!Level)
	{
		return;
	}
	for (AActor* Actor : Level->Actors)
	{
		if (Actor && Actor->ActorHasTag(RigTag))
		{
			// (its transform at the front view: the level holds the rig as the Creator shows it at its default camera)
			Rig.Add({ Actor, Actor->GetActorTransform() });
		}
	}
	AppliedYaw = TNumericLimits<float>::Max();
	AppliedLightRotation = TNumericLimits<float>::Max();
}

void UMwhStageSubsystem::SubstituteTexturedRectLights(ULevel* Level)
{
	if (!Level || CVarTexturedRectLights.GetValueOnGameThread() != 0)
	{
		return;
	}
	for (AActor* Actor : Level->Actors)
	{
		if (!Actor)
		{
			continue;
		}
		FLinearColor Mean(0.f, 0.f, 0.f);
		bool bTagged = false;
		for (const FName& Tag : Actor->Tags)
		{
			const FString Text = Tag.ToString();
			TArray<FString> Parts;
			if (Text.StartsWith(RectMeanTag) && Text.RightChop(FCString::Strlen(RectMeanTag)).ParseIntoArray(Parts, TEXT(",")) == 3)
			{
				Mean = FLinearColor(FCString::Atof(*Parts[0]), FCString::Atof(*Parts[1]), FCString::Atof(*Parts[2]));
				bTagged = true;
			}
		}
		const float Peak = FMath::Max3(Mean.R, Mean.G, Mean.B);
		if (!bTagged || Peak <= 0.f)
		{
			continue;
		}
		TInlineComponentArray<URectLightComponent*> Rects(Actor);
		for (URectLightComponent* Rect : Rects)
		{
			if (!Rect || !Rect->SourceTexture)
			{
				continue;
			}
			// emitted light = intensity x colour x texture: the texture's mean becomes the intensity (its largest channel) and a
			// tint of the colour (the rest), so the light emits on average what it does with its texture. The colour is stored
			// as sRGB: tinted in linear light
			const FLinearColor Linear = Rect->GetLightColor();
			const FLinearColor Tinted(Linear.R * Mean.R / Peak, Linear.G * Mean.G / Peak, Linear.B * Mean.B / Peak);
			Rect->SourceTexture = nullptr;
			Rect->Intensity *= Peak;
			Rect->LightColor = Tinted.ToFColor(true);
			Rect->MarkRenderStateDirty();
			UE_LOGF(LogMwhStage, Display, "UE_RUN MWH_RECT_UNTEXTURED %ls intensity=%.4f mean=%.5f,%.5f,%.5f", *Actor->GetActorNameOrLabel(), Rect->Intensity,
				Mean.R, Mean.G, Mean.B);
		}
	}
}

void UMwhStageSubsystem::SetRunFill(float Intensity, const FVector& From, const FVector& Toward)
{
	UWorld* World = GetWorld();
	if (!World || (Intensity <= 0.f && !FillLight))
	{
		return;
	}
	if (!FillLight)
	{
		FActorSpawnParameters Params;
		Params.ObjectFlags |= RF_Transient;
		FillActor = World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, Params);
		FillLight = NewObject<USpotLightComponent>(FillActor, TEXT("RunFill"));
		FillActor->SetRootComponent(FillLight);
		FillLight->SetMobility(EComponentMobility::Movable);
		FillLight->SetCastShadows(false);
		FillLight->SetIntensityUnits(ELightUnits::Candelas);
		FillLight->SetLightColor(FLinearColor::White);
		// (a fill, not a second key: little of its specular, so the hair's highlights and the skin's sheen are the Creator's lights')
		FillLight->SetSpecularScale(0.2f);
		// (a cone that holds the character: the backdrop behind it is farther and gets little)
		FillLight->SetOuterConeAngle(32.f);
		FillLight->SetInnerConeAngle(8.f);
		FillLight->SetAttenuationRadius(1500.f);
		FillLight->RegisterComponent();
	}
	FillLight->SetVisibility(Intensity > 0.01f);
	FillLight->SetIntensity(Intensity);
	FillActor->SetActorLocationAndRotation(From, (Toward - From).Rotation());
}

void UMwhStageSubsystem::ApplyHairDeepShadows(ULevel* Level, bool bDeep)
{
	int32 Count = 0;
	for (AActor* Actor : Level->Actors)
	{
		TInlineComponentArray<ULightComponent*> Lights(Actor);
		for (ULightComponent* Light : Lights)
		{
			if (Light && Light->CastShadows && Light->bCastDeepShadow != bDeep)
			{
				Light->bCastDeepShadow = bDeep;
				Light->MarkRenderStateDirty();
				++Count;
			}
		}
	}
	// (MwhPage::Line: a Shipping build compiles UE_LOG out, and the automatic switch is checked from this line)
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HAIR_DEEP_SHADOWS %d lights=%d"), bDeep ? 1 : 0, Count));
}

void UMwhStageSubsystem::ApplyTransmission(ULevel* Level)
{
	if (bTransmission)
	{
		for (const TWeakObjectPtr<ULightComponent>& Taken : TransmissionTakenFrom)
		{
			if (ULightComponent* Light = Taken.Get())
			{
				Light->bTransmission = true;
				Light->MarkRenderStateDirty();
			}
		}
		TransmissionTakenFrom.Reset();
		TransmissionOffIn.Reset();
		return;
	}
	for (AActor* Actor : Level->Actors)
	{
		if (!Actor)
		{
			continue;
		}
		TInlineComponentArray<ULightComponent*> Lights(Actor);
		for (ULightComponent* Light : Lights)
		{
			if (Light && Light->bTransmission)
			{
				Light->bTransmission = false;
				Light->MarkRenderStateDirty();
				TransmissionTakenFrom.Add(Light);
			}
		}
	}
	TransmissionOffIn = Level;
}

void UMwhStageSubsystem::ApplyBackgroundColor(ULevel* Level)
{
	// The environment's backdrop is a static mesh actor (the Creator's SM_HalfSphereBackground, material MI_BackgoundPlane) whose material has a colour
	// parameter; the Creator's Background Color sets it through the blueprint's SetBackgroundColor. A dynamic instance of the material takes it here.
	int32 Count = 0;
	for (AActor* Actor : Level->Actors)
	{
		AStaticMeshActor* Backdrop = Cast<AStaticMeshActor>(Actor);
		UStaticMeshComponent* Component = Backdrop ? Backdrop->GetStaticMeshComponent() : nullptr;
		if (!Component || !Component->GetStaticMesh() || !Component->GetStaticMesh()->GetName().Contains(TEXT("HalfSphere")))
		{
			continue;
		}
		UMaterialInstanceDynamic* Instance = Cast<UMaterialInstanceDynamic>(Component->GetMaterial(0));
		if (!Instance)
		{
			Instance = Component->CreateAndSetMaterialInstanceDynamic(0);
		}
		if (!Instance)
		{
			continue;
		}
		TArray<FMaterialParameterInfo> Infos;
		TArray<FGuid> Ids;
		Instance->GetAllVectorParameterInfo(Infos, Ids);
		for (const FMaterialParameterInfo& Info : Infos)
		{
			if (Info.Name.ToString().Contains(TEXT("olor")))
			{
				Instance->SetVectorParameterValue(Info.Name, BackgroundColor);
				++Count;
				break;
			}
		}
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_BACKGROUND_COLOR (%.3f,%.3f,%.3f) backdrops=%d"), BackgroundColor.R, BackgroundColor.G, BackgroundColor.B, Count));
}

void UMwhStageSubsystem::WidenBackdropLights(ULevel* Level)
{
	// The renderer draws a point light as a sphere mesh as large as its radius: seen from inside its back faces, from outside its front faces. The backdrop's
	// only light stands over the character with a radius of 900 cm, and a camera that shows a short character whole stands just outside. The two triangles
	// before it share an edge that lies exactly in the camera's middle plane, and on the page the pixels whose centre is on that edge belonged to neither
	// (camera 930 to 960 cm before the character, 3287 px across; gone with the sphere turned by 3 degrees). The backdrop has no other light: black there.
	// (Probably because such near triangles reach past the rasterizer's range of 32768 px to a side and are cut; never seen natively.)
	// A larger sphere keeps the camera inside at every distance the orbit has. The shader takes the falloff from InvRadius, which stays.
	if (BackdropLightsOf.Get() != Level)
	{
		BackdropLightsOf = Level;
		BackdropLights.Reset();
		for (AActor* Actor : Level->Actors)
		{
			TInlineComponentArray<UPointLightComponent*> Points;
			if (Actor && !Actor->ActorHasTag(RigTag))
			{
				Actor->GetComponents(Points);
			}
			for (UPointLightComponent* Point : Points)
			{
				// (a spot light is a point light too, by its class; with shadows the radius is their depth range)
				if (Point && Point->GetClass() == UPointLightComponent::StaticClass() && !Point->CastShadows && FVector2D(Point->GetComponentLocation()).Size() < 1.0)
				{
					BackdropLights.Add(Point);
				}
			}
		}
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_BACKDROP_LIGHTS %d bounds=%.0f"), BackdropLights.Num(), CVarBackdropLightBounds.GetValueOnGameThread()));
	}
	for (const TWeakObjectPtr<UPointLightComponent>& Weak : BackdropLights)
	{
		const UPointLightComponent* Light = Weak.Get();
		// (looked at in every tick: a light whose render state is made anew has a new proxy with its own radius)
		if (FLocalLightSceneProxy* Proxy = Light ? static_cast<FLocalLightSceneProxy*>(Light->SceneProxy) : nullptr)
		{
			const float Bounds = FMath::Max(Light->AttenuationRadius, CVarBackdropLightBounds.GetValueOnGameThread());
			if (Proxy->Radius != Bounds)
			{
				ENQUEUE_RENDER_COMMAND(MwhBackdropLightBounds)([Proxy, Bounds](FRHICommandListImmediate&) { Proxy->Radius = Bounds; });
			}
		}
	}
}

void UMwhStageSubsystem::Tick(float DeltaTime)
{
	// before a loaded environment shows: its textured rect lights as the platform can draw them
	if (Loading && Loading->GetLoadedLevel() && RectsDoneFor.Get() != Loading->GetLoadedLevel())
	{
		RectsDoneFor = Loading->GetLoadedLevel();
		SubstituteTexturedRectLights(Loading->GetLoadedLevel());
		if (!Loading->GetShouldBeVisibleFlag())
		{
			HoldBack(Loading->GetLoadedLevel());
			Loading->SetShouldBeVisible(true);
		}
	}
	// a level that cannot load (not in this build): the shown environment stays, nothing waits for it any longer
	if (Loading && Loading->GetLevelStreamingState() == ELevelStreamingState::FailedToLoad)
	{
		UE_LOGF(LogMwhStage, Error, "UE_RUN MWH_ENV_FAILED %ls", *EnvironmentNames()[Wanted]);
		Loading->SetIsRequestingUnloadAndRemoval(true);
		Loading = nullptr;
		Wanted = ShownIndex;
	}
	// the new environment replaces the old one once it is on screen (no frame without lights)
	if (Loading && Loading->IsLevelVisible())
	{
		// (the streaming makes a level visible after this tick, so without the hold its lights were drawn beside the old one's for a frame: held back, they
		// come here, in the tick that hides the old one's; what follows below, the background colour and the rig, is done in this tick too)
		const bool bInOneFrame = !HeldBack.IsEmpty();
		for (const TWeakObjectPtr<AActor>& Held : HeldBack)
		{
			if (AActor* Actor = Held.Get())
			{
				Actor->SetActorHiddenInGame(false);
			}
		}
		HeldBack.Reset();
		if (Shown)
		{
			if (const ULevel* Old = bInOneFrame ? Shown->GetLoadedLevel() : nullptr)
			{
				for (AActor* Actor : Old->Actors)
				{
					if (Actor)
					{
						Actor->SetActorHiddenInGame(true);
					}
				}
			}
			Shown->SetIsRequestingUnloadAndRemoval(true);
		}
		Shown = Loading;
		Loading = nullptr;
		ShownIndex = Wanted;
		CollectRig();
		UE_LOGF(LogMwhStage, Display, "UE_RUN MWH_ENV %ls seconds=%.2f rig_lights=%d", *EnvironmentNames()[ShownIndex], FPlatformTime::Seconds() - LoadStart, Rig.Num());
	}
	if (ULevel* Level = Shown ? Shown->GetLoadedLevel() : nullptr)
	{
		// the background colour as asked (a new environment shows the Creator's gray until this)
		if (BackgroundDoneFor.Get() != Level || bBackgroundDirty)
		{
			if (bBackgroundDirty || !BackgroundColor.Equals(FLinearColor::Gray, 0.001f))
			{
				ApplyBackgroundColor(Level);
			}
			BackgroundDoneFor = Level;
			bBackgroundDirty = false;
		}
		// the lights' hair shadows as asked (a new environment's lights keep the level's flags until this)
		const int32 Deep = CVarHairDeepShadows.GetValueOnGameThread() ? 1 : 0;
		if (DeepShadowsDoneFor.Get() != Level || AppliedDeepShadows != Deep)
		{
			// (the levels hold the Creator's flags: nothing to change while the setting is off and the level is new)
			if (Deep != 0 || AppliedDeepShadows == 1)
			{
				ApplyHairDeepShadows(Level, Deep != 0);
			}
			DeepShadowsDoneFor = Level;
			AppliedDeepShadows = Deep;
		}
		// the light through thin skin as asked (a new environment's lights give theirs until this)
		if (bTransmission ? TransmissionOffIn.IsValid() : TransmissionOffIn.Get() != Level)
		{
			ApplyTransmission(Level);
		}
		WidenBackdropLights(Level);
	}
	if (!Rig.IsEmpty() && (!FMath::IsNearlyEqual(AppliedYaw, CameraYaw, 0.01f) || !FMath::IsNearlyEqual(AppliedLightRotation, LightRotation, 0.01f)))
	{
		AppliedYaw = CameraYaw;
		AppliedLightRotation = LightRotation;
		for (const TPair<TWeakObjectPtr<AActor>, FTransform>& Item : Rig)
		{
			if (AActor* Actor = Item.Key.Get())
			{
				// the Creator's rig: the camera's yaw turns every rig light; the character's light rotation turns those under
				// its LightMouseRotator (tagged MwhLightRotator)
				const bool bRotator = Actor->ActorHasTag(RotatorTag);
				const FQuat Turn(FVector::UpVector, FMath::DegreesToRadians(CameraYaw + (bRotator ? LightRotation : 0.f)));
				const FTransform& Front = Item.Value;
				const FVector Offset = Front.GetLocation() - FVector(RigPivot.X, RigPivot.Y, Front.GetLocation().Z);
				const FVector Location = FVector(RigPivot.X, RigPivot.Y, Front.GetLocation().Z) + Turn.RotateVector(Offset);
				Actor->SetActorLocationAndRotation(Location, Turn * Front.GetRotation());
			}
		}
	}
}
