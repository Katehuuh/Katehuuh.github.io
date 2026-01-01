// The panel's model: what the Creator's panels do to the character (presets, the blend slots, the body's measurements, the look, the
// wardrobe, the lighting environment) and the panel's own state. The rest of the controller is MwhSculptPlayerController.cpp.
#include "MwhSculptPlayerController.h"
#include "MwhSculptInternal.h"

#include "Engine/StreamableManager.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "HAL/PlatformTime.h"
#include "MwhAnimTypes.h"
#include "MwhBodyTypes.h"
#include "MwhFaceAppearance.h"
#include "MwhLiveFace.h"
#include "MwhPage.h"
#include "MwhStage.h"
#include "MwhWebcam.h"
#if WITH_EDITOR
#include "AssetCompilingManager.h"
#include "ShaderCompiler.h"
#include "TextureCompiler.h"
#endif

namespace
{
	FStreamableManager& ControllerStreamable()
	{
		static FStreamableManager Manager;
		return Manager;
	}

	/** The presets a blend panel starts with (three that differ in face and in body, so a handle dragged at once shows something) */
	const TCHAR* const DefaultBlendPresets[3] = { TEXT("Ada"), TEXT("Jorge"), TEXT("Sook-ja") };

	const FMwhFaceLook& DefaultLook()
	{
		static const FMwhFaceLook Look;
		return Look;
	}

	/** The body's measurements as pinned now: each one's pin and target (its measured value where it is not pinned) */
	void ReadBodyPins(const AMwhLiveFace& Face, TArray<bool>& OutActive, TArray<float>& OutTargets)
	{
		for (const FMwhBodyConstraint& C : Face.GetBodyConstraints())
		{
			OutActive.Add(C.bActive);
			OutTargets.Add(C.bActive ? C.Target : C.Measured);
		}
	}
}

void AMwhSculptPlayerController::RandomizeFace()
{
	if (AMwhLiveFace* Face = GetFace())
	{
		BeginEdit(TEXT("Randomize"), true);
		Face->Randomize(0.5f);
		AppliedPreset = INDEX_NONE;
	}
}

void AMwhSculptPlayerController::ResetFace()
{
	if (AMwhLiveFace* Face = GetFace())
	{
		BeginEdit(TEXT("Reset Head"), true);
		Face->ResetFace();
		AppliedPreset = INDEX_NONE;
		// (the new MetaHuman's light rotation: the Creator's default)
		if (UMwhStageSubsystem* Stage = GetStage())
		{
			Stage->SetLightRotation(0.f);
		}
	}
}

bool AMwhSculptPlayerController::IsSymmetric() const
{
	const IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(TEXT("mwh.Sculpt.Symmetric"));
	return !Var || Var->GetBool();
}

void AMwhSculptPlayerController::SetSymmetric(bool bOn)
{
	if (IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(TEXT("mwh.Sculpt.Symmetric")))
	{
		Var->Set(bOn, ECVF_SetByConsole);
	}
}

float AMwhSculptPlayerController::GetManipulatorSpeed() const
{
	const IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(TEXT("mwh.Sculpt.Speed"));
	return Var ? Var->GetFloat() : 0.2f;
}

void AMwhSculptPlayerController::SetManipulatorSpeed(float Speed)
{
	if (IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(TEXT("mwh.Sculpt.Speed")))
	{
		Var->Set(FMath::Clamp(Speed, 0.01f, 1.f), ECVF_SetByConsole);
	}
}

bool AMwhSculptPlayerController::IsSmoothHairShadows() const
{
	const IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(TEXT("mwh.Stage.HairDeepShadows"));
	return Var && Var->GetBool();
}

