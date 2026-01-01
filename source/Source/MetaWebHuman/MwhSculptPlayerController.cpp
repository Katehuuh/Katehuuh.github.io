// The controller's frame: its start (the first view and the notices), the hold over a character being put together, the orbit camera
// with its framings, and the handles on screen. Its other concerns: MwhSculptInput.cpp (the mouse and the keys), MwhSculptCommands.cpp
// (the panel's model), MwhSculptHistory.cpp (undo and redo), MwhSculptScript.cpp (the mwh.* console commands and their scripts),
// MwhSculptUi.cpp (the viewport toolbar), MwhSculptTools.cpp (Head Transform's gizmo), MwhSculptIO.cpp (import, export, the link).
#include "MwhSculptPlayerController.h"
#include "MwhSculptInternal.h"

#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "ContentStreaming.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/PlatformProperties.h"
#include "HAL/PlatformTime.h"
#include "InputCoreTypes.h"
#include "MwhCreatorWidgets.h"
#include "MwhFaceAppearance.h"
#include "MwhLiveFace.h"
#include "MwhLocalPlayer.h"
#include "MwhPage.h"
#include "MwhPerf.h"
#include "MwhStage.h"
#include "MwhViewportBar.h"
#include "MwhWarmRead.h"
#include "MwhWebcam.h"
#include "MwhWebPrefetch.h"
#include "Rendering/SlateRenderer.h"
#include "RenderingThread.h"
#include "Styling/CoreStyle.h"
#include "UnrealClient.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"
#include <atomic>

DEFINE_LOG_CATEGORY(LogMwhSculpt);

namespace MwhSculpt
{
	TAutoConsoleVariable<float> CVarEditFov(TEXT("mwh.Camera.EditFov"), 18.0017f,
		TEXT("The editing panels' horizontal field of view (degrees): the Creator's viewport lens, 18.0017, in every view. The framings keep "
			"the same picture at another lens (their distances scale with it): 30 gives the framing scripts written before the UX round"),
		ECVF_Default);

	float EditFov()
	{
		return FMath::Clamp(CVarEditFov.GetValueOnGameThread(), MinLensFov, MaxLensFov);
	}

	bool IsWebPlatform()
	{
		return FCStringAnsi::Stricmp(FPlatformProperties::IniPlatformName(), "Wasm") == 0;
	}
}

namespace
{
	// The viewport's feel (UX round, Docs/UX_ROUND.md). Pixels are those of a 1080-line screen.
	/** Degrees of orbit per pixel of drag, both axes: the editor's mouse sensitivity (MouseSensitivty, 0.2) times the Creator's modifier
	 *  (MetaHumanCharacterEditorSettings MouseSensitivityModifier, 0.4), as the Creator's viewport applies a mouse delta. The picture
	 *  follows the pointer on both axes (a drag to the right turns the near side of the head to the right) */
	constexpr float OrbitDegreesPerPixel = 0.2f * 0.4f;
	/** A right-drag dollies by this share of the distance per pixel, right or down going closer (the editor's orbit zoom: dX - dY with
	 *  the mouse's y up, scaled by the Creator's modifier and by the distance / 1000, the Creator's distance-scaled camera speed) */
	constexpr float ZoomPerPixel = 0.4f / 1000.f;
	/** A middle-drag (or Shift+left) pans the look-at and the camera by this share of the distance per pixel, with the pointer (the
	 *  Creator's orbit pan: camera speed 1 x distance / 1000 x its mouse modifier 0.4) */
	constexpr float PanPerPixel = 0.4f / 1000.f;
	/** A framing's move (F, the view buttons, a bookmark, a region) glides with this time constant (s); the mouse's own moves (orbit,
	 *  pan, zoom, the wheel) go straight to the camera in the frame they arrive, as the Creator applies each mouse delta */
	constexpr float GlideFollowSeconds = 0.075f;
	/** The handles' dots: a body handle's, and a face handle's at most (smaller when the face is far: the Creator's manipulators are
	 *  meshes of a fixed size on the face) */
	constexpr float FaceHandleRadius = 6.5f;
	constexpr float FaceHandleRadiusMin = 3.5f;
	constexpr float BodyHandleRadiusMax = 9.f;
	/** A face handle's dot is this many cm of the face across (6.5 px at the face framing); a body handle's this many cm of the body
	 *  (about 6 px in the whole-body framing, 9 px at most closer in) */
	constexpr float FaceHandleCm = 0.21f;
	constexpr float BodyHandleCm = 1.25f;

	TAutoConsoleVariable<float> CVarRunFill(TEXT("mwh.Stage.RunFill"), 6.f,
		TEXT("While the Run clip plays (a clip the Creator does not have) a soft front fill of this many candelas, from the camera, casts no shadow: "
			"a breast or an arm over the trunk then throws a dark shadow, not a black one, as the Creator's lights alone make it. The Creator's "
			"own clips are left as its lights have them. 0: none"));

	TAutoConsoleVariable<int32> CVarFrameFront(TEXT("mwh.Turntable.FrameFront"), 1,
		TEXT("The turntable on: 1: a framing, and the camera that follows a new character's head, take the character as it stands facing the front, so it stays in the middle of its "
			"turn whenever it is changed. 0 (before cycle 8): as it is turned at that moment, which put the view up to 3 cm (Face) or 8 cm (Body) beside the axis"),
		ECVF_Default);

	TAutoConsoleVariable<int32> CVarInputTrace(TEXT("mwh.Input.Trace"), 0,
		TEXT("1: log each camera drag's first move with the page's clock (UE_RUN MWH_INPUT_TRACE: the game thread applies it, the render "
			"thread takes the frame, the frame is ready to present), to measure the input latency"),
		ECVF_Default);

	TAutoConsoleVariable<int32> CVarOverPole(TEXT("mwh.Camera.OverPole"), 1,
		TEXT("1 (the default): an orbit that passes straight over the head (or under the feet) goes on upside down, as the Creator's. 0: the camera keeps "
			"its horizon level, so the picture spins half a turn in the frame it passes the pole, as before cycle 8"),
		ECVF_Default);

	TAutoConsoleVariable<float> CVarFeetPitch(TEXT("mwh.Camera.FeetPitch"), 45.f,
		TEXT("The Camera menu's Feet (and the 6 key): how far above them the camera looks down on the feet, in degrees. 45 (the default) as the Creator's. 0: straight from "
			"the front at the floor, as before cycle 8"),
		ECVF_Default);

	TAutoConsoleVariable<int32> CVarWearView(TEXT("mwh.Camera.WearView"), 1,
		TEXT("The view when an item is picked in the Wardrobe. 1 (the default): it stays, and only when the place the item goes to is out of the picture it goes "
			"there, from the side the visitor looks from. 0: it never moves, as the Creator's. 2: to the front, on the face or the upper body, at the first item and at "
			"each change between hair and clothes, as before cycle 8"),
		ECVF_Default);

	TAutoConsoleVariable<int32> CVarFailureBesidePanel(TEXT("mwh.UI.FailureBesidePanel"), 1,
		TEXT("A failed download's message in a narrow window: 1: its text wraps earlier, so that Retry and Keep my character stay left of the panel; 0: it lay over the panel's tabs"));
	TAutoConsoleVariable<FString> CVarStartPreset(TEXT("mwh.Start.Preset"), TEXT("auto"),
		TEXT("The preset the page puts on the new character right after the first view, so a visitor is not left with a bald grey head (the legacy web Creator opened on a "
			"finished character; the editor's new character is the blank Topology head, which the page still opens with, and keeps when a script's URL is given): a preset's name; 'none': off; 'auto' (default): "
			"Ada on the page, none in the native game (whose scripts start from the blank character). A script's URL (?mwhrun=, for instance ?mwhrun=mwh.wait%200 for the blank character) takes the start over: nothing is applied"),
		ECVF_Default);
	TAutoConsoleVariable<int32> CVarStartEarly(TEXT("mwh.Start.Early"), 1,
		TEXT("1 (the default): the character the page starts with (mwh.Start.Preset) is the first picture: her skin, hair and meshes are loaded before the models, her vertices come "
			"from Content/MwhRig/early_<preset>.bin (mwh.earlydump), and the models load behind her. 0: the models first, a Topology head, then she takes its place, as before cycle 8. "
			"Read once, at the first frame; without that file the start is the one of 0"),
		ECVF_Default);

	TAutoConsoleVariable<FString> CVarTestEarlyPick(TEXT("mwh.Test.EarlyPick"), TEXT(""),
		TEXT("Checks: this preset is picked, as by a click on its tile, the moment the start's character stands before her models (mwh.Start.Early)"), ECVF_Default);

	TAutoConsoleVariable<int32> CVarStartShots(TEXT("mwh.Start.Shots"), 0,
		TEXT("Checks: 1 takes a picture as the early character is whole (start_early) and one as the start's hold ends (start_models): the same picture"));

	TAutoConsoleVariable<int32> CVarBodyBeforeFirstView(TEXT("mwh.Body.BeforeFirstView"), 1,
		TEXT("1 (the default): the first view is the whole character, as the Creator's: the body is fetched and built while the cover is up and "
			"the first view is declared once it is in (the face model already sits on the default body, mwh.Face.DefaultBody, so nothing on "
			"the face changes when it comes in). 0: the first view is the face model alone, with the body built behind it (mwh.Body.AfterFirstView)"),
		ECVF_Default);

	TAutoConsoleVariable<int32> CVarBodyAfterFirstView(TEXT("mwh.Body.AfterFirstView"), 1,
		TEXT("With mwh.Body.BeforeFirstView 0: 1 (the default): the body is built in the background once the first view is on screen (the "
			"Creator always has the body), and its arrival is shown in one frame (a quiet hold). 0: its data is only fetched ahead, and it is "
			"built when a view or a panel needs it (F or the Body button, the Blend and body panels)"),
		ECVF_Default);

	/** What the model calls a body region, in plain words (a landmark such as "spine_04", with its side in "_l" or "_r") */
	FString PlainRegionName(const FString& Region)
	{
		FString Base = Region;
		FString Side;
		if (Region.EndsWith(TEXT("_l")))
		{
			Base = Region.LeftChop(2);
			Side = TEXT(" (left)");
		}
		else if (Region.EndsWith(TEXT("_r")))
		{
			Base = Region.LeftChop(2);
			Side = TEXT(" (right)");
		}
		static const TMap<FString, FString> Names = {
			{ TEXT("spine_04"), TEXT("Chest and breasts") }, { TEXT("spine_03"), TEXT("Waist") }, { TEXT("pelvis"), TEXT("Hips") },
			{ TEXT("gluteus"), TEXT("Glutes") }, { TEXT("groin"), TEXT("Groin") }, { TEXT("back"), TEXT("Back") },
			{ TEXT("shoulders"), TEXT("Shoulders") }, { TEXT("neck_01"), TEXT("Neck") }, { TEXT("bicep"), TEXT("Upper arm") },
			{ TEXT("elbow"), TEXT("Elbow") }, { TEXT("forearm"), TEXT("Forearm") }, { TEXT("wrist"), TEXT("Wrist") },
			{ TEXT("hand"), TEXT("Hand") }, { TEXT("thigh"), TEXT("Thigh") }, { TEXT("knee"), TEXT("Knee") }, { TEXT("calf"), TEXT("Calf") },
			{ TEXT("foot"), TEXT("Foot") } };
		const FString* Plain = Names.Find(Base);
		return Plain ? *Plain + Side : FString();
	}
}

AMwhSculptPlayerController::AMwhSculptPlayerController()
{
	bAutoManageActiveCameraTarget = false;
	bShowMouseCursor = true;
	Bookmarks.SetNum(4);
}

UMwhStageSubsystem* AMwhSculptPlayerController::GetStage() const
{
	UWorld* World = GetWorld();
	return World ? World->GetSubsystem<UMwhStageSubsystem>() : nullptr;
}

AMwhLiveFace* AMwhSculptPlayerController::GetFace() const
{
	if (!CachedFace.IsValid())
	{
		TActorIterator<AMwhLiveFace> It(GetWorld());
		CachedFace = It ? *It : nullptr;
	}
	return CachedFace.Get();
}

int32 AMwhSculptPlayerController::GetActiveGizmo() const
{
	if (Mode == EMode::Handle || Mode == EMode::PendingHandle)
	{
		return PressGizmo;
	}
	if (ScriptStep.IsSet() && ScriptStep->bDragStarted && !ScriptStep->bReleased)
	{
		return ScriptStep->Handle;
	}
	const AMwhLiveFace* Face = GetFace();
	return Face && Face->IsDragging() ? Face->GetDragGizmo() : INDEX_NONE;
}

void AMwhSculptPlayerController::BeginPlay()
{
	Super::BeginPlay();
	if (!IsLocalController())
	{
		return;
	}
	FInputModeGameAndUI InputMode;
	InputMode.SetHideCursorDuringCapture(false);
	InputMode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
	SetInputMode(InputMode);

	FActorSpawnParameters Params;
	Params.ObjectFlags |= RF_Transient;
	OrbitCamera = GetWorld()->SpawnActor<ACameraActor>(FVector::ZeroVector, FRotator::ZeroRotator, Params);
	// the Creator's lens from the first frame (the face framing once the face is there)
	FieldOfView = MwhSculpt::EditFov();
	Distance = ViewDistance = AtEditLensDistance(115.f);
	OrbitCamera->GetCameraComponent()->SetFieldOfView(CanvasFov(FieldOfView));
	OrbitCamera->GetCameraComponent()->SetConstraintAspectRatio(false);
	// (and its near view plane: the camera menu's value was shown and not applied)
	SetNearPlane(NearPlane);
	UpdateCamera(0.f);
	SetViewTarget(OrbitCamera);

	PresetLibrary = LoadObject<UMwhPresetLibrary>(nullptr, TEXT("/Game/MetaWebHuman/Presets/DA_MwhPresetLibrary.DA_MwhPresetLibrary"));
	if (!PresetLibrary)
	{
		UE_LOGF(LogMwhSculpt, Warning, "MWH the preset library is not in this build");
	}

	if (GEngine && GEngine->GameViewport)
	{
		SAssignNew(PanelWidget, SMwhCreatorPanel).Controller(this);
		PanelRoot = SNew(SBox).HAlign(HAlign_Right).VAlign(VAlign_Fill).Padding(FMargin(0.f, 0.f, 0.f, 0.f))[PanelWidget.ToSharedRef()];
		GEngine->GameViewport->AddViewportWidgetContent(PanelRoot.ToSharedRef(), 10);
		// the Creator's viewport toolbar and its menus over the picture beside the panel (above the panel: a menu may open over it), and
		// the one tooltip layer over everything
		SAssignNew(ViewportBar, SMwhViewportBar).Controller(this);
		GEngine->GameViewport->AddViewportWidgetContent(ViewportBar.ToSharedRef(), 11);
		TooltipRoot = SNew(SMwhTooltipLayer);
		GEngine->GameViewport->AddViewportWidgetContent(TooltipRoot.ToSharedRef(), 30);
		BuildNotices();
	}
	// S0: the page's answers (a URL script, its renderer pick), and the Creator captures' scalability whatever the page or saved
	// settings would start at
	MwhPage::Init();
	MwhApplyStartScalability();
}

