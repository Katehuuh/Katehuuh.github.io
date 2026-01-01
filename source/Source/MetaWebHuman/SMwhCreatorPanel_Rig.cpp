// The Creator panel's Rig & Animate tool (this port's own): the rig, the Creator's template animations, the webcam, the camera, the turntable

#include "Brushes/SlateColorBrush.h"
#include "HAL/IConsoleManager.h"
#include "MwhAnimTypes.h"
#include "MwhWebcam.h"
#include "SMwhCreatorPanelPrivate.h"
#include "Styling/SlateTypes.h"
#include "Widgets/Images/SImage.h"

#define LOCTEXT_NAMESPACE "MwhCreatorPanel"

TSharedRef<SWidget> SMwhCreatorPanel::PreviewStatusLine() const
{
	// a row of fixed height (two lines): the controls below never move when a line comes, goes or wraps (the rig's line is three on a narrow panel)
	return SNew(SBox).Padding(FMargin(2.f, 2.f, 2.f, 6.f)).HeightOverride(48.f)
		[
			SNew(STextBlock).Font(MwhUi::Font(9.f)).AutoWrapText(true)
			.ColorAndOpacity_Lambda([this]()
				{
					const AMwhLiveFace* Face = LiveFace();
					return FSlateColor(Face && Face->GetRigStatus() == AMwhLiveFace::ERigStatus::Failed ? FLinearColor(1.f, 0.4f, 0.3f) : MwhUi::Accent);
				})
			.Text_Lambda([this]()
				{
					const AMwhLiveFace* Face = LiveFace();
					if (!Face)
					{
						return FText::GetEmpty();
					}
					if (Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Loading)
					{
						return FText::Format(LOCTEXT("PreviewBody", "Loading the body (the first time only)... {0} s"),
							FText::AsNumber(FMath::FloorToInt32(Face->GetBodyLoadingSeconds())));
					}
					switch (Face->GetRigStatus())
					{
					case AMwhLiveFace::ERigStatus::Rigging:
						return FText::Format(LOCTEXT("Rigging", "Rigging the face for animation (the first time fetches the rig model, about 125 MB)... {0} s"),
							FText::AsNumber(FMath::FloorToInt32(Face->GetRigSeconds())));
					case AMwhLiveFace::ERigStatus::Failed:
						return FText::FromString(Face->GetRigStatusText());
					default:
						break;
					}
					if (Face->IsPreviewLoading())
					{
						return LOCTEXT("PreviewLoading", "Loading the animation...");
					}
					if (Face->IsRigStale() && !MwhWebcam::IsOn())   // (with the webcam on it is rigged again by itself, and the webcam's line says so)
					{
						return LOCTEXT("RigStale", "The face or the body changed since the rig: play an animation to rig it again.");
					}
					if (Controller->IsEnvironmentLoading())
					{
						return LOCTEXT("EnvLoading", "Loading the lighting...");
					}
					return FText::GetEmpty();
				})
		];
}