void AMwhSculptPlayerController::SetSmoothHairShadows(bool bOn)
{
	if (IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(TEXT("mwh.Stage.HairDeepShadows")))
	{
		Var->Set(bOn, ECVF_SetByConsole);
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SETTING smooth_hair_shadows=%d"), bOn ? 1 : 0));
}

// -------------------------------------------------------------------------------------------------------------------
// The panel's model

void AMwhSculptPlayerController::SetPanel(EMwhPanel InPanel)
{
	// (one Blend tool for the head and the body, as the Creator's Head & Body Blend: the body's own Blend panel is that one)
	if (InPanel == EMwhPanel::BodyBlend)
	{
		InPanel = EMwhPanel::Blend;
	}
	// (the body's skin, its hands and feet are in the Creator's one Skin tool)
	if (InPanel == EMwhPanel::BodySkin)
	{
		InPanel = EMwhPanel::Skin;
	}
	if (Panel == InPanel)
	{
		return;
	}
	bBodyFrameRotate = false;
	// the Creator shows the teeth (jaw open, lips apart) while a Teeth sub-tool is open: the Head's and the Materials' Teeth & Eyelashes
	const bool bWasTeeth = IsTeethSubToolShown();
	Panel = InPanel;
	// (the Creator's Skin tool puts the hands' pose and the framing back when it shuts down)
	if (bShowHands && Panel != EMwhPanel::Skin)
	{
		SetShowHands(false);
	}
	// the webcam belongs to Rig & Animate: leaving the panel turns the camera off (it never runs unseen)
	if (Panel != EMwhPanel::Preview)
	{
		MwhWebcam::Stop();
	}
	// the Creator's Skin, Eyes, Makeup and Teeth & Eyelashes tools put the preview material back to Skin when it is Topology or Clay (the body's skin
	// and the teeth's and eyelashes' materials are panels of the same tools here)
	if (Panel == EMwhPanel::Skin || Panel == EMwhPanel::Eyes || Panel == EMwhPanel::Makeup || Panel == EMwhPanel::TeethEyelashes
		|| Panel == EMwhPanel::MaterialsTeethEyelashes)
	{
		ShowSkinMaterial();
	}
	SyncTeethExpression(bWasTeeth);
	AMwhLiveFace* Face = GetFace();
	// (the Skin tool's body texture and its hands and feet need the body: normally already there, fetched after the first view)
	if (Panel == EMwhPanel::Skin && Face)
	{
		Face->LoadBody();
	}
	if (Panel == EMwhPanel::Blend)
	{
		EnsureDefaultBlendSlots();
		// (its body handles need the body; normally already there, fetched after the first view)
		if (Face)
		{
			Face->LoadBody();
		}
	}
	// the body's model and content are fetched the first time a body panel opens
	const bool bWasPreviewLens = bLastFramingView || FieldOfView != MwhSculpt::EditFov();
	if (Face && Panel == EMwhPanel::Preview)
	{
		// the preview: the body, the clips and the rig are fetched and made now (a loading sign shows), then Idle plays
		Face->OpenPreview();
		if (!IsScriptRunning())
		{
			// the tab's own Camera row offers Face, Torso, Body and Far: a framing a number key picked (Head, Chest, Feet) is not carried in
			// (a close crop of the feet over a character that is being rigged), the face is
			const bool bOffered = Framing == EMwhFraming::Face || Framing == EMwhFraming::UpperBody || Framing == EMwhFraming::Body || Framing == EMwhFraming::Far;
			FrameView(bOffered ? Framing : EMwhFraming::Face);
		}
	}
	else if (Face && MwhIsBodyPanel(Panel))
	{
		Face->LoadBody();
		if (bWasPreviewLens && !IsScriptRunning())
		{
			bBodyFramed = false;
		}
		bBodyFramePending = !bBodyFramed;
	}
	else if ((bBodyFramed || bWasPreviewLens) && !IsScriptRunning())
	{
		FrameCamera(false);
	}
	if (PanelWidget.IsValid())
	{
		PanelWidget->Refresh();
	}
}

int32 AMwhSculptPlayerController::GetTeethSubTool(EMwhPanel Tool) const
{
	return TeethSubTools[Tool == EMwhPanel::MaterialsTeethEyelashes ? 1 : 0];
}

void AMwhSculptPlayerController::SetTeethSubTool(EMwhPanel Tool, int32 SubTool)
{
	const bool bWasTeeth = IsTeethSubToolShown();
	TeethSubTools[Tool == EMwhPanel::MaterialsTeethEyelashes ? 1 : 0] = FMath::Clamp(SubTool, 0, 1);
	// (the Creator's sub-tool sets the expression as it is enabled: UMetaHumanCharacterHeadModelTeethProperties::SetEnabled)
	SyncTeethExpression(bWasTeeth);
	if (PanelWidget.IsValid())
	{
		PanelWidget->Refresh();
	}
}

void AMwhSculptPlayerController::SyncTeethExpression(bool bWasTeeth)
{
	if (bWasTeeth != IsTeethSubToolShown())
	{
		FMwhFaceLook L = GetLook();
		L.HeadModelSettings.Teeth.EnableShowTeethExpression = IsTeethSubToolShown();
		ChangeLook(L);
	}
}

bool AMwhSculptPlayerController::IsTeethSubToolShown() const
{
	return (Panel == EMwhPanel::TeethEyelashes || Panel == EMwhPanel::MaterialsTeethEyelashes) && GetTeethSubTool(Panel) == 0;
}

namespace
{
	/** The Creator's Show Hands pose among the preview's clips (MwhAnimData -Mode=Copy adds AS_PalmPose as the row PalmPose) */
	const TCHAR* PalmPoseRow = TEXT("PalmPose");
}

bool AMwhSculptPlayerController::CanShowHands() const
{
	// (the Creator: "The character must be rigged for the pose to take effect", the check box greyed until then)
	const AMwhLiveFace* Face = GetFace();
	const UMwhAnimLibrary* Library = Face ? Face->GetAnimLibrary() : nullptr;
	return Face && Face->IsRigReady() && Library && Library->Find(PalmPoseRow) != INDEX_NONE;
}

void AMwhSculptPlayerController::SetShowHands(bool bOn)
{
	AMwhLiveFace* Face = GetFace();
	if (!Face || bOn == bShowHands || (bOn && !CanShowHands()))
	{
		return;
	}
	if (bOn)
	{
		// the pose held at its end (the Creator plays its pose clip and frames the hands once it has played: here the pose shows at once, and
		// the hands are framed a moment later, when the posed body has reached the screen)
		const UMwhAnimLibrary* Library = Face->GetAnimLibrary();
		const int32 Palm = Library->Find(PalmPoseRow);
		PreShowHandsFraming = Framing;
		bPreShowHandsFramingView = bLastFramingView;
		bPreShowHandsFocusBody = bFocusBody;
		PreShowHandsFaceClip = Face->GetPreviewFaceClip();
		PreShowHandsBodyClip = Face->GetPreviewBodyClip();
		bShowHands = true;
		Face->SetAnimationTime(FMath::Max(0.f, Library->Clips[Palm].Seconds - 1.f / 60.f));
		Face->PlayPreviewClips(INDEX_NONE, Palm);
		ShowHandsFrameAt = FPlatformTime::Seconds() + 0.3;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SHOW_HANDS 1 clip=%d seconds=%.2f"), Palm, Library->Clips[Palm].Seconds));
		return;
	}
	bShowHands = false;
	ShowHandsFrameAt = 0.0;
	Face->SetAnimationTime(-1.f);
	Face->PlayPreviewClips(PreShowHandsFaceClip, PreShowHandsBodyClip);
	// (the Creator goes back to the camera frame it was on: here the menu's or the keys' framing, or the tool's own face or body framing)
	if (bPreShowHandsFramingView)
	{
		FrameView(PreShowHandsFraming);
	}
	else
	{
		// (the Camera menu's label is the framing's: it goes back to what it said before)
		Framing = PreShowHandsFraming;
		FrameCamera(bPreShowHandsFocusBody);
	}
	MwhPage::Line(TEXT("UE_RUN MWH_SHOW_HANDS 0"));
}

void AMwhSculptPlayerController::EnsureDefaultBlendSlots()
{
	// The Creator's blend tool starts with empty slots and presets dragged into them. Here the first time a blend panel opens, an empty
	// set is filled with three presets that differ most (the face and the body both), so the first drag shows what a blend does; the
	// slots can be emptied (x) and refilled from the grid below them
	if (bDefaultSlotsFilled || !PresetLibrary || HasBlendPreset())
	{
		return;
	}
	bDefaultSlotsFilled = true;
	int32 Slot = 0;
	for (const TCHAR* Name : DefaultBlendPresets)
	{
		const int32 Index = FindPreset(Name);
		if (Index != INDEX_NONE)
		{
			SetBlendSlot(Slot++, Index);
		}
	}
	for (int32 Index = 0; Slot < 3 && Index < PresetLibrary->Names.Num(); ++Index)
	{
		if (!BlendSlots.Contains(Index))
		{
			SetBlendSlot(Slot++, Index);
		}
	}
	ActiveBlendSlot = 0;
}

void AMwhSculptPlayerController::ApplyBodyPreset(int32 Index)
{
	WithPreset(Index, [this](UMwhFacePreset* Preset)
		{
			AMwhLiveFace* Face = GetFace();
			if (Face && !Preset->BodyState.IsEmpty())
			{
				BeginEdit(TEXT("Apply Body"), true);
				Face->LoadBodyState(Preset->BodyState);
				UE_LOGF(LogMwhSculpt, Display, "MWH body preset %ls applied", *Preset->DisplayName);
			}
		});
}

void AMwhSculptPlayerController::BodyRange(const FMwhBodyConstraint& C, float& OutMin, float& OutMax) const
{
	OutMin = C.Min;
	OutMax = C.Max;
	if (bBodyRangesUnlocked)
	{
		// the Creator's unlocked ranges: the model's range widened about its middle
		const float Center = (C.Min + C.Max) * 0.5f;
		const float Half = (C.Max - C.Min) * 0.5f * BodyRangeMultiplier;
		OutMin = Center - Half;
		OutMax = Center + Half;
	}
}

int32 AMwhSculptPlayerController::FindBodyConstraint(const FString& Name) const
{
	const AMwhLiveFace* Face = GetFace();
	if (!Face)
	{
		return INDEX_NONE;
	}
	const TArray<FMwhBodyConstraint>& Constraints = Face->GetBodyConstraints();
	const FString Wanted = Name.Replace(TEXT("_"), TEXT(" "));
	for (int32 Index = 0; Index < Constraints.Num(); ++Index)
	{
		if (Constraints[Index].Name.ToString().Equals(Wanted, ESearchCase::IgnoreCase))
		{
			return Index;
		}
	}
	return Name.IsNumeric() ? FCString::Atoi(*Name) : INDEX_NONE;
}

bool AMwhSculptPlayerController::BeginBodyMeasurement()
{
	AMwhLiveFace* Face = GetFace();
	if (!Face || bBodyMeasuring || !Face->BeginBodyConstraints())
	{
		return false;
	}
	bBodyMeasuring = true;
	BeginEdit(TEXT("Body Measurement"), true);
	BodyDragActive.Reset();
	BodyDragTargets.Reset();
	ReadBodyPins(*Face, BodyDragActive, BodyDragTargets);
	return true;
}

void AMwhSculptPlayerController::ChangeBodyMeasurement(int32 Constraint, float Value)
{
	AMwhLiveFace* Face = GetFace();
	if (!Face || !bBodyMeasuring || !BodyDragActive.IsValidIndex(Constraint))
	{
		return;
	}
	// moving a measurement pins it (the Creator's slider)
	BodyDragActive[Constraint] = true;
	BodyDragTargets[Constraint] = Value;
	Face->UpdateBodyConstraints(BodyDragActive, BodyDragTargets);
}

void AMwhSculptPlayerController::EndBodyMeasurement()
{
	if (AMwhLiveFace* Face = GetFace())
	{
		if (bBodyMeasuring)
		{
			const TArray<FMwhBodyConstraint>& Constraints = Face->GetBodyConstraints();
			for (int32 Index = 0; Index < Constraints.Num() && BodyDragActive.IsValidIndex(Index); ++Index)
			{
				if (BodyDragActive[Index] && BodyDragTargets.IsValidIndex(Index))
				{
					MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_BODY_PIN %s asked=%.2f target=%.2f measured=%.2f range=%.1f..%.1f"),
						*Constraints[Index].Name.ToString(), BodyDragTargets[Index], Constraints[Index].Target, Constraints[Index].Measured,
						Constraints[Index].Min, Constraints[Index].Max));
				}
			}
			Face->EndBodyConstraints();
		}
	}
	bBodyMeasuring = false;
}

