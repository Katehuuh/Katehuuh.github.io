#include "MwhFaceAppearance.h"

#include "Components/SkeletalMeshComponent.h"
#include "Dom/JsonObject.h"
#include "Engine/Engine.h"
#include "Engine/StreamableManager.h"
#include "Engine/World.h"
#include "TimerManager.h"
#include "Engine/Texture2D.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Math/Float16Color.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "MwhBodyAppearance.h"
#include "MwhPage.h"
#include "MwhSkinMaps.h"
#include "MwhUtil.h"
#include "MwhWebPrefetch.h"
#include "HAL/PlatformMemory.h"
#include "Rendering/Texture2DResource.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "TextureResource.h"

DEFINE_LOG_CATEGORY_STATIC(LogMwhAppearance, Log, All);

namespace
{
	// The Creator's preview materials, copied into the project (MwhEditor, MwhCreatorData -Mode=CopyCreator)
	FString Creator(const TCHAR* Relative)
	{
		const FString Path = FString(TEXT("/Game/MetaWebHuman/Creator/")) + Relative;
		return Path + TEXT(".") + FPaths::GetBaseFilename(Path);
	}

	const TCHAR* SkinParents[] = { TEXT("Materials/MI_Skin_Head_UI_LOD0"), TEXT("Materials/MI_Skin_Head_UI_LOD1"), TEXT("Materials/MI_Skin_Head_UI_LOD2"),
		TEXT("Materials/MI_Skin_Head_UI_LOD3"), TEXT("Materials/MI_Skin_Head_UI_LOD4"), TEXT("Materials/MI_Skin_Head_UI_LOD57") };
	const TCHAR* SkinSlots[] = { TEXT("head_shader_shader"), TEXT("head_LOD1_shader_shader"), TEXT("head_LOD2_shader_shader"),
		TEXT("head_LOD3_shader_shader"), TEXT("head_LOD4_shader_shader"), TEXT("head_LOD57_shader_shader") };

	// The synthesis inputs the project adds to the Creator's skin material (MwhCreatorData -Mode=SkinMaterial)
	const FName HFAlbedoParam(TEXT("MWH HF Albedo"));
	const FName LFAlbedoParam(TEXT("MWH LF Albedo"));
	const FName HFRowParams[3] = { FName(TEXT("MWH HF Row R")), FName(TEXT("MWH HF Row G")), FName(TEXT("MWH HF Row B")) };

	const FString EmptyMask = TEXT("Lookdev_UHM/Common/Textures/Placeholders/T_Flat_Black_M");

	FStreamableManager& AppearanceStreamable()
	{
		static FStreamableManager Manager;
		return Manager;
	}

	FString EnumName(const UEnum* Enum, int64 Value)
	{
		return Enum->GetNameStringByValue(Value);
	}

	FString FaceSetPath(int32 Index)
	{
		return FString::Printf(TEXT("/Game/MetaWebHuman/FaceTextures/HF_%03d/DA_HF_%03d.DA_HF_%03d"), Index, Index, Index);
	}

	FString FaceSetFolder(int32 Index)
	{
		return FString::Printf(TEXT("/Game/MetaWebHuman/FaceTextures/HF_%03d"), Index);
	}

	TAutoConsoleVariable<bool> CVarOneSetAtATime(TEXT("mwh.Skin.OneSetAtATime"), true,
		TEXT("Face Texture in the Skin panel: only the index the slider rests on is fetched, one set at a time, and a download no longer wanted stops; 0: every index "
			"passed starts its own load (before)"));
	TAutoConsoleVariable<float> CVarFollowDrag(TEXT("mwh.Skin.FollowDrag"), 0.25f,
		TEXT("While Face Texture is dragged, the skin follows the hand: the index the slider is on is fetched as soon as the one before it is in, at most one in "
			"this many seconds; where the slider rests, that index comes first. 0: nothing is fetched until the slider rests (before)"));
	TAutoConsoleVariable<bool> CVarNeighbours(TEXT("mwh.Skin.Neighbours"), true,
		TEXT("After a pick in the panel the face textures before and after it are fetched ahead into the browser, at a low priority; 0: not (before)"));
	TAutoConsoleVariable<bool> CVarDetailGivesWay(TEXT("mwh.Skin.DetailGivesWay"), true,
		TEXT("The 4k skin's download stops while another character or face texture is on its way; 0: it goes on beside it (before)"));
	TAutoConsoleVariable<bool> CVarCollectInSlices(TEXT("mwh.Skin.CollectInSlices"), true,
		TEXT("The textures of a replaced skin are freed over several frames; 0: all in one frame, two seconds after the change (before)"));

	// The 4k sets (MwhCreatorData -Mode=SkinSets4k): albedo, normal and cavity at 4096, in containers of their own
	FString FaceSet4kFolder(int32 Index)
	{
		return FString::Printf(TEXT("/Game/MetaWebHuman/FaceTextures4k/HF_%03d"), Index);
	}
	FString FaceSet4kPath(int32 Index)
	{
		return FString::Printf(TEXT("%s/DA_HF4k_%03d.DA_HF4k_%03d"), *FaceSet4kFolder(Index), Index, Index);
	}

	TAutoConsoleVariable<int32> CVarSkinDetail(TEXT("mwh.Skin.Detail"), -1,
		TEXT("The skin's texture detail: 0 auto (4k on the desktop renderer while the heap has the room), 1 2k only, 2 4k. -1: the visitor's saved choice, "
			"else auto"));
	/** The heap (MiB of the wasm memory's 4096) below which Auto starts a 4k set (about 160 MiB of work: the set's bytes, their decode) and above
	 *  which it takes a shown 4k set back. The worst combination measured so far peaked at 2967 MiB (Docs/P5_HAIR_WARDROBE.md, review round 3) */
	constexpr double Skin4kStartBelowMB = 3500.0;
	constexpr double Skin4kKeepBelowMB = 3800.0;
	constexpr TCHAR SkinDetailKey[] = TEXT("mwh.skinDetail");

	// The animated maps (MwhCreatorData -Mode=AnimatedMaps) and their inputs in the skin material (-Mode=AnimatedMaterial)
	FString AnimatedMapsPath(int32 Index)
	{
		return FString::Printf(TEXT("/Game/MetaWebHuman/FaceAnimatedMaps/HF_%03d/DA_HF_%03d_Animated.DA_HF_%03d_Animated"), Index, Index, Index);
	}
	/** The coverage of an eyelash type (EMwhEyelashesType's number; 0, none: the empty mask) */
	FString EyelashCoveragePath(int32 Type)
	{
		static const TCHAR* const Names[] = { nullptr, TEXT("S_Sparse"), TEXT("S_Fine"), TEXT("S_Thin"), TEXT("L_SlightCurl"), TEXT("L_Curl"), TEXT("L_ThickCurl") };
		const int32 Which = FMath::Clamp(Type, 0, int32(UE_ARRAY_COUNT(Names)) - 1);
		return Creator(Which == 0 ? *EmptyMask : *FString::Printf(TEXT("Textures/Eyelashes/T_Eyelashes_%s_Coverage"), Names[Which]));
	}
	const FName AnimatedEnabledParam(TEXT("MWH Animated Maps"));
	/** The low-frequency texture's tiles: the albedo's (0), the animated albedo maps' (1-3) */
	constexpr int32 LFTiles = 4;
	FName AnimatedParam(const TCHAR* What, int32 Map)
	{
		return FName(*FString::Printf(TEXT("MWH Animated %s cm%d"), What, Map + 1));
	}
	FName WrinkleNormalParam(int32 Map)
	{
		return FName(*FString::Printf(TEXT("Normal Animated Delta wm%d"), Map + 1));
	}

	TAutoConsoleVariable<bool> CVarAnimatedMaps(TEXT("mwh.Skin.AnimatedMaps"), true,
		TEXT("The face's animated maps (the Creator's wrinkle maps) while the animation preview plays a face clip; 0: the Creator's flat "
			"placeholders (no wrinkles)"));

	/** Shifts a foundation colour's HSV value up, as the Creator derives the concealer colour from the foundation colour */
	FLinearColor ConcealerColor(const FLinearColor& Foundation)
	{
		FLinearColor HSV = Foundation.LinearRGBToHSV();
		HSV.B *= 1.f + 0.17f * 2.f;
		return HSV.HSVToLinearRGB().GetClamped();
	}

	/** A texture parameter, or the material's own texture for none (an instance ignores a null texture once it holds one, so the
	 *  parent's value is set back instead) */
	void SetTextureOrParent(UMaterialInstanceDynamic* Mid, FName Name, UTexture* Value)
	{
		if (!Value && Mid->Parent)
		{
			Mid->Parent->GetTextureParameterValue(Name, Value);
		}
		Mid->SetTextureParameterValue(Name, Value);
	}

	/** A scalar parameter back to the material's own value (left as it is when the material has no such parameter) */
	void ResetScalarToParent(UMaterialInstanceDynamic* Mid, FName Name)
	{
		float Value = 0.f;
		if (Mid->Parent && Mid->Parent->GetScalarParameterValue(Name, Value))
		{
			Mid->SetScalarParameterValue(Name, Value);
		}
	}

	/** A Res x Res low-frequency image (RGB) into its tile of the low-frequency texture, as half floats */
	void UploadLFTile(UTexture2D& Texture, int32 Tile, int32 Res, const TArray<FVector3f>& LF)
	{
		FFloat16Color* Pixels = new FFloat16Color[Res * Res];
		for (int32 P = 0; P < Res * Res; ++P)
		{
			Pixels[P] = FFloat16Color(FLinearColor(LF[P].X, LF[P].Y, LF[P].Z, 1.f));
		}
		FUpdateTextureRegion2D* Region = new FUpdateTextureRegion2D(Tile * Res, 0, 0, 0, Res, Res);
		Texture.UpdateTextureRegions(0, 1, Region, Res * sizeof(FFloat16Color), sizeof(FFloat16Color), reinterpret_cast<uint8*>(Pixels),
			[](uint8* Data, const FUpdateTextureRegion2D* Regions)
			{
				delete[] reinterpret_cast<FFloat16Color*>(Data);
				delete Regions;
			});
	}

	/** The lower-LOD eyelash cards' opacity (the Creator's: 0 while groom eyelashes draw) */
	void SetCardOpacity(UMaterialInstanceDynamic* Cards, float Opacity)
	{
		Cards->SetScalarParameterValue(TEXT("Opacity"), Opacity);
		Cards->SetScalarParameterValue(TEXT("OpacityRT"), Opacity);
	}
}

UMwhFaceAppearance::UMwhFaceAppearance()
{
	PrimaryComponentTick.bCanEverTick = false;
}

UMaterialInstanceDynamic* UMwhFaceAppearance::MakeInstance(const TCHAR* ParentPath, FName Slot, FString& OutError)
{
	UMaterialInterface* Parent = LoadObject<UMaterialInterface>(nullptr, *Creator(ParentPath));
	if (!Parent)
	{
		OutError += FString::Printf(TEXT("missing %s; "), ParentPath);
		return nullptr;
	}
	UMaterialInstanceDynamic* Mid = UMaterialInstanceDynamic::Create(Parent, this, FName(*(TEXT("MID_") + Slot.ToString())));
	if (Face->GetMaterialIndex(Slot) == INDEX_NONE)
	{
		OutError += FString::Printf(TEXT("the face mesh has no slot %s; "), *Slot.ToString());
	}
	else
	{
		Face->SetMaterialByName(Slot, Mid);
	}
	return Mid;
}

