// The controller's mouse and keys: the Creator's mouse map (left-drag orbits or drags a handle, middle or Shift+left pans, right-drag and
// the wheel zoom), the handles' drags of the Sculpt and Blend panels, and the keys (F, the digits, X, Backspace, S, Q W E R, the history's).
// The rest of the controller is MwhSculptPlayerController.cpp.
#include "MwhSculptPlayerController.h"
#include "MwhSculptInternal.h"

#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Components/InputComponent.h"
#include "HAL/PlatformTime.h"
#include "InputCoreTypes.h"
#include "MwhLiveFace.h"
#include "MwhPage.h"

namespace
{
	// The blend circle: 9 cm round the handle in the plane facing the camera (the Creator's Head & Body blend tool: its ancestry circle
	// radius 9 at manipulator size 1), kept between these on a 1080-line screen; the radius fraction below which nothing blends
	constexpr float BlendRadiusCm = 9.f;
	constexpr float BlendRadiusMin = 40.f;
	constexpr float BlendRadiusMaxOfHeight = 0.6f;
	constexpr float BlendDeadZone = 0.02f / 3.f;

	/** The wheel: a tenth of the distance per notch */
	constexpr float WheelStep = 0.9f;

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
	InputComponent->BindKey(EKeys::F, IE_Pressed, this, &AMwhSculptPlayerController::OnFocusKey);
	for (const FKey& Digit : DigitKeys())
	{
		InputComponent->BindKey(Digit, IE_Pressed, this, &AMwhSculptPlayerController::OnNumberKey);
	}
	InputComponent->BindKey(EKeys::MouseScrollUp, IE_Pressed, this, &AMwhSculptPlayerController::OnWheel);
	InputComponent->BindKey(EKeys::MouseScrollDown, IE_Pressed, this, &AMwhSculptPlayerController::OnWheel);
	// the Creator's Move tool keys, Q W E R: screen space, translate, rotate, uniform scale (Head Transform only; Randomize is on X)
	for (const FKey& Key : { EKeys::Q, EKeys::W, EKeys::E, EKeys::R })
	{
		InputComponent->BindKey(Key, IE_Pressed, this, &AMwhSculptPlayerController::OnGizmoKey);
	}
	InputComponent->BindKey(EKeys::X, IE_Pressed, this, &AMwhSculptPlayerController::OnRandomize);
	InputComponent->BindKey(EKeys::BackSpace, IE_Pressed, this, &AMwhSculptPlayerController::OnReset);
	InputComponent->BindKey(EKeys::Delete, IE_Pressed, this, &AMwhSculptPlayerController::OnReset);
	InputComponent->BindKey(EKeys::S, IE_Pressed, this, &AMwhSculptPlayerController::OnToggleSymmetry);
	// the history: Ctrl+Z undoes, Ctrl+Y (and Ctrl+Shift+Z) redoes
	InputComponent->BindKey(FInputChord(EKeys::Z, /*Shift*/ false, /*Ctrl*/ true, /*Alt*/ false, /*Cmd*/ false), IE_Pressed, this, &AMwhSculptPlayerController::OnUndoKey);
	InputComponent->BindKey(FInputChord(EKeys::Y, false, true, false, false), IE_Pressed, this, &AMwhSculptPlayerController::OnRedoKey);
	InputComponent->BindKey(FInputChord(EKeys::Z, true, true, false, false), IE_Pressed, this, &AMwhSculptPlayerController::OnRedoKey);
	// the engine's viewport commands Show FPS (Ctrl+Shift+H) and Show Stats (Shift+L); the L key held is also the light drag's modifier, which a chord leaves alone
	InputComponent->BindKey(FInputChord(EKeys::H, /*Shift*/ true, /*Ctrl*/ true, false, false), IE_Pressed, this, &AMwhSculptPlayerController::OnToggleFpsKey);
	InputComponent->BindKey(FInputChord(EKeys::L, /*Shift*/ true, /*Ctrl*/ false, false, false), IE_Pressed, this, &AMwhSculptPlayerController::OnToggleStatsKey);
}