void AMwhSculptPlayerController::PinBodyMeasurement(int32 Constraint, bool bPinned)
{
	AMwhLiveFace* Face = GetFace();
	if (!Face || !Face->GetBodyConstraints().IsValidIndex(Constraint))
	{
		return;
	}
	TArray<bool> Active;
	TArray<float> Targets;
	ReadBodyPins(*Face, Active, Targets);
	Active[Constraint] = bPinned;
	BeginEdit(TEXT("Pin Measurement"), true);
	Face->SetBodyConstraints(Active, Targets);
}

void AMwhSculptPlayerController::PinBodyMeasurements(const TArray<int32>& Constraints, bool bPinned)
{
	AMwhLiveFace* Face = GetFace();
	if (!Face)
	{
		return;
	}
	TArray<bool> Active;
	TArray<float> Targets;
	ReadBodyPins(*Face, Active, Targets);
	bool bAny = false;
	for (const int32 Constraint : Constraints)
	{
		if (Active.IsValidIndex(Constraint) && Active[Constraint] != bPinned)
		{
			Active[Constraint] = bPinned;
			bAny = true;
		}
	}
	if (bAny)
	{
		BeginEdit(TEXT("Pin Measurements"), true);
		Face->SetBodyConstraints(Active, Targets);
	}
}