void AMwhSculptPlayerController::EndPlay(const EEndPlayReason::Type Reason)
{
	if (GEngine && GEngine->GameViewport)
	{
		if (PanelRoot.IsValid())
		{
			GEngine->GameViewport->RemoveViewportWidgetContent(PanelRoot.ToSharedRef());
		}
		if (NoticeRoot.IsValid())
		{
			GEngine->GameViewport->RemoveViewportWidgetContent(NoticeRoot.ToSharedRef());
		}
		if (ViewportBar.IsValid())
		{
			GEngine->GameViewport->RemoveViewportWidgetContent(ViewportBar.ToSharedRef());
		}
		if (TooltipRoot.IsValid())
		{
			GEngine->GameViewport->RemoveViewportWidgetContent(TooltipRoot.ToSharedRef());
		}
		if (HoldShotHandle.IsValid())
		{
			GEngine->GameViewport->OnScreenshotCaptured().Remove(HoldShotHandle);
		}
		if (GEngine->GameViewport->OnOverrideInputKey().IsBoundToObject(this))
		{
			GEngine->GameViewport->OnOverrideInputKey().Unbind();
		}
	}
	HoldShotHandle.Reset();
	PanelRoot.Reset();
	NoticeRoot.Reset();
	ViewportBar.Reset();
	TooltipRoot.Reset();
	PanelWidget.Reset();
	EndWebRecording();
	Super::EndPlay(Reason);
}

// -------------------------------------------------------------------------------------------------------------------
// S0: the notices (the simplified-renderer card, a failed download with its Retry), the start, the hold

void AMwhSculptPlayerController::BuildNotices()
{
	const FLinearColor NoticeInk(0.92f, 0.93f, 0.95f, 1.0f);
	const FLinearColor NoticeInkDim(0.72f, 0.74f, 0.78f, 1.0f);
	const FLinearColor NoticeAccent(1.0f, 0.62f, 0.18f, 1.0f);
	TWeakObjectPtr<AMwhSculptPlayerController> Weak(this);
	auto Self = [Weak]() { return Weak.Get(); };
	NoticeRoot = SNew(SOverlay).Visibility(EVisibility::SelfHitTestInvisible)
		// The page could not start the desktop renderer: say so before anything else, once; one action (continue)
		+ SOverlay::Slot().HAlign(HAlign_Center).VAlign(VAlign_Center).Padding(FMargin(0.f, 0.f, 420.f, 0.f))
		[
			SNew(SBorder)
			.Visibility_Lambda([Self]() { AMwhSculptPlayerController* C = Self(); return C && C->bTierNoticeShown && !C->bTierNoticeDismissed ? EVisibility::Visible : EVisibility::Collapsed; })
			.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
			.BorderBackgroundColor(FLinearColor(0.035f, 0.036f, 0.042f, 0.96f))
			.Padding(FMargin(30.f, 26.f))
			[
				SNew(SBox).WidthOverride(640.f)
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight()
					[
						SNew(STextBlock).Font(FCoreStyle::GetDefaultFontStyle("Bold", 20)).ColorAndOpacity(NoticeInk).AutoWrapText(true)
						.Text(FText::FromString(TEXT("Your GPU or browser can't run the full Creator")))
					]
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 14.f, 0.f, 0.f)
					[
						SNew(STextBlock).Font(FCoreStyle::GetDefaultFontStyle("Regular", 13)).ColorAndOpacity(NoticeInk).AutoWrapText(true)
						.Text(FText::FromString(TEXT("You can still use it with a simplified view: hair is drawn as cards, eyelash and peach fuzz "
							"grooms are left out, and lighting and shadows are simpler, so it will not look like the MetaHuman Creator. "
							"The full view needs Chrome or Edge on a desktop or laptop with a recent graphics card.")))
					]
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 10.f, 0.f, 0.f)
					[
						SNew(STextBlock).Font(FCoreStyle::GetDefaultFontStyle("Regular", 11)).ColorAndOpacity(NoticeInkDim).AutoWrapText(true)
						.Text_Lambda([]()
							{
								// the reason, and the chip the browser gave the page (a laptop with two chips may have given it the slower one)
								const FString Why = MwhPage::PickedWhy();
								const FString Adapter = MwhPage::AdapterName();
								FString Text = Why.IsEmpty() ? FString() : TEXT("Why: ") + Why + TEXT(".");
								if (!Adapter.IsEmpty())
								{
									Text += (Text.IsEmpty() ? TEXT("") : TEXT(" ")) + FString::Printf(TEXT("The browser gave this page the graphics chip \"%s\". On a laptop with two, "
										"set Chrome to use the high-performance one (Windows Settings, System, Display, Graphics), then reload."), *Adapter);
								}
								return FText::FromString(Text);
							})
					]
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 22.f, 0.f, 0.f).HAlign(HAlign_Left)
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot().AutoWidth()
						[
							SNew(SButton).ContentPadding(FMargin(18.f, 8.f))
							.OnClicked_Lambda([Self]() { if (AMwhSculptPlayerController* C = Self()) { C->bTierNoticeDismissed = true; MwhPage::Line(TEXT("UE_RUN MWH_TIER_NOTICE dismissed")); } return FReply::Handled(); })
							[
								SNew(STextBlock).Font(FCoreStyle::GetDefaultFontStyle("Bold", 13)).Text(FText::FromString(TEXT("Continue with the simplified view")))
							]
						]
						// (the second way out, smaller: the page's pick is a guess about the GPU; this asks the page for the full view, which may draw wrongly)
						+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(14.f, 0.f, 0.f, 0.f)
						[
							SNew(SButton).ContentPadding(FMargin(12.f, 5.f))
							.OnClicked_Lambda([Self]() { if (AMwhSculptPlayerController* C = Self()) { C->TryFullView(); } return FReply::Handled(); })
							[
								SNew(STextBlock).Font(FCoreStyle::GetDefaultFontStyle("Regular", 11)).Text(FText::FromString(TEXT("Try the full view anyway")))
							]
						]
					]
				]
			]
		]
		// The first view can never come: the host refuses a file the face model needs. One card, one action (Reload; the card says whether
		// what was downloaded is still there then: only in a visit that keeps its downloads)
		+ SOverlay::Slot().HAlign(HAlign_Center).VAlign(VAlign_Center).Padding(FMargin(0.f, 0.f, 420.f, 0.f))
		[
			SNew(SBorder)
			.Visibility_Lambda([Self]() { const AMwhSculptPlayerController* C = Self(); return C && !C->GetStartFailureText().IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed; })
			.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
			.BorderBackgroundColor(FLinearColor(0.035f, 0.036f, 0.042f, 0.96f))
			.Padding(FMargin(30.f, 26.f))
			[
				SNew(SBox).WidthOverride(560.f)
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight()
					[
						SNew(STextBlock).Font(FCoreStyle::GetDefaultFontStyle("Bold", 20)).ColorAndOpacity(NoticeInk).AutoWrapText(true)
						.Text(FText::FromString(TEXT("The Creator could not finish starting")))
					]
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 14.f, 0.f, 0.f)
					[
						SNew(STextBlock).Font(FCoreStyle::GetDefaultFontStyle("Regular", 13)).ColorAndOpacity(NoticeInk).AutoWrapText(true)
						.Text_Lambda([Self]() { const AMwhSculptPlayerController* C = Self(); return FText::FromString(C ? C->GetStartFailureText() : FString()); })
					]
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 8.f, 0.f, 0.f)
					[
						SNew(STextBlock).Font(FCoreStyle::GetDefaultFontStyle("Regular", 11)).ColorAndOpacity(NoticeInkDim).AutoWrapText(true)
						.Text_Lambda([]()
							{
								const int32 Kept = MwhPage::KeepsDownloads();
								return FText::FromString(FString(TEXT("The site did not hand the file over. Check the connection and reload")) + (Kept == 1 ? TEXT(": what has already downloaded is kept.")
									: Kept == 0 ? TEXT(". This visit keeps nothing on your computer, so the download starts again.") : TEXT(".")));
							})
					]
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 22.f, 0.f, 0.f).HAlign(HAlign_Left)
					[
						SNew(SButton).ContentPadding(FMargin(18.f, 8.f))
						.OnClicked_Lambda([]() { MwhPage::Reload(); return FReply::Handled(); })
						[
							SNew(STextBlock).Font(FCoreStyle::GetDefaultFontStyle("Bold", 13)).Text(FText::FromString(TEXT("Reload")))
						]
					]
				]
			]
		]
		// A failed download: where the loading sign shows, with one action (Retry). A connection that is gone: the same row, and nothing to press but the way back
		+ SOverlay::Slot().HAlign(HAlign_Left).VAlign(VAlign_Top)
		.Padding(TAttribute<FMargin>::CreateLambda([Self]() { const AMwhSculptPlayerController* C = Self(); const float S = C ? C->GetUiScale() : 1.f; return FMargin(28.f * S, 94.f * S, 0.f, 0.f); }))
		[
			SNew(SBorder)
			.Visibility_Lambda([Self]() { const AMwhSculptPlayerController* C = Self(); return C && C->bHudShown && (!C->GetFailureText().IsEmpty() || !C->GetConnectionText().IsEmpty()) ? EVisibility::Visible : EVisibility::Collapsed; })
			.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
			.BorderBackgroundColor(FLinearColor(0.10f, 0.03f, 0.02f, 0.82f))
			.Padding(FMargin(10.f, 6.f))
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).MaxWidth(TAttribute<float>::CreateLambda([Self]()
					{
						const AMwhSculptPlayerController* C = Self();
						int32 Width = 0, Height = 0;
						if (C)
						{
							C->GetViewportSize(Width, Height);
						}
						if (Width <= 0 || Height <= 0 || CVarFailureBesidePanel.GetValueOnGameThread() == 0)
						{
							return 760.f;
						}
						// (what is left of the panel, less the message's own margins and its two buttons in their row: 278 units)
						const float S = C->GetUiScale();
						return FMath::Clamp(float(Width) - (MwhUi::PanelWidth() + 28.f + 16.f) * S - 278.f, 160.f, 760.f);
					}))
				[
					SNew(STextBlock).Font(FCoreStyle::GetDefaultFontStyle("Regular", 12)).ColorAndOpacity(NoticeAccent).AutoWrapText(true)
					.Text_Lambda([Self]()
						{
							const AMwhSculptPlayerController* C = Self();
							const FString Failure = C ? C->GetFailureText() : FString();
							return FText::FromString(C && Failure.IsEmpty() ? C->GetConnectionText() : Failure);
						})
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(12.f, 0.f, 0.f, 0.f)
				[
					SNew(SButton).ContentPadding(FMargin(14.f, 4.f))
					.Visibility_Lambda([Self]() { const AMwhSculptPlayerController* C = Self(); return C && !C->GetFailureText().IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed; })
					.OnClicked_Lambda([Self]() { if (AMwhSculptPlayerController* C = Self()) { C->RetryFailure(); } return FReply::Handled(); })
					[
						SNew(STextBlock).Font(FCoreStyle::GetDefaultFontStyle("Bold", 12)).Text(FText::FromString(TEXT("Retry")))
					]
				]
				// (a preset that did not come, or not whole: the character before it is one click away)
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(6.f, 0.f, 0.f, 0.f)
				[
					SNew(SButton).ContentPadding(FMargin(14.f, 4.f))
					.Visibility_Lambda([Self]()
						{
							const AMwhSculptPlayerController* C = Self();
							return C && (C->CanLeaveHeldPreset() || (C->CanLeaveFixedBody() && C->GetFailureText().IsEmpty())) ? EVisibility::Visible : EVisibility::Collapsed;
						})
					.OnClicked_Lambda([Self]() { if (AMwhSculptPlayerController* C = Self()) { C->Undo(); } return FReply::Handled(); })
					[
						SNew(STextBlock).Font(FCoreStyle::GetDefaultFontStyle("Bold", 12)).Text(FText::FromString(TEXT("Keep my character")))
					]
				]
			]
		];
	GEngine->GameViewport->AddViewportWidgetContent(NoticeRoot.ToSharedRef(), 20);
}

bool AMwhSculptPlayerController::IsSimplifiedView() const
{
	return MwhSculpt::IsWebPlatform() && !MwhPage::IsFullRenderer();
}

FString AMwhSculptPlayerController::GetFailureText() const
{
	if (FailedPreset != INDEX_NONE)
	{
		const FString Name = PresetLibrary && PresetLibrary->Names.IsValidIndex(FailedPreset) ? PresetLibrary->Names[FailedPreset] : FString(TEXT("the preset"));
		return FString::Printf(TEXT("%s could not be loaded: the download did not finish. Check your connection, then press Retry."), *Name);
	}
	const AMwhLiveFace* Face = GetFace();
	if (!Face)
	{
		return FString();
	}
	const FString Wardrobe = Face->GetWardrobeError();
	if (!Wardrobe.IsEmpty())
	{
		return Wardrobe;
	}
	if (Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Failed)
	{
		// (the model's own reason is in the log: UE_RUN MWH_BODY_FAILED)
		return TEXT("The body could not be loaded: the download did not finish. Check your connection, then press Retry.");
	}
	if (Face->GetAppearance() && Face->GetAppearance()->GetFailedTextureIndex() != INDEX_NONE)
	{
		return TEXT("The face texture could not be loaded: the download did not finish. Check your connection, then press Retry.");
	}
	if (bHoldBodyFailed)
	{
		// (a fixed body's file, the first time it is asked for: the character would stand on the body before)
		return TEXT("The character's body could not be loaded: the download did not finish. Check your connection, then press Retry.");
	}
	if (bHoldStuck)
	{
		return FString::Printf(TEXT("Loading %s stopped: nothing has arrived for two minutes. Check your connection, then press Retry."), *HoldLabel);
	}
	return FString();
}

FString AMwhSculptPlayerController::GetConnectionText() const
{
	const AMwhLiveFace* Face = GetFace();
	if (!Face || !MwhWebPrefetch::IsLineDown() || !GetFailureText().IsEmpty())
	{
		return FString();
	}
	// (only while the visitor waits for something: what is fetched ahead of him waits unsaid)
	const bool bWaits = Face->IsEarly() || IsFetching() || IsFixedBodyComing() || Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Loading
		|| Face->IsWardrobeLoading() || Face->GetRigStatus() == AMwhLiveFace::ERigStatus::Rigging || (Panel == EMwhPanel::Preview && Face->IsPreviewLoading());
	return bWaits ? FString(TEXT("The connection is gone. Loading goes on by itself once it is back.")) : FString();
}

