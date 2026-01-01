// The panel's model: what the Creator's panels do to the character (presets, the blend slots, the body's measurements, the look, the
// wardrobe, the lighting environment) and the panel's own state. The rest of the controller is MwhSculptPlayerController.cpp.
#include "MwhSculptPlayerController.h"
#include "MwhSculptInternal.h"

#include "Engine/StreamableManager.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "MwhAnimTypes.h"
#include "MwhBodyTypes.h"
#include "MwhFaceAppearance.h"
#include "MwhLiveFace.h"
#include "MwhPage.h"
#include "MwhSkinSynthesis.h"
#include "MwhStage.h"
#include "MwhWebPrefetch.h"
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

	TAutoConsoleVariable<int32> CVarToolView(TEXT("mwh.Camera.ToolView"), 0,
		TEXT("The view when another tool is opened. 0 (the default): it stays as the visitor has it, as the Creator's. 1: Body Params goes to the whole body, Rig & Animate "
			"to the framing last picked from the front, every other tool back to the face, as before cycle 8"),
		ECVF_Default);

	TAutoConsoleVariable<int32> CVarPresetLight(TEXT("mwh.Preset.LightRotation"), 0,
		TEXT("The light when a preset is picked. 0 (the default): it stays as the visitor turned it, as the Creator's; the start's character and a script's preset bring "
			"their own (as when the Creator opens that asset). 1: every preset brings its own, as before cycle 8"),
		ECVF_Default);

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
	if (AMwhLiveFace* Face = GetFace(); Face && !RefuseEditWhileHolding())
	{
		if (FaceEditWaits([this]() { RandomizeFace(); }))
		{
			return;
		}
		BeginEdit(TEXT("Randomize"), true);
		Face->Randomize(0.5f);
		AppliedPreset = INDEX_NONE;
	}
}

void AMwhSculptPlayerController::ResetFace()
{
	if (AMwhLiveFace* Face = GetFace(); Face && !RefuseEditWhileHolding())
	{
		if (FaceEditWaits([this]() { ResetFace(); }))
		{
			return;
		}
		BeginEdit(TEXT("Reset Head"), true);
		// (the face state only, as the Creator's ResetFace: the light stays where it is)
		Face->ResetFace();
		AppliedPreset = INDEX_NONE;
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

void AMwhSculptPlayerController::SwitchManipulators()
{
	// (a script's settings are its own: they hold for every tool it opens)
	if ((Panel != EMwhPanel::Blend && Panel != EMwhPanel::Sculpt && Panel != EMwhPanel::HeadSculpt) || IsScriptRunning())
	{
		return;
	}
	if (ManipulatorsTool.IsSet() && ManipulatorsTool.GetValue() != Panel)
	{
		FManipulatorSettings Left;
		Left.Size = ManipulatorSize;
		Left.Speed = GetManipulatorSpeed();
		Left.bSymmetric = IsSymmetric();
		Left.bHide = bHideWhileDragging;
		ManipulatorsOf.Add(ManipulatorsTool.GetValue(), Left);
		const FManipulatorSettings Own = ManipulatorsOf.FindRef(Panel);
		ManipulatorSize = Own.Size;
		SetManipulatorSpeed(Own.Speed);
		SetSymmetric(Own.bSymmetric);
		bHideWhileDragging = Own.bHide;
	}
	ManipulatorsTool = Panel;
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
	// The view stays as the visitor has it, as the Creator's does: its tools ask for a framing only while its camera frame is Auto, which nothing there sets
	// (FMetaHumanCharacterViewportClient::SetAutoFocusToSelectedFrame). The whole body asked for before it was there (F) still comes
	const bool bToolView = CVarToolView.GetValueOnGameThread() != 0;
	bBodyFrameRotate = bBodyFrameRotate && !bToolView;
	// the Creator shows the teeth (jaw open, lips apart) while a Teeth sub-tool is open: the Head's and the Materials' Teeth & Eyelashes
	const bool bWasTeeth = IsTeethSubToolShown();
	Panel = InPanel;
	// (Texture & Material Overrides opens and closes without its Show Teeth, and without the word about the last file)
	bOverrideTeeth = false;
	SkinMapMessage.Reset();
	SwitchManipulators();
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
	// the Creator's Eyes, Makeup and Materials > Teeth & Eyelashes tools put the preview material back to Skin; its Skin tool does so from Topology alone (pores can
	// be judged in Clay), and Head & Body > Teeth & Eyelashes leaves it as it is
	if (Panel == EMwhPanel::Eyes || Panel == EMwhPanel::Makeup || Panel == EMwhPanel::MaterialsTeethEyelashes
		|| (Panel == EMwhPanel::Skin && PreviewMaterial == EPreviewMaterial::Topology))
	{
		ShowSkinMaterial();
	}
	SyncTeethExpression(bWasTeeth);
	AMwhLiveFace* Face = GetFace();
	// (the Skin tool's body texture and its hands and feet need the body: normally already there, fetched after the first view)
	if ((Panel == EMwhPanel::Skin || Panel == EMwhPanel::MaterialsOverrides) && Face)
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
		if (bToolView && !IsScriptRunning())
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
		if (bToolView)
		{
			if (bWasPreviewLens && !IsScriptRunning())
			{
				bBodyFramed = false;
			}
			bBodyFramePending = !bBodyFramed;
		}
	}
	else if (bToolView && (bBodyFramed || bWasPreviewLens) && !IsScriptRunning())
	{
		FrameCamera(false);
	}
	LogView(TEXT("tool"));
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
		// (the panel's state, not an edit: under a hold too)
		if (AMwhLiveFace* Face = GetFace())
		{
			Face->SetLook(L);
		}
	}
}