const FMwhFaceLook& AMwhSculptPlayerController::GetLook() const
{
	const AMwhLiveFace* Face = GetFace();
	return Face ? Face->GetLook() : DefaultLook();
}

void AMwhSculptPlayerController::ChangeLook(const FMwhFaceLook& NewLook)
{
	if (AMwhLiveFace* Face = GetFace())
	{
		Face->SetLook(NewLook);
	}
}

int32 AMwhSculptPlayerController::FindPreset(const FString& Name) const
{
	if (!PresetLibrary)
	{
		return INDEX_NONE;
	}
	// (a name with spaces, a Legacy preset's "Ada (2021)", comes through a script verb with underscores: "Ada_(2021)")
	const FString Spaced = Name.Replace(TEXT("_"), TEXT(" "));
	for (int32 Index = 0; Index < PresetLibrary->Names.Num(); ++Index)
	{
		if (PresetLibrary->Names[Index].Equals(Name, ESearchCase::IgnoreCase) || PresetLibrary->Names[Index].Equals(Spaced, ESearchCase::IgnoreCase))
		{
			return Index;
		}
	}
	return INDEX_NONE;
}

void AMwhSculptPlayerController::WithPreset(int32 Index, TFunction<void(UMwhFacePreset*)> Then)
{
	if (!PresetLibrary || !PresetLibrary->Presets.IsValidIndex(Index))
	{
		return;
	}
	if (const TObjectPtr<UMwhFacePreset>* Loaded = LoadedPresets.Find(Index))
	{
		Then(*Loaded);
		return;
	}
	const FSoftObjectPath Path = PresetLibrary->Presets[Index].ToSoftObjectPath();
	TWeakObjectPtr<AMwhSculptPlayerController> Weak(this);
	PresetLoads.Add(Index, ControllerStreamable().RequestAsyncLoad(Path, FStreamableDelegate::CreateLambda([Weak, Index, Path, Then]()
		{
			AMwhSculptPlayerController* Self = Weak.Get();
			UMwhFacePreset* Preset = Cast<UMwhFacePreset>(Path.ResolveObject());
			if (Self && !Preset)
			{
				// (its download failed: said where the loading sign is, with a Retry, if it is still the one wanted; a preset picked over
				// meanwhile fails quietly: its failure is not the new one's)
				Self->PresetLoads.Remove(Index);
				const bool bWanted = Self->WantedPreset == Index;
				if (bWanted)
				{
					Self->FailedPreset = Index;
				}
				MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_PRESET_FAILED index=%d wanted=%d"), Index, bWanted ? 1 : 0));
			}
			if (!Self || !Preset)
			{
				return;
			}
			Self->LoadedPresets.Add(Index, Preset);
			Self->PresetLoads.Remove(Index);
			Then(Preset);
		}), FStreamableManager::AsyncLoadHighPriority));
}