void AMwhSculptPlayerController::RetryFailure()
{
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_RETRY %s"), *GetFailureText()));
	AMwhLiveFace* Face = GetFace();
	// A preset being put together (the hold): the whole preset again. The groom, outfit or body that failed is one of its pieces,
	// and a failed piece goes back to what was worn before; retried alone, the hold would end on a mix of two characters. (HoldPreset, not the
	// preset picked last: an undo and an import are held too, and the last pick is not their character). Not once the visitor picked something else to
	// wear beside the failure: that would be lost, so only the failed pieces are asked for again
	// (nor the start's character on her way into the models, unless that came to a standstill: ApplyPreset would queue her as a pick of the visitor's, in her own
	// clothes and with an Undo step)
	const bool bAsAsked = IsHolding() && (!bHoldLive || bHoldStuck) && IsHoldUntouched();
	const int32 Preset = FailedPreset != INDEX_NONE ? FailedPreset : bAsAsked ? HoldPreset : INDEX_NONE;
	if (Preset != INDEX_NONE)
	{
		FailedPreset = INDEX_NONE;
		if (Face)
		{
			Face->ClearWardrobeFailure();
			Face->RetryBody();   // (only if it failed)
		}
		ApplyPreset(Preset);
		return;
	}
	if (!Face)
	{
		return;
	}
	if (bAsAsked && (HoldEntry.IsValid() || HoldWardrobe.IsSet()))
	{
		// the character an undo, a redo or a failed import brings back: its entry again, whole; an import: all it wears again (its shapes are in, but for
		// a fixed body whose file did not come)
		Face->ClearWardrobeFailure();
		Face->RetryBody();   // (only if it failed)
		if (HoldEntry.IsValid())
		{
			const TSharedRef<const FHistoryEntry> Entry = HoldEntry.ToSharedRef();
			HoldAndRestore(Entry, /*bFaceShape*/ true, /*bBodyShape*/ true);
			return;
		}
		const FMwhWardrobeSettings Worn = HoldWardrobe.GetValue();
		const FString Label = HoldLabel;
		const TArray<uint8> OwnBody = HoldBodyState;
		const bool bBodyAgain = bHoldBodyFailed && !OwnBody.IsEmpty();
		BeginHold(Label, [this, Worn, OwnBody, bBodyAgain]()
			{
				if (AMwhLiveFace* Held = GetFace())
				{
					Held->SetWardrobe(Worn);
					if (bBodyAgain)
					{
						Held->LoadBodyState(OwnBody);
					}
				}
			});
		HoldWardrobe = Worn;
		HoldBodyState = OwnBody;
		return;
	}
	if (bHoldStuck)
	{
		// (nothing of the hold's own to ask for again, as while an import is still fitting: the wait starts anew)
		bHoldStuck = false;
		HoldProgressAt = -1.0;
	}
	if (Face->CanRetryWardrobe())
	{
		// (saved, kept or linked in the meantime, the character was without the piece that comes on now)
		++CharacterEdits;
		if (!LibraryStates.Contains(CharacterState))
		{
			CharacterState = CharacterEdits;
		}
		Face->RetryWardrobe();
	}
	else if (Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Failed)
	{
		Face->RetryBody();
	}
	else if (Face->GetAppearance())
	{
		Face->GetAppearance()->RetrySkinSet();   // (only if it failed)
	}
}

void AMwhSculptPlayerController::TickStartup()
{
	// the page's URL script (a test run of a page whose configuration has no console: ?mwhrun=...)
	TArray<FString> UrlScript;
	if (MwhPage::TakeUrlScript(UrlScript))
	{
		bUrlScriptStart = true;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_URL_SCRIPT steps=%d"), UrlScript.Num()));
		for (const FString& Line : UrlScript)
		{
			QueueScriptLine(Line);
		}
	}
	TickEarlyStart();
	// the web's mobile renderer: the notice, once (the page's reason arrives a few frames later and fills it in)
	if (!bTierNoticeShown && IsSimplifiedView())
	{
		bTierNoticeShown = true;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_TIER_NOTICE tier=%s"), *MwhPage::PickedTier()));
	}
	// the first complete view: the face model ready, nothing loading. The page's data worker ends its start-up record here,
	// and the body (which every preset and outfit needs, 100 MB) is fetched in the background from now on
	AMwhLiveFace* Face = GetFace();
	const double Now = FPlatformTime::Seconds();
	// the whole character is the first view (the Creator's always is): the body is started as the face model is ready, and the view is
	// declared once it is in (IsBusy holds it while the body loads and while its arrival waits)
	const bool bBodyFirst = CVarBodyBeforeFirstView.GetValueOnGameThread() != 0;
	// the new character's preview material (Topology, as the Creator opens one), before its first view
	if (!bStartMaterialShown && Face && Face->GetStatus() == AMwhLiveFace::EStatus::Ready && !Face->IsEarlyWanted())
	{
		bStartMaterialShown = true;
		SetPreviewMaterial(PreviewMaterial);
	}
	if (bBodyFirst && !bFirstViewDone && Face && Face->GetStatus() == AMwhLiveFace::EStatus::Ready)
	{
		Face->LoadBody();
	}
	if (!bFirstViewDone && Face && Face->GetStatus() == AMwhLiveFace::EStatus::Ready && !Face->IsBusy() && !IsFetching() && Face->IsFaceOnScreen()
		&& (!bBodyFirst || Face->GetBodyStatus() != AMwhLiveFace::EBodyStatus::None))
	{
		bFirstViewDone = true;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_VIEW_READY app_seconds=%.1f tier=%s"), Now - GStartTime,
			MwhPage::IsFullRenderer() ? TEXT("desktop") : TEXT("mobile")));
		// (the page's cover waits for this with <meta name="ue-ready" content="game">: its bar runs to the first view, not to the engine's
		// ready marker, which comes some seconds before the face model is up)
		if (!bGameReadySaid)
		{
			bGameReadySaid = true;
			MwhPage::Line(TEXT("UE_RUN GAME_READY"));
		}
		MwhPage::MarkStartupDone();
		MwhWarmRead::StartShaders();
		// the body: built in the background from now on, so a body view is never empty (the Creator always has it); or only fetched ahead
		if (bBodyFirst)
		{
			// (already in, or failed: its failure sign shows)
		}
		else if (CVarBodyAfterFirstView.GetValueOnGameThread() != 0)
		{
			Face->LoadBody();
		}
		else
		{
			Face->WarmBody();
		}
	}
	// the panel is covered until the first view (IsViewReady); if that view never comes although the face model is ready (a face that
	// does not draw, a fetch that never ends), the cover must not keep the visitor out for good: it lifts 30 s after the face model
	if (!bFirstViewDone && !bStartValve && Face && Face->GetStatus() == AMwhLiveFace::EStatus::Ready)
	{
		if (FaceReadySince < 0.0)
		{
			FaceReadySince = Now;
		}
		else if (Now - FaceReadySince > 30.0)
		{
			bStartValve = true;
			MwhPage::Line(TEXT("UE_RUN MWH_VIEW_VALVE the panel is open although the first view was not declared"));
		}
	}
	if (!bStartFailureLogged)
	{
		const FString Failure = GetStartFailureText();
		if (!Failure.IsEmpty())
		{
			bStartFailureLogged = true;
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_START_FAILURE_SHOWN %s (%s)"), *Failure, *MwhPage::StartFileProblem()));
			// (the card is drawn in the game's canvas, under the page's cover)
			MwhPage::LiftCoverForFailure();
		}
	}
	// the skin's 4k set (the content round): after the first view only, never while a preset is on its way (its pieces have the link), and
	// swapped in whole when its textures are there
	if (bFirstViewDone && Face && Face->GetAppearance())
	{
		Face->GetAppearance()->Drive4k(!IsHolding() && !IsFetching() && !Face->IsBusy() && QueuedPreset == INDEX_NONE, IsCameraNearFace(),
			/*bGiveWay*/ IsHolding() && !IsHoldQuiet());
	}
	// the bases a character link is made against (the start character's states before any preset goes on) and a link being opened
	TickShareLink();
	// a preset asked for before the view was ready: now, as the first thing the view shows (over a start's character shown early: once she is in the models,
	// IsViewReady, so that its Undo step is her, whole, and she stays when its download fails)
	// (or while one of My Characters was being put on: as soon as that one is)
	if (IsViewReady() && QueuedPreset != INDEX_NONE && !IsImporting() && !IsExporting())
	{
		const int32 Index = QueuedPreset;
		QueuedPreset = INDEX_NONE;
		ApplyPreset(Index);
	}
	// a character link the page was opened with (#c=...): its character instead of the start preset, imported as its file would be once decoded;
	// one pasted into the open page's address bar later: the same, once whatever is under way is done
	const bool bLinkMayOpen = !bShareCodeTaken || (Face && !Face->IsBusy() && !IsHolding() && !IsImporting() && !IsExporting() && OpeningShareCode.IsEmpty() && PendingShareImport.IsEmpty());
	if (IsViewReady() && bLinkMayOpen && !StartFaceState.IsEmpty())
	{
		bShareCodeTaken = true;
		FString Code, Problem;
		if (MwhPage::TakeShareCode(Code, Problem))
		{
			bStartPresetHandled = true;
			OpenShareLink(Code);
		}
		else if (!Problem.IsEmpty())
		{
			// (a link too long for an address, or cut or changed on its way: said, and the app opens as it would without it)
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SHARE open ok=0 why=%s"), *Problem));
			ShowToast(Problem == TEXT("long") ? TEXT("This character link is too long to open: ask for the character file (.mwh) instead and import it.")
				: TEXT("This character link cannot be opened: it is cut short or changed. Ask for the link again, or for the character file (.mwh)."), 10.0);
		}
	}
	// the visitor's character on arrival (mwh.Start.Preset): once, after the first view, so the first view and the cold visit's clock are as before; the character on screen
	// stays (the hold) until the preset is complete. One who is on screen already goes into the models before anything else (her pieces are here: under a second);
	// a pick, files and a link wait for that
	const bool bArriving = IsStartArriving();
	if (!bStartPresetHandled && (bArriving ? !StartFaceState.IsEmpty() && !IsHolding() : IsViewReady() && bShareCodeTaken) && PresetLibrary && !PresetLibrary->Presets.IsEmpty())
	{
		bStartPresetHandled = true;
		const int32 Index = bArriving ? EarlyPreset : FindStartPreset();
		// (nor over files dropped before it: ApplyPreset would refuse it, and the visitor's own later pick of it would pass for the start's, without its clothes)
		if (Index != INDEX_NONE && (bArriving || QueuedPreset == INDEX_NONE) && AppliedPreset == INDEX_NONE && !IsHolding() && !IsImporting())
		{
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_START_PRESET %s"), *PresetLibrary->Names[Index]));
			// (the start's character wears the Sports Set alone, the default look: its own outfit would also add its download to the arrival)
			StartPresetIndex = Index;
			ApplyPreset(Index);
			// (the character the Creator opens with is where the history starts, as the Creator's own: no step back to the blank one)
			UndoStack.Reset();
			RedoStack.Reset();
			HoldStep = 0;   // (nothing was done since this hold began: IsHoldUntouched)
		}
	}
	// (the net under it: she is on screen and nothing puts her into the models)
	if (IsFirstViewDone() && bStartPresetHandled && Face && Face->IsEarly() && !IsHolding() && !IsImporting() && !Face->IsBusy())
	{
		Face->EndEarly(TEXT("the start put nothing on"));
	}
}

bool AMwhSculptPlayerController::IsStartArriving() const
{
	const AMwhLiveFace* Face = GetFace();
	// (a hold that came to a standstill opens, as every hold does then)
	return IsFirstViewDone() && (bHoldLive || (Face && Face->IsEarly())) && !bHoldStuck;
}

int32 AMwhSculptPlayerController::FindStartPreset() const
{
	FString Wanted = CVarStartPreset.GetValueOnGameThread();
#if PLATFORM_WASM
	const FString AutoPreset = TEXT("Ada");
#else
	const FString AutoPreset = TEXT("none");
#endif
	Wanted = Wanted.Equals(TEXT("auto"), ESearchCase::IgnoreCase) ? AutoPreset : Wanted;
	// (the mobile tier keeps the blank character: its memory is for what the visitor asks for)
	return Wanted.IsEmpty() || Wanted.Equals(TEXT("none"), ESearchCase::IgnoreCase) || bUrlScriptStart || IsSimplifiedView() ? INDEX_NONE : FindPreset(Wanted);
}

void AMwhSculptPlayerController::TickEarlyStart()
{
	AMwhLiveFace* Face = GetFace();
	if (!Face)
	{
		return;
	}
	if (!bEarlyDecided)
	{
		// (from here on the face model starts when this function says so, however long the preset takes to come over a slow link)
		Face->LeaveModelStart();
		// (the page's script or link decides the start: its answer is there in the first frames)
		if (!MwhPage::IsAnswered() && ++EarlyWaitTicks < 60)
		{
			return;
		}
		bEarlyDecided = true;
		const int32 Index = CVarStartEarly.GetValueOnGameThread() != 0 && CVarBodyBeforeFirstView.GetValueOnGameThread() != 0 && PresetLibrary && !MwhPage::HasShareCode()
			&& Face->GetStatus() == AMwhLiveFace::EStatus::Loading ? FindStartPreset() : INDEX_NONE;
		if (Index == INDEX_NONE)
		{
			Face->StartFaceModel();
			return;
		}
		EarlyPreset = Index;
		WithPreset(Index, [this, Index](UMwhFacePreset* Preset)
			{
				AMwhLiveFace* Start = GetFace();
				if (!Start || Start->IsFaceModelStarted())
				{
					return;
				}
				// (the blank character as it is now is what New Character and the links start from)
				TakeStartDocument();
				ShowSkinMaterial();
				if (UMwhStageSubsystem* Stage = GetStage(); Stage && Preset->bHasLightRotation)
				{
					Stage->SetLightRotation(Preset->LightRotation);
				}
				if (!IsOwnName())
				{
					CharacterName = PresetLibrary->Names[Index];
				}
				Start->BeginEarly(*Preset, AMwhLiveFace::EarlyFile(PresetLibrary->Names[Index]));
			});
		return;
	}
	if (EarlyPreset == INDEX_NONE || IsFirstViewDone())
	{
		return;
	}
	if (!Face->IsEarlyWanted() && (!PresetLoads.Contains(EarlyPreset) || !MwhPage::StartFileProblem().IsEmpty()))
	{
		// (her file or her preset did not come, or the host refuses files of the start: the blank character first, as ever)
		EarlyPreset = INDEX_NONE;
		bEarlyReady = false;
		if (bStartDocumentTaken)
		{
			CharacterName = StartDocument.Name;
			if (UMwhStageSubsystem* Stage = GetStage())
			{
				Stage->SetLightRotation(StartDocument.LightRotation);
			}
			PreviewMaterial = EPreviewMaterial::Topology;
			bStartMaterialShown = false;
		}
		Face->StartFaceModel();
		return;
	}
	if (bEarlyReady || !Face->IsEarlyWhole() || IsFetching() || !Face->IsFaceOnScreen())
	{
		EarlyWholeSince = bEarlyReady ? EarlyWholeSince : -1.0;
		return;
	}
	// her textures streamed in (at most 3 s more), as a hold ends
	const double Now = FPlatformTime::Seconds();
	EarlyWholeSince = EarlyWholeSince < 0.0 ? Now : EarlyWholeSince;
	const bool bStreamed = IStreamingManager::Get().GetNumWantingResources() == 0;
	if (Now - EarlyWholeSince >= (bStreamed ? 0.2 : 3.0))
	{
		bEarlyReady = true;
		bGameReadySaid = true;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_EARLY_READY %s app_seconds=%.1f"), *PresetLibrary->Names[EarlyPreset], Now - GStartTime));
		// (the page's cover lifts on this one; the worker's start-up record notes what was read for it)
		MwhPage::Line(TEXT("UE_RUN GAME_READY"));
		MwhPage::MarkPictureDone();
		if (const FString Pick = CVarTestEarlyPick.GetValueOnGameThread(); !Pick.IsEmpty() && FindPreset(Pick) != INDEX_NONE)
		{
			ApplyPreset(FindPreset(Pick));
		}
		if (CVarStartShots.GetValueOnGameThread() != 0)
		{
			TakeShot(TEXT("start_early"));
		}
	}
}