bool AMwhSculptPlayerController::IsTeethSubToolShown() const
{
	return ((Panel == EMwhPanel::TeethEyelashes || Panel == EMwhPanel::MaterialsTeethEyelashes) && GetTeethSubTool(Panel) == 0)
		|| (Panel == EMwhPanel::MaterialsOverrides && bOverrideTeeth);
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
	// (the Creator goes back to the camera frame it was on, the one the Camera menu named, without turning the view)
	FrameView(PreShowHandsFraming, /*bRotate*/ false);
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
	AMwhLiveFace* Live = GetFace();
	if (!Live || !IsPreset(Index) || RefuseEditWhileHolding())
	{
		return;
	}
	if (Live->GetBodyStatus() != AMwhLiveFace::EBodyStatus::Ready)
	{
		ShowToast(TEXT("The body is still loading. Try again in a moment."), 3.0);
		return;
	}
	// (a blend to a preset asked for before this and still on its way: this body is the newer choice, so only the head is left of that one)
	if (PresetBlend.IsSet() && !PresetBlend->bStepTaken && PresetBlend->Left != EPresetPart::Head)
	{
		if (PresetBlend->Left == EPresetPart::Both)
		{
			PresetBlend->Left = EPresetPart::Head;
		}
		else
		{
			PresetBlend.Reset();
		}
	}
	WantedBodyPreset = Index;
	WantedBodyRevision = Live->GetBodyRevision();
	if (!LoadedPresets.Contains(Index))
	{
		ShowToast(FString::Printf(TEXT("Loading %s's body"), *GetPresetName(Index)), 3.0);
	}
	WithPreset(Index, [this, Index](UMwhFacePreset* Preset)
		{
			AMwhLiveFace* Face = GetFace();
			// (one that arrives after another body was chosen, or while one is being shaped, or under a character being put together, is late: the
			// newer choice stays)
			if (WantedBodyPreset != Index)
			{
				return;
			}
			WantedBodyPreset = INDEX_NONE;
			if (!Face || Face->GetBodyRevision() != WantedBodyRevision || Face->IsBodyEditing() || IsHoldClosed())
			{
				MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_BODY_PRESET_LATE %s"), *Preset->DisplayName));
				return;
			}
			if (!Preset->BodyState.IsEmpty())
			{
				BeginEdit(TEXT("Apply Body"), true);
				Face->LoadBodyState(Preset->BodyState);
				UE_LOGF(LogMwhSculpt, Display, "MWH body preset %ls applied", *Preset->DisplayName);
			}
		});
}

void AMwhSculptPlayerController::BlendToPreset(int32 Index, EPresetPart Part)
{
	const AMwhLiveFace* Live = GetFace();
	if (!Live || !IsPreset(Index) || RefuseEditWhileHolding())
	{
		return;
	}
	if (Part != EPresetPart::Head)
	{
		if (Live->GetBodyStatus() != AMwhLiveFace::EBodyStatus::Ready)
		{
			ShowToast(TEXT("The body is still loading. Try again in a moment."), 3.0);
			return;
		}
		// (a body asked for before this one and still on its way: this is the newer choice)
		WantedBodyPreset = INDEX_NONE;
	}
	FPresetBlend Job;
	Job.Index = Index;
	Job.Left = Part;
	Job.FaceRevision = Live->GetFaceRevision();
	Job.BodyRevision = Live->GetBodyRevision();
	PresetBlend = Job;
	if (!LoadedPresets.Contains(Index))
	{
		ShowToast(FString::Printf(TEXT("Loading %s"), *GetPresetName(Index)), 3.0);
	}
	WithPreset(Index, [this](UMwhFacePreset*) { TickPresetBlend(); });
}