void AMwhSculptPlayerController::ApplyPreset(int32 Index)
{
	// Before the first view (the face model still starting, or its face not drawn yet) a preset is never started: its downloads would
	// share the link with the start-up set (the first view slips by as much), and with no complete character to hold, the hold has
	// nothing to freeze and the preset would show piece by piece. The panel's tiles are covered until then; a script's pick (or a
	// Retry) waits here and goes in the first frame the view is ready (TickStartup).
	if (!IsViewReady())
	{
		QueuedPreset = Index;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_PRESET_QUEUED %s (the first view is not ready)"),
			PresetLibrary && PresetLibrary->Names.IsValidIndex(Index) ? *PresetLibrary->Names[Index] : TEXT("?")));
		return;
	}
	++CharacterEdits;
	// A pick while another preset is still being put together (the visitor clicked on before it came): that one is let go now, so
	// its downloads stop sharing the link with this one (its wardrobe's fetches; its own asset's load if nothing else waits for it)
	if (IsHolding() && HoldPreset != INDEX_NONE && HoldPreset != Index)
	{
		const int32 Superseded = HoldPreset;
		int32 LetGo = 0;
		if (AMwhLiveFace* Face = GetFace())
		{
			LetGo = Face->LetGoWardrobeFetches();
		}
		const TSharedPtr<FStreamableHandle>* Load = PresetLoads.Find(Superseded);
		const bool bDropLoad = Load && !BlendSlots.Contains(Superseded);
		if (bDropLoad)
		{
			if (Load->IsValid())
			{
				(*Load)->CancelHandle();
			}
			PresetLoads.Remove(Superseded);
		}
		// (the download's figure starts again with this preset: the pieces let go are not bytes of this one, and would read as done)
		HoldFinishedBytes = HoldLastLoaded = HoldLastTotal = 0;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_PRESET_SUPERSEDED old=%d new=%d wardrobe_let_go=%d asset_let_go=%d"), Superseded, Index, LetGo, bDropLoad ? 1 : 0));
	}
	WantedPreset = Index;
	FailedPreset = INDEX_NONE;
	const FString Name = PresetLibrary && PresetLibrary->Names.IsValidIndex(Index) ? PresetLibrary->Names[Index] : FString(TEXT("the preset"));
	if (PresetLibrary && PresetLibrary->Names.IsValidIndex(Index))
	{
		CharacterName = Name;
	}
	// (the history: the character as it is, its look, its shapes, what it wears and its lighting, before the preset takes the place of them)
	BeginEdit(FString::Printf(TEXT("Preset %s"), *Name), true, /*bWholeCharacter*/ true);
	// the character on screen stays (frozen) until the preset is complete (the hold, S0)
	BeginHold(Name, [this, Index]() { WithPreset(Index, [this, Index](UMwhFacePreset* Preset)
		{
			AMwhLiveFace* Face = GetFace();
			if (Face && WantedPreset == Index)
			{
				Face->LoadPreset(*Preset);
				Face->SetPresetKey(Preset->DisplayName);
				AppliedPreset = Index;
				// the Creator gives the character the preset's own preview material (InitializeFromPreset): its presets are kept in Skin
				ShowSkinMaterial();
				// the Creator opens a character with its own light rotation
				UMwhStageSubsystem* Stage = GetStage();
				if (Stage && Preset->bHasLightRotation)
				{
					Stage->SetLightRotation(Preset->LightRotation);
				}
				UE_LOGF(LogMwhSculpt, Display, "MWH preset %ls applied", *Preset->DisplayName);
			}
		}); });
	// (after BeginHold, which clears it: the hold now puts this preset together; its tile shows the download)
	HoldPreset = IsHolding() ? Index : INDEX_NONE;
}