bool UMwhFaceAppearance::Init(USkeletalMeshComponent* InFace, const FMwhFaceLook& InLook, bool bEyesFromMaterials, FString& OutError)
{
	Face = InFace;
	SkinModel = LoadObject<UMwhSkinModel>(nullptr, TEXT("/Game/MetaWebHuman/Skin/DA_MwhSkinModel.DA_MwhSkinModel"));
	if (!SkinModel)
	{
		OutError = TEXT("missing the skin model /Game/MetaWebHuman/Skin/DA_MwhSkinModel");
		return false;
	}
	for (int32 Lod = 0; Lod < UE_ARRAY_COUNT(SkinParents); ++Lod)
	{
		Skin.Add(MakeInstance(SkinParents[Lod], SkinSlots[Lod], OutError));
	}
	EyeLeft = MakeInstance(TEXT("Materials/MI_Eye_Left_MHC"), TEXT("eyeLeft_shader_shader"), OutError);
	EyeRight = MakeInstance(TEXT("Materials/MI_Eye_Right_MHC"), TEXT("eyeRight_shader_shader"), OutError);
	EyeShell = MakeInstance(TEXT("Lookdev_UHM/Eye/Materials/MI_eye_occlusion_unified"), TEXT("eyeshell_shader_shader"), OutError);
	LacrimalFluid = MakeInstance(TEXT("Lookdev_UHM/Eye/Materials/MI_eye_lacrimal_fluid_unified"), TEXT("eyeEdge_shader_shader"), OutError);
	Teeth = MakeInstance(TEXT("Materials/MI_Teeth_MHC_UI"), TEXT("teeth_shader_shader"), OutError);
	Eyelashes = MakeInstance(TEXT("Materials/MI_Eyelashes_LowerLODs"), TEXT("eyelashes_shader_shader"), OutError);
	EyelashesHiLods = MakeInstance(TEXT("Materials/MI_Eyelashes_HigherLODs"), TEXT("eyelashes_HiLOD_shader_shader"), OutError);
	Hide = LoadObject<UMaterialInterface>(nullptr, *Creator(TEXT("Materials/M_Hide")));
	for (const TCHAR* Slot : { TEXT("saliva_shader_shader"), TEXT("cartilage_shader_shader") })
	{
		if (Hide && Face->GetMaterialIndex(Slot) != INDEX_NONE)
		{
			Face->SetMaterialByName(Slot, Hide);
		}
	}
	if (Skin.Contains(nullptr) || !EyeLeft || !EyeRight || !Teeth || !Eyelashes || !EyelashesHiLods)
	{
		return false;
	}

	// the low-frequency images the skin material upsamples (point-read, so no filtering or mips), side by side in one texture:
	// the albedo's, then the three animated albedo maps' (one sampled texture: WebGPU allows 48 per shader stage, which the
	// Creator's skin pixel shader reaches so; MwhCreatorData -Mode=AnimatedMaterial)
	const int32 Res = SkinModel->Resolution;
	LFTexture = UTexture2D::CreateTransient(LFTiles * Res, Res, PF_FloatRGBA, TEXT("T_MwhSkinLF"));
	LFTexture->Filter = TF_Nearest;
	LFTexture->SRGB = false;
	LFTexture->AddressX = TA_Clamp;
	LFTexture->AddressY = TA_Clamp;
	LFTexture->NeverStream = true;
	LFTexture->UpdateResource();
	ForEachSkin([this](UMaterialInstanceDynamic* Mid) { Mid->SetTextureParameterValue(LFAlbedoParam, LFTexture); });

	bInitialized = true;
	FMwhFaceLook Start = InLook;
	if (bEyesFromMaterials)
	{
		ReadDefaultEyes(Start.EyesSettings);
	}
	Look = Start;
	Apply(Start, EMwhLookPart::All);
	return true;
}

void UMwhFaceAppearance::ForEachSkin(TFunctionRef<void(UMaterialInstanceDynamic*)> Fn) const
{
	for (UMaterialInstanceDynamic* Mid : Skin)
	{
		if (Mid)
		{
			Fn(Mid);
		}
	}
}

int32 UMwhFaceAppearance::GetShownTextureIndex() const
{
	return ShownSet ? ShownSet->Index : INDEX_NONE;
}

void UMwhFaceAppearance::WithAssets(FName Role, const TArray<FSoftObjectPath>& Paths, TFunction<void(const TArray<UObject*>&)> Then)
{
	TArray<UObject*> Objects;
	const bool bAll = MwhUtil::ResolveAll(Paths, Objects);
	if (TSharedPtr<FStreamableHandle>* Previous = Loads.Find(Role))
	{
		// a newer request for the same role: the older one must not apply when it lands (nor when it has landed in this frame: its callback still waits for the frame's
		// end, and put the older look's textures over this one's)
		if (Previous->IsValid())
		{
			(*Previous)->CancelHandle();
			PendingLoads = FMath::Max(0, PendingLoads - 1);
		}
		Loads.Remove(Role);
	}
	HeldLoads.Remove(Role);
	if (bAll)
	{
		Then(Objects);
		return;
	}
	if (bFetchesHeld)
	{
		HeldLoads.Add(Role, [this, Role, Paths, Then]() { WithAssets(Role, Paths, Then); });
		return;
	}
	++PendingLoads;
	TWeakObjectPtr<UMwhFaceAppearance> Weak(this);
	TSharedPtr<FStreamableHandle> Handle = AppearanceStreamable().RequestAsyncLoad(Paths, FStreamableDelegate::CreateLambda([Weak, Role, Paths, Then]()
		{
			UMwhFaceAppearance* Self = Weak.Get();
			if (!Self)
			{
				return;
			}
			Self->PendingLoads = FMath::Max(0, Self->PendingLoads - 1);
			// (before Then: it may start a newer load under the same role)
			Self->Loads.Remove(Role);
			TArray<UObject*> Loaded;
			MwhUtil::ResolveAll(Paths, Loaded);
			Then(Loaded);
		}), FStreamableManager::AsyncLoadHighPriority);
	if (Handle.IsValid() && Handle->IsLoadingInProgress())
	{
		Loads.Add(Role, Handle);
	}
}

void UMwhFaceAppearance::HoldFetches(bool bHold)
{
	if (bFetchesHeld == bHold)
	{
		return;
	}
	bFetchesHeld = bHold;
	if (!bHold)
	{
		const TMap<FName, TFunction<void()>> Now = MoveTemp(HeldLoads);
		HeldLoads.Reset();
		for (const TPair<FName, TFunction<void()>>& Load : Now)
		{
			Load.Value();
		}
		TickSkinSet();
	}
}

void UMwhFaceAppearance::Apply(const FMwhFaceLook& InLook, uint32 Force)
{
	if (!bInitialized)
	{
		Look = InLook;
		return;
	}
	const FMwhSkinProperties& Old = Look.SkinSettings.Skin;
	const FMwhSkinProperties& New = InLook.SkinSettings.Skin;
	uint32 Parts = Force;
	if (Old.U != New.U || Old.V != New.V)
	{
		Parts |= EMwhLookPart::SkinTone | EMwhLookPart::SkinParameters;
		if (!InLook.EyesSettings.EyeLeft.Sclera.bUseCustomTint || !InLook.EyesSettings.EyeRight.Sclera.bUseCustomTint)
		{
			Parts |= EMwhLookPart::Eyes; // the sclera follows the tone
		}
	}
	// (with a whole character also an index the look had already whose set never came: a failed download is tried again)
	if (Old.FaceTextureIndex != New.FaceTextureIndex || (SkinPickWait < 0.0 && FailedSet == New.FaceTextureIndex && FailedSet != INDEX_NONE))
	{
		Parts |= EMwhLookPart::SkinTexture;
	}
	auto Differs = [](const UScriptStruct* Struct, const void* A, const void* B) { return !Struct->CompareScriptStruct(A, B, PPF_None); };
	if (Old.Roughness != New.Roughness || Old.BodyTextureIndex != New.BodyTextureIndex || Old.bShowTopUnderwear != New.bShowTopUnderwear || Old.UnderwearStyle != New.UnderwearStyle
		|| Differs(FMwhFrecklesProperties::StaticStruct(), &Look.SkinSettings.Freckles, &InLook.SkinSettings.Freckles)
		|| Differs(FMwhAccentRegions::StaticStruct(), &Look.SkinSettings.Accents, &InLook.SkinSettings.Accents))
	{
		Parts |= EMwhLookPart::SkinParameters;
	}
	if (Differs(FMwhMakeupSettings::StaticStruct(), &Look.MakeupSettings, &InLook.MakeupSettings))
	{
		Parts |= EMwhLookPart::Makeup;
	}
	if (Differs(FMwhEyesSettings::StaticStruct(), &Look.EyesSettings, &InLook.EyesSettings))
	{
		Parts |= EMwhLookPart::Eyes;
	}
	if (Differs(FMwhTeethProperties::StaticStruct(), &Look.HeadModelSettings.Teeth, &InLook.HeadModelSettings.Teeth))
	{
		Parts |= EMwhLookPart::Teeth;
	}
	if (Differs(FMwhEyelashesProperties::StaticStruct(), &Look.HeadModelSettings.Eyelashes, &InLook.HeadModelSettings.Eyelashes))
	{
		Parts |= EMwhLookPart::Eyelashes;
	}
	Look = InLook;

	if (Parts & EMwhLookPart::SkinTexture)
	{
		ApplySkinTexture(); // applies the tone and the per-index parameters once the set is there
	}
	if (Parts & EMwhLookPart::SkinTone)
	{
		ApplySkinTone();
	}
	if (Parts & EMwhLookPart::SkinParameters)
	{
		ApplySkinParameters();
	}
	if (Parts & EMwhLookPart::Makeup)
	{
		ApplyMakeup();
	}
	if (Parts & EMwhLookPart::Eyes)
	{
		ApplyEyes();
	}
	if (Parts & EMwhLookPart::Teeth)
	{
		ApplyTeeth();
	}
	if (Parts & EMwhLookPart::Eyelashes)
	{
		ApplyEyelashes();
	}
}

void UMwhFaceAppearance::ApplySkinTexture()
{
	const int32 Index = Look.SkinSettings.Skin.FaceTextureIndex;
	FailedSet = INDEX_NONE;
	WantedSet = INDEX_NONE;
	AheadSets.Reset();
	if (ShownSet && ShownSet->Index == Index)
	{
		DropSkinSetFetch();
		DropSkinAhead();
		return;
	}
	if (!SkinModel->HasTextureSet.IsValidIndex(Index) || !SkinModel->HasTextureSet[Index])
	{
		DropSkinSetFetch();
		DropSkinAhead();
		UE_LOGF(LogMwhAppearance, Warning, "MWH face texture %d is not in this build: the skin keeps index %d", Index, GetShownTextureIndex());
		return;
	}
	SetRequestedAt = FPlatformTime::Seconds();
	WantedSet = Index;
	bWantedAtOnce = SkinPickWait < 0.0 || !CVarOneSetAtATime.GetValueOnGameThread();
	WantedSetFrom = SetRequestedAt + FMath::Max(SkinPickWait, 0.0);
	if (AheadJob != 0 && AheadIndex == Index && !bWantedAtOnce)
	{
		// (the one that was coming ahead: its download goes on as the picked one's)
		DropSkinSetFetch();
		Swap(SetJob, AheadJob);
		Swap(SetJobIndex, AheadIndex);
	}
	DropSkinAhead();
	TickSkinSet();
}

void UMwhFaceAppearance::FetchAhead(TArray<int32> Indices)
{
	if (CVarNeighbours.GetValueOnGameThread() && MwhWebPrefetch::IsAvailable())
	{
		AheadSets = MoveTemp(Indices);
		AheadFrom = FPlatformTime::Seconds() + 0.5;
	}
}

void UMwhFaceAppearance::DropSkinAhead()
{
	if (AheadJob != 0)
	{
		MwhWebPrefetch::Cancel(AheadJob);
		AheadJob = 0;
		AheadIndex = INDEX_NONE;
	}
}

void UMwhFaceAppearance::TickSkinAhead()
{
	if (AheadJob != 0)
	{
		const MwhWebPrefetch::FStatus Status = MwhWebPrefetch::Get(AheadJob);
		if (Status.State == MwhWebPrefetch::EState::Failed || Status.Quiet > 30.0)
		{
			// (nobody asked for it: no word about it, and no more of them)
			AheadSets.Reset();
			DropSkinAhead();
			return;
		}
		if (Status.State != MwhWebPrefetch::EState::Done && Status.State != MwhWebPrefetch::EState::Nothing)
		{
			return;
		}
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SKIN_SET_AHEAD index=%d"), AheadIndex));
		MwhWebPrefetch::Release(AheadJob);
		AheadJob = 0;
		AheadIndex = INDEX_NONE;
	}
	if (AheadSets.IsEmpty() || LoadingSet != INDEX_NONE || FPlatformTime::Seconds() < AheadFrom)
	{
		return;
	}
	const int32 Index = AheadSets[0];
	AheadSets.RemoveAt(0);
	if (!SkinModel || !SkinModel->HasTextureSet.IsValidIndex(Index) || !SkinModel->HasTextureSet[Index] || FSoftObjectPath(FaceSetPath(Index)).ResolveObject())
	{
		return;
	}
	MwhWebPrefetch::FSpec Spec;
	Spec.Folders.Add(FaceSetFolder(Index));
	Spec.Label = FString::Printf(TEXT("skin %d (ahead)"), Index);
	// (after what the visitor waits for, before the 4k skin's 49 MB)
	Spec.Priority = 100;
	AheadJob = MwhWebPrefetch::Start(Spec);
	AheadIndex = AheadJob != 0 ? Index : INDEX_NONE;
}