FString AMwhSculptPlayerController::GetStartFailureText() const
{
	if (IsViewReady())
	{
		return FString();
	}
	const FString Problem = MwhPage::StartFileProblem();
	if (Problem.IsEmpty())
	{
		return FString();
	}
	// (the data worker reports a read it gave up on after its own retries; the engine reads it again by itself and a host that comes
	// back lets the start go on: the card waits 15 s, and goes away if the first view comes after all)
	const double Now = FPlatformTime::Seconds();
	if (StartProblemSince < 0.0)
	{
		StartProblemSince = Now;
	}
	// (the file's name stays in the log: UE_RUN MWH_START_FAILURE_SHOWN)
	return Now - StartProblemSince < 15.0 ? FString() : FString(TEXT("The Creator could not finish starting: a file it needs would not download."));
}

void AMwhSculptPlayerController::TryFullView() const
{
	MwhPage::Reload(/*bFullView*/ true);
}

double AMwhSculptPlayerController::GetHoldSeconds() const
{
	return HoldSince >= 0.0 ? FPlatformTime::Seconds() - HoldSince : 0.0;
}

FString AMwhSculptPlayerController::GetHoldBytesText() const
{
	return MwhWebPrefetch::BytesText(HoldFinishedBytes + HoldLastLoaded, HoldFinishedBytes + HoldLastTotal);
}

float AMwhSculptPlayerController::GetHoldFraction() const
{
	const int64 Total = HoldFinishedBytes + HoldLastTotal;
	return IsHolding() && Total > 0 ? FMath::Clamp(float(double(HoldFinishedBytes + HoldLastLoaded) / double(Total)), 0.f, 1.f) : -1.f;
}

double AMwhSculptPlayerController::GetHoldIdleSeconds() const
{
	return HoldSince >= 0.0 && HoldProgressAt >= 0.0 ? FPlatformTime::Seconds() - HoldProgressAt : 0.0;
}

bool AMwhSculptPlayerController::IsCharacterSettled() const
{
	const AMwhLiveFace* Face = GetFace();
	return Face && Face->GetStatus() == AMwhLiveFace::EStatus::Ready && !Face->IsBusy() && !IsSkinLoading() && PresetLoads.IsEmpty() && !ImportJob.IsValid()
		&& !Face->IsWardrobeLoading() && !Face->IsOutfitFitting() && Face->GetBodyStatus() != AMwhLiveFace::EBodyStatus::Loading;
}

void AMwhSculptPlayerController::BeginHold(const FString& Label, TFunction<void()> Then, bool bQuiet, bool bLive)
{
	const double Now = FPlatformTime::Seconds();
	AMwhLiveFace* Face = GetFace();
	HoldLabel = Label;
	// (ApplyPreset names its preset after this, HoldAndRestore its history entry; any other hold puts neither together)
	HoldPreset = INDEX_NONE;
	HoldEntry.Reset();
	HoldWardrobe.Reset();
	HoldBodyState.Reset();
	HoldStep = UndoStack.IsEmpty() ? 0 : UndoStack.Last().Id;
	bHoldEdited = false;
	bHoldBodyFailed = false;
	bHoldQuiet = bQuiet && HoldSince < 0.0;
	bHoldLive = bLive && HoldSince < 0.0;
	HoldSettledSince = -1.0;
	HoldProgressAt = -1.0;
	bHoldStuck = false;
	// (a failure from before is not this character's: its message would stand where the loading sign is, take edits under the hold, and the hold would not end)
	FailedPreset = INDEX_NONE;
	if (Face && !bHoldQuiet)
	{
		Face->ClearWardrobeFailure();
		LetGoBodyReads(TEXT("FixedCompatibility/"));   // (the character before this one, if its body has not come: this one's is asked for after Then)
	}
	if (HoldSince < 0.0)
	{
		bHoldChanged = false;
		HoldSince = Now;
		HoldEyes = EyesOnActor();
		HoldFinishedBytes = HoldLastLoaded = HoldLastTotal = 0;
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HOLD start %s%s"), *Label, bHoldLive ? TEXT(" (live)") : TEXT("")));
	if (bHoldLive)
	{
		Then();
		return;
	}
	// held already (a pick while the last one is put together): the frozen frame stays, the new change starts now
	if (HoldTexture || bHoldCapturePending || !GEngine || !GEngine->GameViewport || !Face || Face->GetStatus() != AMwhLiveFace::EStatus::Ready)
	{
		if (bHoldCapturePending)
		{
			// (the change that waited for the frame is dropped: this one takes its place. Never an import's, which must start: no preset is
			// picked over an import (ApplyPreset). An import starts under no hold, but one of My Presets does, and takes a preset's place here)
			HoldThen = MoveTemp(Then);
			return;
		}
		if (Face)
		{
			Face->EndEarly(TEXT("another character"));
		}
		Then();
		return;
	}
	// the frame on screen now, read back at the end of this frame (the HUD's own lines left out of it), then the change; a face
	// not drawn yet (its shaders still being prepared) is waited for first: a frame without it would freeze an empty view
	bHoldCapturePending = true;
	HoldCaptureAskedAt = Now;
	HoldThen = MoveTemp(Then);
	bHoldCaptureWaitsForFace = !Face->IsFaceOnScreen();
	if (!bHoldCaptureWaitsForFace)
	{
		RequestHoldCapture();
	}
}

void AMwhSculptPlayerController::RequestHoldCapture()
{
	bHoldCaptureWaitsForFace = false;
	HoldCaptureAskedAt = FPlatformTime::Seconds();
	HoldShotHandle = GEngine->GameViewport->OnScreenshotCaptured().AddWeakLambda(this, [this](int32 Width, int32 Height, const TArray<FColor>& Pixels)
		{
			OnHoldCaptured(Width, Height, Pixels);
		});
	FScreenshotRequest::RequestScreenshot(/*bInShowUI*/ false);
}

void AMwhSculptPlayerController::OnHoldCaptured(int32 Width, int32 Height, const TArray<FColor>& Pixels)
{
	if (!bHoldCapturePending)
	{
		return;
	}
	if (GEngine && GEngine->GameViewport && HoldShotHandle.IsValid())
	{
		GEngine->GameViewport->OnScreenshotCaptured().Remove(HoldShotHandle);
	}
	HoldShotHandle.Reset();
	bHoldCapturePending = false;
	bHoldCaptureWaitsForFace = false;
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HOLD frame %dx%d"), Width, Height));
	if (Width > 0 && Height > 0 && Pixels.Num() == Width * Height)
	{
		// (FColor is B, G, R, A in memory: PF_B8G8R8A8; the back buffer's alpha is not coverage, so it is made opaque)
		TArray<FColor> Opaque = Pixels;
		for (FColor& C : Opaque)
		{
			C.A = 255;
		}
		UTexture2D* Texture = UTexture2D::CreateTransient(Width, Height, PF_B8G8R8A8, NAME_None,
			TConstArrayView64<uint8>(reinterpret_cast<const uint8*>(Opaque.GetData()), int64(Opaque.Num()) * 4));
		if (Texture)
		{
			Texture->SRGB = true;
			Texture->NeverStream = true;
			Texture->UpdateResource();
			HoldTexture = Texture;
		}
	}
	TFunction<void()> Then = MoveTemp(HoldThen);
	HoldThen = nullptr;
	if (AMwhLiveFace* Face = GetFace())
	{
		// (another character than the start's is put on, under the frozen picture: its garments are fitted to the models' body)
		Face->EndEarly(TEXT("another character"));
	}
	if (Then)
	{
		Then();
	}
}

void AMwhSculptPlayerController::TickHold()
{
	const double Now = FPlatformTime::Seconds();
	if (bHoldCapturePending && bHoldCaptureWaitsForFace)
	{
		// the frozen frame waits for the face on screen (the change waits with it: at most a few seconds, then it goes on without)
		const AMwhLiveFace* Face = GetFace();
		if (Face && Face->IsFaceOnScreen() && GEngine && GEngine->GameViewport)
		{
			RequestHoldCapture();
		}
		else if (Now - HoldCaptureAskedAt > 10.0)
		{
			OnHoldCaptured(0, 0, TArray<FColor>());
		}
	}
	else if (bHoldCapturePending && Now - HoldCaptureAskedAt > 1.0)
	{
		// no frame came back (a hidden tab draws none): the change goes on without the frozen frame
		OnHoldCaptured(0, 0, TArray<FColor>());
	}
	if (HoldSince < 0.0 || bHoldCapturePending)
	{
		return;
	}
	// What the hold waits for, as one number (the bytes in of every fetch on its way, and which pieces are still to come): a
	// change is progress. Each piece has its own failure (a download that fails or stops); this is the net under them: nothing
	// moved for HoldStuckSeconds shows as a failure with its Retry, the last complete character staying (never the partial new
	// one). It goes again by itself when something moves
	constexpr double HoldStuckSeconds = 120.0;
	if (const AMwhLiveFace* Held = GetFace())
	{
		const uint64 Key = (uint64(FMath::Max<int64>(Held->GetWardrobeLoadedBytes(), 0)) << 16) | (Held->IsBusy() ? 1u : 0u)
			| (IsSkinLoading() ? 2u : 0u) | (PresetLoads.IsEmpty() ? 0u : 4u) | (Held->IsWardrobeLoading() ? 8u : 0u)
			| (Held->IsOutfitFitting() ? 16u : 0u) | (uint64(uint8(Held->GetBodyStatus())) << 5);
		// the preset's download as one figure: a piece that ends takes its bytes out of the pieces' total, and into the finished ones'
		int64 Loaded = 0, Total = 0;
		Held->GetWardrobeBytes(Loaded, Total);
		if (Total < HoldLastTotal)
		{
			HoldFinishedBytes += HoldLastTotal - Total;
		}
		HoldLastLoaded = Loaded;
		HoldLastTotal = Total;
		if (Key != HoldProgressKey || HoldProgressAt < 0.0)
		{
			HoldProgressKey = Key;
			HoldProgressAt = Now;
			if (bHoldStuck)
			{
				bHoldStuck = false;
				MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HOLD moving again %s"), *HoldLabel));
			}
		}
	}
	if (MwhWebPrefetch::IsLineDown())
	{
		HoldProgressAt = Now;   // (it waits for the connection, which the notice row says, and goes on by itself: not stuck, however long)
	}
	if (!bHoldQuiet && !GetFailureText().IsEmpty())
	{
		if (bHoldEdited)
		{
			EndHold(TEXT("edited beside a failure"), /*bWhole*/ false);
			return;
		}
		if (FailedPreset != INDEX_NONE && !bHoldChanged && CanLeaveHeldPreset() && UndoStack.Last().State == CharacterState)
		{
			// (the preset's own asset did not come, and nothing of it was put on: the visitor's character is as it was, so it is his again, with the message
			// and its Retry beside it. One that the hold had begun to change stays under the frozen picture: Undo, or the message's second button, brings it back)
			LeaveHeldPreset(TEXT("its download failed"));
			return;
		}
		if (FailedPreset != INDEX_NONE && FailedPreset == HoldPreset && !bHoldChanged && UndoStack.IsEmpty())
		{
			// (the start's character, which has no step: the blank one before it is whole, and the visitor's until the Retry)
			WantedPreset = INDEX_NONE;
			HoldPreset = INDEX_NONE;
			EndHold(TEXT("its download failed"), /*bWhole*/ false);
			return;
		}
		// a piece could not load: the last complete character stays, with the failure and its Retry where the sign was (the
		// new character would be partial); no time limit, the visitor retries, takes the character back (Undo), changes it as it is or picks something else
		HoldSettledSince = -1.0;
		return;
	}
	bHoldEdited = false;
	if (!IsCharacterSettled())
	{
		HoldSettledSince = -1.0;
	}
	else if (AMwhLiveFace* Early = GetFace(); Early && Early->IsEarly())
	{
		// (the models have the start's character now: theirs takes the place of the one on screen, vertex for vertex)
		HoldSettledSince = -1.0;
		Early->EndEarly(TEXT("the models have her"));
	}
	else
	{
		if (HoldSettledSince < 0.0)
		{
			HoldSettledSince = Now;
		}
		// and the textures it shows streamed in (at most 3 s more): the first frame of the new character is a finished one
		const bool bStreamed = IStreamingManager::Get().GetNumWantingResources() == 0;
		if (Now - HoldSettledSince >= (bStreamed ? 0.2 : 3.0))
		{
			EndHold(bStreamed ? TEXT("settled") : TEXT("settled, textures still streaming"));
			return;
		}
	}
	if (Now - HoldProgressAt > HoldStuckSeconds)
	{
		bHoldStuck = true;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HOLD stuck %s seconds=%.1f"), *HoldLabel, Now - HoldSince));
	}
}

bool AMwhSculptPlayerController::CanLeaveHeldPreset() const
{
	// (its step is the newest one: with others on top, taken beside a piece that failed, Undo takes those first. A frozen frame on its way: a moment later)
	return IsHolding() && !bHoldQuiet && !bHoldCapturePending && HoldPreset != INDEX_NONE && !IsImporting() && !UndoStack.IsEmpty() && IsHoldUntouched()
		&& UndoStack.Last().bWholeCharacter && !UndoStack.Last().bStatesPending;
}

void AMwhSculptPlayerController::LeaveHeldPreset(const TCHAR* Why)
{
	AMwhLiveFace* Face = GetFace();
	const int32 Left = HoldPreset;
	const bool bLoadLeft = DropPresetLoad(Left);
	WantedPreset = INDEX_NONE;
	FHistoryEntry Entry = TakeBackLastStep();
	// (nothing was put on yet, and the frozen picture is this step's own: the character is there as it was)
	const bool bStays = !bHoldChanged && Entry.State == CharacterState;
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_PRESET_LEFT index=%d stays=%d asset_let_go=%d undo=%d redo=%d (%s)"), Left, bStays ? 1 : 0, bLoadLeft ? 1 : 0,
		UndoStack.Num(), RedoStack.Num(), Why));
	if (!bStays)
	{
		LetGoHeldFetches();
		HoldAndRestore(MakeShared<const FHistoryEntry>(MoveTemp(Entry)), /*bFaceShape*/ true, /*bBodyShape*/ true);
		return;
	}
	if (Face)
	{
		Face->ResumeWardrobeFetches();   // (let go for a preset picked over another: what the character wears is wanted again)
	}
	HoldPreset = INDEX_NONE;   // (its links' base is not taken from this character)
	EndHold(Why, /*bWhole*/ false);
}