void AMwhSculptPlayerController::SetBlendSlot(int32 Slot, int32 Preset)
{
	if (!BlendSlots.IsValidIndex(Slot))
	{
		return;
	}
	BlendSlots[Slot] = Preset;
	bDefaultSlotsFilled = true;
	if (Preset != INDEX_NONE)
	{
		WithPreset(Preset, [](UMwhFacePreset*) {});
		ActiveBlendSlot = (Slot + 1) % 3;
	}
}

UTexture2D* AMwhSculptPlayerController::GetPresetThumbnail(int32 Index)
{
	if (!PresetLibrary || !PresetLibrary->Thumbnails.IsValidIndex(Index) || PresetLibrary->Thumbnails[Index].IsNull())
	{
		return nullptr;
	}
	if (const TObjectPtr<UTexture2D>* Loaded = LoadedThumbnails.Find(Index))
	{
		return *Loaded;
	}
	if (!ThumbnailLoads.Contains(Index))
	{
		const FSoftObjectPath Path = PresetLibrary->Thumbnails[Index].ToSoftObjectPath();
		TWeakObjectPtr<AMwhSculptPlayerController> Weak(this);
		ThumbnailLoads.Add(Index, ControllerStreamable().RequestAsyncLoad(Path, FStreamableDelegate::CreateLambda([Weak, Index, Path]()
			{
				if (AMwhSculptPlayerController* Self = Weak.Get())
				{
					Self->LoadedThumbnails.Add(Index, Cast<UTexture2D>(Path.ResolveObject()));
				}
			})));
	}
	return nullptr;
}

