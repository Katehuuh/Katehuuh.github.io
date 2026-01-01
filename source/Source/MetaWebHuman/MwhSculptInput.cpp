// The controller's mouse and keys: the Creator's mouse map (left-drag orbits or drags a handle, middle or Shift+left pans, right-drag and
// the wheel zoom), the handles' drags of the Sculpt and Blend panels, and the keys (F, the digits, X, S, Q W E R, the history's).
// The rest of the controller is MwhSculptPlayerController.cpp.
#include "MwhSculptPlayerController.h"
#include "MwhSculptInternal.h"

#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Components/InputComponent.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "InputCoreTypes.h"
#include "MwhLiveFace.h"
#include "MwhPage.h"
#include "UnrealClient.h"

namespace
{
	// The blend circle: 9 cm round the handle in the plane facing the camera (the Creator's Head & Body blend tool: its ancestry circle
	// radius 9 at manipulator size 1), kept between these on a 1080-line screen; the radius fraction below which nothing blends
	constexpr float BlendRadiusCm = 9.f;
	constexpr float BlendRadiusMin = 40.f;
	constexpr float BlendRadiusMaxOfHeight = 0.6f;
	constexpr float BlendDeadZone = 0.02f / 3.f;

	TAutoConsoleVariable<int32> CVarBlendFromPress(TEXT("mwh.Blend.FromPress"), 1,
		TEXT("A blend handle: 1: the way out of the circle's middle is the pointer's way since the press, as in the Creator, so a press let go in place blends nothing and leaves no "
			"Undo step, and the pointer back where it pressed is the shape it began with. 0 (before cycle 8): it is the pointer's distance from the handle's middle, which a press "
			"beside it already has"));

	/** The wheel: a tenth of the distance per notch */
	constexpr float WheelStep = 0.9f;

	TAutoConsoleVariable<int32> CVarBlendFaceAtOnce(TEXT("mwh.Blend.FaceAtOnce"), 1,
		TEXT("A Shift+Ctrl blend (head and body): 1: the head's half is queued right behind the body's on release, so the head follows within the same edit. "
			"0 (before cycle 8): it waits until nothing is loading any more, a garment's next size included"));

	TAutoConsoleVariable<int32> CVarBlendHeadLive(TEXT("mwh.Blend.HeadLive"), 1,
		TEXT("A Shift+Ctrl blend (head and body): 1: the head is blended with the body on every step of the drag, as in the Creator. 0 (before cycle 8): the body alone, "
			"and the head after the release"));

	TAutoConsoleVariable<int32> CVarGizmoKeep(TEXT("mwh.Gizmo.KeepWhileOrbiting"), 1,
		TEXT("Head Transform's Translate, Rotate and Uniform Scale: 1: a press beside the gizmo and the dots only turns the view, and the picked region keeps its "
			"gizmo, as in the Creator. 0 (before cycle 8): it lets the region go"));

	/** The number keys 1 to 6 (made on first use: the engine's keys are another module's statics) */
	const TArray<FKey>& DigitKeys()
	{
		static const TArray<FKey> Keys = { EKeys::One, EKeys::Two, EKeys::Three, EKeys::Four, EKeys::Five, EKeys::Six };
		return Keys;
	}
}

void AMwhSculptPlayerController::SetupInputComponent()
{
	Super::SetupInputComponent();
	InputComponent->BindKey(EKeys::LeftMouseButton, IE_Pressed, this, &AMwhSculptPlayerController::OnLeftPressed);
	InputComponent->BindKey(EKeys::RightMouseButton, IE_Pressed, this, &AMwhSculptPlayerController::OnCameraButtonPressed);
	InputComponent->BindKey(EKeys::MiddleMouseButton, IE_Pressed, this, &AMwhSculptPlayerController::OnCameraButtonPressed);
	for (const FKey& Button : { EKeys::LeftMouseButton, EKeys::RightMouseButton, EKeys::MiddleMouseButton })
	{
		InputComponent->BindKey(Button, IE_Released, this, &AMwhSculptPlayerController::OnButtonReleased);
	}
	InputComponent->BindKey(EKeys::MouseScrollUp, IE_Pressed, this, &AMwhSculptPlayerController::OnWheel);
	InputComponent->BindKey(EKeys::MouseScrollDown, IE_Pressed, this, &AMwhSculptPlayerController::OnWheel);
	// The shortcuts: a binding is called at the next tick, once for each press and in the order of all the presses and releases, the mouse's too (a drag let go
	// before Ctrl+Z is over when the Undo comes). The modifiers it finds are those held by then, so they are kept as the key is pressed: Ctrl+Z pressed and let
	// go within one long frame was a plain Z
	for (const FKey& Key : { EKeys::Z, EKeys::Y, EKeys::S, EKeys::H, EKeys::L, EKeys::F, EKeys::X, EKeys::F9, EKeys::Q, EKeys::W, EKeys::E, EKeys::R })
	{
		InputComponent->BindKey(Key, IE_Pressed, this, &AMwhSculptPlayerController::OnShortcutKey);
	}
	for (const FKey& Digit : DigitKeys())
	{
		InputComponent->BindKey(Digit, IE_Pressed, this, &AMwhSculptPlayerController::OnShortcutKey);
	}
	if (GEngine && GEngine->GameViewport)
	{
		GEngine->GameViewport->OnOverrideInputKey().BindUObject(this, &AMwhSculptPlayerController::OnKeyEvent);
	}
}