void UMwhFaceAppearance::DropSkinSetFetch()
{
	if (SetJob != 0)
	{
		// (what has arrived of it stays in the browser)
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SKIN_SET_DROPPED index=%d"), SetJobIndex));
		MwhWebPrefetch::Cancel(SetJob);
		SetJob = 0;
		SetJobIndex = INDEX_NONE;
	}
}

void UMwhFaceAppearance::TickSkinSet()
{
	if (bFetchesHeld)
	{
		return;
	}
	// (a held slider that moves on: the set on its way comes in and shows, then the one the slider is on by then; once it rests, that one alone counts)
	const double Now = FPlatformTime::Seconds();
	const float FollowEvery = CVarFollowDrag.GetValueOnGameThread();
	const bool bFollow = FollowEvery > 0.f && WantedSet != INDEX_NONE && !bWantedAtOnce && Now < WantedSetFrom;
	if (SetJob != 0 && SetJobIndex != WantedSet && !bFollow)
	{
		DropSkinSetFetch();
	}
	if (WantedSet == INDEX_NONE)
	{
		TickSkinAhead();
		return;
	}
	if (WantedSet == LoadingSet)
	{
		return;
	}
	if (SetJob != 0)
	{
		const MwhWebPrefetch::FStatus Status = MwhWebPrefetch::Get(SetJob);
		const bool bFailed = Status.State == MwhWebPrefetch::EState::Failed;
		// (a worker that says nothing for half a minute: the engine reads the set itself)
		const bool bSilent = Status.Quiet > 30.0;
		if (!bFailed && !bSilent && Status.State != MwhWebPrefetch::EState::Done && Status.State != MwhWebPrefetch::EState::Nothing)
		{
			return;
		}
		if (bSilent)
		{
			MwhWebPrefetch::Cancel(SetJob);
		}
		else
		{
			MwhWebPrefetch::Release(SetJob);
		}
		const int32 Arrived = SetJobIndex;
		SetJob = 0;
		SetJobIndex = INDEX_NONE;
		if (bFailed)
		{
			FailSkinSet(Arrived, TEXT("the download failed"));
			return;
		}
		LoadSkinSet(Arrived);
		return;
	}
	if (bWantedAtOnce || FSoftObjectPath(FaceSetPath(WantedSet)).ResolveObject())
	{
		LoadSkinSet(WantedSet);
		return;
	}
	// one set at a time: the one the engine is reading lands and shows first (its reads cannot be called back)
	if (LoadingSet != INDEX_NONE || (Now < WantedSetFrom && (!bFollow || Now - FollowedAt < FollowEvery)))
	{
		return;
	}
	if (bFollow)
	{
		FollowedAt = Now;
	}
	// the bytes first, by the data worker: that download stops when the slider moves on
	MwhWebPrefetch::FSpec Spec;
	Spec.Folders.Add(FaceSetFolder(WantedSet));
	Spec.Label = FString::Printf(TEXT("skin %d"), WantedSet);
	SetJob = MwhWebPrefetch::Start(Spec);
	if (SetJob != 0)
	{
		SetJobIndex = WantedSet;
		return;
	}
	LoadSkinSet(WantedSet);
}

void UMwhFaceAppearance::LoadSkinSet(int32 Index)
{
	LoadingSet = Index;
	WithAssets(TEXT("FaceTextureSet"), { FSoftObjectPath(FaceSetPath(Index)) }, [this, Index](const TArray<UObject*>& Loaded)
		{
			LoadingSet = INDEX_NONE;
			UMwhFaceTextureSet* Set = Loaded.IsEmpty() ? nullptr : Cast<UMwhFaceTextureSet>(Loaded[0]);
			if (!Set)
			{
				FailSkinSet(Index, TEXT("the set did not load"));
				return;
			}
			// (a set the slider has passed meanwhile shows until the one it is on now is in: the skin follows the hand; not on the way to a whole
			// character, whose own set is the only one to show)
			const bool bWanted = Look.SkinSettings.Skin.FaceTextureIndex == Index;
			if (bWanted || (WantedSet != INDEX_NONE && !bWantedAtOnce))
			{
				ShowSkinSet(Set);
			}
			if (WantedSet == Index)
			{
				WantedSet = INDEX_NONE;
			}
		});
}

void UMwhFaceAppearance::FailSkinSet(int32 Index, const TCHAR* Why)
{
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SKIN_SET_FAILED index=%d wanted=%d shown=%d %s"), Index, WantedSet, GetShownTextureIndex(), Why));
	// (the one the look has now: said with a Retry; one passed on the way is nobody's loss)
	if (WantedSet == Index)
	{
		WantedSet = INDEX_NONE;
		FailedSet = Index;
	}
}

void UMwhFaceAppearance::RetrySkinSet()
{
	if (FailedSet != INDEX_NONE)
	{
		ApplySkinTexture();
	}
}

void UMwhFaceAppearance::CollectLater()
{
	if (UWorld* World = GetWorld())
	{
		// (a drag that shows set after set does not put the collection off for ever: a set is 12 MB)
		if (++SetsToCollect > 8 && World->GetTimerManager().IsTimerActive(CollectTimer))
		{
			return;
		}
		TWeakObjectPtr<UMwhFaceAppearance> Weak(this);
		World->GetTimerManager().SetTimer(CollectTimer, FTimerDelegate::CreateLambda([Weak]()
			{
				if (UMwhFaceAppearance* Self = Weak.Get())
				{
					Self->SetsToCollect = 0;
				}
				GEngine->ForceGarbageCollection(/*bForcePurge*/ !CVarCollectInSlices.GetValueOnGameThread());
			}), 2.0f, false);
	}
}

void UMwhFaceAppearance::ShowSkinSet(UMwhFaceTextureSet* Set)
{
	const int32 Index = Set->Index;
	SetFetchMs = (FPlatformTime::Seconds() - SetRequestedAt) * 1000.0;
	if (ShownSet)
	{
		// the replaced set is unreferenced now
		CollectLater();
	}
	ShownSet = Set;
	// (a new index: its 2k set is on the skin until its own 4k set has arrived)
	bShown4k = false;
	Cancel4k();
	SetArrivedAt = FPlatformTime::Seconds();
	BindSetMaps(*Set);
	UE_LOGF(LogMwhAppearance, Display, "UE_RUN MWH_SKIN_SET index=%d fetch_ms=%.1f", Index, SetFetchMs);
	ApplySkinTone();
	ApplySkinParameters();
	// another index's animated maps go; this index's come if the preview asks for them
	if (ShownAnimated && ShownAnimated->Index != Index)
	{
		HideAnimatedMaps();
		ShownAnimated = nullptr;
	}
	ApplyAnimatedMaps();
}

bool UMwhFaceAppearance::GetShownMaps(UTexture2D*& OutAlbedo, UTexture2D*& OutNormal, UTexture2D*& OutCavity, FMwhSkinTone& OutTone, int32& OutIndex) const
{
	if (!ShownSet)
	{
		return false;
	}
	const UMwhFaceTextureSet* Maps = bShown4k && ShownSet4k ? ShownSet4k.Get() : ShownSet.Get();
	OutAlbedo = Maps->Albedo;
	OutNormal = Maps->Normal;
	OutCavity = Maps->Cavity;
	OutTone = Tone;
	OutIndex = ShownSet->Index;
	return OutAlbedo && OutNormal && OutCavity;
}

void UMwhFaceAppearance::WithExportMaps(int32 Index, TFunction<void(UMwhFaceAnimatedMaps*, UTexture2D*)> Then)
{
	const FMwhEyelashesProperties& E = Look.HeadModelSettings.Eyelashes;
	const FSoftObjectPath Lashes(EyelashCoveragePath(int32(E.Type) == 0 ? 1 : int32(E.Type)));
	WithAssets(TEXT("ExportMaps"), { FSoftObjectPath(AnimatedMapsPath(Index)), Lashes }, [Then = MoveTemp(Then)](const TArray<UObject*>& Loaded)
		{
			Then(Loaded.IsValidIndex(0) ? Cast<UMwhFaceAnimatedMaps>(Loaded[0]) : nullptr, Loaded.IsValidIndex(1) ? Cast<UTexture2D>(Loaded[1]) : nullptr);
		});
}

void UMwhFaceAppearance::GetEyeAndTeethNormals(UTexture2D*& OutEyes, UTexture2D*& OutTeeth) const
{
	UTexture* Value = nullptr;
	OutEyes = EyeLeft && EyeLeft->GetTextureParameterValue(FName(TEXT("Sclera Normal")), Value) ? Cast<UTexture2D>(Value) : nullptr;
	Value = nullptr;
	OutTeeth = Teeth && Teeth->GetTextureParameterValue(FName(TEXT("Normal")), Value) ? Cast<UTexture2D>(Value) : nullptr;
}

void UMwhFaceAppearance::WithTextureSet(int32 Index, TFunction<void(UMwhFaceTextureSet*)> Then)
{
	if (!SkinModel || !SkinModel->HasTextureSet.IsValidIndex(Index) || !SkinModel->HasTextureSet[Index])
	{
		Then(nullptr);
		return;
	}
	WithAssets(TEXT("ImportToneSet"), { FSoftObjectPath(FaceSetPath(Index)) }, [Then = MoveTemp(Then)](const TArray<UObject*>& Loaded)
		{
			Then(Loaded.IsEmpty() ? nullptr : Cast<UMwhFaceTextureSet>(Loaded[0]));
		});
}

// ---------------------------------------------------------------------------------------------------------------------
// The 4k skin set

namespace
{
	int32 GStoredSkinDetail = -2;

	/** The wasm heap in use (MiB), read twice a second at most; 0 natively */
	double HeapUsedMB()
	{
#if PLATFORM_WASM
		static double CheckedAt = -1.0;
		static double UsedMB = 0.0;
		const double Now = FPlatformTime::Seconds();
		if (CheckedAt < 0.0 || Now - CheckedAt > 0.5)
		{
			UsedMB = double(FPlatformMemory::GetStats().UsedPhysical) / (1024.0 * 1024.0);
			CheckedAt = Now;
		}
		return UsedMB;
#else
		return 0.0;
#endif
	}
}

UMwhFaceAppearance::ESkinDetail UMwhFaceAppearance::GetSkinDetail()
{
	const int32 Override = CVarSkinDetail.GetValueOnAnyThread();
	if (Override >= 0)
	{
		return ESkinDetail(FMath::Clamp(Override, 0, 2));
	}
	if (GStoredSkinDetail == -2)
	{
		GStoredSkinDetail = MwhPage::StoredInt(SkinDetailKey, 0);
	}
	return ESkinDetail(FMath::Clamp(GStoredSkinDetail, 0, 2));
}

void UMwhFaceAppearance::SetSkinDetail(ESkinDetail Detail)
{
	GStoredSkinDetail = int32(Detail);
	CVarSkinDetail.AsVariable()->Set(-1, ECVF_SetByCode);
	MwhPage::StoreInt(SkinDetailKey, int32(Detail));
}

bool UMwhFaceAppearance::Auto4kAllowed(FString* OutWhy)
{
#if PLATFORM_WASM
	if (!MwhPage::IsFullRenderer())
	{
		if (OutWhy)
		{
			*OutWhy = TEXT("this page runs the simplified renderer");
		}
		return false;
	}
	const double Used = HeapUsedMB();
	if (Used >= Skin4kStartBelowMB)
	{
		if (OutWhy)
		{
			*OutWhy = FString::Printf(TEXT("the browser's memory is at %.0f of 4096 MB"), Used);
		}
		return false;
	}
#endif
	return true;
}

bool UMwhFaceAppearance::Wants4k(int32 Index) const
{
	if (!SkinModel || !SkinModel->HasTextureSet4k.IsValidIndex(Index) || !SkinModel->HasTextureSet4k[Index])
	{
		return false;
	}
	switch (GetSkinDetail())
	{
	case ESkinDetail::K2:
		return false;
	case ESkinDetail::K4:
		return true;
	default:
		break;
	}
	// (Auto: a camera far from the face shows none of what 4k adds, nor does the Topology material, which draws no skin texture; a set that is on
	// the skin, or on its way, stays while it moves about)
	if ((!bCameraNear4k || bTopology) && !bShown4k && Phase4k == EPhase4k::Idle)
	{
		return false;
	}
#if PLATFORM_WASM
	if (!MwhPage::IsFullRenderer())
	{
		return false;
	}
	// (a shown set is kept up to a higher mark than one is started at, so a heap hovering at the mark does not swap back and forth)
	return HeapUsedMB() < (bShown4k ? Skin4kKeepBelowMB : Skin4kStartBelowMB);
#else
	return true;
#endif
}