UTexture2D* AMwhSculptPlayerController::GetToneSwatch() const
{
	const AMwhLiveFace* Face = GetFace();
	return Face && Face->GetAppearance() ? Face->GetAppearance()->GetToneSwatch() : nullptr;
}

UTexture2D* AMwhSculptPlayerController::GetIrisPicker()
{
	if (!IrisPicker && !IrisPickerLoad.IsValid())
	{
		const FSoftObjectPath Path(TEXT("/Game/MetaWebHuman/Creator/Lookdev_UHM/Eye/Textures/T_iris_color_picker.T_iris_color_picker"));
		TWeakObjectPtr<AMwhSculptPlayerController> Weak(this);
		IrisPickerLoad = ControllerStreamable().RequestAsyncLoad(Path, FStreamableDelegate::CreateLambda([Weak, Path]()
			{
				if (AMwhSculptPlayerController* Self = Weak.Get())
				{
					Self->IrisPicker = Cast<UTexture2D>(Path.ResolveObject());
				}
			}));
	}
	return IrisPicker;
}

const UMwhSkinModel* AMwhSculptPlayerController::GetSkinModel() const
{
	const AMwhLiveFace* Face = GetFace();
	return Face && Face->GetAppearance() ? Face->GetAppearance()->GetSkinModel() : nullptr;
}

bool AMwhSculptPlayerController::IsSkinLoading() const
{
	const AMwhLiveFace* Face = GetFace();
	return Face && Face->GetAppearance() && Face->GetAppearance()->IsLoading();
}

bool AMwhSculptPlayerController::IsFetching() const
{
	bool bCompiling = false;
#if WITH_EDITOR
	// native runs of the editor binary build shaders and textures on demand: script steps wait for them, so shots are final
	// (and the grooms' and bindings' derived data, built on load the first time)
	bCompiling = (GShaderCompilingManager && GShaderCompilingManager->GetNumRemainingJobs() > 0)
		|| FTextureCompilingManager::Get().GetNumRemainingTextures() > 0 || FAssetCompilingManager::Get().GetNumRemainingAssets() > 0;
#endif
	// (a hold: the next script step waits until the new character is on screen, or until a failure with its Retry shows)
	const bool bHoldWaiting = (IsHolding() || bHoldCapturePending) && GetFailureText().IsEmpty();
	return IsSkinLoading() || !PresetLoads.IsEmpty() || bCompiling || IsEnvironmentLoading() || !WardrobeImageLoads.IsEmpty() || bHoldWaiting
		|| IsImporting() || IsExporting();
}