void AMwhSculptPlayerController::TickPresetBlend()
{
	AMwhLiveFace* Face = GetFace();
	if (!PresetBlend.IsSet() || !Face)
	{
		return;
	}
	const TObjectPtr<UMwhFacePreset>* Loaded = LoadedPresets.Find(PresetBlend->Index);
	const UMwhFacePreset* Preset = Loaded ? Loaded->Get() : nullptr;
	if (!Preset)
	{
		return;   // (on its way; a download that fails takes the request back: WithPreset)
	}
	FPresetBlend& Job = PresetBlend.GetValue();
	const bool bNewerShape = (Job.Left != EPresetPart::Body && Face->GetFaceRevision() != Job.FaceRevision)
		|| (Job.Left != EPresetPart::Head && Face->GetBodyRevision() != Job.BodyRevision);
	if (!Job.bStepTaken && (bNewerShape || IsHoldClosed()))
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_PRESET_BLEND_LATE %s"), *Preset->DisplayName));
		ShowToast(FString::Printf(TEXT("%s has loaded. Double-click it again to use it."), *Preset->DisplayName), 4.0);
		PresetBlend.Reset();
		return;
	}
	// (a drag still held, or the last edit still being committed: the next frame asks again)
	if (!Face->CanTakeEdit() || Face->IsBodyEditing() || (Job.Left != EPresetPart::Head && !Face->CanStartBodyEdit()))
	{
		return;
	}
	if (!Job.bStepTaken)
	{
		Job.bStepTaken = true;
		const FString Step = Job.Left == EPresetPart::Both ? FString::Printf(TEXT("Blend to %s"), *Preset->DisplayName)
			: Job.Left == EPresetPart::Head ? FString::Printf(TEXT("Apply %s's Head"), *Preset->DisplayName) : FString::Printf(TEXT("Apply %s's Body"), *Preset->DisplayName);
		BeginEdit(Step, /*bGeometry*/ true);
		AppliedPreset = INDEX_NONE;
		// (a body of another height puts the head elsewhere: the camera follows it once the shapes are in, as after a Shift+Ctrl blend)
		if (Job.Left != EPresetPart::Head)
		{
			BlendBothEyes = EyesOnActor();
			bReframeAfterBlendBoth = true;
		}
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_PRESET_BLEND %s part=%d space=%d type=%d"), *Preset->DisplayName, int32(Job.Left), int32(BlendOption), int32(BodyBlendOption)));
	}
	const TArray<float> Full = { 1.f };
	if (Job.Left != EPresetPart::Head)
	{
		TArray<TSharedPtr<const TArray<uint8>>> BodyStates;
		BodyStates.Add(MakeShared<const TArray<uint8>>(Preset->BodyState));
		if (!Preset->BodyState.IsEmpty() && Face->BeginBodyBlend(INDEX_NONE, BodyStates, BodyBlendOption))
		{
			Face->UpdateBodyBlend(Full);
			Face->EndBodyBlend();
		}
		if (Job.Left == EPresetPart::Body)
		{
			PresetBlend.Reset();
			return;
		}
		// (the models take their edits one after the other: the face's half is queued right behind the body's)
		Job.Left = EPresetPart::Head;
		if (!Face->CanTakeEdit())
		{
			return;
		}
	}
	TArray<TSharedPtr<const TArray<uint8>>> FaceStates;
	FaceStates.Add(MakeShared<const TArray<uint8>>(Preset->FaceState));
	// (both sides, whatever Symmetric Manipulation says: the Creator's call)
	if (!Preset->FaceState.IsEmpty() && Face->BeginBlend(INDEX_NONE, FaceStates, BlendOption, /*bSymmetric*/ true))
	{
		Face->UpdateBlend(Full);
		Face->EndBlend();
	}
	PresetBlend.Reset();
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
	if (!Face || bBodyMeasuring || RefuseEditWhileHolding())
	{
		return false;
	}
	if (IsHistoryQueued() || !Face->BeginBodyConstraints())
	{
		// (the last body change is still on its way, or an Undo pressed before waits for it, mostly a fraction of a second: the drag starts once the body it brings is
		// there, with that body's pins, PlayerTick)
		bBodyMeasureWaits = true;
		BodyMeasureAsked = INDEX_NONE;   // (this slider's, once it has a value: ChangeBodyMeasurement)
		return false;
	}
	bBodyMeasureWaits = false;
	BodyMeasureAsked = INDEX_NONE;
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
	if (Face && !bBodyMeasuring && bBodyMeasureWaits && !BeginBodyMeasurement())
	{
		BodyMeasureAsked = Constraint;
		BodyMeasureAskedValue = Value;
		return;
	}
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
		else if (bBodyMeasureWaits && BodyMeasureAsked != INDEX_NONE)
		{
			// (let go before it could start: the value it was let go at, as soon as the body takes it)
			AskBodyPin(BodyMeasureAsked, true, BodyMeasureAskedValue, TEXT("Body Measurement"));
			TickBodyPins();
		}
	}
	bBodyMeasuring = false;
	bBodyMeasureWaits = false;
	BodyMeasureAsked = INDEX_NONE;
}

void AMwhSculptPlayerController::AskBodyPin(int32 Constraint, bool bPinned, const TOptional<float>& Value, const FString& Label)
{
	if (BodyPinsAsked.IsEmpty())
	{
		BodyPinsSince = FPlatformTime::Seconds();
		bPinsAfterHistory = IsHistoryQueued();
	}
	BodyPinsAsked.Add(Constraint, TPair<bool, TOptional<float>>(bPinned, Value));
	BodyPinsLabel = Label;
}

void AMwhSculptPlayerController::TickBodyPins()
{
	bPinsAfterHistory = bPinsAfterHistory && IsHistoryQueued();
	if (BodyPinsAsked.IsEmpty() || bPinsAfterHistory)
	{
		return;
	}
	AMwhLiveFace* Face = GetFace();
	if (Face && !IsHoldClosed() && !bBodyMeasuring && Face->CanStartBodyConstraints())
	{
		TArray<bool> Active;
		TArray<float> Targets;
		ReadBodyPins(*Face, Active, Targets);
		for (const TPair<int32, TPair<bool, TOptional<float>>>& Pin : BodyPinsAsked)
		{
			if (Active.IsValidIndex(Pin.Key))
			{
				Active[Pin.Key] = Pin.Value.Key;
				Targets[Pin.Key] = Pin.Value.Value.Get(Targets[Pin.Key]);
			}
		}
		BodyPinsAsked.Reset();
		const TGuardValue<bool> Waited(bWaitedStep, true);
		BeginEdit(BodyPinsLabel, true);
		Face->SetBodyConstraints(Active, Targets);
	}
	else if (IsHoldClosed() || FPlatformTime::Seconds() - BodyPinsSince > 30.0)   // (a fixed body's first download can take over ten; an Undo waits as long)
	{
		// (another character is coming, or the body stays busy: said, rather than taken much later)
		BodyPinsAsked.Reset();
		ShowToast(TEXT("The body is still busy. Try again in a moment."), 3.0);
	}
}

void AMwhSculptPlayerController::PickFixedBody(int32 Type)
{
	AMwhLiveFace* Face = GetFace();
	if (!Face || RefuseEditWhileHolding())
	{
		return;
	}
	const bool bComing = IsFixedBodyComing();
	if (Type == (bComing ? BodyPick.Type : Face->GetBodyType()))
	{
		return;
	}
	if (bComing)
	{
		LetGoBodyReads(TEXT("FixedCompatibility/"));
	}
	const int32 TopBefore = UndoStack.IsEmpty() ? 0 : UndoStack.Last().Id;
	BeginEdit(TEXT("Body Type"), true);
	const int32 Top = UndoStack.IsEmpty() ? 0 : UndoStack.Last().Id;
	BodyPick.Type = Type;
	BodyPick.Step = Top != TopBefore ? Top : 0;
	BodyPick.Before = Face->GetBodyRevision();
	Face->SetBodyType(Type);
	BodyPick.After = Face->GetBodyRevision();
	BodyPick.bUndone = false;
}