void UMwhFaceAppearance::Cancel4k()
{
	if (Job4k != 0)
	{
		MwhWebPrefetch::Cancel(Job4k);
		Job4k = 0;
	}
	if (Load4k.IsValid())
	{
		Load4k->CancelHandle();
		Load4k.Reset();
	}
	Phase4k = EPhase4k::Idle;
	Index4k = INDEX_NONE;
	Frames4kWaited = 0;
	if (ShownSet4k && !bShown4k)
	{
		// (a set that is not on the skin: its three 4096 maps are let go)
		ShownSet4k = nullptr;
		CollectLater();
	}
}

void UMwhFaceAppearance::Show2k()
{
	if (!ShownSet)
	{
		return;
	}
	bShown4k = false;
	BindSetMaps(*ShownSet);
	if (ShownSet4k)
	{
		// (off the skin: its three 4096 maps are let go, about 40 MiB on the GPU)
		ShownSet4k = nullptr;
		CollectLater();
	}
	ApplySkinTone();
	UE_LOGF(LogMwhAppearance, Display, "UE_RUN MWH_SKIN_2K index=%d", ShownSet->Index);
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SKIN_2K index=%d"), ShownSet->Index));
}

void UMwhFaceAppearance::Swap4kIn(UMwhFaceTextureSet* Set)
{
	const double Start = FPlatformTime::Seconds();
	ShownSet4k = Set;
	bShown4k = true;
	// one frame: the three textures and the albedo's value ranges (the rows of the tone's matrix) change together
	BindSetMaps(*Set);
	ApplySkinTone();
	Phase4k = EPhase4k::Idle;
	Frames4kWaited = 0;
	const double SwapMs = (FPlatformTime::Seconds() - Start) * 1000.0;
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SKIN_4K index=%d swap_ms=%.1f after_s=%.1f heap_mb=%.0f"), Set->Index, SwapMs,
		FPlatformTime::Seconds() - SetArrivedAt, HeapUsedMB()));
}

void UMwhFaceAppearance::BindSetMaps(const UMwhFaceTextureSet& Set)
{
	ForEachSkin([&Set, this](UMaterialInstanceDynamic* Mid)
		{
			if (!bReferenceAlbedo)
			{
				UTexture2D* OwnColor = OwnMap(MwhSkinMaps::FaceColor);
				Mid->SetTextureParameterValue(HFAlbedoParam, OwnColor ? OwnColor : Set.Albedo.Get());
			}
			UTexture2D* OwnNormal = OwnMap(MwhSkinMaps::FaceNormal);
			UTexture2D* OwnCavity = OwnMap(MwhSkinMaps::FaceCavity);
			Mid->SetTextureParameterValue(TEXT("Normal"), OwnNormal ? OwnNormal : Set.Normal.Get());
			Mid->SetTextureParameterValue(TEXT("Cavity"), OwnCavity ? OwnCavity : Set.Cavity.Get());
		});
}

void UMwhFaceAppearance::Drive4k(bool bMayFetch, bool bCameraNear, bool bGiveWay)
{
	bCameraNear4k = bCameraNear;
	if (!ShownSet || !SkinModel)
	{
		return;
	}
	if (CVarDetailGivesWay.GetValueOnGameThread() && (WantedSet != INDEX_NONE || (bGiveWay && Phase4k == EPhase4k::Fetching)))
	{
		// the shown face is about to go, or another character is being put together: the link is that one's
		if (Phase4k != EPhase4k::Idle || Job4k != 0)
		{
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SKIN_4K_LET_GO index=%d"), Index4k));
			Cancel4k();
		}
		return;
	}
	const int32 Index = ShownSet->Index;
	if (!Wants4k(Index))
	{
		if (bShown4k)
		{
			Show2k();
		}
		if (Phase4k != EPhase4k::Idle || Job4k != 0)
		{
			Cancel4k();
		}
		return;
	}
	if (bShown4k && ShownSet4k && ShownSet4k->Index == Index)
	{
		return;
	}
	if (Index4k != Index)
	{
		Cancel4k();
		Index4k = Index;
	}
	const double Now = FPlatformTime::Seconds();
	auto StartLoad = [this, Index]()
	{
		Phase4k = EPhase4k::Loading;
		Phase4kSince = FPlatformTime::Seconds();
		TWeakObjectPtr<UMwhFaceAppearance> Weak(this);
		const FSoftObjectPath Path(FaceSet4kPath(Index));
		// (its own handle: the 4k set is not a load the look waits for, the preset hold and the first view never wait for it)
		Load4k = AppearanceStreamable().RequestAsyncLoad(Path, FStreamableDelegate::CreateLambda([Weak, Index, Path]()
			{
				UMwhFaceAppearance* Self = Weak.Get();
				if (!Self || Self->Index4k != Index || !Self->ShownSet || Self->ShownSet->Index != Index)
				{
					return;
				}
				Self->Load4k.Reset();
				UMwhFaceTextureSet* Set = Cast<UMwhFaceTextureSet>(Path.ResolveObject());
				if (!Set || !Set->Albedo || !Set->Normal || !Set->Cavity)
				{
					Self->Phase4k = EPhase4k::Failed;
					Self->RetryAt4k = FPlatformTime::Seconds() + 30.0;
					MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SKIN_4K_FAILED index=%d the set did not load"), Index));
					return;
				}
				Self->ShownSet4k = Set;
				Self->Phase4k = EPhase4k::Waiting;
				Self->Frames4kWaited = 0;
				Self->Phase4kSince = FPlatformTime::Seconds();
			}));
	};
	switch (Phase4k)
	{
	case EPhase4k::Idle:
		{
			if (!bMayFetch)
			{
				return;
			}
			// the bytes first, at the lowest priority, by the data worker (the engine's own read of 49 MB would share the link with
			// whatever the visitor does next, at the engine's priority); natively, and where the worker does not prefetch, the engine reads
			MwhWebPrefetch::FSpec Spec;
			Spec.Folders.Add(FaceSet4kFolder(Index));
			Spec.Label = FString::Printf(TEXT("skin 4k %d"), Index);
			Spec.Priority = 1000;
			Job4k = MwhWebPrefetch::Start(Spec);
			Phase4kSince = Now;
			if (Job4k != 0)
			{
				Phase4k = EPhase4k::Fetching;
			}
			else
			{
				StartLoad();
			}
			return;
		}
	case EPhase4k::Fetching:
		{
			const MwhWebPrefetch::FStatus Status = MwhWebPrefetch::Get(Job4k);
			if (Status.State == MwhWebPrefetch::EState::Done || Status.State == MwhWebPrefetch::EState::Nothing)
			{
				MwhWebPrefetch::Release(Job4k);
				Job4k = 0;
				MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SKIN_4K_BYTES index=%d mb=%.1f seconds=%.1f"), Index, double(Status.Loaded) / (1024.0 * 1024.0), Now - Phase4kSince));
				StartLoad();
			}
			else if (Status.State == MwhWebPrefetch::EState::Failed || Status.Quiet > 30.0)
			{
				// (a worker that says nothing for half a minute was stopped by the browser and has forgotten the job, a waiting one is heard of every three
				// seconds: asked again, which starts it anew)
				const bool bSilent = Status.State != MwhWebPrefetch::EState::Failed;
				bSilent ? MwhWebPrefetch::Cancel(Job4k) : MwhWebPrefetch::Release(Job4k);
				Job4k = 0;
				Phase4k = EPhase4k::Failed;
				RetryAt4k = Now + (bSilent ? 1.0 : 15.0);
				MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SKIN_4K_FAILED index=%d %s (the 2k skin stays)"), Index, bSilent ? TEXT("the data worker is silent") : TEXT("the download failed")));
			}
			return;
		}
	case EPhase4k::Loading:
		return;
	case EPhase4k::Waiting:
		{
			if (!bMayFetch)
			{
				return;
			}
			bool bReady = ShownSet4k && ShownSet4k->Albedo && ShownSet4k->Normal && ShownSet4k->Cavity;
			if (bReady)
			{
				for (UTexture2D* T : { ShownSet4k->Albedo.Get(), ShownSet4k->Normal.Get(), ShownSet4k->Cavity.Get() })
				{
					bReady &= T->GetResource() != nullptr && !T->HasPendingInitOrStreaming();
				}
			}
			Frames4kWaited = bReady ? Frames4kWaited + 1 : 0;
			// (a few frames after the three resources exist: the RHI has them when the first frame with them is drawn)
			if (Frames4kWaited >= 4)
			{
				Swap4kIn(ShownSet4k);
			}
			else if (Now - Phase4kSince > 120.0)
			{
				Phase4k = EPhase4k::Failed;
				RetryAt4k = Now + 30.0;
				MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SKIN_4K_FAILED index=%d the textures never got their resources"), Index));
			}
			return;
		}
	case EPhase4k::Failed:
		if (bMayFetch && Now >= RetryAt4k)
		{
			Phase4k = EPhase4k::Idle;
		}
		return;
	}
}

FString UMwhFaceAppearance::FourKStatusText() const
{
	if (Phase4k == EPhase4k::Fetching && Job4k != 0)
	{
		const MwhWebPrefetch::FStatus Status = MwhWebPrefetch::Get(Job4k);
		const FString Bytes = MwhWebPrefetch::BytesText(Status.Loaded, Status.Total);
		return Bytes.IsEmpty() ? FString(TEXT("4K skin: fetching")) : FString::Printf(TEXT("4K skin: %s"), *Bytes);
	}
	if (Phase4k == EPhase4k::Loading || Phase4k == EPhase4k::Waiting)
	{
		return TEXT("4K skin: loading");
	}
	return FString();
}

void UMwhFaceAppearance::SetAnimatedMapsWanted(bool bWanted)
{
	const bool bOn = CVarAnimatedMaps.GetValueOnGameThread();
	if (bWanted == bAnimatedWanted && bOn == bAnimatedOn)
	{
		return;
	}
	bAnimatedWanted = bWanted;
	bAnimatedOn = bOn;
	if (!bOn)
	{
		HideAnimatedMaps();
		return;
	}
	ApplyAnimatedMaps();
}

int32 UMwhFaceAppearance::GetShownAnimatedIndex() const
{
	return ShownAnimated && bAnimatedBound ? ShownAnimated->Index : INDEX_NONE;
}

bool UMwhFaceAppearance::IsAnimatedMapsLoading() const
{
	const TSharedPtr<FStreamableHandle>* Handle = Loads.Find(TEXT("AnimatedMaps"));
	return Handle && Handle->IsValid() && (*Handle)->IsLoadingInProgress();
}

double UMwhFaceAppearance::AnimatedMapsLoadingSeconds() const
{
	return IsAnimatedMapsLoading() ? FPlatformTime::Seconds() - AnimatedRequestedAt : 0.0;
}

void UMwhFaceAppearance::ApplyAnimatedMaps()
{
	if (!ShownSet || !CVarAnimatedMaps.GetValueOnGameThread())
	{
		return;
	}
	const int32 Index = ShownSet->Index;
	auto Bind = [this](UMwhFaceAnimatedMaps* Maps)
	{
		ShownAnimated = Maps;
		ForEachSkin([Maps](UMaterialInstanceDynamic* Mid)
			{
				for (int32 Map = 0; Map < 3; ++Map)
				{
					Mid->SetTextureParameterValue(WrinkleNormalParam(Map), Maps->NormalDelta.IsValidIndex(Map) ? Maps->NormalDelta[Map].Get() : nullptr);
					Mid->SetTextureParameterValue(AnimatedParam(TEXT("HF"), Map), Maps->ColorHF.IsValidIndex(Map) ? Maps->ColorHF[Map].Get() : nullptr);
				}
			});
		bAnimatedBound = true;
		ApplyAnimatedTone();
		ForEachSkin([](UMaterialInstanceDynamic* Mid) { Mid->SetScalarParameterValue(AnimatedEnabledParam, 1.f); });
	};
	if (ShownAnimated && ShownAnimated->Index == Index)
	{
		if (!bAnimatedBound)
		{
			Bind(ShownAnimated);
		}
		return;
	}
	if (!bAnimatedWanted)
	{
		return;
	}
	AnimatedRequestedAt = FPlatformTime::Seconds();
	WithAssets(TEXT("AnimatedMaps"), { FSoftObjectPath(AnimatedMapsPath(Index)) }, [this, Index, Bind](const TArray<UObject*>& Loaded)
		{
			UMwhFaceAnimatedMaps* Maps = Cast<UMwhFaceAnimatedMaps>(Loaded[0]);
			if (!Maps || !ShownSet || ShownSet->Index != Index || !CVarAnimatedMaps.GetValueOnGameThread())
			{
				if (!Maps)
				{
					UE_LOGF(LogMwhAppearance, Warning, "MWH animated maps %d are not in this build: the skin shows no wrinkles", Index);
				}
				return;
			}
			Bind(Maps);
			UE_LOGF(LogMwhAppearance, Display, "UE_RUN MWH_ANIMATED_MAPS index=%d fetch_ms=%.1f", Index, (FPlatformTime::Seconds() - AnimatedRequestedAt) * 1000.0);
		});
}