void AMwhSculptPlayerController::WearItem(int32 Slot, const FString& Name)
{
	AMwhLiveFace* Face = GetFace();
	if (!Face)
	{
		return;
	}
	// what is worn is a history step: Undo puts the previous grooms and outfit back
	BeginWardrobeEdit(Name.IsEmpty() ? TEXT("Take Off") : FString::Printf(TEXT("Wear %s"), *Name));
	if (Slot == INDEX_NONE)
	{
		Face->SetOutfit(Name);
	}
	else if (Slot >= 0 && Slot < MwhWardrobe::NumGroomSlots)
	{
		Face->SetGroom(EMwhGroomSlot(Slot), Name);
	}
	UE_LOGF(LogMwhSculpt, Display, "MWH wear %ls %ls", Slot == INDEX_NONE ? TEXT("Outfit") : MwhWardrobe::SlotName(EMwhGroomSlot(Slot)),
		Name.IsEmpty() ? TEXT("none") : *Name);
}

UTexture2D* AMwhSculptPlayerController::GetWardrobeImage(const TSoftObjectPtr<UTexture2D>& Image)
{
	const FSoftObjectPath Path = Image.ToSoftObjectPath();
	if (Path.IsNull())
	{
		return nullptr;
	}
	if (const TObjectPtr<UTexture2D>* Loaded = WardrobeImages.Find(Path))
	{
		return *Loaded;
	}
	// (an image that could not be loaded is asked for again 15 s later; meanwhile the tile shows its caption)
	const double* FailedAt = WardrobeImageFailedAt.Find(Path);
	if (!WardrobeImageLoads.Contains(Path) && (!FailedAt || FPlatformTime::Seconds() - *FailedAt > 15.0))
	{
		TWeakObjectPtr<AMwhSculptPlayerController> Weak(this);
		auto Done = [Weak, Path]()
		{
			if (AMwhSculptPlayerController* Self = Weak.Get())
			{
				Self->WardrobeImageLoads.Remove(Path);
				if (UTexture2D* Texture = Cast<UTexture2D>(Path.ResolveObject()))
				{
					Self->WardrobeImages.Add(Path, Texture);
					Self->WardrobeImageFailedAt.Remove(Path);
				}
				else
				{
					Self->WardrobeImageFailedAt.Add(Path, FPlatformTime::Seconds());
				}
			}
		};
		TSharedPtr<FStreamableHandle> Handle = ControllerStreamable().RequestAsyncLoad(Path, FStreamableDelegate::CreateLambda(Done));
		if (Handle.IsValid() && Handle->IsLoadingInProgress())
		{
			WardrobeImageLoads.Add(Path, Handle);
		}
		else
		{
			Done();
		}
	}
	const TObjectPtr<UTexture2D>* Loaded = WardrobeImages.Find(Path);
	return Loaded ? Loaded->Get() : nullptr;
}

bool AMwhSculptPlayerController::IsWardrobeImageFailed(const TSoftObjectPtr<UTexture2D>& Image) const
{
	return WardrobeImageFailedAt.Contains(Image.ToSoftObjectPath()) && !WardrobeImageLoads.Contains(Image.ToSoftObjectPath());
}

void AMwhSculptPlayerController::SetEnvironment(int32 Index)
{
	if (UMwhStageSubsystem* Stage = GetStage())
	{
		// (a change of lighting is a history step; Undo restores it, and the light rotation and background colour with it)
		if (Index != Stage->GetEnvironment())
		{
			BeginEnvironmentEdit(TEXT("Lighting Environment"));
		}
		Stage->SetEnvironment(Index);
	}
}

int32 AMwhSculptPlayerController::GetEnvironment() const
{
	const UMwhStageSubsystem* Stage = GetStage();
	return Stage ? Stage->GetEnvironment() : INDEX_NONE;
}

bool AMwhSculptPlayerController::IsEnvironmentLoading() const
{
	const UMwhStageSubsystem* Stage = GetStage();
	return Stage && Stage->IsLoading();
}