bool AMwhSculptPlayerController::OnKeyEvent(FInputKeyEventArgs& Event)
{
	// (a key held down goes on as IE_Repeat, which is no shortcut's. What a text box types never comes here: it takes the key itself)
	if (Event.Event == IE_Pressed && !Event.Key.IsMouseButton() && FSlateApplication::IsInitialized())
	{
		// (Slate's state does not know the Cmd key of a browser, the viewport does)
		const FModifierKeysState Held = FSlateApplication::Get().GetModifierKeys();
		FKeyPress& Press = KeyPresses.AddDefaulted_GetRef();
		Press.Key = Event.Key;
		Press.bCtrl = Held.IsControlDown();
		Press.bShift = Held.IsShiftDown();
		Press.bAlt = Held.IsAltDown();
		Press.bCmd = Held.IsCommandDown() || (Event.Viewport && (Event.Viewport->KeyState(EKeys::LeftCommand) || Event.Viewport->KeyState(EKeys::RightCommand)));
	}
	return false;   // (the engine takes every key: it calls the bindings, and keeps which keys are down for a drag, which asks for L, Shift and Ctrl)
}

void AMwhSculptPlayerController::OnShortcutKey(FKey Key)
{
	const int32 Pressed = KeyPresses.IndexOfByPredicate([&Key](const FKeyPress& Press) { return Press.Key == Key; });
	if (Pressed == INDEX_NONE)
	{
		return;   // (no press of its own: the engine makes one of a key that was held already as the page came back to it)
	}
	KeyHeld = KeyPresses[Pressed];
	KeyPresses.RemoveAt(Pressed);
	// (Ctrl with Alt is a keyboard's AltGr, which types a sign)
	const bool bCtrl = KeyHeld.bCtrl && !KeyHeld.bAlt && !KeyHeld.bCmd;
	if (Key == EKeys::Z)
	{
		// the history: Ctrl+Z undoes, Ctrl+Y (and Ctrl+Shift+Z) redoes
		if (bCtrl)
		{
			KeyHeld.bShift ? OnRedoKey() : OnUndoKey();
		}
	}
	else if (Key == EKeys::Y)
	{
		if (bCtrl && !KeyHeld.bShift)
		{
			OnRedoKey();
		}
	}
	else if (Key == EKeys::S)
	{
		bCtrl && !KeyHeld.bShift ? OnSaveKey() : OnToggleSymmetry();
	}
	else if (Key == EKeys::H)
	{
		// the engine's viewport commands Show FPS (Ctrl+Shift+H) and Show Stats (Shift+L); the L key held is also the light drag's modifier
		if (bCtrl && KeyHeld.bShift)
		{
			OnToggleFpsKey();
		}
	}
	else if (Key == EKeys::L)
	{
		if (KeyHeld.bShift && !IsCommandKeyHeld())
		{
			OnToggleStatsKey();
		}
	}
	else if (Key == EKeys::F)
	{
		OnFocusKey();
	}
	else if (Key == EKeys::X)
	{
		// (no key resets the head, as in the Creator: Reset Head is a button of the head tools)
		OnRandomize();
	}
	else if (Key == EKeys::F9)
	{
		// (the engine viewports' Screen Capture)
		TakePicture();
	}
	else if (Key == EKeys::Q || Key == EKeys::W || Key == EKeys::E || Key == EKeys::R)
	{
		// the Creator's Move tool keys: screen space, translate, rotate, uniform scale (Head Transform only; Randomize is on X)
		OnGizmoKey(Key);
	}
	else if (DigitKeys().Contains(Key))
	{
		OnNumberKey(Key);
	}
}

bool AMwhSculptPlayerController::MousePixel(FVector2D& Out) const
{
	if (ScriptPixel.IsSet())
	{
		Out = ScriptPixel.GetValue();
		return true;
	}
	float X = 0.0f, Y = 0.0f;
	if (!GetMousePosition(X, Y))
	{
		return false;
	}
	Out = FVector2D(X, Y);
	return true;
}

int32 AMwhSculptPlayerController::PickHandle(const FVector2D& Pixel) const
{
	// The nearest visible handle whose dot (as the HUD draws it, grown a little as it does under the pointer) the press is on; two
	// handles closer to each other than a few pixels (a hand and its wrist from the front) go to the one nearer the camera
	int32 Best = INDEX_NONE;
	double BestDistance = TNumericLimits<double>::Max();
	float BestDepth = 0.f;
	for (int32 Index = 0; Index < Handles.Num(); ++Index)
	{
		if (!Handles[Index].bVisible)
		{
			continue;
		}
		const double D = FVector2D::Distance(Handles[Index].Screen, Pixel);
		if (D > Handles[Index].Radius + MwhSculpt::PickMargin * UiScale)
		{
			continue;
		}
		const bool bTie = Best != INDEX_NONE && FMath::Abs(D - BestDistance) < 4.0 * UiScale;
		if (Best == INDEX_NONE || (bTie ? Handles[Index].Depth < BestDepth : D < BestDistance))
		{
			Best = Index;
			BestDistance = D;
			BestDepth = Handles[Index].Depth;
		}
	}
	return Best;
}