void AMwhSculptPlayerController::LetGoHeldFetches()
{
	if (AMwhLiveFace* Face = GetFace(); Face && IsHolding())
	{
		Face->LetGoWardrobeFetches();
		// (the download's figure starts again: the pieces let go are not bytes of the next character)
		HoldFinishedBytes = HoldLastLoaded = HoldLastTotal = 0;
	}
}

bool AMwhSculptPlayerController::CanStepOverHold(bool bWhole) const
{
	if (bHoldQuiet || bHoldCapturePending || IsImporting() || FailedPreset != INDEX_NONE || IsHeldPresetToCome())
	{
		return false;
	}
	return !GetFailureText().IsEmpty() || (bWhole && (HoldEntry.IsValid() || HoldWardrobe.IsSet()));
}

void AMwhSculptPlayerController::EndHold(const TCHAR* Why, bool bWhole)
{
	const double Seconds = GetHoldSeconds();
	MwhPage::Line(FString::Printf(TEXT("UE_RUN %s %s seconds=%.2f (%s)"), bWhole ? TEXT("MWH_PRESET_READY") : TEXT("MWH_HOLD left"), *HoldLabel, Seconds, Why));
	FollowCharacter(HoldEyes);
	TakeFramingAfterHold();
	// (the first picture after the frozen one is the final one: a framing asked for under the hold is where it ends, not gliding there)
	if (!bHoldLive)
	{
		SnapCamera();
	}
	bHoldLive = false;
	if (CVarStartShots.GetValueOnGameThread() != 0)
	{
		TakeShot(TEXT("start_models"));
	}
	// (the body that came with the preset is followed already)
	if (const AMwhLiveFace* Face = GetFace())
	{
		FollowEyes = EyesOnActor();
		FollowBodyStatus = uint8(Face->GetBodyStatus());
	}
	if (HoldPreset != INDEX_NONE)
	{
		// (the preset is on, whole, and nothing is edited yet: what a link of its edits is made against)
		TakeShareBase(HoldPreset);
	}
	if (HoldTexture)
	{
		// (32 MB at 4K: not left for the next garbage collection. The HUD is its only reader, and draws after this)
		HoldTexture->ReleaseResource();
	}
	HoldTexture = nullptr;
	HoldSince = -1.0;
	HoldPreset = INDEX_NONE;
	HoldEntry.Reset();
	HoldWardrobe.Reset();
	HoldBodyState.Reset();
	HoldStep = 0;
	bHoldChanged = false;
	bHoldEdited = false;
	bHoldBodyFailed = false;
	bHoldQuiet = false;
	HoldSettledSince = -1.0;
	HoldProgressAt = -1.0;
	bHoldStuck = false;
}

FVector AMwhSculptPlayerController::EyesOnActor() const
{
	const AMwhLiveFace* Face = GetFace();
	return Face ? Face->GetActorTransform().InverseTransformPosition(Face->GetEyesCenter()) : FVector::ZeroVector;
}

void AMwhSculptPlayerController::FollowCharacter(const FVector& EyesBefore, bool bSnap)
{
	const AMwhLiveFace* Face = GetFace();
	if (!Face || Face->GetStatus() != AMwhLiveFace::EStatus::Ready || bAbsoluteCamera)
	{
		return;
	}
	// (how far the head moved on the character: what the turntable turned meanwhile is no move. As it faces the front: the camera looks at the axis of the turn,
	// and there and back again, at two moments of the turn, comes to nothing)
	const FVector OnActor = EyesOnActor() - EyesBefore;
	const FVector Moved = CVarFrameFront.GetValueOnGameThread() ? OnActor * Face->GetActorScale3D() : Face->GetActorTransform().TransformVector(OnActor);
	if (Moved.Size() < 0.05)
	{
		return;
	}
	// (the picked point is the character's: it moves as the eyes do)
	if (SelectedPoint.IsSet())
	{
		SelectedPoint.GetValue() += Moved;
	}
	if (bCameraFramed)
	{
		// the framing the visitor last picked, on the character as it is now (a preset's or a new body's head sits elsewhere)
		// (from where it was framed: the framing itself put the view there)
		bLastFramingView ? FrameView(Framing, /*bRotate*/ false) : FrameCamera(bBodyFramed);
	}
	else
	{
		Target += Moved;
	}
	// (the character changed under a frozen frame: the camera is on it in the frame the new one shows, not gliding there; a character
	// the visitor changed in front of the picture, as a blend, is followed by a glide)
	if (bSnap)
	{
		SnapCamera();
	}
	UE_LOGF(LogMwhSculpt, Display, "MWH camera follows the character: eyes moved %.2f cm", Moved.Size());
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_CAMERA_FOLLOW eyes_moved_cm=%.2f snap=%d"), Moved.Size(), bSnap ? 1 : 0));
}