bool AMwhSculptPlayerController::MousePixel(FVector2D& Out) const
{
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
	if (!Face || !Face->BeginDrag(Gizmo, bLandmark))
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
		if (Slot != INDEX_NONE && !LoadedPresets.Contains(Slot))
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

bool AMwhSculptPlayerController::GetBlendStates(bool bBody, TArray<TSharedPtr<const TArray<uint8>>>& OutStates) const
{
	bool bAny = false;
	for (int32 Slot : BlendSlots)
	{
		const TObjectPtr<UMwhFacePreset>* Preset = LoadedPresets.Find(Slot);
		const UMwhFacePreset* P = Preset ? Preset->Get() : nullptr;
		const TArray<uint8>* State = !P ? nullptr : bBody ? &P->BodyState : &P->FaceState;
		const bool bHas = State && !State->IsEmpty();
		OutStates.Add(bHas ? MakeShared<TArray<uint8>>(*State) : TSharedPtr<const TArray<uint8>>());
		bAny |= bHas;
	}
	return bAny;
}

bool AMwhSculptPlayerController::StartBlendDrag(int32 Handle, const FVector2D& Pixel, bool bAllRegions, bool bBoth)
{
	AMwhLiveFace* Face = GetFace();
	if (!Face || !BlendPresetsReady() || !Handles.IsValidIndex(Handle))
	{
		return false;
	}
	// Shift+Ctrl blends the head and the body: the body live (its regions all), the face with the same weights once the body is done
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
	bBodyBlendDrag = bBody;
	bBlendBoth = bBoth;
	BlendView.bActive = true;
	BlendView.bBody = bBody;
	BlendView.Center = Handles[Handle].Screen;
	BlendView.Handle = BlendView.Center;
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
	FVector2D Offset = Pixel - BlendView.Center;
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
}

void AMwhSculptPlayerController::TickBlendBoth()
{
	AMwhLiveFace* Face = GetFace();
	if (!PendingFaceBlend.IsSet() || !Face || Face->IsBusy() || Face->IsBodyEditing() || Face->IsDragging() || !BlendPresetsReady())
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
	DragButton = EKeys::LeftMouseButton;
	// the Creator's Orbit Selection (Ctrl + Alt + left click), and its light drag (L held + left-drag turns the light rig)
	const bool bCtrl = IsInputKeyDown(EKeys::LeftControl) || IsInputKeyDown(EKeys::RightControl);
	const bool bAlt = IsInputKeyDown(EKeys::LeftAlt) || IsInputKeyDown(EKeys::RightAlt);
	if (bCtrl && bAlt)
	{
		OrbitSelection(Pixel);
		return;
	}
	if (IsInputKeyDown(EKeys::L))
	{
		Mode = EMode::Light;
		LightDragStartX = float(Pixel.X);
		LightDragStartRotation = GetLightRotation();
		return;
	}
	// (Alt turns the left button into the camera's, over a handle too: the Creator's viewport, Alt + left-drag orbits)
	// Head Transform's Translate, Rotate and Scale modes: a press on the selected region's gizmo takes a part of it; a press on a dot selects
	// that region (the gizmo comes up on it); a press on nothing lets the selection go and orbits as ever
	if (!bAlt && Panel == EMwhPanel::Sculpt && GizmoMode != EGizmoMode::ScreenSpace)
	{
		const int32 Part = PickGizmoPart(Pixel);
		if (Part != INDEX_NONE)
		{
			BeginEdit(GizmoMode == EGizmoMode::Translate ? TEXT("Translate Head Region") : GizmoMode == EGizmoMode::Rotate ? TEXT("Rotate Head Region") : TEXT("Scale Head Region"), true);
			if (StartGizmoDrag(Part, Pixel))
			{
				Mode = EMode::Transform;
			}
			return;
		}
		const int32 Picked = PickHandle(Pixel);
		if (Picked != INDEX_NONE)
		{
			SelectedGizmo = Picked;
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_GIZMO_SELECT region=%d"), Picked));
			return;
		}
		SelectedGizmo = INDEX_NONE;
	}
	// Head Sculpt with Ctrl held: a click on a landmark removes it, a click on the face adds one where the pointer is
	if (!bAlt && bCtrl && Panel == EMwhPanel::HeadSculpt)
	{
		if (AMwhLiveFace* Face = GetFace())
		{
			const int32 Landmark = PickHandle(Pixel);
			FVector RayOrigin, RayDirection;
			if (Landmark != INDEX_NONE || DeprojectScreenPositionToWorld(float(Pixel.X), float(Pixel.Y), RayOrigin, RayDirection))
			{
				BeginEdit(TEXT("Change Face Landmarks"), true);
				if (Landmark != INDEX_NONE)
				{
					Face->RemoveLandmark(Landmark);
				}
				else
				{
					Face->AddLandmarkAtRay(RayOrigin, RayDirection);
				}
			}
		}
		return;
	}
	const int32 Gizmo = !bAlt && AreHandlesShown() ? PickHandle(Pixel) : INDEX_NONE;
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
			if (const AMwhLiveFace* Live = GetFace())
			{
				BlendBothEyes = Live->GetEyesCenter();
			}
		}
		BeginEdit(bBlendDrag ? TEXT("Blend") : Panel == EMwhPanel::HeadSculpt ? TEXT("Move Face Landmark") : TEXT("Head Transform"), true);
		const bool bStarted = bBlendDrag ? StartBlendDrag(Gizmo, Pixel, bShift || (bBlendAllRegions && !IsBodyHandle(Gizmo)), bBlendBoth)
			: StartHandleDrag(Gizmo, Pixel);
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

void AMwhSculptPlayerController::BeginCameraDrag(EMode DragMode)
{
	Mode = DragMode;
	bCameraFramed = false;
	SmoothCamera();
}

void AMwhSculptPlayerController::EndPointerDrag()
{
	if (Mode == EMode::Transform)
	{
		FVector2D Pixel;
		if (MousePixel(Pixel))
		{
			MoveGizmoDrag(Pixel);
		}
		EndGizmoDrag();
	}
	else if (Mode == EMode::Handle)
	{
		FVector2D Pixel;
		if (MousePixel(Pixel))
		{
			bBlendDrag ? MoveBlendDrag(Pixel) : MoveHandleDrag(Pixel);
		}
		bBlendDrag ? EndBlendDrag() : EndHandleDrag();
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
	// (one step per notch, in the frame it arrives: the goal and the shown camera together)
	if (!IsOverUi() && !IsScriptRunning())
	{
		const bool bIn = Key == EKeys::MouseScrollUp;
		auto Step = [bIn](float Cm) { return FMath::Clamp(bIn ? Cm * WheelStep : Cm / WheelStep, MwhSculpt::MinDistance, MwhSculpt::MaxDistance); };
		Distance = Step(Distance);
		ViewDistance = Step(ViewDistance);
		bCameraFramed = false;
		SmoothCamera();
	}
}

void AMwhSculptPlayerController::OnFocusKey()
{
	// The Creator's F: the face, then the body, then the face again (in the preview: its framings in turn)
	if (IsScriptRunning())
	{
		return;
	}
	BeginCameraEdit(TEXT("Camera"));
	if (Panel == EMwhPanel::Preview)
	{
		FrameView(Framing == EMwhFraming::Face ? EMwhFraming::Body : EMwhFraming::Face);
		return;
	}
	// turned to the front, as the Creator's F (FocusOnSelectedFrame with bInRotate); the body fetched first if it is not there
	FocusFrame(!bFocusBody);
}

void AMwhSculptPlayerController::OnNumberKey(FKey Key)
{
	const int32 Number = DigitKeys().IndexOfByKey(Key) + 1;
	if (IsScriptRunning())
	{
		return;
	}
	const bool bCtrl = IsInputKeyDown(EKeys::LeftControl) || IsInputKeyDown(EKeys::RightControl) || IsInputKeyDown(EKeys::LeftCommand) || IsInputKeyDown(EKeys::RightCommand);
	const bool bAlt = IsInputKeyDown(EKeys::LeftAlt) || IsInputKeyDown(EKeys::RightAlt);
	const bool bShift = IsInputKeyDown(EKeys::LeftShift) || IsInputKeyDown(EKeys::RightShift);
	if (bCtrl || bAlt)
	{
		// The Creator's camera bookmarks (Ctrl + 1..4 stores, 1..4 goes back). The plain digits are the framings here, so going back is
		// Alt + digit, and the store is the Creator's Ctrl + digit or Shift + Alt + digit (a browser takes Ctrl + digit for its tabs)
		if (Number <= 4)
		{
			OnBookmarkKey(Number - 1, bCtrl || bShift);
		}
		return;
	}
	// the old web Creator's: 1 Face, 2 Head, 3 Chest, 4 Torso, 5 Body, 6 Feet
	static const EMwhFraming Keys[] = { EMwhFraming::FaceClose, EMwhFraming::Face, EMwhFraming::Chest, EMwhFraming::UpperBody, EMwhFraming::Body, EMwhFraming::Feet };
	AMwhLiveFace* Face = GetFace();
	if (!Face || Number < 1 || Number > 6)
	{
		return;
	}
	const EMwhFraming Wanted = Keys[Number - 1];
	if (Wanted != EMwhFraming::Face && Wanted != EMwhFraming::FaceClose && Face->GetBodyStatus() != AMwhLiveFace::EBodyStatus::Ready)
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
		Bookmarks[Slot] = FBookmark{ Target, Yaw, Pitch, Distance };
		ShowToast(FString::Printf(TEXT("View %d saved. Press Alt+%d to come back to it."), Slot + 1, Slot + 1), 2.0);
	}
	else if (Bookmarks[Slot].IsSet())
	{
		BeginCameraEdit(TEXT("Camera"));
		Target = Bookmarks[Slot]->Target;
		Yaw = Bookmarks[Slot]->Yaw;
		Pitch = Bookmarks[Slot]->Pitch;
		Distance = Bookmarks[Slot]->Distance;
		bCameraFramed = false;
		bAbsoluteCamera = false;
		SmoothCamera();
	}
}

void AMwhSculptPlayerController::OnRandomize()
{
	if (!IsScriptRunning())
	{
		RandomizeFace();
	}
}

void AMwhSculptPlayerController::OnReset()
{
	if (!IsScriptRunning())
	{
		ResetFace();
	}
}

void AMwhSculptPlayerController::OnToggleSymmetry()
{
	SetSymmetric(!IsSymmetric());
}