bool AMwhSculptPlayerController::IsFixedBodyComing() const
{
	const AMwhLiveFace* Face = GetFace();
	return Face && BodyPick.Type != INDEX_NONE && Face->IsBodyChanging() && Face->GetBodyRevision() == BodyPick.After;
}

void AMwhSculptPlayerController::LetGoBodyReads(const FString& PathPart)
{
	const AMwhLiveFace* Face = GetFace();
	if (Face && Face->IsBodyChanging() && MwhWebPrefetch::IsLineDown())
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_BODY_READS_LET_GO %s"), *PathPart));
		BodyLetGoAt = FPlatformTime::Seconds();
		MwhWebPrefetch::LetGoReads(PathPart);
	}
}

void AMwhSculptPlayerController::TakeBackBodyPick()
{
	AMwhLiveFace* Face = GetFace();
	if (Face && BodyPick.Step != 0 && Face->GetBodyRevision() == BodyPick.After && !UndoStack.IsEmpty() && UndoStack.Last().Id == BodyPick.Step)
	{
		CharacterState = TakeBackLastStep().State;
		++CharacterEdits;
		Face->NoteBodyStayed(BodyPick.Before);
		if (!QueuedHistorySteps.IsEmpty() && QueuedHistorySteps[0])
		{
			// (an Undo pressed while it was on its way was for this step)
			QueuedHistorySteps.RemoveAt(0);
			QueuedHistorySince = IsHistoryQueued() ? QueuedHistorySince : -1.0;
		}
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_BODY_TYPE_LEFT type=%d undo=%d redo=%d"), BodyPick.Type, UndoStack.Num(), RedoStack.Num()));
	}
	BodyPick = FBodyPick();
}

void AMwhSculptPlayerController::PinBodyMeasurement(int32 Constraint, bool bPinned)
{
	const AMwhLiveFace* Face = GetFace();
	if (!Face || !Face->GetBodyConstraints().IsValidIndex(Constraint) || RefuseEditWhileHolding())
	{
		return;
	}
	// (taken now, or in the frame the last body change is uploaded: never a history step for a pin that was refused)
	AskBodyPin(Constraint, bPinned, TOptional<float>(), TEXT("Pin Measurement"));
	TickBodyPins();
}

void AMwhSculptPlayerController::PinBodyMeasurements(const TArray<int32>& Constraints, bool bPinned)
{
	const AMwhLiveFace* Face = GetFace();
	if (!Face || RefuseEditWhileHolding())
	{
		return;
	}
	const TArray<FMwhBodyConstraint>& Pins = Face->GetBodyConstraints();
	for (const int32 Constraint : Constraints)
	{
		if (Pins.IsValidIndex(Constraint) && Pins[Constraint].bActive != bPinned)
		{
			AskBodyPin(Constraint, bPinned, TOptional<float>(), TEXT("Pin Measurements"));
		}
	}
	TickBodyPins();
}

const FMwhFaceLook& AMwhSculptPlayerController::GetLook() const
{
	const AMwhLiveFace* Face = GetFace();
	return Face ? Face->GetLook() : DefaultLook();
}