bool AMwhSculptPlayerController::RayToPlane(const FVector2D& Pixel, const FVector& PlanePoint, const FVector& PlaneNormal, FVector& OutHit) const
{
	FVector Origin, Direction;
	if (!DeprojectScreenPositionToWorld(float(Pixel.X), float(Pixel.Y), Origin, Direction))
	{
		return false;
	}
	const double Along = FVector::DotProduct(Direction, PlaneNormal);
	if (FMath::Abs(Along) < 1.0e-6)
	{
		return false;
	}
	OutHit = Origin + Direction * (FVector::DotProduct(PlanePoint - Origin, PlaneNormal) / Along);
	return true;
}

bool AMwhSculptPlayerController::StartHandleDrag(int32 Gizmo, const FVector2D& Pixel)
{
	AMwhLiveFace* Face = GetFace();
	const bool bLandmark = Panel == EMwhPanel::HeadSculpt;
	// (under a hold, the body's arrival too, it waits: the frozen picture would show nothing of the drag, the hold would not end before the release,
	// and the history takes no step)
	if (!Face || IsHolding() || !Face->BeginDrag(Gizmo, bLandmark))
	{
		return false;
	}
	// the handle moves in the plane through it that faces the camera, as in the Creator's screen-space move
	DragPlanePoint = (bLandmark ? Face->GetLandmarkWorldPositions() : Face->GetGizmoWorldPositions())[Gizmo];
	DragPlaneNormal = OrbitCamera ? OrbitCamera->GetActorForwardVector() : FVector::ForwardVector;
	if (!RayToPlane(Pixel, DragPlanePoint, DragPlaneNormal, DragStartHit))
	{
		DragStartHit = DragPlanePoint;
	}
	return true;
}

void AMwhSculptPlayerController::MoveHandleDrag(const FVector2D& Pixel)
{
	AMwhLiveFace* Face = GetFace();
	FVector Hit;
	if (Face && Face->IsDragging() && RayToPlane(Pixel, DragPlanePoint, DragPlaneNormal, Hit))
	{
		Face->UpdateDrag(Hit - DragStartHit);
	}
}

void AMwhSculptPlayerController::EndHandleDrag()
{
	if (AMwhLiveFace* Face = GetFace())
	{
		Face->EndDrag();
	}
}

FVector2D AMwhSculptPlayerController::BlendItemDirection(int32 Item)
{
	// at 90, 210 and 330 degrees (counter-clockwise, y up), as the Creator lays its three preset items around the handle
	const double Angle = FMath::DegreesToRadians(90.0 + 120.0 * Item);
	return FVector2D(FMath::Cos(Angle), -FMath::Sin(Angle));
}

bool AMwhSculptPlayerController::BlendPresetsReady() const
{
	for (int32 Slot : BlendSlots)
	{
		if (Slot != INDEX_NONE && !LoadedPresets.Contains(Slot) && !FailedBlendPresets.Contains(Slot))
		{
			return false;
		}
	}
	return true;
}

float AMwhSculptPlayerController::BlendCircleRadius(int32 Handle) const
{
	// 9 cm at the handle's depth, in pixels (the camera's field of view is horizontal), within a usable size on screen
	int32 SizeX = 0, SizeY = 0;
	GetViewportSize(SizeX, SizeY);
	const float Min = BlendRadiusMin * UiScale;
	if (!Handles.IsValidIndex(Handle) || !OrbitCamera || SizeX <= 0 || Handles[Handle].Depth <= 1.f)
	{
		return Min * 2.f;
	}
	const double Tan = FMath::Tan(FMath::DegreesToRadians(double(OrbitCamera->GetCameraComponent()->FieldOfView) * 0.5));
	// (the Creator's ring, its items and its clamp all scale with the Manipulator Size: ring scale = gizmo scale x Size x 10, clamp = 9 cm x Size)
	const double Pixels = BlendRadiusCm * FMath::Max(ManipulatorSize, 0.1f) * SizeX * 0.5 / (Tan * Handles[Handle].Depth);
	return FMath::Clamp(float(Pixels), Min, FMath::Max(Min, BlendRadiusMaxOfHeight * float(SizeY)));
}

bool AMwhSculptPlayerController::GetBlendStates(bool bBody, TArray<TSharedPtr<const TArray<uint8>>>& OutStates)
{
	// one shared copy of each slot's state for as long as its preset stays in a slot: the models keep what they read from a state by the address of its
	// copy, and a new copy at every press left about 11 MB of face states behind each time
	TMap<int32, TSharedPtr<const TArray<uint8>>>& Shared = bBody ? BlendBodyStates : BlendFaceStates;
	for (auto It = Shared.CreateIterator(); It; ++It)
	{
		if (!BlendSlots.Contains(It.Key()))
		{
			It.RemoveCurrent();
		}
	}
	bool bAny = false;
	for (int32 Slot : BlendSlots)
	{
		const TObjectPtr<UMwhFacePreset>* Preset = LoadedPresets.Find(Slot);
		const UMwhFacePreset* P = Preset ? Preset->Get() : nullptr;
		const TArray<uint8>* State = !P ? nullptr : bBody ? &P->BodyState : &P->FaceState;
		const bool bHas = State && !State->IsEmpty();
		TSharedPtr<const TArray<uint8>> Copy = Shared.FindRef(Slot);
		if (bHas && !Copy.IsValid())
		{
			Copy = MakeShared<const TArray<uint8>>(*State);
			Shared.Add(Slot, Copy);
		}
		OutStates.Add(bHas ? Copy : TSharedPtr<const TArray<uint8>>());
		bAny |= bHas;
	}
	return bAny;
}