void UMwhFaceAppearance::HideAnimatedMaps()
{
	if (!bAnimatedBound)
	{
		return;
	}
	bAnimatedBound = false;
	ForEachSkin([](UMaterialInstanceDynamic* Mid)
		{
			Mid->SetScalarParameterValue(AnimatedEnabledParam, 0.f);
			// (the material's own textures: the Creator's flat placeholders)
			for (int32 Map = 0; Map < 3; ++Map)
			{
				SetTextureOrParent(Mid, WrinkleNormalParam(Map), nullptr);
				SetTextureOrParent(Mid, AnimatedParam(TEXT("HF"), Map), nullptr);
			}
		});
	BindOwnAnimatedMaps();
}

void UMwhFaceAppearance::BindOwnAnimatedMaps()
{
	bool bColor = false, bAny = false;
	for (int32 Map = 0; Map < 3; ++Map)
	{
		bColor |= OwnMap(MwhSkinMaps::FaceColorCM1 + Map) != nullptr;
		bAny |= bColor || OwnMap(MwhSkinMaps::FaceNormalWM1 + Map) != nullptr;
	}
	bOwnAnimated = bAny;
	if (!bAny || !LFTexture)
	{
		return;
	}
	for (int32 Map = 0; Map < 3; ++Map)
	{
		if (UTexture2D* Wrinkles = OwnMap(MwhSkinMaps::FaceNormalWM1 + Map))
		{
			ForEachSkin([Wrinkles, Map](UMaterialInstanceDynamic* Mid) { Mid->SetTextureParameterValue(WrinkleNormalParam(Map), Wrinkles); });
		}
		UTexture2D* Color = OwnMap(MwhSkinMaps::FaceColorCM1 + Map);
		if (!Color && (!bColor || bAnimatedBound))
		{
			continue;
		}
		// The material makes saturate(2 * (low frequency + Offset + Scale * map) + 0.5): with no low frequency, -0.25 and 0.5 that is the map as it is, and
		// with 0 and 0 the flat placeholder (one switch turns all three on, and the others' maps are not there)
		TArray<FVector3f> NoLowFrequency;
		NoLowFrequency.SetNumZeroed(SkinModel->Resolution * SkinModel->Resolution);
		UploadLFTile(*LFTexture, Map + 1, SkinModel->Resolution, NoLowFrequency);
		const float Offset = Color ? -0.25f : 0.f, Scale = Color ? 0.5f : 0.f;
		ForEachSkin([Color, Offset, Scale, Map](UMaterialInstanceDynamic* Mid)
			{
				if (Color)
				{
					Mid->SetTextureParameterValue(AnimatedParam(TEXT("HF"), Map), Color);
				}
				Mid->SetVectorParameterValue(AnimatedParam(TEXT("Offset"), Map), FLinearColor(Offset, Offset, Offset, 0.f));
				Mid->SetVectorParameterValue(AnimatedParam(TEXT("Scale"), Map), FLinearColor(Scale, Scale, Scale, 0.f));
			});
	}
	if (bColor)
	{
		ForEachSkin([](UMaterialInstanceDynamic* Mid) { Mid->SetScalarParameterValue(AnimatedEnabledParam, 1.f); });
	}
}

void UMwhFaceAppearance::BindOwnChestMaps()
{
	for (int32 Map = MwhSkinMaps::FirstBodyMap; Map < MwhSkinMaps::Num; ++Map)
	{
		const MwhSkinMaps::FMap& Info = MwhSkinMaps::Get(Map);
		UTexture2D* Texture = Info.bOnBody ? nullptr : OwnMap(Map);
		if (Texture)
		{
			const FName Parameter(Info.Parameter);
			ForEachSkin([Texture, Parameter](UMaterialInstanceDynamic* Mid) { Mid->SetTextureParameterValue(Parameter, Texture); });
		}
	}
}

void UMwhFaceAppearance::ApplyOwnMaps()
{
	// (as it was before the tone below binds the animated ones anew)
	const bool bWasOwnAnimated = bOwnAnimated;
	if (ShownSet)
	{
		BindSetMaps(bShown4k && ShownSet4k ? *ShownSet4k : *ShownSet);
		ApplySkinTone();
	}
	// (the neck and chest, and "Use Texture Override")
	ApplySkinParameters();
	if (!bWasOwnAnimated)
	{
		BindOwnAnimatedMaps();
	}
	else if (bAnimatedBound)
	{
		// (own ones were on: the character's are bound again under the ones that stay)
		bAnimatedBound = false;
		ApplyAnimatedMaps();
	}
	else
	{
		bAnimatedBound = true;
		HideAnimatedMaps();
	}
}

void UMwhFaceAppearance::TickOwnMaps()
{
	const FMwhTextureMaterialOverrides& Wanted = Look.SkinSettings.TextureMaterialOverrides;
	if (!bInitialized || (Wanted.Maps.IsEmpty() && HeldOwnKeys.IsEmpty() && !bUnpackingOwnMaps))
	{
		return;
	}
	HeldOwnMaps.SetNum(MwhSkinMaps::Num);
	HeldOwnKeys.SetNum(MwhSkinMaps::Num);
	OwnMaps.SetNum(MwhSkinMaps::Num);
	bool bChanged = false, bWorking = false, bLetGo = false, bHeld = false;
	for (int32 Map = 0; Map < MwhSkinMaps::Num; ++Map)
	{
		const FMwhSkinMapOverride* Own = MwhSkinMaps::Of(Wanted, Map);
		if (!Own)
		{
			bLetGo |= HeldOwnMaps[Map] != nullptr;
			HeldOwnMaps[Map] = nullptr;
			HeldOwnKeys[Map].Reset();
		}
		else if (Own->Key != HeldOwnKeys[Map] && Wanted.bEnableTextureOverrides)
		{
			// (the map before it stays on the skin until this one is unpacked)
			FString Why;
			const MwhSkinMaps::EState State = MwhSkinMaps::Request(Own->Key, Map, &Why);
			if (State == MwhSkinMaps::EState::Working)
			{
				bWorking = true;
			}
			else
			{
				bLetGo |= HeldOwnMaps[Map] != nullptr;
				HeldOwnMaps[Map] = State == MwhSkinMaps::EState::Ready ? MwhSkinMaps::Take(Own->Key, Map) : nullptr;
				HeldOwnKeys[Map] = Own->Key;
				if (!HeldOwnMaps[Map])
				{
					MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OWN_MAP_FAILED %s %s %s"), MwhSkinMaps::Get(Map).Name, *Own->File, *Why));
					OwnMapsDamaged.AddUnique(Own->File);
				}
			}
		}
		bHeld |= !HeldOwnKeys[Map].IsEmpty();
		UTexture2D* Show = Wanted.bEnableTextureOverrides ? HeldOwnMaps[Map].Get() : nullptr;
		if (OwnMaps[Map] != Show)
		{
			OwnMaps[Map] = Show;
			bChanged = true;
		}
	}
	if (bUnpackingOwnMaps && !bWorking)
	{
		MwhSkinMaps::DropPixels();
	}
	bUnpackingOwnMaps = bWorking;
	if (!bHeld)
	{
		HeldOwnKeys.Reset();
	}
	if (bChanged)
	{
		++OwnMapsSerial;
		ApplyOwnMaps();
	}
	if (bLetGo)
	{
		CollectLater();
	}
}

void UMwhFaceAppearance::ApplyAnimatedTone()
{
	if (!ShownAnimated || !LFTexture)
	{
		return;
	}
	const int32 Res = SkinModel->Resolution;
	for (int32 Map = 0; Map < 3; ++Map)
	{
		FMwhAnimatedTone AnimatedTone;
		if (!MwhSkinSynthesis::ComputeAnimated(*SkinModel, *ShownAnimated, Map, Look.SkinSettings.Skin.U, AnimatedTone))
		{
			UE_LOGF(LogMwhAppearance, Error, "MWH animated map %d of index %d: no synthesis (its data does not fit the skin model)", Map + 1, ShownAnimated->Index);
			continue;
		}
		UploadLFTile(*LFTexture, Map + 1, Res, AnimatedTone.LF);
		ForEachSkin([&AnimatedTone, Map](UMaterialInstanceDynamic* Mid)
			{
				Mid->SetVectorParameterValue(AnimatedParam(TEXT("Offset"), Map), FLinearColor(AnimatedTone.Offset.X, AnimatedTone.Offset.Y, AnimatedTone.Offset.Z, 0.f));
				Mid->SetVectorParameterValue(AnimatedParam(TEXT("Scale"), Map), FLinearColor(AnimatedTone.Scale.X, AnimatedTone.Scale.Y, AnimatedTone.Scale.Z, 0.f));
			});
	}
	BindOwnAnimatedMaps();
}

FString UMwhFaceAppearance::DescribeAnimatedMapWeights() const
{
	const UMaterialInstanceDynamic* Mid = Skin.IsEmpty() ? nullptr : Skin[0].Get();
	if (!Mid)
	{
		return TEXT("no skin");
	}
	TArray<TPair<float, FString>> Weights;
	for (const FScalarParameterValue& Value : Mid->ScalarParameterValues)
	{
		const FString Name = Value.ParameterInfo.Name.ToString();
		if (Name.StartsWith(TEXT("head_wm")) && Value.ParameterValue > 0.01f)
		{
			Weights.Add({ Value.ParameterValue, Name });
		}
	}
	Weights.Sort([](const TPair<float, FString>& A, const TPair<float, FString>& B) { return A.Key > B.Key; });
	FString Out = FString::Printf(TEXT("weights=%d shown_index=%d"), Weights.Num(), GetShownAnimatedIndex());
	for (int32 I = 0; I < Weights.Num() && I < 6; ++I)
	{
		Out += FString::Printf(TEXT(" %s=%.2f"), *Weights[I].Value, Weights[I].Key);
	}
	return Out;
}

void UMwhFaceAppearance::ApplySkinTone()
{
	if (!ShownSet)
	{
		return; // the first set has not arrived yet; its arrival applies the tone
	}
	const double Start = FPlatformTime::Seconds();
	const FMwhSkinProperties& S = Look.SkinSettings.Skin;
	if (!MwhSkinSynthesis::Compute(*SkinModel, ShownSet->Index, ShownSet->LFComplement, S.U, S.V, Tone, bShown4k && ShownSet4k && ShownSet4k->Index == ShownSet->Index))
	{
		UE_LOGF(LogMwhAppearance, Error, "MWH skin tone synthesis failed for index %d", ShownSet->Index);
		return;
	}
	// the low-frequency image, as half floats, to the GPU (the texture's first tile)
	// (the visitor's own Base Color is the finished picture: no low frequency, and its colours as they are)
	const bool bOwnColor = OwnMap(MwhSkinMaps::FaceColor) != nullptr;
	TArray<FVector3f> NoLowFrequency;
	if (bOwnColor)
	{
		NoLowFrequency.SetNumZeroed(Tone.Resolution * Tone.Resolution);
	}
	UploadLFTile(*LFTexture, 0, Tone.Resolution, bOwnColor ? NoLowFrequency : Tone.LF);
	const FVector3f Rows[3] = { bOwnColor ? FVector3f(1.f, 0.f, 0.f) : Tone.HFRowR, bOwnColor ? FVector3f(0.f, 1.f, 0.f) : Tone.HFRowG,
		bOwnColor ? FVector3f(0.f, 0.f, 1.f) : Tone.HFRowB };
	ForEachSkin([&Rows](UMaterialInstanceDynamic* Mid)
		{
			for (int32 Row = 0; Row < 3; ++Row)
			{
				Mid->SetVectorParameterValue(HFRowParams[Row], FLinearColor(Rows[Row].X, Rows[Row].Y, Rows[Row].Z, 0.f));
			}
		});
	// (the animated albedo maps' deltas depend on the tone through its gains)
	ApplyAnimatedTone();
	ToneUpdateMs = (FPlatformTime::Seconds() - Start) * 1000.0;
}