TSharedRef<SWidget> SMwhCreatorPanel::BuildPreview()
{
	TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);
	Box->AddSlot().AutoHeight()[Hint(LOCTEXT("PreviewHint",
		"The face is rigged here, on this machine, then the Creator's animations play on face and body. Editing the face or the body "
		"while a clip plays keeps it playing; its expressions and correctives come back once the face is rigged again, a moment after the edit."))];
	Box->AddSlot().AutoHeight()[PreviewStatusLine()];
	auto Face = [this]() { return LiveFace(); };

	// one play button
	Box->AddSlot().AutoHeight().Padding(2.f, 4.f)
		[
			SNew(SMwhButton).FontSize(11.f)
			.Text_Lambda([Face]()
				{
					const AMwhLiveFace* F = Face();
					return F && F->GetPreviewClip() != INDEX_NONE && !F->IsAnimationPaused() ? LOCTEXT("Pause", "Pause") : LOCTEXT("Play", "Play");
				})
			.OnClicked_Lambda([Face]()
				{
					AMwhLiveFace* F = Face();
					if (!F)
					{
						return;
					}
					if (F->GetPreviewClip() == INDEX_NONE)
					{
						F->PlayPickedClips();
					}
					else
					{
						F->SetAnimationPaused(!F->IsAnimationPaused());
					}
				})
		];

	// The webcam: the browser's equivalent of the Creator's Live Link controller (Animation Controller: Live Link), with its subject's state LED and
	// its Capture Neutral Head Pose. Epic's realtime solver runs in this page; the face follows the camera like a mirror, the body keeps its clip
	if (MwhWebcam::IsAvailable())
	{
		Box->AddSlot().AutoHeight()[Title(LOCTEXT("Webcam", "Webcam"))];
		// (the size is this build's own, measured by its publish)
		const int32 DownloadMb = MwhWebcam::DownloadMegabytes();
		Box->AddSlot().AutoHeight()[Hint(FText::Format(LOCTEXT("WebcamHint",
			"Your camera moves the face like a mirror (Epic's MetaHuman Animator solver, run in this browser), and the head, the body, the hands and the fingers: each part it sees, the rest stands at ease. Its pictures never leave the page: "
			"nothing is uploaded or stored. The start downloads {0}, kept in memory only unless you chose to keep downloaded data on this browser. Face the camera with light on your face: raised brows and sideways mouth movements come out weaker than yours; a tongue you stick out shows too."),
			DownloadMb > 0 ? FText::Format(LOCTEXT("WebcamSize", "{0} MB"), FText::AsNumber(DownloadMb)) : LOCTEXT("WebcamSizeUnknown", "its networks")))];
		Box->AddSlot().AutoHeight().Padding(2.f, 4.f)
			[
				SNew(SMwhButton).FontSize(11.f)
				.Text_Lambda([]() { return MwhWebcam::IsOn() ? LOCTEXT("WebcamStop", "Stop Webcam") : LOCTEXT("WebcamStart", "Start Webcam"); })
				.Selected_Lambda([]() { return MwhWebcam::IsOn(); })
				.Tip(LOCTEXT("WebcamTip", "Turns the camera on or off. The browser asks before the camera opens. Off, the face goes back to its animation."))
				.OnClicked_Lambda([Face]()
					{
						if (MwhWebcam::IsOn())
						{
							MwhWebcam::Stop();
							return;
						}
						// the rig first: the camera drives the face's rig controls, as a face clip does
						AMwhLiveFace* F = Face();
						if (F && !F->IsRigReady() && F->GetRigStatus() != AMwhLiveFace::ERigStatus::Rigging)
						{
							F->Rig();
						}
						MwhWebcam::Start();
					})
			];
		{
			TSharedRef<SHorizontalBox> Row = SNew(SHorizontalBox);
			Row->AddSlot().FillWidth(1.f).Padding(2.f)
				[
					SNew(SMwhButton).Text(LOCTEXT("WebcamNeutral", "Neutral Pose")).FontSize(9.f)
					.Enabled_Lambda([]() { const MwhWebcam::EState S = MwhWebcam::GetStatus().State; return S == MwhWebcam::EState::Live || S == MwhWebcam::EState::TooFar || S == MwhWebcam::EState::NoFace; })
					.Tip(LOCTEXT("WebcamNeutralTip", "Capture Neutral Pose: relax your face and look at the camera, and this face becomes the neutral one (Epic's Capture Neutral Head Pose)."))
					.OnClicked_Lambda([]() { MwhWebcam::CaptureNeutral(); })
				];
			Row->AddSlot().FillWidth(1.f).Padding(2.f)
				[
					SNew(SMwhButton).Text(LOCTEXT("WebcamMirror", "Mirror")).FontSize(9.f)
					.Selected_Lambda([]() { return MwhWebcam::GetMirror(); })
					.Tip(LOCTEXT("WebcamMirrorTip", "On: the face moves as your reflection does. Off: as another person seen face to face (Epic's Live Link)."))
					.OnClicked_Lambda([]() { MwhWebcam::SetMirror(!MwhWebcam::GetMirror()); })
				];
			Row->AddSlot().FillWidth(1.f).Padding(2.f)
				[
					SNew(SMwhButton).Text(LOCTEXT("WebcamPreview", "My Camera")).FontSize(9.f)
					.Selected_Lambda([]() { return MwhWebcam::GetPreview(); })
					.Tip(LOCTEXT("WebcamPreviewTip", "Shows a small picture of your camera at the left of the view, to frame yourself and light your face. Only you see it: it is drawn on this page and never stored or sent."))
					.OnClicked_Lambda([]() { MwhWebcam::SetPreview(!MwhWebcam::GetPreview()); })
				];
			Box->AddSlot().AutoHeight()[Row];
		}
		// Brow boost: 1 is Epic's solver output (parity); up to 2 scales the brow-raise controls, which the camera gives weaker than the face makes them.
		// Kept like the other webcam settings (those have no undo step either)
		Box->AddSlot().AutoHeight().Padding(FMargin(2.f, 2.f))
			[
				SNew(SMwhSlider).Label(LOCTEXT("WebcamBrowBoost", "Brow boost")).Min(1.f).Max(2.f).Decimals(2).DefaultValue(TOptional<float>(1.f))
				.Tip(LOCTEXT("WebcamBrowBoostTip", "Multiplies the brow-raise controls of the camera's face (1 = the solver's own output, as Epic's; up to 2). Raise it if your brows move less on the character than on you."))
				.Value_Lambda([]() { return MwhWebcam::GetBrowBoost(); })
				.OnChanged_Lambda([](float V) { MwhWebcam::SetBrowBoost(V); })
			];
		// a row of fixed height (two lines) with the subject's state LED (green OK, orange no face, yellow too far, red failed) and the numbers
		static const FSlateColorBrush LedBrush(FLinearColor::White);
		Box->AddSlot().AutoHeight()
			[
				SNew(SBox).Padding(FMargin(2.f, 2.f, 2.f, 6.f)).HeightOverride(48.f)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Top).Padding(0.f, 2.f, 6.f, 0.f)
					[
						SNew(SBox).WidthOverride(10.f).HeightOverride(10.f)
						[
							SNew(SImage).Image(&LedBrush)
							.ColorAndOpacity_Lambda([]()
								{
									switch (MwhWebcam::GetStatus().State)
									{
									case MwhWebcam::EState::Live: return FSlateColor(FLinearColor(0.1f, 0.85f, 0.2f));
									case MwhWebcam::EState::NoFace: return FSlateColor(FLinearColor(1.f, 0.55f, 0.05f));
									case MwhWebcam::EState::TooFar: return FSlateColor(MwhWebcam::IsBodyTracking() ? MwhUi::Accent : FLinearColor(1.f, 0.9f, 0.1f));
									case MwhWebcam::EState::Error: return FSlateColor(FLinearColor(1.f, 0.25f, 0.2f));
									case MwhWebcam::EState::Off: return FSlateColor(FLinearColor(0.3f, 0.3f, 0.3f));
									default: return FSlateColor(MwhUi::Accent);
									}
								})
						]
					]
					+ SHorizontalBox::Slot().FillWidth(1.f)
					[
						SNew(STextBlock).Font(MwhUi::Font(9.f)).AutoWrapText(true)
						.ColorAndOpacity_Lambda([]() { return FSlateColor(MwhWebcam::GetStatus().State == MwhWebcam::EState::Error ? FLinearColor(1.f, 0.4f, 0.3f) : MwhUi::Accent); })
						.Text_Lambda([Face]()
							{
								const MwhWebcam::FStatus S = MwhWebcam::GetStatus();
								if (S.State == MwhWebcam::EState::Off)
								{
									const FText Why = MwhWebcam::Describe(S);
									return Why.IsEmpty() ? LOCTEXT("WebcamOff", "Off. Start it, look at the camera and move your face.") : Why;
								}
								FText Line = MwhWebcam::Describe(S);
								const AMwhLiveFace* F = Face();
								const bool bSolving = S.State == MwhWebcam::EState::Live || S.State == MwhWebcam::EState::TooFar || S.State == MwhWebcam::EState::NoFace || S.State == MwhWebcam::EState::Calibrating;
								if (bSolving && F && !F->IsRigReady())
								{
									return F->GetRigStatus() == AMwhLiveFace::ERigStatus::Rigging
										? FText::Format(LOCTEXT("WebcamNeedsRig", "{0} The face is being rigged first (the rig model is fetched the first time)."), Line)
										: F->GetRigStatus() == AMwhLiveFace::ERigStatus::Failed ? FText::Format(LOCTEXT("WebcamNoRig", "{0} The face has no rig, so it cannot follow you."), Line)
										: FText::Format(LOCTEXT("WebcamStaleRig", "{0} The face or the body changed: it is rigged again in a moment."), Line);
								}
								if (S.State == MwhWebcam::EState::Live || S.State == MwhWebcam::EState::TooFar)
								{
									return S.State == MwhWebcam::EState::Live
										? FText::Format(LOCTEXT("WebcamNumbers", "{0}   {1} fps"), Line, FText::AsNumber(FMath::RoundToInt(S.Fps)))
										: Line;
								}
								return Line;
							})
					]
				]
			];
		// the body's own line: its state (loading, OK with its rate and the parts it follows, no body, failed)
		Box->AddSlot().AutoHeight().Padding(FMargin(18.f, 0.f, 2.f, 6.f))
			[
				SNew(STextBlock).Font(MwhUi::Font(9.f)).AutoWrapText(true)
				.Visibility_Lambda([]() { return MwhWebcam::IsOn() ? EVisibility::Visible : EVisibility::Collapsed; })
				.ColorAndOpacity_Lambda([]()
					{
						const MwhWebcam::EBodyState S = MwhWebcam::GetBodyStatus().State;
						return FSlateColor(S == MwhWebcam::EBodyState::Error ? FLinearColor(1.f, 0.4f, 0.3f) : S == MwhWebcam::EBodyState::NoBody ? FLinearColor(1.f, 0.65f, 0.2f) : MwhUi::Accent);
					})
				.Text_Lambda([]() { return MwhWebcam::DescribeBody(MwhWebcam::GetBodyStatus()); })
			];
		Box->AddSlot().AutoHeight()[Hint(LOCTEXT("WebcamCredits",
			"Credits: Epic's MetaHuman Animator realtime solver, trained from NVIDIA TAO Pretrained Classification Model Weights (CC BY 4.0); onnxruntime-web (MIT). "
			"Body and hands: Google's MediaPipe Pose Landmarker and Hand Landmarker (Apache License 2.0). Tongue: trained from Microsoft's TinyCLIP (MIT)."))];
	}

	// the clips, in the Creator's template table order, by group
	const AMwhLiveFace* Current = Face();
	const UMwhAnimLibrary* Library = Current ? Current->GetAnimLibrary() : nullptr;
	if (!Library)
	{
		Box->AddSlot().AutoHeight()[Hint(LOCTEXT("AnimsLoading", "The animations appear once they are loaded."))];
	}
	else
	{
		TArray<FString> Groups;
		for (const FMwhAnimClip& Clip : Library->Clips)
		{
			if (Clip.IsListed())
			{
				Groups.AddUnique(Clip.Group);
			}
		}
		for (const FString& Group : Groups)
		{
			Box->AddSlot().AutoHeight()[Title(FText::FromString(Group))];
			TSharedRef<SWrapBox> Wrap = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(3.0, 3.0));
			for (int32 Index = 0; Index < Library->Clips.Num(); ++Index)
			{
				if (Library->Clips[Index].Group != Group)
				{
					continue;
				}
				Wrap->AddSlot()
					[
						SNew(SMwhButton).Text(FText::FromString(Library->Clips[Index].Name)).FontSize(9.f)
						.Selected_Lambda([Face, Index]() { const AMwhLiveFace* F = Face(); return F && F->GetPickedClip() == Index; })
						.OnClicked_Lambda([Face, Index]() { if (AMwhLiveFace* F = Face()) { F->SetAnimationTime(-1.f); F->PlayPreviewClip(Index); } })
					];
			}
			Box->AddSlot().AutoHeight()[Wrap];
		}
		Box->AddSlot().AutoHeight().Padding(2.f, 4.f)
			[
				SNew(SMwhButton).Text(LOCTEXT("APose", "Stop (A pose)")).FontSize(9.f)
				.OnClicked_Lambda([Face]() { if (AMwhLiveFace* F = Face()) { F->StopPreview(); } })
			];
	}

	// camera
	// The Creator's Preview Scene Details picks the face clip and the body clip separately (Face Animation, Body Animation); each is a list of the
	// clips that have that part, and "None" for no part. They start folded (they repeat the rows above)
	if (Library)
	{
		if (!bAnimPickersInit)
		{
			bAnimPickersInit = true;
			for (const TCHAR* Name : { TEXT("Face Animation"), TEXT("Body Animation") })
			{
				Folded.Add(FoldId(EMwhPanel::Preview, Name));
			}
		}
		for (const bool bFacePart : { true, false })
		{
			Box->AddSlot().AutoHeight()[Title(bFacePart ? LOCTEXT("FaceAnimation", "Face Animation") : LOCTEXT("BodyAnimation", "Body Animation"))];
			TSharedRef<SWrapBox> Picker = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(3.0, 3.0));
			Picker->AddSlot()
				[
					SNew(SMwhButton).Text(LOCTEXT("PartNone", "None")).FontSize(9.f)
					.Selected_Lambda([Face, bFacePart]() { const AMwhLiveFace* F = Face(); return F && F->GetPickedClip() != INDEX_NONE && (bFacePart ? F->GetPickedFaceClip() : F->GetPickedBodyClip()) == INDEX_NONE; })
					.OnClicked_Lambda([Face, bFacePart]()
						{
							if (AMwhLiveFace* F = Face())
							{
								F->NotePreviewStopped();   // (for the case that no part is left; one that plays on takes it back)
								F->SetAnimationTime(-1.f);
								bFacePart ? F->PlayPreviewClips(INDEX_NONE, F->GetPickedBodyClip()) : F->PlayPreviewClips(F->GetPickedFaceClip(), INDEX_NONE);
							}
						})
				];
			for (int32 Index = 0; Index < Library->Clips.Num(); ++Index)
			{
				if (!Library->Clips[Index].IsListed() || (bFacePart ? Library->Clips[Index].Face.IsNull() : Library->Clips[Index].Body.IsNull()))
				{
					continue;
				}
				Picker->AddSlot()
					[
						SNew(SMwhButton).Text(FText::FromString(Library->Clips[Index].Name)).FontSize(9.f)
						.Selected_Lambda([Face, Index, bFacePart]() { const AMwhLiveFace* F = Face(); return F && (bFacePart ? F->GetPickedFaceClip() : F->GetPickedBodyClip()) == Index; })
						.OnClicked_Lambda([Face, Index, bFacePart]()
							{
								if (AMwhLiveFace* F = Face())
								{
									F->SetAnimationTime(-1.f);
									bFacePart ? F->PlayPreviewClips(Index, F->GetPickedBodyClip()) : F->PlayPreviewClips(F->GetPickedFaceClip(), Index);
								}
							})
					];
			}
			Box->AddSlot().AutoHeight()[Picker];
		}
	}
	Box->AddSlot().AutoHeight()[Title(LOCTEXT("Camera", "Camera"))];
	{
		const TArray<EMwhFraming> Framings = { EMwhFraming::Face, EMwhFraming::UpperBody, EMwhFraming::Body, EMwhFraming::Far };
		Box->AddSlot().AutoHeight()
			[
				ButtonRow({ LOCTEXT("FrameFace", "Face"), LOCTEXT("FrameUpper", "Torso"), LOCTEXT("FrameBody", "Body"), LOCTEXT("FrameFar", "Far") },
					[this, Framings](int32 Index) { if (Controller.IsValid()) { Controller->FrameView(Framings[Index]); } },
					[this, Framings](int32 Index) { return Controller.IsValid() && Controller->GetFraming() == Framings[Index]; })
			];
	}
	Box->AddSlot().AutoHeight()[Title(LOCTEXT("Turntable", "Turntable"))];
	{
		const TArray<float> Speeds = { 0.f, 15.f, 45.f };
		Box->AddSlot().AutoHeight()
			[
				ButtonRow({ LOCTEXT("TurnOff", "Off"), LOCTEXT("TurnSlow", "Slow"), LOCTEXT("TurnFast", "Fast") },
					[Face, Speeds](int32 Index) { if (AMwhLiveFace* F = Face()) { F->SetTurntable(Speeds[Index]); } },
					[Face, Speeds](int32 Index) { const AMwhLiveFace* F = Face(); return F && FMath::IsNearlyEqual(F->GetTurntable(), Speeds[Index]); })
			];
	}

	// lighting: the Creator's environments, its background colour and its light rig's rotation are the toolbar's Environment menu
	Box->AddSlot().AutoHeight()[Title(LOCTEXT("Lighting", "Lighting"))];
	Box->AddSlot().AutoHeight()[Hint(LOCTEXT("LightingInToolbar", "The lighting environments, the background color and the light rig's rotation are in the Environment menu of the toolbar over the picture. Hold L and drag in the picture to turn the lights."))];

	// the body's correctives (RigLogic on the body DNA): on as in the Creator; off to compare
	Box->AddSlot().AutoHeight()[Title(LOCTEXT("BodyCorrectives", "Body Correctives"))];
	Box->AddSlot().AutoHeight().Padding(2.f)
		[
			SNew(SMwhButton).FontSize(9.f)
			.Text_Lambda([]() { return AMwhLiveFace::AreCorrectivesOn() ? LOCTEXT("CorrOn", "Correctives: on") : LOCTEXT("CorrOff", "Correctives: off"); })
			.Selected_Lambda([]() { return AMwhLiveFace::AreCorrectivesOn(); })
			.OnClicked_Lambda([]()
				{
					if (IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(TEXT("mwh.Body.Correctives")))
					{
						Var->Set(!AMwhLiveFace::AreCorrectivesOn(), ECVF_SetByConsole);
					}
				})
		];
	return Box;
}

#undef LOCTEXT_NAMESPACE