void AMwhSculptPlayerController::ChangeLook(const FMwhFaceLook& NewLook)
{
	if (AMwhLiveFace* Face = GetFace(); Face && !RefuseEditWhileHolding())
	{
		FMwhFaceLook Edited = NewLook;
		if (const UMwhSkinModel* Model = GetSkinModel())
		{
			MwhSkinSynthesis::FollowSkinTone(*Model, &Face->GetLook(), Edited);
		}
		// (another eyelash style, and Enable Grooms, change the eyelash groom that is worn: their step holds what was worn as well, or its Undo would
		// give a preset, which has a groom but no style, no eyelashes at all)
		const FMwhEyelashesProperties& LashesBefore = Face->GetLook().HeadModelSettings.Eyelashes;
		const FMwhEyelashesProperties& LashesNow = Edited.HeadModelSettings.Eyelashes;
		if ((LashesBefore.Type != LashesNow.Type || LashesBefore.bEnableGrooms != LashesNow.bEnableGrooms) && !UndoStack.IsEmpty()
			&& !UndoStack.Last().bWholeCharacter && !UndoStack.Last().bWardrobe)
		{
			UndoStack.Last().bWardrobe = true;
			UndoStack.Last().Wardrobe = Face->GetWardrobe();
		}
		Face->SetLook(Edited);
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

void AMwhSculptPlayerController::DropSparePresets(int32 Newest)
{
	constexpr int32 MostPresets = 12;
	const int32 Held = LoadedPresets.Num();
	for (auto It = LoadedPresets.CreateIterator(); It && LoadedPresets.Num() > MostPresets; ++It)
	{
		// (a preset whose own states are kept for links is needed with them: ShareBase)
		const int32 Index = It.Key();
		if (Index != Newest && Index != AppliedPreset && Index != WantedPreset && Index != HoldPreset && Index != WantedBodyPreset && Index != OpeningSharePreset
			&& !BlendSlots.Contains(Index) && !(PresetBlend.IsSet() && PresetBlend->Index == Index) && !FindShareBase(Index))
		{
			It.RemoveCurrent();
		}
	}
	if (LoadedPresets.Num() < Held)
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_PRESETS_DROPPED dropped=%d loaded=%d"), Held - LoadedPresets.Num(), LoadedPresets.Num()));
	}
}

void AMwhSculptPlayerController::WithPreset(int32 Index, TFunction<void(UMwhFacePreset*)> Then)
{
	if (MyCharacters.FindIndex(Index).IsValid())
	{
		WithMyPreset(Index, MoveTemp(Then));
		return;
	}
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
			// (checks: mwh.Test.FailLoad preset loads a preset that is not in memory as if its download had failed)
			if (const IConsoleVariable* FailLoad = IConsoleManager::Get().FindConsoleVariable(TEXT("mwh.Test.FailLoad")); FailLoad && FailLoad->GetString() == TEXT("preset"))
			{
				Preset = nullptr;
			}
			if (Self && !Preset)
			{
				// (its download failed: said where the loading sign is, with a Retry, if it is still the one wanted; a preset picked over
				// meanwhile fails quietly: its failure is not the new one's)
				Self->PresetLoads.Remove(Index);
				const bool bWanted = Self->WantedPreset == Index;
				if (bWanted)
				{
					Self->FailedPreset = Index;
					if (AMwhLiveFace* Face = Self->GetFace())
					{
						Face->ResumeWardrobeFetches();   // (no preset sets the wardrobe now: what the character wears is wanted again)
					}
				}
				const FString Name = Self->PresetLibrary && Self->PresetLibrary->Names.IsValidIndex(Index) ? Self->PresetLibrary->Names[Index] : FString(TEXT("The preset"));
				if (Self->BlendSlots.Contains(Index))
				{
					// (the handles go on without it; a press on one asks for it again: AskForBlendPresets)
					Self->FailedBlendPresets.Add(Index);
					if (!bWanted && Self->Panel == EMwhPanel::Blend)
					{
						Self->ShowToast(FString::Printf(TEXT("%s could not be loaded: the download did not finish. Press a handle to try again."), *Name), 5.0);
					}
				}
				if (Self->WantedBodyPreset == Index)
				{
					Self->WantedBodyPreset = INDEX_NONE;
					Self->ShowToast(FString::Printf(TEXT("%s's body could not be loaded: the download did not finish. Check your connection and try again."), *Name), 5.0);
				}
				if (Self->PresetBlend.IsSet() && Self->PresetBlend->Index == Index)
				{
					Self->PresetBlend.Reset();
					Self->ShowToast(FString::Printf(TEXT("%s could not be loaded: the download did not finish. Check your connection and try again."), *Name), 5.0);
				}
				MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_PRESET_FAILED index=%d wanted=%d"), Index, bWanted ? 1 : 0));
			}
			if (!Self || !Preset)
			{
				return;
			}
			Self->LoadedPresets.Add(Index, Preset);
			Self->PresetLoads.Remove(Index);
			Self->FailedBlendPresets.Remove(Index);
			Self->DropSparePresets(Index);
			Then(Preset);
		}), FStreamableManager::AsyncLoadHighPriority));
}

bool AMwhSculptPlayerController::DropPresetLoad(int32 Index)
{
	const TSharedPtr<FStreamableHandle>* Load = PresetLoads.Find(Index);
	if (!Load || BlendSlots.Contains(Index))
	{
		return false;
	}
	if (Load->IsValid())
	{
		(*Load)->CancelHandle();
	}
	PresetLoads.Remove(Index);
	return true;
}

int32 AMwhSculptPlayerController::GetLoadingPreset() const
{
	if (!IsHolding())
	{
		return INDEX_NONE;
	}
	const TSharedPtr<FMwhSavedCharacter> Mine = HoldPreset == INDEX_NONE && IsImporting() ? MyCharacters.Find(ImportingMine) : nullptr;
	return Mine.IsValid() ? Mine->Index : HoldPreset;
}