void UMwhFaceAppearance::ApplySkinParameters()
{
	const FMwhSkinSettings& Settings = Look.SkinSettings;
	const FMwhSkinProperties& S = Settings.Skin;
	// (what every skin instance takes alike, made once: the accents' parameter names and the body tone)
	FName AccentNames[FMwhAccentRegions::Num][3];
	for (int32 Region = 0; Region < FMwhAccentRegions::Num; ++Region)
	{
		const FString Name = FString(TEXT("SA_")) + FMwhAccentRegions::RegionName(Region);
		AccentNames[Region][0] = FName(*(Name + TEXT("Lightness")));
		AccentNames[Region][1] = FName(*(Name + TEXT("Redness")));
		AccentNames[Region][2] = FName(*(Name + TEXT("Saturation")));
	}
	const FVector3f Bias = MwhSkinSynthesis::BodyBias(MwhSkinSynthesis::ToneColor(*SkinModel, S.U, S.V));
	const FVector3f Gain = MwhSkinSynthesis::BodyGain(UMwhBodyAppearance::GainU(S.U, ShownChestTone));

	ForEachSkin([&Settings, &S, &AccentNames, &Bias, &Gain, this](UMaterialInstanceDynamic* Mid)
		{
			// accents: SA_<Region><Redness|Saturation|Lightness>
			for (int32 Region = 0; Region < FMwhAccentRegions::Num; ++Region)
			{
				const FMwhAccentRegionProperties& R = Settings.Accents.Region(Region);
				Mid->SetScalarParameterValue(AccentNames[Region][0], R.Lightness);
				Mid->SetScalarParameterValue(AccentNames[Region][1], R.Redness);
				Mid->SetScalarParameterValue(AccentNames[Region][2], R.Saturation);
			}
			// freckles (the mask texture arrives separately)
			Mid->SetScalarParameterValue(TEXT("Freckles"), Settings.Freckles.Mask != EMwhFrecklesMask::None ? 1.f : 0.f);
			Mid->SetScalarParameterValue(TEXT("FrecklesDensity"), Settings.Freckles.Density);
			Mid->SetScalarParameterValue(TEXT("FrecklesStrength"), Settings.Freckles.Strength);
			Mid->SetScalarParameterValue(TEXT("FrecklesSaturation"), Settings.Freckles.Saturation);
			Mid->SetScalarParameterValue(TEXT("FrecklesToneShift"), Settings.Freckles.ToneShift);
			Mid->SetScalarParameterValue(TEXT("Roughness UI Multiply"), S.Roughness);
			Mid->SetScalarParameterValue(TEXT("Use Texture Override"), bOwnBodyColorShown ? 1.f : 0.f);

			// per face texture index: reset the overridable parameters to the material's own values, then the index's row
			for (const FName& Name : SkinModel->OverrideParameterNames)
			{
				ResetScalarToParent(Mid, Name);
			}
			// (the index on the skin: the look's own may still be on its way, or have failed)
			const int32 MapsIndex = ShownSet ? ShownSet->Index : S.FaceTextureIndex;
			if (SkinModel->ParameterOverrides.IsValidIndex(MapsIndex))
			{
				for (const TPair<FName, float>& Override : SkinModel->ParameterOverrides[MapsIndex].Scalars)
				{
					Mid->SetScalarParameterValue(Override.Key, Override.Value);
				}
			}

			// body tone (the head's neck and chest blend into the body)
			Mid->SetScalarParameterValue(TEXT("rbias"), Bias.X);
			Mid->SetScalarParameterValue(TEXT("gbias"), Bias.Y);
			Mid->SetScalarParameterValue(TEXT("bbias"), Bias.Z);
			Mid->SetScalarParameterValue(TEXT("rgain"), Gain.X);
			Mid->SetScalarParameterValue(TEXT("ggain"), Gain.Y);
			Mid->SetScalarParameterValue(TEXT("bgain"), Gain.Z);
			// (a print on the skin: the top shows where the style has one, and the cloth's micro detail never)
			const bool bTop = S.bShowTopUnderwear && MwhUnderwear::HasTop(S.UnderwearStyle);
			Mid->SetScalarParameterValue(TEXT("Show Top Underwear"), bTop ? 1.f : 0.f);
			Mid->SetScalarParameterValue(TEXT("Micro MaskC Strength"), 0.f);
		});

	// freckles mask
	TArray<FSoftObjectPath> FrecklesPath;
	if (Settings.Freckles.Mask != EMwhFrecklesMask::None)
	{
		FrecklesPath.Add(FSoftObjectPath(Creator(*FString::Printf(TEXT("Textures/ArtistDelights/Freckles/T_Freckles_%03d"), int32(Settings.Freckles.Mask)))));
	}
	WithAssets(TEXT("Freckles"), FrecklesPath, [this](const TArray<UObject*>& Loaded)
		{
			UTexture* Mask = Loaded.IsEmpty() ? nullptr : Cast<UTexture>(Loaded[0]);
			// no mask: the material's own texture (the Creator sets none, on an instance that never had one)
			ForEachSkin([Mask](UMaterialInstanceDynamic* Mid) { SetTextureOrParent(Mid, TEXT("FrecklesMask"), Mask); });
		});

	// the chest area's body textures: by tone half and by body texture; the top underwear's colour and normal as the Creator
	// applies them from the character's body texture set (ApplyBodyTexturesToFaceMaterial: Chest_Underwear_*, 2k), here the
	// game's 2k copies (Tools/editor/underwear_2k.py; without them the material kept its default, the plugin's 1k maps)
	const int32 ToneHalf = UMwhBodyAppearance::ToneHalf(S.U);
	const int32 Surface = UMwhBodyAppearance::SurfaceId(S.BodyTextureIndex);
	const TArray<FSoftObjectPath> Chest = {
		FSoftObjectPath(Creator(*FString::Printf(TEXT("Optional/BodyTextures/T_Skin_V%d_Chest_BC"), ToneHalf))),
		FSoftObjectPath(Creator(*FString::Printf(TEXT("Optional/BodyTextures/SurfaceDetail/T_Chr%04d_Chest_N"), Surface))),
		FSoftObjectPath(Creator(*FString::Printf(TEXT("Optional/BodyTextures/SurfaceDetail/T_Chr%04d_Chest_Ca"), Surface))),
		// (the face material prints the top on the neck and chest from the mask's B; a style with a top of its own has a head mask)
		FSoftObjectPath(MwhUnderwear::HeadMaskAsset(S.UnderwearStyle)),
		// (the print is flat: a flat normal and a flat colour, no folds and no weave)
		FSoftObjectPath(MwhUnderwear::FlatNormalAsset()) };
	// the head's print colour (a style with a top: its hems and straps go on across the seam with the body's)
	TArray<FSoftObjectPath> ChestAndColor = Chest;
	if (const TCHAR* HeadColor = MwhUnderwear::HeadColorAsset(S.UnderwearStyle))
	{
		ChestAndColor.Add(FSoftObjectPath(HeadColor));
	}
	WithAssets(TEXT("Chest"), ChestAndColor, [this, Chest, ToneHalf](const TArray<UObject*>& Loaded)
		{
			// (the chest's skin texture is this half's now: the gain goes with it, as on the body)
			if (ShownChestTone != ToneHalf && Loaded.IsValidIndex(0) && Cast<UTexture>(Loaded[0]))
			{
				ShownChestTone = ToneHalf;
				const FVector3f ToneGain = MwhSkinSynthesis::BodyGain(UMwhBodyAppearance::GainU(Look.SkinSettings.Skin.U, ShownChestTone));
				ForEachSkin([&ToneGain](UMaterialInstanceDynamic* Mid)
					{
						Mid->SetScalarParameterValue(TEXT("rgain"), ToneGain.X);
						Mid->SetScalarParameterValue(TEXT("ggain"), ToneGain.Y);
						Mid->SetScalarParameterValue(TEXT("bgain"), ToneGain.Z);
					});
			}
			static const TCHAR* Parameters[] = { TEXT("Color_CHEST"), TEXT("Normal_CHEST"), TEXT("Cavity_Chest"), TEXT("Underwear_Mask"),
				TEXT("Underwear_Chest_Normal") };
			ForEachSkin([&Loaded, &Chest](UMaterialInstanceDynamic* Mid)
				{
					for (int32 Index = 0; Index < UE_ARRAY_COUNT(Parameters); ++Index)
					{
						UTexture* Texture = Cast<UTexture>(Loaded[Index]);
						Mid->SetTextureParameterValue(Parameters[Index], Texture);
						UTexture* Bound = nullptr;
						Mid->GetTextureParameterValue(FName(Parameters[Index]), Bound);
						if (!Texture || Bound != Texture)
						{
							UE_LOGF(LogMwhAppearance, Warning, "MWH chest texture %ls not bound on %ls: %ls (bound: %ls)", Parameters[Index], *Mid->GetName(),
								Texture ? *Texture->GetPathName() : *(Chest[Index].ToString() + TEXT(" did not load")), Bound ? *Bound->GetPathName() : TEXT("none"));
						}
					}
					UTexture* HeadColor = Loaded.IsValidIndex(UE_ARRAY_COUNT(Parameters)) ? Cast<UTexture>(Loaded[UE_ARRAY_COUNT(Parameters)]) : nullptr;
					if (UTexture* Print = HeadColor ? HeadColor : MwhUnderwear::PrintColorTexture())
					{
						Mid->SetTextureParameterValue(TEXT("Underwear_Chest_BaseColor"), Print);
					}
				});
			CharacterChest.Reset();
			for (UObject* Object : Loaded)
			{
				CharacterChest.Add(Object);
			}
			BindOwnChestMaps();
			bOwnBodyColorShown = OwnMap(MwhSkinMaps::BodyColor) != nullptr;
			ForEachSkin([this](UMaterialInstanceDynamic* Mid) { Mid->SetScalarParameterValue(TEXT("Use Texture Override"), bOwnBodyColorShown ? 1.f : 0.f); });
		});
}