void AMwhSculptPlayerController::PlayerTick(float DeltaTime)
{
	Super::PlayerTick(DeltaTime);
	KeyPresses.Reset();   // (the bindings have been called: what is left is no shortcut's)
	if (!IsLocalController())
	{
		return;
	}
	Script.Append(MoveTemp(MwhSculpt::QueuedScriptLines()));
	MwhSculpt::QueuedScriptLines().Reset();
	FMwhPerf::Get().Tick(DeltaTime);

	int32 SizeX = 0, SizeY = 0;
	GetViewportSize(SizeX, SizeY);
	UiScale = SizeY > 0 ? float(SizeY) / 1080.0f : 1.0f;

	AMwhLiveFace* Face = GetFace();
	// a tool that reshapes with handles or points holds the character still in its rest pose (AMwhLiveFace::SetEditPoseHeld)
	if (Face)
	{
		Face->SetEditPoseHeld(AreHandlesShown());
		Face->SetCharacterHeld(IsHolding());
	}
	if (Face && !bTargetFromFace && (Face->GetStatus() == AMwhLiveFace::EStatus::Ready || Face->IsEarly()))
	{
		// the first view: the Creator's face framing (its FocusOnFace), there from the first frame
		bTargetFromFace = true;
		if (!IsScriptRunning() && Script.IsEmpty())
		{
			FrameCamera(false);
			SnapCamera();
		}
		else
		{
			Target = Face->GetFaceCenter();
		}
		FollowEyes = EyesOnActor();
	}
	TickStartup();
	TickHold();
	TickIO();
	// (the Global Delta slider's drag lost the pointer without being let go: the window lost the focus, or its panel was built again. The spin box then
	// reports no end, and the garment would stay hidden with every other drag refused: it ends here, at the value it had)
	if (Face && Face->IsBodyDeltaHeld() && FSlateApplication::IsInitialized() && !FSlateApplication::Get().HasAnyMouseCaptor())
	{
		Face->EndBodyDelta();
	}
	// (an edit that waits goes before an Undo pressed after it)
	TickWaitingEdit();
	TickHistory();
	// (a measurement's slider taken while the body was still busy, and held still since: its drag starts now. One that lost the pointer meanwhile is let go at the
	// value it had: left waiting, its drag would start under the next control that holds the pointer, and nothing would end it)
	if (bBodyMeasureWaits && BodyMeasureAsked != INDEX_NONE && FSlateApplication::IsInitialized())
	{
		if (!FSlateApplication::Get().HasAnyMouseCaptor())
		{
			EndBodyMeasurement();
			bBodyMeasureWaits = true;   // (a slider that was never told of its end reports no new beginning either: ChangeBodyMeasurement begins it)
		}
		else if (Face && !IsHoldClosed() && !IsHistoryQueued() && Face->CanStartBodyConstraints())
		{
			ChangeBodyMeasurement(BodyMeasureAsked, BodyMeasureAskedValue);
		}
	}
	TickBodyPins();
	TickSaving();
	TickLibrary();
	// Full body from the webcam: when the camera first drives the body, a whole-body framing widens to Far, so raised arms and jumps stay in the
	// picture. Once per start of the camera: the tracker loses a body that leaves its sight for half a second and finds it again, and the
	// visitor's own framing choices afterwards are kept
	if (MwhWebcam::GetBodyStatus().State == MwhWebcam::EBodyState::Off)
	{
		bMocapWidened = false;
	}
	else if (!bMocapWidened && Face && Face->IsMocapDriving())
	{
		bMocapWidened = true;
		if (Framing == EMwhFraming::Body && bCameraFramed)
		{
			FrameView(EMwhFraming::Far);
		}
	}
	// Show Hands: the hands framed once the pose has settled (the Creator's ticker after its pose clip; the framing then follows the posed hands)
	if (bShowHands && ShowHandsFrameAt > 0.0 && FPlatformTime::Seconds() >= ShowHandsFrameAt)
	{
		ShowHandsFrameAt = 0.0;
		FrameView(EMwhFraming::Hands);
	}
	// The body's first arrival: the picture is frozen first (the hold), then the body comes in, the face is attached to it and the camera
	// follows, and the new picture shows in one frame, never the frames between (the body attached a frame before the camera followed,
	// the face's pose copied from the body a frame later). A script or a capture without the HUD lets it in at once; a hold already up
	// (a preset being put together) covers it as it is
	if (Face)
	{
		Face->SetBodyArrivalGate(true);
		if (Face->IsBodyArrivalWaiting())
		{
			if (IsScriptRunning() || !bHudShown || IsHolding() || !bFirstViewDone)
			{
				// (before the first view the cover is up: nothing to freeze)
				Face->ReleaseBodyArrival();
			}
			else if (!Face->IsRigHeld())
			{
				// (a drag held now, a handle's or a look slider's steps, goes on in the moving picture: the body comes in at its release)
				// (quiet: the face stays where it is, so its handles stay, and the change is a fraction of a second: no sign)
				BeginHold(TEXT("the MetaHuman body"), [this]()
					{
						if (AMwhLiveFace* Held = GetFace())
						{
							Held->ReleaseBodyArrival();
						}
					}, /*bQuiet*/ true);
			}
		}
	}
	// the body arrived (or a new one replaced it) outside a hold: the camera keeps the character where it framed it
	if (Face && !IsHolding() && uint8(Face->GetBodyStatus()) != FollowBodyStatus)
	{
		const bool bArrived = Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Ready;
		FollowBodyStatus = uint8(Face->GetBodyStatus());
		if (bArrived && !Face->IsBusy())
		{
			FollowCharacter(FollowEyes);
		}
		else if (bArrived)
		{
			FollowBodyStatus = uint8(AMwhLiveFace::EBodyStatus::Loading);   // (again once its first evaluation is on)
		}
	}
	if (Face && Face->GetStatus() == AMwhLiveFace::EStatus::Ready && !Face->IsBusy() && !IsHolding())
	{
		FollowEyes = EyesOnActor();
	}
	// the F key or the Body button pressed before the body was there goes to it now, turned to the front (with mwh.Camera.ToolView 1 a body panel
	// shows the whole body too, once: the visitor's F key or Face button then stays on the face)
	if (Face && (MwhIsBodyPanel(Panel) || bBodyFrameRotate) && bBodyFramePending && !IsScriptRunning() && Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Ready && !Face->IsBusy())
	{
		FrameCamera(true, bBodyFrameRotate);
		bBodyFrameRotate = false;
	}
	// (a garment picked before the body was there: the view goes to its place now, if it is out of the picture)
	if (Face && !PendingWornPlace.IsEmpty() && Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Ready && !Face->IsBusy() && !IsHolding())
	{
		const FString Kind = MoveTemp(PendingWornPlace);
		PendingWornPlace.Reset();
		// (still worn: not taken off, undone or replaced by a preset's clothes since; a preset outfit's tile asks for the whole body)
		const FMwhWardrobeSettings& Wears = Face->GetWardrobe();
		const bool bStillWorn = Kind == MwhWardrobe::KindFull ? Wears.HasGarment() : Wears.Outfits.ContainsByPredicate([Face, &Kind](const FMwhWornItem& W)
			{
				return MwhWardrobe::KindOf(Face->GetOutfitLibrary(), W.Item) == Kind;
			});
		if (Panel == EMwhPanel::Wardrobe && bStillWorn)
		{
			ShowWornPlace(Kind);
		}
	}
	// (what arrives while the visitor's hand is on the panel (a button held, a list or a colour picker open, a number being typed) is shown when
	// it is free: a rebuild takes the slider, the popup or the box from under it)
	const bool bPanelFree = !PanelWidget.IsValid() || !PanelWidget->IsInUse();
	if (Face && uint8(Face->GetBodyStatus()) != ShownBodyStatus && bPanelFree)
	{
		ShownBodyStatus = uint8(Face->GetBodyStatus());
		if (PanelWidget.IsValid() && MwhIsBodyPanel(Panel))
		{
			PanelWidget->Refresh();
		}
	}
	// the preview lists its clips once their library is there
	if (Face && Panel == EMwhPanel::Preview && (Face->GetAnimLibrary() != nullptr) != bPreviewLibraryShown && bPanelFree)
	{
		bPreviewLibraryShown = Face->GetAnimLibrary() != nullptr;
		if (PanelWidget.IsValid())
		{
			PanelWidget->Refresh();
		}
	}
	// the Costume panel follows what is worn (an item loaded shows its parameters); the Wardrobe's tiles, badges and sizes follow
	// it by themselves (rebuilding it would take the search box's focus while one types)
	if (Face && Panel == EMwhPanel::Costume && Face->GetWardrobeRevision() != ShownWardrobeRevision && bPanelFree)
	{
		ShownWardrobeRevision = Face->GetWardrobeRevision();
		if (PanelWidget.IsValid())
		{
			PanelWidget->Refresh();
		}
	}
	// The pointer first (a drag moves the goal), then the camera follows it, then what is drawn on the camera as it is now
	FVector2D Pixel = FVector2D::ZeroVector;
	const bool bPointer = !IsScriptRunning() && MousePixel(Pixel);
	if (!bPointer)
	{
		HoverGizmo = INDEX_NONE;
	}
	// a button released outside the page is never seen: the drag ends when the engine no longer holds the button down
	if (Mode != EMode::None && DragButton.IsValid() && !IsInputKeyDown(DragButton))
	{
		EndPointerDrag();
	}
	if (bPointer)
	{
		switch (Mode)
		{
		case EMode::None:
		{
			HoverGizmo = IsOverUi() || !AreHandlesDrawn() ? INDEX_NONE : PickHandle(Pixel);
			break;
		}
		case EMode::PendingHandle:
			// the previous edit was still being committed when the handle was pressed: start as soon as it is done
			if (bBlendDrag ? StartBlendDrag(PressGizmo, PressPixel, IsInputKeyDown(EKeys::LeftShift) || IsInputKeyDown(EKeys::RightShift) || (bBlendAllRegions && !IsBodyHandle(PressGizmo)), bBlendBoth)
				: StartHandleDrag(PressGizmo, PressPixel))
			{
				Mode = EMode::Handle;
				bBlendDrag ? MoveBlendDrag(Pixel) : MoveHandleDrag(Pixel);
				TakePressStep();
			}
			break;
		case EMode::Handle:
			bBlendDrag ? MoveBlendDrag(Pixel) : MoveHandleDrag(Pixel);
			TakePressStep();
			break;
		case EMode::PendingTransform:
			// (the same for a part of the gizmo)
			if (StartGizmoDrag(PressPart, PressPixel))
			{
				Mode = EMode::Transform;
				MoveGizmoDrag(Pixel);
				TakePressStep();
			}
			break;
		case EMode::Transform:
			MoveGizmoDrag(Pixel);
			TakePressStep();
			break;
		case EMode::Light:
			// the Creator's rate: a drag across the viewport's width is 360 degrees, within -270 .. 270
			SetLightRotation(LightDragStartRotation + float(Pixel.X - LightDragStartX) / FMath::Max(1.f, VisibleWidth()) * 360.f);
			break;
		case EMode::Orbit:
		case EMode::Pan:
		case EMode::Zoom:
		{
			const FVector2D Delta = (Pixel - LastPixel) / UiScale;
			if (Delta.IsNearlyZero())
			{
				break;
			}
			bCameraFramed = false;
			bAbsoluteCamera = false;
			SmoothCamera();
			// The mouse moves the camera in the frame its move arrives, as the Creator applies each mouse delta: the goal and the shown
			// camera move together (a framing's glide still under way goes on from where it is)
			if (Mode == EMode::Orbit)
			{
				// the picture follows the pointer on both axes: a drag to the right brings the near side round to the right
				const float Turn = float(Delta.X) * OrbitDegreesPerPixel;
				Yaw += Turn;
				ViewYaw += Turn;
				// (no limit on the pitch, as the Creator's orbit: over the pole the view turns upside down)
				const float PitchStep = float(Delta.Y) * OrbitDegreesPerPixel;
				Pitch += PitchStep;
				ViewPitch += PitchStep;
			}
			else if (Mode == EMode::Zoom)
			{
				// right or down goes closer (the editor's dX - dY with the mouse's y up), by a share of the distance
				const float Scale = FMath::Exp(-float(Delta.X + Delta.Y) * ZoomPerPixel);
				Distance = FMath::Clamp(Distance * Scale, MwhSculpt::MinDragDistance, MwhSculpt::MaxDragDistance);
				ViewDistance = FMath::Clamp(ViewDistance * Scale, MwhSculpt::MinDragDistance, MwhSculpt::MaxDragDistance);
			}
			else
			{
				// The Creator's orbit-camera pan (FEditorViewportClient, the orbit pan branch): the look-at and the camera move with the
				// pointer, right with a drag to the right and up with a drag up, so the picture moves against it; by the mouse delta times the
				// camera speed (1), the distance / 1000 (its distance-scaled camera speed) and its mouse modifier 0.4: 0.0004 of the
				// distance per pixel
				const double WorldPerPixel = double(PanPerPixel) * double(ViewDistance);
				const FRotationMatrix CameraAxes(FRotator(-ViewPitch, ViewYaw + 180.f, 0.f));
				const FVector Move = (CameraAxes.GetUnitAxis(EAxis::Y) * Delta.X - CameraAxes.GetUnitAxis(EAxis::Z) * Delta.Y) * WorldPerPixel;
				// (no limit, as the Creator's pan: F brings the character back)
				Target += Move;
				ViewTarget += Move;
				PanOffset += Move;
			}
			// (mwh.Input.Trace: the first move of a drag, timed on the page's clock: the game thread applies it now; the render thread takes
			// this frame and the frame is ready to present later, both logged as they happen)
			if (CVarInputTrace.GetValueOnGameThread() != 0 && TraceFrame == 0)
			{
				TraceFrame = GFrameCounter;
				MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_INPUT_TRACE stage=game frame=%llu epoch_ms=%.2f mode=%d dx=%.1f dy=%.1f"), TraceFrame, MwhPage::EpochMs(),
					int32(Mode), Delta.X, Delta.Y));
				MwhPage::TraceMark("mwh_game_input");
				// the Slate renderer's present callback, hooked once: it logs the first back buffer ready after the frame's render commands
				// (both on the render thread, in order)
				static std::atomic<uint64> GTraceArmed{ 0 };
				static bool bPresentHooked = false;
				if (!bPresentHooked && FSlateApplication::IsInitialized() && FSlateApplication::Get().GetRenderer())
				{
					bPresentHooked = true;
					FSlateApplication::Get().GetRenderer()->OnBackBufferReadyToPresent().AddLambda([](SWindow&, ISlateViewportProvider&)
						{
							if (const uint64 Armed = GTraceArmed.exchange(0))
							{
								MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_INPUT_TRACE stage=present frame=%llu epoch_ms=%.2f"), Armed, MwhPage::EpochMs()));
								MwhPage::TraceMark("mwh_backbuffer_ready");
							}
						});
				}
				const uint64 Frame = TraceFrame;
				ENQUEUE_RENDER_COMMAND(MwhInputTrace)([Frame](FRHICommandListImmediate&)
					{
						MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_INPUT_TRACE stage=render frame=%llu epoch_ms=%.2f"), Frame, MwhPage::EpochMs()));
						MwhPage::TraceMark("mwh_render_input_frame");
						GTraceArmed.store(Frame);
					});
			}
			break;
		}
		}
		LastPixel = Pixel;
	}
	// the cursor says what a press would do
	const bool bOverHandle = Mode == EMode::None && (HoverGizmo != INDEX_NONE || GizmoView.Hover != INDEX_NONE);
	CurrentMouseCursor = Mode == EMode::Orbit || IsHandleHeld() ? EMouseCursor::GrabHandClosed
		: Mode == EMode::Light ? EMouseCursor::ResizeLeftRight
		: Mode == EMode::Pan ? EMouseCursor::CardinalCross : Mode == EMode::Zoom ? EMouseCursor::ResizeUpDown
		: bOverHandle ? EMouseCursor::Hand : EMouseCursor::Default;
	// (Slate asks for the cursor when the pointer moves: a cursor that changed under a still pointer, the pointer having just come to
	// rest on a handle, is asked for now)
	if (CurrentMouseCursor != AppliedCursor)
	{
		AppliedCursor = CurrentMouseCursor;
		if (FSlateApplication::IsInitialized())
		{
			FSlateApplication::Get().QueryCursor();
		}
	}
	RunScript(DeltaTime);
	TickBlendBoth();
	TickPresetBlend();
	TickReframeAfterBlendBoth();
	UpdateRunLook();
	UpdateCamera(DeltaTime);
	// the toolbar's box: handles under it are neither drawn nor picked
	ToolbarRect = bHudShown && ViewportBar.IsValid() ? ViewportBar->GetRowRect() : FBox2D(ForceInit);
	UpdateHandles();
	// the selected region's transform gizmo (Head Transform's Translate, Rotate and Scale modes), and which part of it the pointer is on
	UpdateGizmoView();
	LogHandlesIfChanged();
	GizmoView.Hover = INDEX_NONE;
	if (Mode == EMode::None && bPointer)
	{
		GizmoView.Hover = PickGizmoPart(Pixel);
	}
	UpdateLandmarkSpot(bPointer, Pixel);
	// the picture centred beside the panel (the local player's projection reads it)
	MwhSetViewCentreShift(ViewCentreShift());
	// the Creator's light rig turns with its orbit camera (the front view is yaw 90)
	if (UMwhStageSubsystem* Stage = GetStage())
	{
		Stage->SetCameraYaw(ViewYaw - 90.f);
	}
}

void AMwhSculptPlayerController::SnapCamera()
{
	ViewTarget = Target;
	ViewYaw = Yaw;
	ViewPitch = Pitch;
	ViewDistance = Distance;
	UpdateCamera(0.f);
}

void AMwhSculptPlayerController::FollowTarget(const FVector& Location)
{
	Target = Location;
	UpdateCamera(0.f);
}

void AMwhSculptPlayerController::UpdateCamera(float DeltaTime)
{
	if (!OrbitCamera)
	{
		return;
	}
	if (bAbsoluteCamera)
	{
		ViewYaw = Yaw;
		OrbitCamera->SetActorLocationAndRotation(AbsoluteLocation, AbsoluteRotation);
		OrbitCamera->GetCameraComponent()->SetFieldOfView(CanvasFov(FieldOfView));
		return;
	}
	// A script (and a frame asked for before the first tick) places the camera at once. The mouse's own moves are already on the shown
	// camera (they move it and the goal together); what is left between them is a framing's move (F, a view button, a bookmark, a
	// region), which glides: frame-rate independent (1 - e^(-dt/tau))
	if (DeltaTime <= 0.f || IsScriptRunning() || !bSmoothView)
	{
		ViewTarget = Target;
		ViewYaw = Yaw;
		ViewPitch = Pitch;
		ViewDistance = Distance;
	}
	else
	{
		const float Glide = 1.f - FMath::Exp(-DeltaTime / GlideFollowSeconds);
		ViewYaw += FMath::FindDeltaAngleDegrees(ViewYaw, Yaw) * Glide;
		ViewPitch += (Pitch - ViewPitch) * Glide;
		ViewTarget += (Target - ViewTarget) * Glide;
		ViewDistance += (Distance - ViewDistance) * Glide;
		// (settled: the same numbers, so nothing keeps moving by a hair)
		if (FMath::IsNearlyEqual(ViewDistance, Distance, 0.01f) && FMath::IsNearlyEqual(ViewYaw, Yaw, 0.01f) && FMath::IsNearlyEqual(ViewPitch, Pitch, 0.01f)
			&& ViewTarget.Equals(Target, 0.01))
		{
			ViewTarget = Target;
			ViewYaw = Yaw;
			ViewPitch = Pitch;
			ViewDistance = Distance;
		}
	}
	const FVector Location = ViewTarget + FRotator(ViewPitch, ViewYaw, 0.0f).Vector() * ViewDistance;
	// (along the same line as ViewTarget - Location at every pitch, and without its half turn at the pole: the rotation the pan goes by)
	OrbitCamera->SetActorLocationAndRotation(Location, CVarOverPole.GetValueOnGameThread() != 0 ? FRotator(-ViewPitch, ViewYaw + 180.f, 0.f)
		: (ViewTarget - Location).Rotation());
	// the lens spans the visible part of the window (beside the panel), as the Creator's 18 degrees span its viewport
	OrbitCamera->GetCameraComponent()->SetFieldOfView(CanvasFov(FieldOfView));
}

bool AMwhSculptPlayerController::ProjectToScreen(const FVector& World, FVector2D& Out, float& OutDepth) const
{
	int32 SizeX = 0, SizeY = 0;
	GetViewportSize(SizeX, SizeY);
	if (!OrbitCamera || SizeX <= 0 || SizeY <= 0)
	{
		return false;
	}
	// the camera as it was just placed (the engine's own projection reads the view it cached before this tick moved the camera)
	const FRotationMatrix Axes(OrbitCamera->GetActorRotation());
	const FVector Relative = World - OrbitCamera->GetActorLocation();
	const double Depth = FVector::DotProduct(Relative, Axes.GetUnitAxis(EAxis::X));
	if (Depth < 1.0)
	{
		return false;
	}
	// (the camera's field of view is the horizontal one, the aspect the viewport's: SetConstraintAspectRatio(false))
	const double Tan = FMath::Tan(FMath::DegreesToRadians(double(OrbitCamera->GetCameraComponent()->FieldOfView) * 0.5));
	const double X = FVector::DotProduct(Relative, Axes.GetUnitAxis(EAxis::Y)) / (Depth * Tan) + double(ViewCentreShift());
	const double Y = FVector::DotProduct(Relative, Axes.GetUnitAxis(EAxis::Z)) / (Depth * Tan) * double(SizeX) / double(SizeY);
	Out = FVector2D((X * 0.5 + 0.5) * SizeX, (0.5 - Y * 0.5) * SizeY);
	OutDepth = float(Depth);
	return true;
}

double AMwhSculptPlayerController::PixelsPerCmAt(float Depth) const
{
	int32 SizeX = 0, SizeY = 0;
	GetViewportSize(SizeX, SizeY);
	return OrbitCamera && SizeX > 0 ? double(SizeX) * 0.5 / (FMath::Tan(FMath::DegreesToRadians(double(OrbitCamera->GetCameraComponent()->FieldOfView) * 0.5)) * FMath::Max(double(Depth), 1.0)) : 0.0;
}

float AMwhSculptPlayerController::ViewCentreShift() const
{
	// the panel covers the right of the window: the picture's centre moves to the middle of what is left (normalised device units,
	// -1 .. 1 across the window), so a framing centres the character in the part a visitor sees, as the Creator's viewport beside its
	// panel does. Without the panel (mwh.hud 0: the captures) the picture is the whole window's
	int32 SizeX = 0, SizeY = 0;
	GetViewportSize(SizeX, SizeY);
	if (!bHudShown || SizeX <= 0 || SizeY <= 0 || !PanelWidget.IsValid())
	{
		return 0.f;
	}
	const float PanelPixels = MwhUi::PanelWidth() * float(SizeY) / 1080.f;
	return -FMath::Clamp(PanelPixels / float(SizeX), 0.f, 0.45f);
}