bool AMwhSculptPlayerController::StartBlendDrag(int32 Handle, const FVector2D& Pixel, bool bAllRegions, bool bBoth)
{
	AMwhLiveFace* Face = GetFace();
	if (!Face || IsHolding() || !BlendPresetsReady() || !Handles.IsValidIndex(Handle))
	{
		return false;
	}
	// Shift+Ctrl blends the head and the body, all their regions: the body's steps show the head blended with the same weights, and the head's own edit follows
	// once the body is done
	const bool bBody = Handles[Handle].bBody || bBoth;
	TArray<TSharedPtr<const TArray<uint8>>> States;
	if (!GetBlendStates(bBody, States))
	{
		return false;
	}
	const int32 Region = Handles[Handle].bBody ? Handle - NumFaceHandles : Handle;
	const bool bStarted = bBody ? Face->BeginBodyBlend(bAllRegions || bBoth ? INDEX_NONE : Region, States, BodyBlendOption)
		: Face->BeginBlend(bAllRegions ? INDEX_NONE : Region, States, BlendOption, IsSymmetric());
	if (!bStarted)
	{
		return false;
	}
	TArray<TSharedPtr<const TArray<uint8>>> FaceStates;
	if (bBoth && CVarBlendHeadLive.GetValueOnGameThread() != 0 && GetBlendStates(/*bBody*/ false, FaceStates))
	{
		Face->BlendHeadWithBody(FaceStates, BlendOption, IsSymmetric());
	}
	bBodyBlendDrag = bBody;
	bBlendBoth = bBoth;
	BlendView.bActive = true;
	BlendView.bBody = bBody;
	BlendView.Center = Handles[Handle].Screen;
	BlendView.Handle = BlendView.Center;
	BlendView.Grab = CVarBlendFromPress.GetValueOnGameThread() ? Pixel - BlendView.Center : FVector2D::ZeroVector;
	BlendView.Radius = BlendCircleRadius(Handle);
	BlendView.Weights = { 0.f, 0.f, 0.f };
	UE_LOGF(LogMwhSculpt, Display, "MWH blend start handle=%d kind=%ls region=%d all=%d both=%d radius=%.1f", Handle, Handles[Handle].bBody ? TEXT("body") : TEXT("face"),
		Region, bAllRegions ? 1 : 0, bBoth ? 1 : 0, BlendView.Radius);
	return true;
}

void AMwhSculptPlayerController::MoveBlendDrag(const FVector2D& Pixel)
{
	AMwhLiveFace* Face = GetFace();
	if (!Face || !(bBodyBlendDrag ? Face->IsBodyBlending() : Face->IsBlending()))
	{
		return;
	}
	FVector2D Offset = Pixel - BlendView.Center - BlendView.Grab;
	const double Dist = Offset.Size();
	if (Dist > BlendView.Radius)
	{
		Offset *= BlendView.Radius / Dist;
	}
	BlendView.Handle = BlendView.Center + Offset;
	// weights as the Creator's blend circle gives them: the two presets either side of the direction share the radius
	// fraction by angle (the first preset straight up, the second 120 degrees on, counter-clockwise)
	TArray<float> Weights = { 0.f, 0.f, 0.f };
	const double Ratio = FMath::Clamp(Dist / BlendView.Radius, 0.0, 1.0);
	if (Dist > BlendDeadZone * BlendView.Radius)
	{
		const double X = -Offset.Y;   // towards the first preset
		const double Y = -Offset.X;   // 90 degrees on, towards the second
		const double Turn = (FMath::Atan2(Y, X) + 2.0 * PI) / (2.0 * PI) * 3.0;
		const int32 Index = int32(Turn);
		const double Delta = Turn - double(Index);
		Weights[Index % 3] = float((1.0 - Delta) * Ratio);
		Weights[(Index + 1) % 3] = float(Delta * Ratio);
	}
	BlendView.Weights = Weights;
	bBodyBlendDrag ? Face->UpdateBodyBlend(Weights) : Face->UpdateBlend(Weights);
}

void AMwhSculptPlayerController::EndBlendDrag()
{
	if (AMwhLiveFace* Face = GetFace())
	{
		bBodyBlendDrag ? Face->EndBodyBlend() : Face->EndBlend();
	}
	// (Shift+Ctrl: the face follows with the same weights once the body's blend is committed; TickBlendBoth)
	if (bBlendBoth && BlendView.Weights.ContainsByPredicate([](float W) { return W > 0.f; }))
	{
		PendingFaceBlend = BlendView.Weights;
	}
	// (and the camera follows the head once both are in: a shorter body puts the head lower in the picture)
	if (bBlendBoth)
	{
		bReframeAfterBlendBoth = true;
	}
	BlendView.bActive = false;
	bBodyBlendDrag = false;
	bBlendBoth = false;
	TickBlendBoth();
}