void UMwhFaceAppearance::ApplyMakeup()
{
	const FMwhMakeupSettings& M = Look.MakeupSettings;
	ForEachSkin([&M](UMaterialInstanceDynamic* Mid)
		{
			Mid->SetVectorParameterValue(TEXT("Makeup Foundation Color"), M.Foundation.Color);
			Mid->SetScalarParameterValue(TEXT("Makeup Foundation Roughness"), M.Foundation.Roughness);
			Mid->SetScalarParameterValue(TEXT("Makeup Foundation Opacity"), M.Foundation.Intensity);
			Mid->SetVectorParameterValue(TEXT("Makeup Concealer Color"), ConcealerColor(M.Foundation.Color));
			Mid->SetScalarParameterValue(TEXT("Makeup Concealer Opacity"), M.Foundation.Concealer);

			Mid->SetVectorParameterValue(TEXT("Makeup Eye Primary Color"), M.Eyes.PrimaryColor);
			Mid->SetVectorParameterValue(TEXT("Makeup Eye Secondary Color"), M.Eyes.SecondaryColor);
			Mid->SetScalarParameterValue(TEXT("Makeup Eye Primary Roughness"), M.Eyes.Roughness);
			Mid->SetScalarParameterValue(TEXT("Makeup Eye Secondary Roughness"), M.Eyes.Roughness);
			Mid->SetScalarParameterValue(TEXT("Makeup Eye Primary Opacity"), M.Eyes.Opacity);
			Mid->SetScalarParameterValue(TEXT("Makeup Eye Secondary Opacity"), M.Eyes.Opacity);
			Mid->SetScalarParameterValue(TEXT("Makeup Eye Primary Metallic"), M.Eyes.Metalness);
			Mid->SetScalarParameterValue(TEXT("Makeup Eye Secondary Metallic"), M.Eyes.Metalness);

			Mid->SetVectorParameterValue(TEXT("Makeup Blusher Color"), M.Blush.Color);
			Mid->SetScalarParameterValue(TEXT("Makeup Blusher Opacity"), M.Blush.Intensity);
			Mid->SetScalarParameterValue(TEXT("Makeup Blusher Roughness"), M.Blush.Roughness);

			Mid->SetVectorParameterValue(TEXT("Makeup Lipstick Color"), M.Lips.Color);
			Mid->SetScalarParameterValue(TEXT("Makeup Lipstick Opacity"), M.Lips.Opacity);
			Mid->SetScalarParameterValue(TEXT("Makeup Lipstick Roughness"), M.Lips.Roughness);
			Mid->SetScalarParameterValue(TEXT("Makeup Lipstick Metallic"), M.Lips.Metalness);
		});

	// the masks: the chosen type's, or the empty mask
	auto Mask = [](bool bOn, const FString& Path) { return FSoftObjectPath(Creator(*(bOn ? Path : EmptyMask))); };
	const TArray<FSoftObjectPath> Masks = {
		Mask(M.Foundation.bApplyFoundation, TEXT("Textures/ArtistDelights/Foundation/T_FoundationConcealer_001")),
		Mask(M.Eyes.Type != EMwhEyeMakeupType::None, FString::Printf(TEXT("Textures/ArtistDelights/EyeMakeup/T_EyeMakeup_%s"),
			*EnumName(StaticEnum<EMwhEyeMakeupType>(), int64(M.Eyes.Type)))),
		Mask(M.Blush.Type != EMwhBlushMakeupType::None, FString::Printf(TEXT("Textures/ArtistDelights/BlushMakeup/T_BlushMakeup_%s"),
			*EnumName(StaticEnum<EMwhBlushMakeupType>(), int64(M.Blush.Type)))),
		Mask(M.Lips.Type != EMwhLipsMakeupType::None, FString::Printf(TEXT("Textures/ArtistDelights/LipsMakeup/T_LipsMakeup_%s"),
			*EnumName(StaticEnum<EMwhLipsMakeupType>(), int64(M.Lips.Type)))) };
	WithAssets(TEXT("Makeup"), Masks, [this](const TArray<UObject*>& Loaded)
		{
			ForEachSkin([&Loaded](UMaterialInstanceDynamic* Mid)
				{
					Mid->SetTextureParameterValue(TEXT("Makeup FoundationConcealer Mask"), Cast<UTexture>(Loaded[0]));
					Mid->SetTextureParameterValue(TEXT("Makeup EyeMask"), Cast<UTexture>(Loaded[1]));
					Mid->SetTextureParameterValue(TEXT("Makeup Blusher Mask"), Cast<UTexture>(Loaded[2]));
					Mid->SetTextureParameterValue(TEXT("Makeup Lipstick Mask"), Cast<UTexture>(Loaded[3]));
				});
		});
}

void UMwhFaceAppearance::ApplyEyes()
{
	const float U = Look.SkinSettings.Skin.U;
	auto ApplyEye = [this, U](UMaterialInstanceDynamic* Mid, const FMwhEyeProperties& Eye, FName Role)
	{
		const FMwhEyeIrisProperties& I = Eye.Iris;
		Mid->SetScalarParameterValue(TEXT("Iris Rotation"), I.IrisRotation);
		Mid->SetScalarParameterValue(TEXT("Iris Primary Color Hue"), I.PrimaryColorU);
		Mid->SetScalarParameterValue(TEXT("Iris Primary Color Value"), I.PrimaryColorV);
		Mid->SetScalarParameterValue(TEXT("Iris Secondary Color Hue"), I.SecondaryColorU);
		Mid->SetScalarParameterValue(TEXT("Iris Secondary Color Value"), I.SecondaryColorV);
		Mid->SetScalarParameterValue(TEXT("Iris Color Blend Coverage"), I.ColorBlend);
		Mid->SetScalarParameterValue(TEXT("Iris Color Blend Coverage Softness"), I.ColorBlendSoftness);
		Mid->SetScalarParameterValue(TEXT("Iris Color Blend Switch"), float(I.BlendMethod));
		Mid->SetScalarParameterValue(TEXT("Iris Shadow Details Amount"), I.ShadowDetails);
		Mid->SetScalarParameterValue(TEXT("Limbal Ring Size"), I.LimbalRingSize);
		Mid->SetScalarParameterValue(TEXT("Limbal Ring Softness"), I.LimbalRingSoftness);
		Mid->SetVectorParameterValue(TEXT("Limbal Ring Color (Mult)"), I.LimbalRingColor);
		Mid->SetScalarParameterValue(TEXT("Iris Global Saturation"), I.GlobalSaturation);
		Mid->SetVectorParameterValue(TEXT("Iris Color Multiply"), I.GlobalTint);

		Mid->SetScalarParameterValue(TEXT("Pupil Dilation"), Eye.Pupil.Dilation);
		Mid->SetScalarParameterValue(TEXT("Pupil Feather Strength"), Eye.Pupil.Feather);

		Mid->SetScalarParameterValue(TEXT("Cornea Size"), Eye.Cornea.Size);
		Mid->SetScalarParameterValue(TEXT("Corneal Limbus Softness"), Eye.Cornea.LimbusSoftness);
		Mid->SetVectorParameterValue(TEXT("Corneal Limbus Color (Mult)"), Eye.Cornea.LimbusColor);

		const FMwhEyeScleraProperties& S = Eye.Sclera;
		Mid->SetScalarParameterValue(TEXT("Sclera Rotation"), S.Rotation);
		Mid->SetVectorParameterValue(TEXT("Sclera Color Multiply"), S.bUseCustomTint ? S.Tint : MwhSkinSynthesis::ScleraTint(U));
		Mid->SetScalarParameterValue(TEXT("Sclera Transmission Spread"), S.TransmissionSpread);
		Mid->SetVectorParameterValue(TEXT("Sclera Transmission Color (Mult)"), S.TransmissionColor);
		Mid->SetScalarParameterValue(TEXT("Sclera Irritation Veins Opacity"), S.VascularityIntensity);
		Mid->SetScalarParameterValue(TEXT("Sclera Irritation Area Size"), S.VascularityCoverage);

		// the iris pattern's masks and normal (patterns A..I)
		const TCHAR Pattern = TCHAR(TEXT('A') + uint8(I.IrisPattern));
		const TArray<FSoftObjectPath> Iris = {
			FSoftObjectPath(Creator(*FString::Printf(TEXT("Lookdev_UHM/Eye/Textures/Iris/T_Iris_%c_M"), Pattern))),
			FSoftObjectPath(Creator(*FString::Printf(TEXT("Lookdev_UHM/Eye/Textures/Iris/T_Iris_%c_N"), Pattern))) };
		TWeakObjectPtr<UMaterialInstanceDynamic> WeakMid(Mid);
		WithAssets(Role, Iris, [WeakMid](const TArray<UObject*>& Loaded)
			{
				if (UMaterialInstanceDynamic* M = WeakMid.Get())
				{
					M->SetTextureParameterValue(TEXT("Iris Pattern Masks"), Cast<UTexture>(Loaded[0]));
					M->SetTextureParameterValue(TEXT("Iris Normal"), Cast<UTexture>(Loaded[1]));
				}
			});
	};
	ApplyEye(EyeLeft, Look.EyesSettings.EyeLeft, TEXT("IrisLeft"));
	ApplyEye(EyeRight, Look.EyesSettings.EyeRight, TEXT("IrisRight"));
}

void UMwhFaceAppearance::ApplyTeeth()
{
	const FMwhTeethProperties& T = Look.HeadModelSettings.Teeth;
	Teeth->SetVectorParameterValue(TEXT("Teeth Basecolor Multiply"), T.TeethColor);
	Teeth->SetVectorParameterValue(TEXT("Gums Basecolor Multiply"), T.GumColor);
	Teeth->SetVectorParameterValue(TEXT("Plaque Basecolor Multiply"), T.PlaqueColor);
	Teeth->SetScalarParameterValue(TEXT("Plaque Amount"), T.PlaqueAmount);
}

void UMwhFaceAppearance::ApplyEyelashes()
{
	const FMwhEyelashesProperties& E = Look.HeadModelSettings.Eyelashes;
	for (UMaterialInstanceDynamic* Mid : { Eyelashes.Get(), EyelashesHiLods.Get() })
	{
		Mid->SetVectorParameterValue(TEXT("DyeColor"), E.DyeColor);
		Mid->SetScalarParameterValue(TEXT("Roughness"), E.Roughness);
		Mid->SetScalarParameterValue(TEXT("HairMelanin"), E.Melanin);
		Mid->SetScalarParameterValue(TEXT("HairRedness"), E.Redness);
	}
	// the lower-LOD cards are hidden while groom eyelashes draw (the Creator's opacity 0), shown with hair cards
	SetCardOpacity(Eyelashes, EyelashCardOpacity);

	const FSoftObjectPath Mask(EyelashCoveragePath(int32(E.Type)));
	WithAssets(TEXT("EyelashMask"), { Mask }, [this](const TArray<UObject*>& Loaded)
		{
			for (UMaterialInstanceDynamic* Mid : { Eyelashes.Get(), EyelashesHiLods.Get() })
			{
				Mid->SetTextureParameterValue(TEXT("Texture"), Cast<UTexture>(Loaded[0]));
			}
		});
}

void UMwhFaceAppearance::SetEyelashCardOpacity(float Opacity)
{
	if (EyelashCardOpacity == Opacity)
	{
		return;
	}
	EyelashCardOpacity = Opacity;
	if (bInitialized && Eyelashes)
	{
		SetCardOpacity(Eyelashes, EyelashCardOpacity);
	}
}

void UMwhFaceAppearance::SetClothing(UTexture* HiddenFaces, const FVector3f& HiddenFaceSettings)
{
	if (!bInitialized)
	{
		return;
	}
	// the Creator's preview: the combined hidden-face map of what is worn on every skin instance, or its no-op (the
	// material's own white map: keep every face)
	ForEachSkin([HiddenFaces, &HiddenFaceSettings](UMaterialInstanceDynamic* Mid)
		{
			SetTextureOrParent(Mid, TEXT("HideMaskTexture"), HiddenFaces);
			if (HiddenFaces)
			{
				Mid->SetScalarParameterValue(TEXT("HideMaskMaxCullValue"), HiddenFaceSettings.X);
				Mid->SetScalarParameterValue(TEXT("HideMaskMinKeepValue"), HiddenFaceSettings.Y);
				Mid->SetScalarParameterValue(TEXT("HideMaskMaxShrinkDistance"), HiddenFaceSettings.Z);
			}
		});
}

void UMwhFaceAppearance::SetTopology(bool bOn)
{
	if (!bInitialized || bTopology == bOn)
	{
		return;
	}
	if (bOn && !GrayHead)
	{
		auto Gray = [this](const TCHAR* Path) -> UMaterialInstanceDynamic*
		{
			UMaterialInterface* Parent = LoadObject<UMaterialInterface>(nullptr, *Creator(Path));
			return Parent ? UMaterialInstanceDynamic::Create(Parent, this) : nullptr;
		};
		GrayHead = Gray(TEXT("Materials/M_GrayTexture_Head"));
		GrayEyes = Gray(TEXT("Materials/M_GrayTexture_Eyes"));
		GrayTeeth = Gray(TEXT("Materials/M_GrayTexture_Teeth"));
		if (!GrayHead || !GrayEyes || !GrayTeeth)
		{
			UE_LOGF(LogMwhAppearance, Warning, "MWH topology: the grey materials are not in the content");
			GrayHead = nullptr;
			return;
		}
	}
	bTopology = bOn;
	auto Put = [this](const TCHAR* Slot, UMaterialInterface* Material)
	{
		if (Material && Face->GetMaterialIndex(Slot) != INDEX_NONE)
		{
			Face->SetMaterialByName(Slot, Material);
		}
	};
	// (the Creator's Default set: the lacrimal fluid, the eye shell and the eyelash cards get its empty material; its grooms are untouched)
	for (int32 Lod = 0; Lod < Skin.Num() && Lod < UE_ARRAY_COUNT(SkinSlots); ++Lod)
	{
		Put(SkinSlots[Lod], bOn ? static_cast<UMaterialInterface*>(GrayHead) : static_cast<UMaterialInterface*>(Skin[Lod]));
	}
	Put(TEXT("eyeLeft_shader_shader"), bOn ? static_cast<UMaterialInterface*>(GrayEyes) : static_cast<UMaterialInterface*>(EyeLeft));
	Put(TEXT("eyeRight_shader_shader"), bOn ? static_cast<UMaterialInterface*>(GrayEyes) : static_cast<UMaterialInterface*>(EyeRight));
	Put(TEXT("teeth_shader_shader"), bOn ? static_cast<UMaterialInterface*>(GrayTeeth) : static_cast<UMaterialInterface*>(Teeth));
	Put(TEXT("eyeshell_shader_shader"), bOn ? Hide.Get() : static_cast<UMaterialInterface*>(EyeShell));
	Put(TEXT("eyeEdge_shader_shader"), bOn ? Hide.Get() : static_cast<UMaterialInterface*>(LacrimalFluid));
	Put(TEXT("eyelashes_shader_shader"), bOn ? Hide.Get() : static_cast<UMaterialInterface*>(Eyelashes));
	Put(TEXT("eyelashes_HiLOD_shader_shader"), bOn ? Hide.Get() : static_cast<UMaterialInterface*>(EyelashesHiLods));
	UE_LOGF(LogMwhAppearance, Display, "UE_RUN MWH_TOPOLOGY face %d", bOn ? 1 : 0);
}