float AMwhSculptPlayerController::VisibleWidth() const
{
	int32 SizeX = 0, SizeY = 0;
	GetViewportSize(SizeX, SizeY);
	// (the shift is half the panel's share of the window, in device units: the visible part is the window less the panel)
	return float(SizeX) * (1.f + ViewCentreShift());
}

float AMwhSculptPlayerController::CanvasFov(float Lens) const
{
	int32 SizeX = 0, SizeY = 0;
	GetViewportSize(SizeX, SizeY);
	const float Visible = VisibleWidth();
	if (SizeX <= 0 || Visible <= 1.f)
	{
		return Lens;
	}
	return float(FMath::RadiansToDegrees(2.0 * FMath::Atan(FMath::Tan(FMath::DegreesToRadians(double(Lens) * 0.5)) * double(SizeX) / double(Visible))));
}

double AMwhSculptPlayerController::TanHalfVertical() const
{
	int32 SizeX = 0, SizeY = 0;
	GetViewportSize(SizeX, SizeY);
	const double Aspect = SizeX > 0 && SizeY > 0 ? double(SizeY) / double(SizeX) : 9.0 / 16.0;
	return FMath::Tan(FMath::DegreesToRadians(double(CanvasFov(FieldOfView)) * 0.5)) * Aspect;
}

float AMwhSculptPlayerController::AtEditLensDistance(float Distance30) const
{
	// (the same picture on the window: the distance scales with 1 / tan of half the window's field of view)
	return Distance30 * float(FMath::Tan(FMath::DegreesToRadians(15.0)) / FMath::Tan(FMath::DegreesToRadians(double(CanvasFov(MwhSculpt::EditFov())) * 0.5)));
}

bool AMwhSculptPlayerController::CreatorFraming(EMwhFraming InFraming, FVector& OutTarget, float& OutDistance, const FBox* HeadBounds) const
{
	const AMwhLiveFace* Face = GetFace();
	if (!Face)
	{
		return false;
	}
	FBox Box(ForceInit);
	const bool bFront = CVarFrameFront.GetValueOnGameThread() != 0;
	if (InFraming == EMwhFraming::Face)
	{
		// FocusOnFace(0.4, (0, 0, 0.58)) of the face component's bounds as the Creator has them: from the top of the head down past the
		// chest, about 1.23 x the head's width and 1.04 x its depth across, its half height 0.23 x the head's top above the floor (Ada,
		// Celeste and Walter in captures of the Creator). The box is 0.4 of them, its centre 0.58 of
		// the half height above their middle: the aim about 6 cm under the eyes, the shoulders in view
		const FBox Head = HeadBounds ? *HeadBounds : Face->GetHeadBounds(bFront);
		const double Top = Head.Max.Z;
		const FVector Extent(Head.GetExtent().X * 1.232, Head.GetExtent().Y * 1.044, 0.23 * FMath::Max(Top, 50.0));
		const FVector Middle(Head.GetCenter().X, Head.GetCenter().Y, Top - Extent.Z);
		const FVector Center = Middle + FVector(0.0, 0.0, 0.58 * Extent.Z);
		Box = FBox(Center - Extent * 0.4, Center + Extent * 0.4);
	}
	else if (InFraming == EMwhFraming::SelectedPoint && SelectedPoint.IsSet())
	{
		Box = FBox(SelectedPoint.GetValue() - FVector(5.0), SelectedPoint.GetValue() + FVector(5.0));
	}
	else if (InFraming == EMwhFraming::FaceClose)
	{
		// the face fills the picture: the head's box, a little over half of it (about 21 cm of the face's height at the lens)
		const FBox Head = Face->GetHeadBounds(bFront);
		const FVector Centre = Head.GetCenter() - FVector(0.0, 0.0, 0.04 * Head.GetExtent().Z);
		Box = FBox(Centre - Head.GetExtent() * 0.6, Centre + Head.GetExtent() * 0.6);
	}
	else if (InFraming == EMwhFraming::Hands)
	{
		// FocusOnHands: the box of the two hand joints (the body's hand region handles) where the pose shown has them (Show Hands' open palms),
		// a hand's size round each
		const TArray<FString>& Names = Face->GetBodyGizmoNames();
		const TArray<FVector>& Positions = Face->GetBodyGizmoWorldPositions();
		TArray<FVector> Posed;
		Face->GetPosedGizmoWorldPositions(/*bWithBody*/ true, Posed);
		const int32 BodyStart = Posed.Num() - Positions.Num();
		for (int32 Index = 0; Index < Names.Num() && Index < Positions.Num(); ++Index)
		{
			const FVector Hand = BodyStart >= 0 && Posed.IsValidIndex(BodyStart + Index) ? Posed[BodyStart + Index] : Positions[Index];
			if (Names[Index].Contains(TEXT("hand")) && !Positions[Index].IsZero())
			{
				Box += Hand;
			}
		}
		if (!Box.IsValid)
		{
			const FBox Body = Face->GetBodyBounds();
			const double Height = Body.Max.Z - Body.Min.Z;
			Box = FBox(FVector(Body.Min.X, Body.Min.Y, Body.Min.Z + Height * 0.38), FVector(Body.Max.X, Body.Max.Y, Body.Min.Z + Height * 0.5));
		}
		Box = Box.ExpandBy(14.0);
	}
	else
	{
		// FocusOnBody(0.9) and the Far frame's FocusOnBody(1.25) of body and face; the upper body from the hips up; the chest and the
		// feet the bands of the body's height they are, over the width of the trunk and of the feet
		FBox Body = Face->GetBodyBounds(bFront);
		const double Height = Body.Max.Z - Body.Min.Z;
		double Scale = InFraming == EMwhFraming::Far ? 1.25 : 0.9;
		if (InFraming == EMwhFraming::UpperBody)
		{
			Body.Min.Z = Body.Max.Z - Height * 0.52;
		}
		else if (InFraming == EMwhFraming::Chest || InFraming == EMwhFraming::Feet)
		{
			const FVector Centre = Body.GetCenter(), Extent = Body.GetExtent();
			const bool bChest = InFraming == EMwhFraming::Chest;
			Body = FBox(FVector(Centre.X - Extent.X * (bChest ? 0.42 : 0.4), Centre.Y - Extent.Y, Body.Min.Z + Height * (bChest ? 0.62 : 0.0)),
				FVector(Centre.X + Extent.X * (bChest ? 0.42 : 0.4), Centre.Y + Extent.Y, Body.Min.Z + Height * (bChest ? 0.86 : 0.1)));
			Scale = 1.0;
		}
		Box = Body.ExpandBy((Scale - 1.0) * FBoxSphereBounds(Body).SphereRadius);
	}
	// FocusViewportOnBox: the box's sphere scaled by the viewport's aspect (wider than tall), at the lens (across the visible part)
	int32 SizeX = 0, SizeY = 0;
	GetViewportSize(SizeX, SizeY);
	const double Aspect = SizeY > 0 ? double(VisibleWidth()) / double(SizeY) : 16.0 / 9.0;
	const double Radius = FMath::Max(Box.GetExtent().Size(), 10.0) * FMath::Max(Aspect, 1.0);
	OutTarget = Box.GetCenter();
	OutDistance = float(Radius / FMath::Tan(FMath::DegreesToRadians(double(FieldOfView) * 0.5)));
	return true;
}

const TArray<FVector>& AMwhSculptPlayerController::HandleWorldPositions() const
{
	// the face's handles, then (the Blend panel) the body's region handles, where the body's pose of this frame has them: a clip that is
	// playing (the idle after a visit to Rig & Animate) moves the limbs, and a handle stays on its limb
	HandleWorld.Reset();
	if (const AMwhLiveFace* Face = GetFace())
	{
		if (AreLandmarksShown())
		{
			// Head Sculpt: the landmarks are the handles
			HandleWorld = Face->GetLandmarkWorldPositions();
		}
		else if (AreHandlesShown())
		{
			Face->GetPosedGizmoWorldPositions(AreBodyHandlesShown(), HandleWorld);
		}
		else
		{
			// (no handles on this panel: nothing is drawn or picked, the rest positions are enough)
			HandleWorld.Append(Face->GetGizmoWorldPositions());
		}
	}
	return HandleWorld;
}

void AMwhSculptPlayerController::UpdateHandles()
{
	const AMwhLiveFace* Face = GetFace();
	Handles.Reset();
	NumFaceHandles = 0;
	if (!Face || !OrbitCamera)
	{
		return;
	}
	const TArray<FVector>& World = HandleWorldPositions();
	// (Head Sculpt: the handles are the landmarks, the model's own set, of any number)
	const bool bLandmarks = AreLandmarksShown();
	// handles on the far side of the head (of the body: measured across, so limbs at the side stay) are hidden. The side a handle is on is the
	// rest pose's: a limb that a clip swings to the back of the body keeps its handle (which the clip's pose draws on the limb), where the
	// pose's own side would take half of them away from one frame to the next
	const TArray<FVector>& FaceRest = bLandmarks ? Face->GetLandmarkWorldPositions() : Face->GetGizmoWorldPositions();
	const TArray<FVector>& BodyRest = Face->GetBodyGizmoWorldPositions();
	NumFaceHandles = FaceRest.Num();
	const FVector FaceCenter = Face->GetFaceCenter();
	const FVector BodyCenter = Face->GetBodyCenter();
	const FVector ToCameraFrom[2] = { (OrbitCamera->GetActorLocation() - FaceCenter).GetSafeNormal(), (OrbitCamera->GetActorLocation() - BodyCenter).GetSafeNormal() };
	int32 SizeX = 0, SizeY = 0;
	GetViewportSize(SizeX, SizeY);
	// pixels per cm at a depth of 1 cm (the camera's field of view is horizontal)
	const double PixelsPerCmAtOne = SizeX > 0 ? SizeX * 0.5 / FMath::Tan(FMath::DegreesToRadians(double(OrbitCamera->GetCameraComponent()->FieldOfView) * 0.5)) : 0.0;
	Handles.SetNum(World.Num());
	// (the markers' radii as below, at a Size of 1)
	UpdateHiddenHandles(*Face, FaceRest, Panel == EMwhPanel::Blend ? 0.9f : bLandmarks ? FaceHandleCm * float(0.0017 / 0.0035) : FaceHandleCm);
	// (the Blend tool's Show Manipulators; a Size of 0 hides them too)
	const bool bManipulatorsOn = (Panel != EMwhPanel::Blend || bShowManipulators) && ManipulatorSize > 0.01f;
	for (int32 Index = 0; Index < World.Num(); ++Index)
	{
		FHandle& Handle = Handles[Index];
		Handle.bBody = Index >= NumFaceHandles;
		if (World[Index].IsZero())
		{
			continue;
		}
		const int32 BodyIndex = Index - NumFaceHandles;
		const FVector& Rest = Handle.bBody ? (BodyRest.IsValidIndex(BodyIndex) ? BodyRest[BodyIndex] : World[Index]) : (FaceRest.IsValidIndex(Index) ? FaceRest[Index] : World[Index]);
		FVector Out = Rest - (Handle.bBody ? BodyCenter : FaceCenter);
		if (Handle.bBody)
		{
			Out.Z = 0.0;
		}
		// (the one that is held stays, wherever the drag takes it)
		const bool bFacing = !Handle.bBody && HiddenHandles.IsValidIndex(Index) ? !HiddenHandles[Index] || Index == GetActiveGizmo()
			: FVector::DotProduct(Out.GetSafeNormal(), ToCameraFrom[Handle.bBody ? 1 : 0]) > (Handle.bBody ? -0.35 : -0.15);
		Handle.bVisible = bManipulatorsOn && bFacing && ProjectToScreen(World[Index], Handle.Screen, Handle.Depth);
		// Handles are world-sized, as the Creator's manipulator meshes (one scale for the face's and the body's): a fixed size on the
		// character, larger as the camera comes closer, kept usable on screen; the Size setting scales them (0..5, the Creator's)
		if (Panel == EMwhPanel::Blend)
		{
			// the Creator's Blend manipulator, the same for every face and body handle: one quad of 0.006 x 300 = 1.8 cm, times the Size
			// (SM_Blend_Gizmo in MetaHumanCharacterEditorBodyEditingTools.cpp), as far across on screen as its depth makes it
			Handle.Radius = float(0.9 * double(ManipulatorSize) * PixelsPerCmAtOne / FMath::Max(double(Handle.Depth), 1.0));
		}
		else
		{
			// (a Head Sculpt landmark's dot is the Creator's Sculpt manipulator, 0.0017 of a unit against the Move tool's 0.0035: half as large)
			const double Cm = Handle.bBody ? BodyHandleCm : bLandmarks ? FaceHandleCm * (0.0017 / 0.0035) : FaceHandleCm;
			const float OnScreen = float(Cm * PixelsPerCmAtOne / FMath::Max(double(Handle.Depth), 1.0)) / UiScale;
			const float Max = bLandmarks ? FaceHandleRadius * 0.5f : Handle.bBody ? BodyHandleRadiusMax : FaceHandleRadius;
			Handle.Radius = UiScale * FMath::Clamp(OnScreen, bLandmarks ? FaceHandleRadiusMin * 0.6f : FaceHandleRadiusMin, Max) * ManipulatorSize;
		}
		// (never under the viewport's own buttons: a press there is the button's)
		if (Handle.bVisible && ToolbarRect.bIsValid && ToolbarRect.ExpandBy(double(Handle.Radius + MwhSculpt::PickMargin * UiScale)).IsInside(Handle.Screen))
		{
			Handle.bVisible = false;
		}
	}
	// (checks: the camera's own projection against the engine's, once the handles are first on screen)
	static bool bChecked = false;
	if (!bChecked && Handles.Num() > 0 && Handles[0].bVisible && !IsScriptRunning())
	{
		bChecked = true;
		FVector2D Engine;
		if (ProjectWorldLocationToScreen(World[0], Engine, /*bPlayerViewportRelative*/ false))
		{
			UE_LOGF(LogMwhSculpt, Display, "UE_RUN MWH_PROJECT_CHECK mine=(%.1f,%.1f) engine=(%.1f,%.1f)", Handles[0].Screen.X, Handles[0].Screen.Y, Engine.X, Engine.Y);
		}
	}
}