void AMwhSculptPlayerController::ApplyPreset(int32 Index, FMwhImportPlan* MyPlan)
{
	const TSharedPtr<FMwhSavedCharacter> Mine = MyCharacters.FindIndex(Index);
	// Before the first view (the face model still starting, or its face not drawn yet) a preset is never started: its downloads would
	// share the link with the start-up set (the first view slips by as much), and with no complete character to hold, the hold has
	// nothing to freeze and the preset would show piece by piece. A pick (a tile's, a script's or a Retry) waits here and goes in the
	// first frame the view is ready (TickStartup). The start's own, who is on screen already, is what the view waits for.
	if (!IsViewReady() && !(IsStartArriving() && Index == EarlyPreset && Index == StartPresetIndex))
	{
		QueuedPreset = Index;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_PRESET_QUEUED %s (the first view is not ready)"),
			PresetLibrary && PresetLibrary->Names.IsValidIndex(Index) ? *PresetLibrary->Names[Index] : TEXT("?")));
		return;
	}
	auto Queue = [this, Index](const TCHAR* Why)
	{
		QueuedPreset = Index;
		if (IsHistoryQueued())
		{
			DropQueuedHistory(TEXT("a preset was picked"));
		}
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_PRESET_QUEUED %s (%s)"), *GetPresetName(Index), Why));
	};
	// (one of My Characters is being put on, which takes a second or two and cannot be let go: the last pick waits for it and goes then, TickStartup)
	if (const EImportFrom From = GetImportFrom(); From == EImportFrom::Mine || From == EImportFrom::MyPreset)
	{
		if (From == EImportFrom::MyPreset && Mine.IsValid() && Mine->Id == ImportingMine)
		{
			QueuedPreset = INDEX_NONE;   // (clicked twice: it is this one)
			return;
		}
		Queue(TEXT("another one is being put on"));
		return;
	}
	// (an import goes on under its hold and would come out over the pick, or under its name)
	if (IsImporting())
	{
		MwhPage::Line(TEXT("UE_RUN MWH_PRESET_REFUSED importing"));
		ShowToast(TEXT("An import is still running. Wait for it to finish, then pick a preset."), 3.0);
		return;
	}
	DropWaitingExport();
	if (Mine.IsValid())
	{
		if (IsExporting())
		{
			Queue(TEXT("a file is being written"));   // (an import and an export never run at once)
			return;
		}
		if (!MyPlan)
		{
			PutOnMine(Mine->Id, /*bAsPreset*/ true);   // (its file is read first; it comes back here with it)
			return;
		}
	}
	DropWaitingPick();
	++CharacterEdits;
	WantedBodyPreset = INDEX_NONE;
	if (DnaFiles.bApplied)
	{
		// (another character: 75 MB a head. Files that still wait for Apply stay, to be fitted on this one)
		DnaFiles = FDnaFiles();
	}
	// (an Undo or Redo still waiting for the character was pressed before this pick: taken after it, it would take the pick away)
	if (IsHistoryQueued())
	{
		DropQueuedHistory(TEXT("a preset was picked"));
	}
	// (a pick of another preset than the start's own, before the start's came: the start's look is not this one's)
	if (Index != StartPresetIndex)
	{
		StartPresetIndex = INDEX_NONE;
	}
	// (a handle still held is let go first: its edit is the old character's, a step of its own)
	DropHeldEdits();
	// A pick while another preset is still being put together (the visitor clicked on before it came): that one is let go now, so
	// its downloads stop sharing the link with this one (its wardrobe's fetches; its own asset's load if nothing else waits for it)
	// (or while an undo is putting a character together: its fetches are let go the same way)
	// (or while the clothes of a character just opened still load)
	const bool bHeldTouched = IsHolding() && !bHoldQuiet && !IsHoldUntouched();   // (something else was picked to wear beside a piece that failed)
	const bool bHeldOpened = IsHolding() && !HoldEntry.IsValid() && HoldWardrobe.IsSet();
	const TSharedPtr<const FHistoryEntry> Interrupted = IsHolding() && !bHeldTouched ? HoldEntry : TSharedPtr<const FHistoryEntry>();
	if (IsHolding() && (HoldEntry.IsValid() || bHeldOpened || (HoldPreset != INDEX_NONE && HoldPreset != Index)))
	{
		const int32 Superseded = HoldPreset;
		int32 LetGo = 0;
		if (AMwhLiveFace* Face = GetFace())
		{
			LetGo = Face->LetGoWardrobeFetches();
		}
		const bool bDropLoad = DropPresetLoad(Superseded);
		// (the download's figure starts again with this preset: the pieces let go are not bytes of this one, and would read as done)
		HoldFinishedBytes = HoldLastLoaded = HoldLastTotal = 0;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_PRESET_SUPERSEDED old=%d new=%d wardrobe_let_go=%d asset_let_go=%d"), Superseded, Index, LetGo, bDropLoad ? 1 : 0));
	}
	// (a character link still on its way starts from another preset than this pick: it must not come out over it, now or later)
	if (Index != OpeningSharePreset)
	{
		LeaveShareLink();
	}
	WantedPreset = MyPlan ? INDEX_NONE : Index;   // (one of one's own is no asset: a shipped one still on its way must not come out over it)
	FailedPreset = INDEX_NONE;
	const FString Name = MyPlan ? MyPlan->Name : PresetLibrary && PresetLibrary->Names.IsValidIndex(Index) ? PresetLibrary->Names[Index] : FString(TEXT("the preset"));
	// (the history: the character as it is, its look, its shapes, what it wears and its lighting, before the preset takes the place of them)
	if (Interrupted.IsValid())
	{
		// (the character an undo was bringing back left its stack when the undo began: the pick takes the place of that one, so Undo returns to it)
		FHistoryEntry Back = *Interrupted;
		Back.Label = FString::Printf(TEXT("Preset %s"), *Name);
		Back.At = FPlatformTime::Seconds();
		if (!Back.bEnvironment)
		{
			// (one of Compare's two, which hold no lighting and no preview material: those that are on, before the preset brings its own)
			Back.bEnvironment = true;
			CaptureKindState(Back);
			Back.Material = PreviewMaterial;
		}
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HISTORY_KEPT %s (undo interrupted by preset %d)"), *Interrupted->Name, Index));
		PushHistory(MoveTemp(Back));
	}
	else if (bHeldOpened || bHeldTouched)
	{
		// (a character just opened whose clothes were still on their way, or one that something was picked for since: it is on the models and in no step yet,
		// and BeginEdit takes none under a hold)
		FHistoryEntry Opened = CaptureHistory(FString::Printf(TEXT("Preset %s"), *Name), /*bGeometry*/ true, /*bWholeCharacter*/ true);
		if (!bHeldTouched)
		{
			Opened.Wardrobe = HoldWardrobe.GetValue();
		}
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HISTORY_KEPT %s (its clothes interrupted by preset %d)"), *Opened.Name, Index));
		PushHistory(MoveTemp(Opened));
	}
	else
	{
		// (picked over a preset that has not come: that one's step stays, for the character it began from (BeginEdit), and is this one's now, in name too)
		if (IsHolding() && !bHoldQuiet && UndoStack.Num() > 0 && PresetLibrary && PresetLibrary->Names.IsValidIndex(HoldPreset) && UndoStack.Last().Label == FString::Printf(TEXT("Preset %s"), *PresetLibrary->Names[HoldPreset]))
		{
			UndoStack.Last().Label = FString::Printf(TEXT("Preset %s"), *Name);
		}
		BeginEdit(FString::Printf(TEXT("Preset %s"), *Name), true, /*bWholeCharacter*/ true);
	}
	if (MyPlan)
	{
		ImportingMine = Mine->Id;
		StartImport(MoveTemp(*MyPlan), EImportFrom::MyPreset);
		return;
	}
	const bool bOwnLight = Index == StartPresetIndex || IsScriptRunning() || CVarPresetLight.GetValueOnGameThread() != 0;
	// the character on screen stays (frozen) until the preset is complete (the hold, S0); the start's own is on screen already, only its models change
	const bool bLive = Index == EarlyPreset && Index == StartPresetIndex && GetFace() && GetFace()->IsEarly();
	BeginHold(Name, [this, Index, Name, bOwnLight, bLive]() { WithPreset(Index, [this, Index, Name, bOwnLight, bLive](UMwhFacePreset* Preset)
		{
			AMwhLiveFace* Face = GetFace();
			if (Face && WantedPreset == Index)
			{
				// (a preset picked wears its own clothes, as the Creator's InitializeFromPreset; the start's character the Sports Set alone)
				bHoldChanged = IsHolding();
				Face->LoadPreset(*Preset, /*bOwnOutfit*/ Index != StartPresetIndex);
				StartPresetIndex = INDEX_NONE;
				Face->SetPresetKey(Preset->DisplayName);
				AppliedPreset = Index;
				// (only now: a preset that did not come leaves the character its name; and one a visitor gave stays. A preset as it comes needs no saving)
				if (PresetLibrary && PresetLibrary->Names.IsValidIndex(Index) && !IsOwnName())
				{
					CharacterName = Name;
					bNameOfMyPreset = false;
					MineId = 0;   // (another character by its name too: Save makes a new one of it, not over the one that was saved)
				}
				TakeNewState(/*bSaved*/ true, /*bLibrary*/ true);
				// the Creator gives the character the preset's own preview material (InitializeFromPreset): its presets are kept in Skin
				// (the start's own, on screen already, has both since TickEarlyStart: what a visitor has turned or picked in the early view stays)
				if (!bLive)
				{
					ShowSkinMaterial();
				}
				// the Creator opens a character with its own light rotation, and leaves the light alone where a preset is put on the one that is open
				UMwhStageSubsystem* Stage = GetStage();
				if (Stage && bOwnLight && !bLive && Preset->bHasLightRotation)
				{
					Stage->SetLightRotation(Preset->LightRotation);
				}
				UE_LOGF(LogMwhSculpt, Display, "MWH preset %ls applied", *Preset->DisplayName);
			}
		}); }, /*bQuiet*/ bLive, bLive);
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
		FailedBlendPresets.Remove(Preset);   // (asked for now, whatever became of it before)
		WithPreset(Preset, [](UMwhFacePreset*) {});
		ActiveBlendSlot = (Slot + 1) % 3;
	}
}