void AMwhSculptPlayerController::TickBlendBoth()
{
	AMwhLiveFace* Face = GetFace();
	if (!PendingFaceBlend.IsSet() || !Face || Face->IsBodyEditing() || !Face->CanTakeEdit() || !BlendPresetsReady())
	{
		return;
	}
	// (the models take their edits one after the other: the face's blend, queued now, starts from the face as the body's commit leaves it)
	if (CVarBlendFaceAtOnce.GetValueOnGameThread() == 0 && Face->IsBusy())
	{
		return;
	}
	TArray<TSharedPtr<const TArray<uint8>>> States;
	GetBlendStates(/*bBody*/ false, States);
	const TArray<float> Weights = PendingFaceBlend.GetValue();
	PendingFaceBlend.Reset();
	if (Face->BeginBlend(INDEX_NONE, States, BlendOption, IsSymmetric()))
	{
		Face->UpdateBlend(Weights);
		Face->EndBlend();
		UE_LOGF(LogMwhSculpt, Display, "MWH blend both: the face follows the body (%.2f %.2f %.2f)", Weights[0], Weights[1], Weights[2]);
	}
}

void AMwhSculptPlayerController::OnLeftPressed()
{
	FVector2D Pixel;
	if (IsScriptRunning() || Mode != EMode::None || !MousePixel(Pixel) || IsOverUi())
	{
		return;
	}
	LastPixel = Pixel;
	PressPixel = Pixel;
	PressHistoryFrom = NextHistoryId;
	DragButton = EKeys::LeftMouseButton;
	// the Creator's Orbit Selection (Ctrl + Alt + left click), and its light drag (L held + left-drag turns the light rig)
	const bool bCtrl = IsInputKeyDown(EKeys::LeftControl) || IsInputKeyDown(EKeys::RightControl);
	const bool bAlt = IsInputKeyDown(EKeys::LeftAlt) || IsInputKeyDown(EKeys::RightAlt);
	if (bCtrl && bAlt)
	{
		if (OrbitSelection(Pixel))
		{
			BeginCameraDrag(EMode::Orbit);
		}
		return;
	}
	if (IsInputKeyDown(EKeys::L))
	{
		Mode = EMode::Light;
		LightDragStartX = float(Pixel.X);
		LightDragStartRotation = GetLightRotation();
		return;
	}
	// (Alt turns the left button into the camera's, over a handle too: the Creator's viewport, Alt + left-drag orbits; so does the frozen picture of a
	// hold, which shows no handle)
	const bool bHandles = !bAlt && AreHandlesDrawn();
	// Head Transform's Translate, Rotate and Scale modes: a press on the selected region's gizmo takes a part of it; a press on a dot selects
	// that region (the gizmo comes up on it); a press on nothing orbits, and the region keeps its gizmo (the Creator's tool takes a press only where it
	// hits a manipulator: UMetaHumanCharacterEditorMeshEditingTool::HitTest)
	if (bHandles && Panel == EMwhPanel::Sculpt && GizmoMode != EGizmoMode::ScreenSpace)
	{
		const int32 Part = PickGizmoPart(Pixel);
		if (Part != INDEX_NONE)
		{
			PressStep = GizmoMode == EGizmoMode::Translate ? TEXT("Translate Head Region") : GizmoMode == EGizmoMode::Rotate ? TEXT("Rotate Head Region") : TEXT("Scale Head Region");
			PressPart = Part;
			// (as a dot's press: while the last edit is still being committed it waits, and the part stays lit)
			GizmoView.Active = Part;
			Mode = StartGizmoDrag(Part, Pixel) ? EMode::Transform : EMode::PendingTransform;
			return;
		}
		const int32 Picked = PickHandle(Pixel);
		if (Picked != INDEX_NONE)
		{
			SelectedGizmo = Picked;
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_GIZMO_SELECT region=%d"), Picked));
			return;
		}
		if (CVarGizmoKeep.GetValueOnGameThread() == 0)
		{
			SelectedGizmo = INDEX_NONE;
		}
	}
	// Head Sculpt with Ctrl held: a click on a landmark removes it, a click on the face adds one where the pointer is; beside the face there is nothing to
	// take, and the press orbits as without Ctrl (the Creator's)
	if (bHandles && bCtrl && Panel == EMwhPanel::HeadSculpt)
	{
		if (!ToggleLandmark(Pixel))
		{
			BeginCameraDrag(EMode::Orbit);
		}
		return;
	}
	const int32 Gizmo = bHandles ? PickHandle(Pixel) : INDEX_NONE;
	if (Gizmo != INDEX_NONE)
	{
		const bool bBlendPanel = Panel == EMwhPanel::Blend;
		// (which handle the press took, and how far from its centre: a press that orbits where a handle was lit can be traced)
		UE_LOGF(LogMwhSculpt, Display, "MWH press handle=%d kind=%ls at=(%.0f,%.0f) off=%.1f px radius=%.1f", Gizmo, IsBodyHandle(Gizmo) ? TEXT("body") : TEXT("face"),
			Pixel.X, Pixel.Y, FVector2D::Distance(Handles[Gizmo].Screen, Pixel), Handles[Gizmo].Radius);
		// a blend with nothing to blend towards does nothing: say so, where the visitor is looking, and what to do
		if (bBlendPanel && !HasBlendPreset())
		{
			ShowToast(TEXT("Put a preset in one of the three slots first, then drag a handle towards it."));
			return;
		}
		PressGizmo = Gizmo;
		bBlendDrag = bBlendPanel;
		// the Creator's modifiers: Shift blends every region of the handle's kind, Shift+Ctrl the head and the body together
		const bool bShift = IsInputKeyDown(EKeys::LeftShift) || IsInputKeyDown(EKeys::RightShift);
		bBodyBlendDrag = bBlendDrag && (IsBodyHandle(Gizmo) || (bShift && bCtrl));
		bBlendBoth = bBlendDrag && bShift && bCtrl;
		if (bBlendBoth)
		{
			BlendBothEyes = EyesOnActor();
		}
		PressStep = bBlendDrag ? TEXT("Blend") : Panel == EMwhPanel::HeadSculpt ? TEXT("Move Face Landmark") : TEXT("Head Transform");
		const bool bStarted = bBlendDrag ? StartBlendDrag(Gizmo, Pixel, bShift || (bBlendAllRegions && !IsBodyHandle(Gizmo)), bBlendBoth)
			: StartHandleDrag(Gizmo, Pixel);
		if (bBlendDrag)
		{
			AskForBlendPresets();
		}
		Mode = bStarted ? EMode::Handle : EMode::PendingHandle;
		if (!bStarted && !bBlendDrag)
		{
			// (it starts as soon as the face takes it: what holds it is in the log, and again if the release comes first)
			if (const AMwhLiveFace* Face = GetFace())
			{
				MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_DRAG_WAIT handle=%d reason=%s"), Gizmo, *Face->GetDragBlock()));
			}
		}
		if (!bStarted && bBodyBlendDrag)
		{
			const AMwhLiveFace* Face = GetFace();
			if (Face && Face->GetBodyStatus() != AMwhLiveFace::EBodyStatus::Ready)
			{
				ShowToast(TEXT("The body is still loading. The handle works as soon as it has."));
			}
		}
	}
	else
	{
		// the background: orbit, whatever else is held (the Creator's left-drag: its ShouldOrbitCamera is always true; Shift is its blend
		// modifier, not a camera one, and Ctrl has no pan: that is the middle button)
		BeginCameraDrag(EMode::Orbit);
	}
}