void UMwhFaceAppearance::SetClay(bool bClay)
{
	if (bInitialized)
	{
		ForEachSkin([bClay](UMaterialInstanceDynamic* Mid) { Mid->SetScalarParameterValue(TEXT("ClayMaterial"), bClay ? 1.f : 0.f); });
	}
}

bool UMwhFaceAppearance::SetBakedGroom(const FString& SlotName, const FBakedGroom& Groom)
{
	if (!bInitialized || Skin.IsEmpty() || !Skin[0])
	{
		return false;
	}
	const FName Map(*(SlotName + TEXT("AttributeMap")));
	UTexture* Default = nullptr;
	if (!Skin[0]->Parent || !Skin[0]->Parent->GetTextureParameterValue(Map, Default))
	{
		return false; // (the Creator's check: no such parameter, the groom is not drawn as a texture)
	}
	for (int32 Index = 0; Index < Skin.Num(); ++Index)
	{
		UMaterialInstanceDynamic* Mid = Skin[Index];
		if (!Mid)
		{
			continue;
		}
		// (the last instance draws LODs 5 to 7: the Creator's per-LOD loop leaves it as its LOD 7 has it)
		const int32 Lod = Index < Skin.Num() - 1 ? Index : 7;
		Mid->SetTextureParameterValue(Map, Groom.Texture && Lod >= Groom.FirstLod ? Groom.Texture : Default);
		for (const FName& Name : Groom.ScalarDefaults)
		{
			ResetScalarToParent(Mid, Name);
		}
		for (const FName& Name : Groom.VectorDefaults)
		{
			FLinearColor Value;
			if (Mid->Parent && Mid->Parent->GetVectorParameterValue(Name, Value))
			{
				Mid->SetVectorParameterValue(Name, Value);
			}
		}
		for (const TPair<FName, float>& S : Groom.Scalars)
		{
			Mid->SetScalarParameterValue(S.Key, S.Value);
		}
		for (const TPair<FName, FLinearColor>& V : Groom.Vectors)
		{
			Mid->SetVectorParameterValue(V.Key, V.Value);
		}
		for (const TPair<FName, UTexture*>& T : Groom.Textures)
		{
			SetTextureOrParent(Mid, T.Key, T.Value);
		}
	}
	return true;
}

void UMwhFaceAppearance::ReadDefaultEyes(FMwhEyesSettings& Out) const
{
	auto Read = [](const UMaterialInterface* M, FMwhEyeProperties& E)
	{
		if (!M)
		{
			return;
		}
		float BlendSwitch = 1.f;
		M->GetScalarParameterValue(TEXT("Iris Rotation"), E.Iris.IrisRotation);
		M->GetScalarParameterValue(TEXT("Iris Primary Color Hue"), E.Iris.PrimaryColorU);
		M->GetScalarParameterValue(TEXT("Iris Primary Color Value"), E.Iris.PrimaryColorV);
		M->GetScalarParameterValue(TEXT("Iris Secondary Color Hue"), E.Iris.SecondaryColorU);
		M->GetScalarParameterValue(TEXT("Iris Secondary Color Value"), E.Iris.SecondaryColorV);
		M->GetScalarParameterValue(TEXT("Iris Color Blend Coverage"), E.Iris.ColorBlend);
		M->GetScalarParameterValue(TEXT("Iris Color Blend Coverage Softness"), E.Iris.ColorBlendSoftness);
		M->GetScalarParameterValue(TEXT("Iris Color Blend Switch"), BlendSwitch);
		E.Iris.BlendMethod = BlendSwitch < 0.5f ? EMwhEyesBlendMethod::Radial : EMwhEyesBlendMethod::Structural;
		M->GetScalarParameterValue(TEXT("Iris Shadow Details Amount"), E.Iris.ShadowDetails);
		M->GetScalarParameterValue(TEXT("Limbal Ring Size"), E.Iris.LimbalRingSize);
		M->GetScalarParameterValue(TEXT("Limbal Ring Softness"), E.Iris.LimbalRingSoftness);
		M->GetVectorParameterValue(TEXT("Limbal Ring Color (Mult)"), E.Iris.LimbalRingColor);
		M->GetScalarParameterValue(TEXT("Iris Global Saturation"), E.Iris.GlobalSaturation);
		M->GetVectorParameterValue(TEXT("Iris Color Multiply"), E.Iris.GlobalTint);
		M->GetScalarParameterValue(TEXT("Pupil Dilation"), E.Pupil.Dilation);
		M->GetScalarParameterValue(TEXT("Pupil Feather Strength"), E.Pupil.Feather);
		M->GetScalarParameterValue(TEXT("Cornea Size"), E.Cornea.Size);
		M->GetScalarParameterValue(TEXT("Corneal Limbus Softness"), E.Cornea.LimbusSoftness);
		M->GetVectorParameterValue(TEXT("Corneal Limbus Color (Mult)"), E.Cornea.LimbusColor);
		M->GetScalarParameterValue(TEXT("Sclera Rotation"), E.Sclera.Rotation);
		M->GetVectorParameterValue(TEXT("Sclera Color Multiply"), E.Sclera.Tint);
		M->GetScalarParameterValue(TEXT("Sclera Transmission Spread"), E.Sclera.TransmissionSpread);
		M->GetVectorParameterValue(TEXT("Sclera Transmission Color (Mult)"), E.Sclera.TransmissionColor);
		M->GetScalarParameterValue(TEXT("Sclera Irritation Veins Opacity"), E.Sclera.VascularityIntensity);
		M->GetScalarParameterValue(TEXT("Sclera Irritation Area Size"), E.Sclera.VascularityCoverage);
	};
	Read(EyeLeft ? EyeLeft->Parent.Get() : nullptr, Out.EyeLeft);
	Read(EyeRight ? EyeRight->Parent.Get() : nullptr, Out.EyeRight);
}

UTexture2D* UMwhFaceAppearance::GetToneSwatch()
{
	if (!ToneSwatch && SkinModel)
	{
		constexpr int32 Size = 128;
		TArray<FColor> Pixels;
		Pixels.SetNumUninitialized(Size * Size);
		for (int32 Y = 0; Y < Size; ++Y)
		{
			for (int32 X = 0; X < Size; ++X)
			{
				// the tone colour is already sRGB-encoded: store it as is in an sRGB texture
				const FLinearColor C = MwhSkinSynthesis::ToneColor(*SkinModel, (X + 0.5f) / Size, (Y + 0.5f) / Size);
				Pixels[Y * Size + X] = FColor(uint8(FMath::Clamp(C.R, 0.f, 1.f) * 255.f + 0.5f), uint8(FMath::Clamp(C.G, 0.f, 1.f) * 255.f + 0.5f),
					uint8(FMath::Clamp(C.B, 0.f, 1.f) * 255.f + 0.5f), 255);
			}
		}
		ToneSwatch = UTexture2D::CreateTransient(Size, Size, PF_B8G8R8A8, TEXT("T_MwhToneSwatch"));
		ToneSwatch->SRGB = true;
		ToneSwatch->NeverStream = true;
		void* Data = ToneSwatch->GetPlatformData()->Mips[0].BulkData.Lock(LOCK_READ_WRITE);
		FMemory::Memcpy(Data, Pixels.GetData(), Pixels.Num() * sizeof(FColor));
		ToneSwatch->GetPlatformData()->Mips[0].BulkData.Unlock();
		ToneSwatch->UpdateResource();
	}
	return ToneSwatch;
}

void UMwhFaceAppearance::SetReferenceAlbedo(UTexture2D* Albedo)
{
	// the reference instances are the same skin with the material's synthesis switched off (MwhCreatorData -Mode=Reference,
	// uncooked: native checks only); the current parameters move over
	static const TCHAR* Lods[] = { TEXT("LOD0"), TEXT("LOD1"), TEXT("LOD2"), TEXT("LOD3"), TEXT("LOD4"), TEXT("LOD57") };
	bReferenceAlbedo = Albedo != nullptr;
	for (int32 Lod = 0; Lod < Skin.Num(); ++Lod)
	{
		const FString RefPath = FString::Printf(TEXT("/Game/MwhTest/Reference/MI_Skin_Head_UI_%s_Ref.MI_Skin_Head_UI_%s_Ref"), Lods[Lod], Lods[Lod]);
		UMaterialInterface* Parent = Albedo ? LoadObject<UMaterialInterface>(nullptr, *RefPath) : LoadObject<UMaterialInterface>(nullptr, *Creator(SkinParents[Lod]));
		if (!Parent || !Skin[Lod])
		{
			UE_LOGF(LogMwhAppearance, Warning, "MWH reference: no %ls", Albedo ? *RefPath : SkinParents[Lod]);
			continue;
		}
		UMaterialInstanceDynamic* Mid = UMaterialInstanceDynamic::Create(Parent, this);
		Mid->CopyParameterOverrides(Skin[Lod]);
		if (Albedo)
		{
			Mid->SetTextureParameterValue(TEXT("Basecolor"), Albedo);
		}
		Face->SetMaterialByName(SkinSlots[Lod], Mid);
		Skin[Lod] = Mid;
	}
}

bool UMwhFaceAppearance::DumpParameters(const FString& File) const
{
	TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	auto Dump = [&Root](const UMaterialInstanceDynamic* Mid, const FString& Slot)
	{
		if (!Mid)
		{
			return;
		}
		TSharedRef<FJsonObject> M = MakeShared<FJsonObject>();
		M->SetStringField(TEXT("parent"), Mid->Parent ? Mid->Parent->GetName() : TEXT(""));
		TSharedRef<FJsonObject> Scalars = MakeShared<FJsonObject>();
		for (const FScalarParameterValue& P : Mid->ScalarParameterValues)
		{
			Scalars->SetNumberField(P.ParameterInfo.Name.ToString(), P.ParameterValue);
		}
		TSharedRef<FJsonObject> Vectors = MakeShared<FJsonObject>();
		for (const FVectorParameterValue& P : Mid->VectorParameterValues)
		{
			Vectors->SetStringField(P.ParameterInfo.Name.ToString(), FString::Printf(TEXT("%.6f,%.6f,%.6f,%.6f"), P.ParameterValue.R,
				P.ParameterValue.G, P.ParameterValue.B, P.ParameterValue.A));
		}
		TSharedRef<FJsonObject> Textures = MakeShared<FJsonObject>();
		for (const FTextureParameterValue& P : Mid->TextureParameterValues)
		{
			Textures->SetStringField(P.ParameterInfo.Name.ToString(), P.ParameterValue ? P.ParameterValue->GetName() : TEXT("None"));
		}
		M->SetObjectField(TEXT("scalar"), Scalars);
		M->SetObjectField(TEXT("vector"), Vectors);
		M->SetObjectField(TEXT("texture"), Textures);
		Root->SetObjectField(Slot, M);
	};
	for (int32 Lod = 0; Lod < Skin.Num(); ++Lod)
	{
		Dump(Skin[Lod], SkinSlots[Lod]);
	}
	Dump(EyeLeft, TEXT("eyeLeft_shader_shader"));
	Dump(EyeRight, TEXT("eyeRight_shader_shader"));
	Dump(EyeShell, TEXT("eyeshell_shader_shader"));
	Dump(LacrimalFluid, TEXT("eyeEdge_shader_shader"));
	Dump(Teeth, TEXT("teeth_shader_shader"));
	Dump(Eyelashes, TEXT("eyelashes_shader_shader"));
	Dump(EyelashesHiLods, TEXT("eyelashes_HiLOD_shader_shader"));
	FString Text;
	FJsonSerializer::Serialize(Root, TJsonWriterFactory<>::Create(&Text));
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(File), true);
	return FFileHelper::SaveStringToFile(Text, *File);
}