void AMwhSculptPlayerController::AskForBlendPresets()
{
	FString Loading, Failed;
	bool bOthers = false;
	for (const int32 Slot : BlendSlots)
	{
		if (Slot == INDEX_NONE || LoadedPresets.Contains(Slot))
		{
			bOthers |= Slot != INDEX_NONE;
			continue;
		}
		const bool bFailed = FailedBlendPresets.Contains(Slot);
		FString& Names = bFailed ? Failed : Loading;
		const FString Name = IsPreset(Slot) ? GetPresetName(Slot) : FString(TEXT("The preset"));
		Names += (Names.IsEmpty() ? TEXT("") : TEXT(", ")) + Name;
		if (!PresetLoads.Contains(Slot))
		{
			WithPreset(Slot, [](UMwhFacePreset*) {});
		}
	}
	if (!Failed.IsEmpty())
	{
		ShowToast(FString::Printf(TEXT("%s could not be loaded: trying again.%s"), *Failed, bOthers ? TEXT(" The blend uses the other presets meanwhile.") : TEXT("")), 4.0);
	}
	else if (!Loading.IsEmpty())
	{
		ShowToast(FString::Printf(TEXT("Still loading: %s. The handle works as soon as it is there."), *Loading), 3.0);
	}
}

UTexture2D* AMwhSculptPlayerController::GetPresetThumbnail(int32 Index)
{
	if (const TSharedPtr<FMwhSavedCharacter> Mine = MyCharacters.FindIndex(Index))
	{
		return GetMyPicture(Mine->Id, /*bBody*/ false);
	}
	if (!PresetLibrary || !PresetLibrary->Thumbnails.IsValidIndex(Index) || PresetLibrary->Thumbnails[Index].IsNull())
	{
		return nullptr;
	}
	if (const TObjectPtr<UTexture2D>* Loaded = LoadedThumbnails.Find(Index))
	{
		return *Loaded;
	}
	// (a picture that could not be loaded is asked for again 15 s later, as a wardrobe picture is; meanwhile the tile shows its name)
	const double* FailedAt = ThumbnailFailedAt.Find(Index);
	if (!ThumbnailLoads.Contains(Index) && (!FailedAt || FPlatformTime::Seconds() - *FailedAt > 15.0))
	{
		const FSoftObjectPath Path = PresetLibrary->Thumbnails[Index].ToSoftObjectPath();
		TWeakObjectPtr<AMwhSculptPlayerController> Weak(this);
		auto Done = [Weak, Index, Path]()
		{
			if (AMwhSculptPlayerController* Self = Weak.Get())
			{
				Self->ThumbnailLoads.Remove(Index);
				if (UTexture2D* Texture = Cast<UTexture2D>(Path.ResolveObject()))
				{
					Self->LoadedThumbnails.Add(Index, Texture);
					Self->ThumbnailFailedAt.Remove(Index);
				}
				else
				{
					Self->ThumbnailFailedAt.Add(Index, FPlatformTime::Seconds());
				}
			}
		};
		TSharedPtr<FStreamableHandle> Handle = ControllerStreamable().RequestAsyncLoad(Path, FStreamableDelegate::CreateLambda(Done));
		if (Handle.IsValid() && Handle->IsLoadingInProgress())
		{
			ThumbnailLoads.Add(Index, Handle);
		}
		else
		{
			Done();
		}
	}
	const TObjectPtr<UTexture2D>* Loaded = LoadedThumbnails.Find(Index);
	return Loaded ? Loaded->Get() : nullptr;
}