bool AMwhSculptPlayerController::ToggleLandmark(const FVector2D& Pixel)
{
	AMwhLiveFace* Face = GetFace();
	if (!Face || Panel != EMwhPanel::HeadSculpt || !AreHandlesDrawn())
	{
		return false;
	}
	// (a click beside the face, or on an eye, adds nothing: no step, and the Redo steps stay)
	const int32 Landmark = PickHandle(Pixel);
	FVector RayOrigin, RayDirection, Vertex, Normal;
	if (Landmark == INDEX_NONE && !(DeprojectScreenPositionToWorld(float(Pixel.X), float(Pixel.Y), RayOrigin, RayDirection) && Face->PickFaceVertex(RayOrigin, RayDirection, Vertex, Normal)))
	{
		return false;
	}
	if (FaceEditWaits([this, Pixel]() { ToggleLandmark(Pixel); }))
	{
		return true;
	}
	BeginEdit(TEXT("Change Face Landmarks"), true);
	if (Landmark != INDEX_NONE)
	{
		Face->RemoveLandmark(Landmark);
	}
	else
	{
		Face->AddLandmarkAtRay(RayOrigin, RayDirection);
	}
	return true;
}

bool AMwhSculptPlayerController::FaceEditWaits(TFunction<void()> Again)
{
	const AMwhLiveFace* Face = GetFace();
	if (IsHoldClosed())
	{
		// (under the frozen picture of a preset or an import it would land unseen on the character after it, with no Undo step)
		return true;
	}
	if (IsHolding() && !IsHoldQuiet())
	{
		EndHold(TEXT("edited beside a failure"), /*bWhole*/ false);   // (as BeginEdit, which such an edit comes to once the face takes it)
	}
	if (Face && Face->CanTakeEdit() && !IsHolding())
	{
		return false;
	}
	if (Face && Face->GetStatus() == AMwhLiveFace::EStatus::Ready && !Face->IsDragging())
	{
		WaitingEdit = MoveTemp(Again);
		WaitingEditSince = FPlatformTime::Seconds();
		bWaitingAfterHistory = IsHistoryQueued();
	}
	return true;
}

void AMwhSculptPlayerController::TickWaitingEdit()
{
	if (!WaitingEdit || (bWaitingAfterHistory && IsHistoryQueued()))
	{
		return;
	}
	const AMwhLiveFace* Face = GetFace();
	if (Face && Face->CanTakeEdit() && !IsHolding())
	{
		TFunction<void()> Again = MoveTemp(WaitingEdit);
		WaitingEdit = nullptr;
		const TGuardValue<bool> Waited(bWaitedStep, true);
		Again();
	}
	else if (FPlatformTime::Seconds() - WaitingEditSince > 5.0)
	{
		// (a commit takes a fraction of a second: this one does not end, and an edit much later would surprise)
		WaitingEdit = nullptr;
	}
}