void AMwhSculptPlayerController::FrameCamera(bool bBody, bool bRotate)
{
	const AMwhLiveFace* Face = GetFace();
	if (!Face)
	{
		return;
	}
	bCameraFramed = true;
	bLastFramingView = false;
	PanOffset = FVector::ZeroVector;
	// (every framing names itself on the Camera button, as the Creator's FocusOnSelectedFrame writes its camera frame)
	Framing = bBody ? EMwhFraming::Body : EMwhFraming::Face;
	// (the body framed: a body panel's pending framing is done; the face framing of a refresh keeps it pending)
	bBodyFramePending = bBodyFramePending && !bBody;
	// the Creator's lens in every view (mwh.Camera.EditFov, across the visible part of the window) and its framings: F, the Face and
	// Body buttons and the panels' own framings are its FocusOnFace and FocusOnBody
	FieldOfView = MwhSculpt::EditFov();
	FVector NewTarget;
	float NewDistance = Distance;
	if (CreatorFraming(bBody ? EMwhFraming::Body : EMwhFraming::Face, NewTarget, NewDistance))
	{
		Target = NewTarget;
		Distance = FMath::Clamp(NewDistance, MwhSculpt::MinDistance, MwhSculpt::MaxDistance);
	}
	bBodyFramed = bBody;
	// the F key and the camera menu turn the view to the front (the Creator's FocusOnSelectedFrame with bInRotate); a panel's own
	// framing keeps the visitor's rotation (the Creator's tools ask for a focus without rotating)
	if (bRotate)
	{
		Yaw = 90.f;
		Pitch = 0.f;
	}
	bAbsoluteCamera = false;
	// (a visitor's framing glides; a script's is at once)
	IsScriptRunning() ? SnapCamera() : SmoothCamera();
	LogView(TEXT("framing"));
}

void AMwhSculptPlayerController::LogView(const TCHAR* Why) const
{
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_VIEW %s framing=%d panel=%d target=(%.1f,%.1f,%.1f) yaw=%.1f pitch=%.1f distance=%.1f"), Why, int32(Framing), int32(Panel),
		Target.X, Target.Y, Target.Z, Yaw, Pitch, Distance));
}

void AMwhSculptPlayerController::FocusFrame(bool bBody)
{
	AMwhLiveFace* Face = GetFace();
	if (!Face || IsScriptRunning())
	{
		return;
	}
	// (the visitor's choice: a body panel no longer frames the body by itself)
	bBodyFramePending = false;
	bBodyFrameRotate = false;
	if (bBody && Face->GetBodyStatus() != AMwhLiveFace::EBodyStatus::Ready && !Face->IsEarly())
	{
		// the body is not there yet: fetch it (its loading sign shows) and go to it once it is
		Face->LoadBody();
		if (Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Failed)
		{
			Face->RetryBody();
		}
		bBodyFramePending = true;
		bBodyFrameRotate = true;
		Framing = EMwhFraming::Body;
		return;
	}
	FrameCamera(bBody, /*bRotate*/ true);
}

FString AMwhSculptPlayerController::GetHandleLabel(int32 Handle) const
{
	const AMwhLiveFace* Face = GetFace();
	if (!Face || !Handles.IsValidIndex(Handle))
	{
		return FString();
	}
	if (!IsBodyHandle(Handle))
	{
		return NumFaceHandles == 22 && !AreLandmarksShown() ? FaceRegionName(Handle) : FString();
	}
	const int32 Region = Handle - NumFaceHandles;
	return Face->GetBodyGizmoNames().IsValidIndex(Region) ? PlainRegionName(Face->GetBodyGizmoNames()[Region]) : FString();
}

FString AMwhSculptPlayerController::FaceRegionName(int32 Gizmo)
{
	// The face model's 22 region handles in its template's order (MetaHumanCharacter Face/IdentityTemplate bounds_config.json: where each
	// sits on the archetype face), named by where they are; the left is the character's
	static const TCHAR* const Names[22] = {
		TEXT("Top of the head"), TEXT("Temple (left)"), TEXT("Temple (right)"), TEXT("Back of the head"), TEXT("Forehead"),
		TEXT("Eye (left)"), TEXT("Eye (right)"), TEXT("Under the eye (left)"), TEXT("Under the eye (right)"), TEXT("Cheekbone (left)"),
		TEXT("Cheekbone (right)"), TEXT("Ear (left)"), TEXT("Ear (right)"), TEXT("Nose"), TEXT("Cheek (left)"), TEXT("Cheek (right)"),
		TEXT("Mouth"), TEXT("Chin"), TEXT("Under the chin"), TEXT("Neck"), TEXT("Jaw (left)"), TEXT("Jaw (right)") };
	return Gizmo >= 0 && Gizmo < 22 ? FString(Names[Gizmo]) : FString();
}

void AMwhSculptPlayerController::FocusBodyRegion(const FString& Region)
{
	AMwhLiveFace* Face = GetFace();
	if (!Face || IsScriptRunning())
	{
		return;
	}
	const TArray<FString>& Names = Face->GetBodyGizmoNames();
	const TArray<FVector>& World = Face->GetBodyGizmoWorldPositions();
	// the first handle of that region (a pair's left one first): the camera looks at it from the side it is on
	const int32 Index = Names.IndexOfByPredicate([&Region](const FString& Name) { return Name == Region || Name.StartsWith(Region + TEXT("_")); });
	if (Index == INDEX_NONE || !World.IsValidIndex(Index) || World[Index].IsZero())
	{
		return;
	}
	const FVector Center = Face->GetBodyCenter();
	const FVector Handle = World[Index];
	// (the model's front is +Y of the character: the handle on the back half of the body is seen from behind)
	const bool bBehind = Handle.Y < Center.Y - 1.0;
	// wide enough to judge a blend by the outline: the chest from the navel to the neck, the waist, hips and glutes from the ribs to the
	// knees (the region's handle near the middle; the outline's sides in view)
	const bool bChest = Region == TEXT("spine_04");
	const double VisibleHeight = bChest ? 72.0 : 88.0;
	FieldOfView = MwhSculpt::EditFov();
	Target = FVector(Center.X, Center.Y, Handle.Z - (bChest ? 2.0 : 16.0));
	Distance = float(VisibleHeight * 0.5 / TanHalfVertical());
	Yaw = bBehind ? 270.f : 90.f;
	Pitch = 0.f;
	bCameraFramed = false;
	bAbsoluteCamera = false;
	PanOffset = FVector::ZeroVector;
	SmoothCamera();
	PulseHandle = NumFaceHandles + Index;
	PulseUntil = FPlatformTime::Seconds() + 2.5;
}

void AMwhSculptPlayerController::ShowToast(const FString& Text, double Seconds)
{
	Toast = Text;
	ToastUntil = FPlatformTime::Seconds() + Seconds;
}

void AMwhSculptPlayerController::UpdateRunLook()
{
	const AMwhLiveFace* Face = GetFace();
	UMwhStageSubsystem* Stage = GetStage();
	if (!OrbitCamera || !Stage)
	{
		return;
	}
	const float Fill = FMath::Max(CVarRunFill.GetValueOnGameThread(), 0.f) * (Face ? Face->GetRunAmount() : 0.f);
	if (Fill <= 0.f && AppliedRunFill <= 0.f)
	{
		return;
	}
	AppliedRunFill = Fill;
	// from the camera (a little above it), at the point it looks at
	Stage->SetRunFill(Fill, OrbitCamera->GetActorLocation() + FVector(0.0, 0.0, 15.0), ViewTarget);
}

void AMwhSculptPlayerController::TickReframeAfterBlendBoth()
{
	AMwhLiveFace* Face = GetFace();
	// (the shapes in, not the garments' next size too, which can be a download)
	if (!bReframeAfterBlendBoth || PendingFaceBlend.IsSet() || !Face || Face->GetStatus() != AMwhLiveFace::EStatus::Ready || Face->HasWorkInFlight() || Face->IsBodyEditing()
		|| Face->IsDragging() || Mode != EMode::None)
	{
		return;
	}
	bReframeAfterBlendBoth = false;
	FollowCharacter(BlendBothEyes, /*bSnap*/ false);
	FollowEyes = EyesOnActor();
}

// -------------------------------------------------------------------------------------------------------------------
// The preview: framings, lighting

void AMwhSculptPlayerController::FrameView(EMwhFraming InFraming, bool bRotate)
{
	const AMwhLiveFace* Face = GetFace();
	if (!Face)
	{
		return;
	}
	Framing = InFraming;
	bCameraFramed = true;
	bLastFramingView = true;
	PanOffset = FVector::ZeroVector;
	// the Creator's viewport: its lens (18 degrees across the visible part), its FocusOnFace / FocusOnBody boxes fitted as
	// FocusViewportOnBox fits them, from the front (the MetaHuman faces +Y)
	FieldOfView = MwhSculpt::EditFov();
	bAbsoluteCamera = false;
	FVector NewTarget;
	float NewDistance = Distance;
	if (CreatorFraming(InFraming, NewTarget, NewDistance))
	{
		Target = NewTarget;
		Distance = NewDistance;
	}
	UE_LOGF(LogMwhSculpt, Display, "MWH framing %d target=%ls distance=%.1f", int32(InFraming), *Target.ToCompactString(), Distance);
	if (bRotate)
	{
		Yaw = 90.f;
		// (the Creator's Feet looks down on them)
		Pitch = InFraming == EMwhFraming::Feet ? FMath::Clamp(CVarFeetPitch.GetValueOnGameThread(), 0.f, 89.f) : 0.f;
	}
	bBodyFramed = InFraming != EMwhFraming::Face && InFraming != EMwhFraming::FaceClose;
	IsScriptRunning() ? SnapCamera() : SmoothCamera();
	LogView(TEXT("framing"));
}

double AMwhSculptPlayerController::ShownShare(const FBox& Box) const
{
	int32 SizeX = 0, SizeY = 0;
	GetViewportSize(SizeX, SizeY);
	if (!Box.IsValid || SizeX <= 0 || SizeY <= 0)
	{
		return 1.0;
	}
	// (ProjectToScreen's sums, in device units, for the camera a glide is on its way to)
	const FVector Location = Target + FRotator(Pitch, Yaw, 0.f).Vector() * double(Distance);
	const FRotationMatrix Axes(FRotator(-Pitch, Yaw + 180.f, 0.f));
	const double Tan = FMath::Tan(FMath::DegreesToRadians(double(CanvasFov(FieldOfView)) * 0.5));
	const double Aspect = double(SizeX) / double(SizeY);
	const double Shift = double(ViewCentreShift());
	FVector2D Low(UE_BIG_NUMBER, UE_BIG_NUMBER), High(-UE_BIG_NUMBER, -UE_BIG_NUMBER);
	for (int32 Corner = 0; Corner < 8; ++Corner)
	{
		const FVector At((Corner & 1) != 0 ? Box.Max.X : Box.Min.X, (Corner & 2) != 0 ? Box.Max.Y : Box.Min.Y, (Corner & 4) != 0 ? Box.Max.Z : Box.Min.Z);
		const FVector Relative = At - Location;
		const double Depth = FMath::Max(FVector::DotProduct(Relative, Axes.GetUnitAxis(EAxis::X)), 1.0);
		const FVector2D On(FVector::DotProduct(Relative, Axes.GetUnitAxis(EAxis::Y)) / (Depth * Tan) + Shift, FVector::DotProduct(Relative, Axes.GetUnitAxis(EAxis::Z)) / (Depth * Tan) * Aspect);
		Low = FVector2D(FMath::Min(Low.X, On.X), FMath::Min(Low.Y, On.Y));
		High = FVector2D(FMath::Max(High.X, On.X), FMath::Max(High.Y, On.Y));
	}
	// (the picture: the window's -1 to 1, less the panel at the right)
	const double Right = 1.0 + 2.0 * Shift;
	const double Wide = FMath::Min(High.X, Right) - FMath::Max(Low.X, -1.0);
	const double Tall = FMath::Min(High.Y, 1.0) - FMath::Max(Low.Y, -1.0);
	const double Whole = FMath::Min((High.X - Low.X) * (High.Y - Low.Y), (Right + 1.0) * 2.0);
	return Wide > 0.0 && Tall > 0.0 && Whole > 0.0 ? FMath::Min(Wide * Tall / Whole, 1.0) : 0.0;
}

void AMwhSculptPlayerController::ShowWornPlace(const FString& Kind, bool bNone)
{
	const int32 When = CVarWearView.GetValueOnGameThread();
	const AMwhLiveFace* Face = GetFace();
	PendingWornPlace.Reset();
	if (!Face || When <= 0)
	{
		return;
	}
	const bool bGroom = Kind.IsEmpty();
	if (When >= 2)
	{
		if (WornFramed != (bGroom ? 1 : 0))
		{
			WornFramed = bGroom ? 1 : 0;
			FrameView(bGroom ? EMwhFraming::Face : EMwhFraming::UpperBody);
		}
		return;
	}
	// (nothing to go to: None picked, a camera a script placed, or a pick that is not taken while a character is put together: RefuseEditWhileHolding)
	if (bNone || bAbsoluteCamera || IsHoldClosed())
	{
		return;
	}
	if (!bGroom && Face->GetBodyStatus() != AMwhLiveFace::EBodyStatus::Ready)
	{
		PendingWornPlace = Kind;   // (PlayerTick, once it is there)
		return;
	}
	// where the item goes: the head, or the garment's share of the body's height (across, the trunk and the legs: the arms' ends do not count), and the
	// framing that shows it
	FBox Place(ForceInit);
	EMwhFraming There = EMwhFraming::Face;
	if (bGroom)
	{
		Place = Face->GetHeadBounds();
	}
	else
	{
		const bool bTop = Kind == MwhWardrobe::KindTop, bBottom = Kind == MwhWardrobe::KindBottom, bShoes = Kind == MwhWardrobe::KindShoes;
		const FBox Body = Face->GetBodyBounds();
		const double Height = Body.Max.Z - Body.Min.Z;
		const double Middle = Body.GetCenter().X, Half = Body.GetExtent().X * 0.42;
		Place = FBox(FVector(Middle - Half, Body.Min.Y, Body.Min.Z + Height * (bShoes ? 0.0 : bTop ? 0.5 : 0.05)),
			FVector(Middle + Half, Body.Max.Y, Body.Min.Z + Height * (bShoes ? 0.1 : bBottom ? 0.55 : 0.86)));
		There = bShoes ? EMwhFraming::Feet : bTop ? EMwhFraming::UpperBody : EMwhFraming::Body;
	}
	const double Share = ShownShare(Place);
	FVector NewTarget = Target;
	float NewDistance = Distance;
	const bool bMove = Share < 0.4 && CreatorFraming(There, NewTarget, NewDistance);
	if (bMove)
	{
		// (the angle and the lens stay the visitor's; the view follows the character from here as one he set himself)
		Framing = There;
		bCameraFramed = false;
		bLastFramingView = false;
		bBodyFramed = !bGroom;
		PanOffset = FVector::ZeroVector;
		Target = NewTarget;
		Distance = FMath::Clamp(NewDistance, MwhSculpt::MinDistance, MwhSculpt::MaxDistance);
		IsScriptRunning() ? SnapCamera() : SmoothCamera();
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_WEAR_VIEW kind=%s shown=%.2f moved=%d framing=%d yaw=%.1f pitch=%.1f distance=%.1f"), bGroom ? TEXT("groom") : *Kind, Share, bMove ? 1 : 0,
		int32(Framing), Yaw, Pitch, Distance));
}