UTexture2D* AMwhSculptPlayerController::GetToneSwatch() const
{
	const AMwhLiveFace* Face = GetFace();
	return Face && Face->GetAppearance() ? Face->GetAppearance()->GetToneSwatch() : nullptr;
}

UTexture2D* AMwhSculptPlayerController::GetIrisPicker()
{
	if (!IrisPicker && !IrisPickerLoad.IsValid() && (IrisPickerFailedAt < 0.0 || FPlatformTime::Seconds() - IrisPickerFailedAt > 15.0))
	{
		const FSoftObjectPath Path(TEXT("/Game/MetaWebHuman/Creator/Lookdev_UHM/Eye/Textures/T_iris_color_picker.T_iris_color_picker"));
		TWeakObjectPtr<AMwhSculptPlayerController> Weak(this);
		IrisPickerFailedAt = -1.0;
		IrisPickerLoad = ControllerStreamable().RequestAsyncLoad(Path, FStreamableDelegate::CreateLambda([Weak, Path]()
			{
				if (AMwhSculptPlayerController* Self = Weak.Get())
				{
					Self->IrisPicker = Cast<UTexture2D>(Path.ResolveObject());
					Self->IrisPickerFailedAt = Self->IrisPicker ? -1.0 : FPlatformTime::Seconds();
				}
			}));
	}
	else if (!IrisPicker && IrisPickerLoad.IsValid() && IrisPickerFailedAt >= 0.0)
	{
		IrisPickerLoad.Reset();   // (its load failed: the next one is asked for 15 s after it, as the other pictures)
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
		|| IsImporting() || IsExporting() || PresetBlend.IsSet() || !SkinMapsUnderWay.IsEmpty();
}

void AMwhSculptPlayerController::WearItem(int32 Slot, const FString& Name, bool bToggle, const FString& Step)
{
	AMwhLiveFace* Face = GetFace();
	if (!Face || RefuseEditWhileHolding())
	{
		return;
	}
	// what is worn is a history step: Undo puts the previous grooms and outfits back
	const bool bTakeOff = Name.IsEmpty() || (Slot == INDEX_NONE && bToggle && Face->GetWardrobe().FindOutfit(Name));
	FString StepLabel = Step;
	if (StepLabel.IsEmpty() && bTakeOff)
	{
		// (named after what goes: two items taken off within a moment are two steps, and steps of one name would be one)
		const FString Removed = Slot >= 0 && Slot < MwhWardrobe::NumGroomSlots ? FString(MwhWardrobe::SlotName(EMwhGroomSlot(Slot)))
			: Name.IsEmpty() ? FString(TEXT("Clothes")) : MwhWardrobe::OutfitLabel(Face->GetOutfitLibrary(), Name);
		StepLabel = TEXT("Take Off ") + Removed;
	}
	else if (StepLabel.IsEmpty())
	{
		StepLabel = FString::Printf(TEXT("Wear %s"), *Name);
	}
	BeginWardrobeEdit(StepLabel);
	if (Slot == INDEX_NONE)
	{
		// (the Outfits take several items, one per layer: a worn one clicked again is taken off, as the Creator's Toggle)
		Face->SetOutfit(Name, bToggle);
	}
	else if (Slot >= 0 && Slot < MwhWardrobe::NumGroomSlots)
	{
		Face->SetGroom(EMwhGroomSlot(Slot), Name);
	}
	UE_LOGF(LogMwhSculpt, Display, "MWH wear %ls %ls", Slot == INDEX_NONE ? TEXT("Outfit") : MwhWardrobe::SlotName(EMwhGroomSlot(Slot)),
		Name.IsEmpty() ? TEXT("none") : *Name);
}

void AMwhSculptPlayerController::TakeOffOutfit(const FString& Name, const FString& Step)
{
	AMwhLiveFace* Face = GetFace();
	if (!Face || !Face->GetWardrobe().FindOutfit(Name) || RefuseEditWhileHolding())
	{
		return;
	}
	BeginWardrobeEdit(Step.IsEmpty() ? TEXT("Take Off ") + MwhWardrobe::OutfitLabel(Face->GetOutfitLibrary(), Name) : Step);
	Face->TakeOffOutfit(Name);
	UE_LOGF(LogMwhSculpt, Display, "MWH take off Outfit %ls", *Name);
}

bool AMwhSculptPlayerController::WearPresetOutfit(const FString& Name)
{
	AMwhLiveFace* Face = GetFace();
	const UMwhOutfitLibrary* Library = Face ? Face->GetOutfitLibrary() : nullptr;
	const FMwhPresetOutfit* Outfit = Library ? Library->FindPresetOutfit(Name) : nullptr;
	if (!Outfit)
	{
		return false;
	}
	if (RefuseEditWhileHolding())
	{
		return true;
	}
	// (a tile clicked again takes its garments off, as any worn tile)
	const bool bTakeOff = MwhWardrobe::IsPresetOutfitWorn(Face->GetWardrobe(), Library, *Outfit);
	BeginWardrobeEdit(FString::Printf(TEXT("%s %s's Outfit"), bTakeOff ? TEXT("Take Off") : TEXT("Wear"), *Outfit->Name));
	Face->WearOutfitParts(Outfit->Parts, bTakeOff);
	UE_LOGF(LogMwhSculpt, Display, "MWH %ls preset outfit %ls (%d garments)", bTakeOff ? TEXT("take off") : TEXT("wear"), *Outfit->Name, Outfit->Parts.Num());
	return true;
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
	if (UMwhStageSubsystem* Stage = GetStage(); Stage && !RefuseEditWhileHolding())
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