void AMwhSculptPlayerController::TakePressStep()
{
	const AMwhLiveFace* Face = GetFace();
	if (PressStep.IsEmpty() || !Face)
	{
		return;
	}
	const bool bBlending = Mode == EMode::Handle && bBlendDrag;
	if (bBlending ? BlendView.Weights.ContainsByPredicate([](float W) { return W > 0.f; }) : Face->HasDragChange())
	{
		const FString Label = MoveTemp(PressStep);
		PressStep.Reset();
		BeginEdit(Label, /*bGeometry*/ true);
	}
}

void AMwhSculptPlayerController::DropHeldEdits()
{
	if (IsHandleHeld())
	{
		EndPointerDrag();
	}
	DropEmptyStep();   // (now: by TickHistory's turn the last step is the preset's or the import's that this makes way for, and that one would go)
	WaitingEdit = nullptr;
	PendingFaceBlend.Reset();
	PresetBlend.Reset();
	bReframeAfterBlendBoth = false;
}

void AMwhSculptPlayerController::BeginCameraDrag(EMode DragMode)
{
	Mode = DragMode;
	bCameraFramed = false;
	SmoothCamera();
}

void AMwhSculptPlayerController::EndPointerDrag()
{
	const bool bHeld = IsHandleHeld();
	if (Mode == EMode::Transform)
	{
		FVector2D Pixel;
		if (MousePixel(Pixel))
		{
			MoveGizmoDrag(Pixel);
		}
		TakePressStep();
		EndGizmoDrag();
	}
	else if (Mode == EMode::Handle)
	{
		FVector2D Pixel;
		if (MousePixel(Pixel))
		{
			bBlendDrag ? MoveBlendDrag(Pixel) : MoveHandleDrag(Pixel);
		}
		TakePressStep();
		bBlendDrag ? EndBlendDrag() : EndHandleDrag();
	}
	else if (Mode == EMode::PendingTransform)
	{
		GizmoView.Active = INDEX_NONE;
	}
	else if (Mode == EMode::PendingHandle)
	{
		if (const AMwhLiveFace* Face = GetFace())
		{
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_DRAG_DROPPED handle=%d reason=%s"), PressGizmo, *Face->GetDragBlock()));
		}
		bBodyBlendDrag = false;
		bBlendBoth = false;
	}
	if (bHeld)
	{
		// (step=0: nothing had changed, so no Undo step was taken)
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HANDLE_RELEASE mode=%d step=%d undo=%d redo=%d"), int32(Mode), PressStep.IsEmpty() ? 1 : 0, UndoStack.Num(), RedoStack.Num()));
	}
	PressStep.Reset();
	Mode = EMode::None;
	DragButton = FKey();
	TraceFrame = 0;
	HandlesLogAfter = FPlatformTime::Seconds() + 1.0;
}

void AMwhSculptPlayerController::OnButtonReleased(FKey Button)
{
	if (Mode != EMode::None && DragButton == Button)
	{
		EndPointerDrag();
	}
}

void AMwhSculptPlayerController::OnCameraButtonPressed(FKey Button)
{
	// the Creator's mouse map: the right button zooms (drag up to go closer), the middle one pans
	FVector2D Pixel;
	if (!IsScriptRunning() && Mode == EMode::None && MousePixel(Pixel) && !IsOverUi())
	{
		LastPixel = Pixel;
		DragButton = Button;
		BeginCameraDrag(Button == EKeys::RightMouseButton ? EMode::Zoom : EMode::Pan);
	}
}

void AMwhSculptPlayerController::OnWheel(FKey Key)
{
	// (one step per notch, in the frame it arrives: the goal and the shown camera together. Not with a handle held: its drag follows the pointer's ray from
	// the camera, and would pull the face along with it; the keys below that move the camera wait for its release too)
	if (!IsOverUi() && !IsScriptRunning() && !IsHandleHeld())
	{
		const bool bIn = Key == EKeys::MouseScrollUp;
		// (the wheel's own limits: a view the right drag brought closer or took further away stays there, until the wheel turns the other way)
		auto Step = [bIn](float Cm)
		{
			return bIn ? FMath::Max(Cm * WheelStep, FMath::Min(Cm, MwhSculpt::MinDistance)) : FMath::Min(Cm / WheelStep, FMath::Max(Cm, MwhSculpt::MaxDistance));
		};
		Distance = Step(Distance);
		ViewDistance = Step(ViewDistance);
		bCameraFramed = false;
		SmoothCamera();
	}
}

void AMwhSculptPlayerController::OnFocusKey()
{
	// The Creator's F: the point Orbit Selection has just picked; then the face, the whole body and that point in turn; the face from any other framing
	if (IsScriptRunning() || IsCommandKeyHeld() || IsHandleHeld())
	{
		return;
	}
	BeginCameraEdit(TEXT("Camera"));
	const bool bToPoint = SelectedPoint.IsSet() && (bPointToFrame || Framing == EMwhFraming::Body);
	bPointToFrame = false;
	if (bToPoint)
	{
		FramePoint();
		return;
	}
	// turned to the front, as the Creator's F (FocusOnSelectedFrame with bInRotate); the body fetched first if it is not there
	FocusFrame(Framing == EMwhFraming::Face);
}

void AMwhSculptPlayerController::OnNumberKey(FKey Key)
{
	const int32 Number = DigitKeys().IndexOfByKey(Key) + 1;
	if (IsScriptRunning())
	{
		return;
	}
	const bool bCtrl = KeyHeld.bCtrl || KeyHeld.bCmd, bAlt = KeyHeld.bAlt, bShift = KeyHeld.bShift;
	if (bCtrl || bAlt)
	{
		// The Creator's camera bookmarks (Ctrl + 1..4 stores, 1..4 goes back). The plain digits are the framings here, so going back is
		// Alt + digit, and the store is the Creator's Ctrl + digit or Shift + Alt + digit (a browser takes Ctrl + digit for its tabs)
		if (Number <= 4)
		{
			OnBookmarkKey(Number - 1, bCtrl || bShift);
		}
		else if (bAlt && !bCtrl && !bShift && Number <= 6)
		{
			// the editor's Alt+5 Detail Lighting and Alt+6 Lighting Only; its Alt+4, back to Lit, is a stored view here, so the same key again goes back
			const int32 Wanted = Number == 5 ? 2 : 3;
			SetViewMode(GetViewMode() == Wanted ? 0 : Wanted);
		}
		return;
	}
	// the old web Creator's: 1 Face, 2 Head, 3 Chest, 4 Torso, 5 Body, 6 Feet
	static const EMwhFraming Keys[] = { EMwhFraming::FaceClose, EMwhFraming::Face, EMwhFraming::Chest, EMwhFraming::UpperBody, EMwhFraming::Body, EMwhFraming::Feet };
	AMwhLiveFace* Face = GetFace();
	if (!Face || Number < 1 || Number > 6 || IsHandleHeld())
	{
		return;
	}
	const EMwhFraming Wanted = Keys[Number - 1];
	if (Wanted != EMwhFraming::Face && Wanted != EMwhFraming::FaceClose && Face->GetBodyStatus() != AMwhLiveFace::EBodyStatus::Ready && !Face->IsEarly())
	{
		// the body is not there yet: fetched, and the framing of the whole body follows once it is
		FocusFrame(true);
		return;
	}
	bBodyFramePending = false;
	bBodyFrameRotate = false;
	BeginCameraEdit(TEXT("Camera"));
	FrameView(Wanted);
}

void AMwhSculptPlayerController::OnBookmarkKey(int32 Slot, bool bStore)
{
	if (IsScriptRunning() || !Bookmarks.IsValidIndex(Slot))
	{
		return;
	}
	UE_LOGF(LogMwhSculpt, Display, "MWH bookmark %d %ls", Slot + 1, bStore ? TEXT("stored") : Bookmarks[Slot].IsSet() ? TEXT("recalled") : TEXT("empty"));
	if (bStore)
	{
		Bookmarks[Slot] = FBookmark{ Target, Yaw, Pitch, Distance, GetLensFov() };
		ShowToast(FString::Printf(TEXT("View %d saved. Press Alt+%d to come back to it."), Slot + 1, Slot + 1), 2.0);
	}
	else if (Bookmarks[Slot].IsSet() && !IsHandleHeld())
	{
		BeginCameraEdit(TEXT("Camera"));
		Target = Bookmarks[Slot]->Target;
		Yaw = Bookmarks[Slot]->Yaw;
		Pitch = Bookmarks[Slot]->Pitch;
		Distance = Bookmarks[Slot]->Distance;
		bCameraFramed = false;
		bAbsoluteCamera = false;
		SmoothCamera();
		if (!FMath::IsNearlyEqual(GetLensFov(), Bookmarks[Slot]->LensFov, 1.0e-3f))
		{
			// (the lens it was stored with. The view is there at once then, as the Creator's: gliding, the new lens would first show the old place)
			FieldOfView = Bookmarks[Slot]->LensFov;
			MwhSculpt::CVarEditFov->Set(FieldOfView, ECVF_SetByCode);
			SnapCamera();
		}
	}
}

bool AMwhSculptPlayerController::IsCommandKeyHeld() const
{
	return KeyHeld.bCtrl || KeyHeld.bCmd || KeyHeld.bAlt;
}

void AMwhSculptPlayerController::OnRandomize()
{
	// (only while a tool with the face's handles is open: from any other tool the key would change a head nobody is working on)
	if (!IsScriptRunning() && !IsCommandKeyHeld() && !IsHandleHeld() && AreHandlesShown())
	{
		RandomizeFace();
	}
}

void AMwhSculptPlayerController::OnToggleSymmetry()
{
	if (IsScriptRunning() || IsCommandKeyHeld())
	{
		return;
	}
	SetSymmetric(!IsSymmetric());
	// (the check box is on the Head tools' panels alone: said here, as the key works on every panel)
	ShowToast(IsSymmetric() ? TEXT("Symmetric Manipulation on") : TEXT("Symmetric Manipulation off"), 1.5);
}
