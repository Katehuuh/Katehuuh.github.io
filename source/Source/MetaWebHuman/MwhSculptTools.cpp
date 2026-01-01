// Head Transform's gizmo modes and Head Sculpt's landmark clicks (round 6, tools): the Creator's Move tool puts a transform gizmo on the
// region a visitor picked (Q: the screen-space move of the dots as before, W: Translate, E: Rotate, R: Uniform Scale), and its Sculpt tool
// moves landmarks and adds or removes them with Ctrl. The rest of the controller is MwhSculptPlayerController.cpp.
#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Engine/Engine.h"
#include "HAL/IConsoleManager.h"
#include "InputCoreTypes.h"
#include "MwhLiveFace.h"
#include "MwhPage.h"
#include "MwhSculptPlayerController.h"

namespace
{
	TAutoConsoleVariable<int32> CVarGizmoEngineLook(TEXT("mwh.Gizmo.EngineLook"), 1,
		TEXT("Head Transform's Translate, Rotate and Uniform Scale gizmo: 1: the engine's mesh gizmo in shape, size and colour, as the Creator shows it (solid arrows, "
			"plane squares in the colour of their normal, a quarter ring towards the camera and the whole ring while held, one grey box). 0 (before cycle 8): "
			"thin lines with flat heads, three full rings, and arms on the scale box"));

	TAutoConsoleVariable<int32> CVarLandmarkPreview(TEXT("mwh.Landmarks.CtrlPreview"), 1,
		TEXT("Head Sculpt with Ctrl held: 1: the landmark under the pointer turns red (a click removes it), and over bare skin a red line stands where a click would add "
			"one, as in the Creator. 0 (before cycle 8): every landmark turns red, and nothing shows where a new one would go"));

	/** The engine's gizmo meshes on a 1080-line screen, a unit to the pixel (Engine/Content/InteractiveToolsFramework/Meshes, their bounds and their thumbnails;
	 *  placed as CombinedTransformGizmo.cpp does): GizmoArrowHandle's tip, where its head begins and how round that is; GizmoPlaneHandle's near and far edge
	 *  along both axes; GizmoFullCircleHandle's band; GizmoBoxHandle's half side */
	constexpr double ArrowTip = 92.0;
	constexpr double ArrowHeadFrom = 66.0;
	constexpr double ArrowHeadRadius = 7.2;
	constexpr double PlaneFrom = 30.0;
	constexpr double PlaneTo = 50.0;
	constexpr double RingOuter = 110.0;
	constexpr double RingInner = 95.5;
	constexpr double BoxHalf = 10.0;

	/** An arrow's length on a 1080-line screen, and the radius the pointer takes a ring at (the middle of its band) */
	double GizmoReach() { return CVarGizmoEngineLook.GetValueOnGameThread() != 0 ? ArrowTip : 84.0; }
	double GizmoRingRadius() { return CVarGizmoEngineLook.GetValueOnGameThread() != 0 ? 0.5 * (RingOuter + RingInner) : 0.85 * 84.0; }
	/** How near the pointer must be to a line or a ring to hold it */
	constexpr float GizmoPickPixels = 9.f;
	/** A uniform scale drag: this many pixels (right or up) double the scale it began with */
	constexpr float ScalePixelsPerUnit = 150.f;
	/** The cosines at which the engine's gizmo leaves a part out (GizmoArrowComponent, GizmoRectangleComponent, GizmoCircleComponent): an arrow within
	 *  15 degrees of the line of sight, a plane within 14.5 and a ring within 3 of edge-on. There a pixel under the pointer is centimetres along the
	 *  arrow, or tens of degrees round the ring */
	constexpr double ArrowEndOn = 0.965;
	constexpr double PlaneEdgeOn = 0.25;
	constexpr double RingEdgeOn = 0.05;
	/** A ring nearer edge-on than this is turned by the pointer's way along it, not by where the pointer's ray meets its plane */
	constexpr double RingGrazing = 0.25;

	TAutoConsoleVariable<int32> CVarGizmoHideEndOn(TEXT("mwh.Gizmo.HideEndOn"), 1,
		TEXT("Head Transform's Translate and Rotate gizmo: 1: an arrow that points at the camera, and a plane or a ring seen edge-on, are neither drawn nor "
			"picked, as in the engine's gizmo, and a ring seen at a grazing angle turns with the pointer's way along it. 0 (before cycle 8): every part is "
			"offered in every view, and a pixel on those moves the region by centimetres or turns it by tens of degrees"));

	TAutoConsoleVariable<int32> CVarHandleDepth(TEXT("mwh.Handles.DepthTest"), 1,
		TEXT("The face's dots, landmarks and Blend manipulators: 1: one that the head itself hides (behind the nose or the far cheek) is neither drawn nor picked, as the "
			"Creator's markers, which are depth tested 2 cm in front of the skin. 0 (before cycle 8): only those on the far side of the head's centre are hidden"));

	double DistanceToSegment(const FVector2D& P, const FVector2D& A, const FVector2D& B)
	{
		const FVector2D AB = B - A;
		const double Length2 = AB.SizeSquared();
		const double T = Length2 > UE_SMALL_NUMBER ? FMath::Clamp(FVector2D::DotProduct(P - A, AB) / Length2, 0.0, 1.0) : 0.0;
		return FVector2D::Distance(P, A + AB * T);
	}

	bool InsideQuad(const FVector2D& P, const FVector2D (&Q)[4])
	{
		// (a convex quad, either winding: the point is on the same side of all four edges)
		double Sign = 0.0;
		for (int32 I = 0; I < 4; ++I)
		{
			const FVector2D E = Q[(I + 1) % 4] - Q[I];
			const double Cross = E.X * (P.Y - Q[I].Y) - E.Y * (P.X - Q[I].X);
			if (FMath::Abs(Cross) < UE_SMALL_NUMBER)
			{
				continue;
			}
			if (Sign == 0.0)
			{
				Sign = Cross;
			}
			else if ((Sign > 0.0) != (Cross > 0.0))
			{
				return false;
			}
		}
		return true;
	}
}

void AMwhSculptPlayerController::UpdateHiddenHandles(const AMwhLiveFace& Face, const TArray<FVector>& Rest, float MarkerCm)
{
	// (the test is with the head's rest pose, which these tools hold it in, and so with the handles' places in it: in the frame a tool opens the character
	// still stands in its clip's pose, and handles placed on that one, tested once against the head at rest, were gone until the camera moved)
	if (CVarHandleDepth.GetValueOnGameThread() == 0 || !OrbitCamera || NumFaceHandles == 0 || Rest.Num() < NumFaceHandles || !(AreHandlesShown() || AreLandmarksShown()) || !Face.IsEditPoseHeld())
	{
		HiddenHandles.Reset();
		return;
	}
	const FVector Eye = OrbitCamera->GetActorLocation();
	const FVector From = Face.GetFaceTransform().InverseTransformPosition(Eye);
	const bool bOther = HiddenHandles.Num() != NumFaceHandles || HiddenMarkerCm != MarkerCm;
	if (!bOther && HiddenShape == Face.GetFaceShapeSerial() && HiddenFrom.Equals(From, 0.05))
	{
		return;
	}
	// (twenty times a second while the view or the face moves: a millisecond's work)
	const double Now = FPlatformTime::Seconds();
	if (!bOther && Now - HiddenAt < 0.05)
	{
		return;
	}
	HiddenAt = Now;
	HiddenFrom = From;
	HiddenShape = Face.GetFaceShapeSerial();
	HiddenMarkerCm = MarkerCm;
	constexpr float TowardsEyeCm = 2.f;
	Face.FindHiddenByHead(Eye, MakeArrayView(Rest.GetData(), NumFaceHandles), TowardsEyeCm, MarkerCm * 0.5f, HiddenHandles);
}

bool AMwhSculptPlayerController::IsLandmarkToggleHeld() const
{
	return Panel == EMwhPanel::HeadSculpt && (IsInputKeyDown(EKeys::LeftControl) || IsInputKeyDown(EKeys::RightControl)) && !(IsInputKeyDown(EKeys::LeftAlt) || IsInputKeyDown(EKeys::RightAlt));
}

bool AMwhSculptPlayerController::IsLandmarkPreviewOn() const
{
	return CVarLandmarkPreview.GetValueOnGameThread() != 0;
}

void AMwhSculptPlayerController::UpdateLandmarkSpot(bool bPointer, const FVector2D& Pixel)
{
	const bool bWasShown = LandmarkSpot.bShown;
	LandmarkSpot.bShown = false;
	const AMwhLiveFace* Face = GetFace();
	if (bPointer && Mode == EMode::None && Face && OrbitCamera && IsLandmarkPreviewOn() && IsLandmarkToggleHeld() && AreHandlesDrawn() && HoverGizmo == INDEX_NONE && !IsOverUi())
	{
		// (the head as the camera sees it: an orbit, a zoom and the turntable all change it)
		const FTransform View = Face->GetFaceTransform().GetRelativeTransform(OrbitCamera->GetActorTransform());
		if (LandmarkSpotRevision != Face->GetFaceRevision() || LandmarkSpotPixel != Pixel || !View.Equals(LandmarkSpotView, 1.0e-4))
		{
			LandmarkSpotRevision = Face->GetFaceRevision();
			LandmarkSpotPixel = Pixel;
			LandmarkSpotView = View;
			FVector RayOrigin, RayDirection;
			bLandmarkSpotFound = DeprojectScreenPositionToWorld(float(Pixel.X), float(Pixel.Y), RayOrigin, RayDirection)
				&& Face->PickFaceVertex(RayOrigin, RayDirection, LandmarkSpotVertex, LandmarkSpotNormal);
		}
		constexpr double LineCm = 5.0;
		float FromDepth = 0.f, ToDepth = 0.f;
		LandmarkSpot.bShown = bLandmarkSpotFound && ProjectToScreen(LandmarkSpotVertex, LandmarkSpot.From, FromDepth)
			&& ProjectToScreen(LandmarkSpotVertex + LandmarkSpotNormal * LineCm, LandmarkSpot.To, ToDepth);
	}
	else
	{
		LandmarkSpotRevision = INDEX_NONE;
	}
	if (LandmarkSpot.bShown != bWasShown)
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_LANDMARK_SPOT shown=%d from=%.0f,%.0f to=%.0f,%.0f"), LandmarkSpot.bShown ? 1 : 0, LandmarkSpot.From.X, LandmarkSpot.From.Y,
			LandmarkSpot.To.X, LandmarkSpot.To.Y));
	}
}

void AMwhSculptPlayerController::LogHandlesIfChanged()
{
	int32 Visible = 0;
	for (const FHandle& Handle : Handles)
	{
		Visible += Handle.bVisible ? 1 : 0;
	}
	uint32 Key = HashCombine(GetTypeHash(int32(Panel)), GetTypeHash(Handles.Num()));
	Key = HashCombine(Key, HashCombine(GetTypeHash(SelectedGizmo), GetTypeHash(int32(GizmoMode))));
	Key = HashCombine(Key, GetTypeHash(Visible));
	const double Now = FPlatformTime::Seconds();
	const bool bAfterDrag = HandlesLogAfter > 0.0 && Now >= HandlesLogAfter;
	if ((Key == LastHandlesKey && !bAfterDrag) || (!bAfterDrag && Now - LastHandlesLogTime < 0.7))
	{
		return;
	}
	LastHandlesKey = Key;
	LastHandlesLogTime = Now;
	HandlesLogAfter = -1.0;
	if (!AreHandlesShown() || Visible == 0)
	{
		return;
	}
	FString List;
	for (int32 Index = 0; Index < Handles.Num() && List.Len() < 3000; ++Index)
	{
		if (Handles[Index].bVisible)
		{
			List += FString::Printf(TEXT("%d:%.0f,%.0f,%.0f;"), Index, Handles[Index].Screen.X, Handles[Index].Screen.Y, Handles[Index].Radius);
		}
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HANDLES panel=%d mode=%d selected=%d n=%d visible=%d %s"), int32(Panel), int32(GizmoMode), SelectedGizmo, Handles.Num(), Visible, *List));
}

void AMwhSculptPlayerController::SetGizmoMode(EGizmoMode InMode)
{
	if (Mode == EMode::Transform || Mode == EMode::PendingTransform)
	{
		return;   // (a drag in progress keeps its mode, as the Creator's SetGizmoType does)
	}
	GizmoMode = InMode;
	if (GizmoMode == EGizmoMode::ScreenSpace)
	{
		SelectedGizmo = INDEX_NONE;
	}
	GizmoView.bShown = false;
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_GIZMO_MODE %d"), int32(GizmoMode)));
}

void AMwhSculptPlayerController::OnGizmoKey(FKey Key)
{
	// the Creator's keys of its Move tool: Q screen space, W translate, E rotate, R scale (only while that tool is open)
	if (!IsScriptRunning() && Panel == EMwhPanel::Sculpt && !IsCommandKeyHeld())
	{
		SetGizmoMode(Key == EKeys::W ? EGizmoMode::Translate : Key == EKeys::E ? EGizmoMode::Rotate : Key == EKeys::R ? EGizmoMode::Scale : EGizmoMode::ScreenSpace);
	}
}

void AMwhSculptPlayerController::UpdateGizmoView()
{
	GizmoView.bShown = false;
	const AMwhLiveFace* Face = GetFace();
	if (Panel != EMwhPanel::Sculpt || GizmoMode == EGizmoMode::ScreenSpace)
	{
		if (Mode != EMode::Transform)
		{
			SelectedGizmo = INDEX_NONE;
		}
		return;
	}
	if (SelectedGizmo == INDEX_NONE || !Face || !OrbitCamera || IsHolding())
	{
		return;
	}
	const TArray<FVector>& World = Face->GetGizmoWorldPositions();
	if (!World.IsValidIndex(SelectedGizmo) || World[SelectedGizmo].IsZero())
	{
		SelectedGizmo = INDEX_NONE;
		return;
	}
	GizmoOrigin = World[SelectedGizmo];
	// the gizmo's axes are the face mesh's (the Creator's gizmo is in the Local system of its manipulator, which stands in the mesh's space)
	const FTransform ToWorld = Face->GetFaceTransform();
	for (int32 K = 0; K < 3; ++K)
	{
		FVector Unit = FVector::ZeroVector;
		Unit[K] = 1.0;
		GizmoAxes[K] = ToWorld.TransformVectorNoScale(Unit).GetSafeNormal();
	}
	FVector2D Origin;
	float Depth = 0.f;
	int32 SizeX = 0, SizeY = 0;
	GetViewportSize(SizeX, SizeY);
	if (SizeX <= 0 || !ProjectToScreen(GizmoOrigin, Origin, Depth))
	{
		return;
	}
	// the same size on screen whatever the distance (a gizmo of a fixed reach in pixels, as the engine's transform gizmo draws)
	const double PixelsPerCm = double(SizeX) * 0.5 / FMath::Tan(FMath::DegreesToRadians(double(OrbitCamera->GetCameraComponent()->FieldOfView) * 0.5)) / FMath::Max(double(Depth), 1.0);
	// (a pixel of the 1080-line screen at the gizmo's depth, in cm)
	const double Unit1080 = double(UiScale) / FMath::Max(PixelsPerCm, 1.0e-6);
	const double Reach = GizmoReach() * Unit1080;
	const bool bEngineLook = CVarGizmoEngineLook.GetValueOnGameThread() != 0;
	auto Project = [this, &Origin](const FVector& Point)
	{
		FVector2D Screen;
		float D = 0.f;
		return ProjectToScreen(Point, Screen, D) ? Screen : Origin;
	};
	GizmoView.bShown = true;
	GizmoView.bEngineLook = bEngineLook;
	GizmoView.Mode = GizmoMode;
	GizmoView.Origin = Origin;
	const FVector Sight = (GizmoOrigin - OrbitCamera->GetActorLocation()).GetSafeNormal();
	const bool bHide = CVarGizmoHideEndOn.GetValueOnGameThread() != 0;
	for (int32 K = 0; K < 3; ++K)
	{
		const double Facing = FMath::Abs(FVector::DotProduct(GizmoAxes[K], Sight));
		GizmoView.bHidden[K] = bHide && ((GizmoMode == EGizmoMode::Translate && Facing > ArrowEndOn) || (GizmoMode == EGizmoMode::Rotate && Facing < RingEdgeOn));
		// (the plane across this axis: the planes are XY, XZ and YZ, their normals Z, Y and X)
		GizmoView.bHidden[5 - K] = bHide && Facing < PlaneEdgeOn;
	}
	for (int32 K = 0; K < 3; ++K)
	{
		GizmoView.Tip[K] = Project(GizmoOrigin + GizmoAxes[K] * Reach);
		GizmoView.Ring[K].Reset();
	}
	if (GizmoMode == EGizmoMode::Translate)
	{
		// the planes' little squares between the axes: XY, XZ, YZ, from 0.3 to 0.6 of the arrow
		const int32 Pairs[3][2] = { { 0, 1 }, { 0, 2 }, { 1, 2 } };
		for (int32 P = 0; P < 3; ++P)
		{
			const FVector& A = GizmoAxes[Pairs[P][0]];
			const FVector& B = GizmoAxes[Pairs[P][1]];
			const double Lo = bEngineLook ? PlaneFrom * Unit1080 : 0.3 * Reach, Hi = bEngineLook ? PlaneTo * Unit1080 : 0.6 * Reach;
			GizmoView.Plane[P][0] = Project(GizmoOrigin + A * Lo + B * Lo);
			GizmoView.Plane[P][1] = Project(GizmoOrigin + A * Hi + B * Lo);
			GizmoView.Plane[P][2] = Project(GizmoOrigin + A * Hi + B * Hi);
			GizmoView.Plane[P][3] = Project(GizmoOrigin + A * Lo + B * Hi);
			GizmoView.Depth[3 + P] = FVector::DotProduct(A + B, Sight) * 0.5 * (Lo + Hi);
		}
		// the arrows' heads: the tip and the rim of the base
		constexpr int32 RimSteps = 16;
		for (int32 K = 0; K < 3; ++K)
		{
			const FVector& U = GizmoAxes[(K + 1) % 3];
			const FVector& V = GizmoAxes[(K + 2) % 3];
			const FVector Base = GizmoOrigin + GizmoAxes[K] * (ArrowHeadFrom * Unit1080);
			GizmoView.HeadBase[K] = Project(Base);
			GizmoView.Head[K].Reset();
			GizmoView.Head[K].Add(GizmoView.Tip[K]);
			for (int32 Step = 0; Step < RimSteps; ++Step)
			{
				const double Angle = UE_DOUBLE_TWO_PI * double(Step) / double(RimSteps);
				GizmoView.Head[K].Add(Project(Base + (U * FMath::Cos(Angle) + V * FMath::Sin(Angle)) * (ArrowHeadRadius * Unit1080)));
			}
			GizmoView.Depth[K] = FVector::DotProduct(GizmoAxes[K], Sight) * 0.5 * Reach;
		}
	}
	else if (GizmoMode == EGizmoMode::Rotate)
	{
		constexpr int32 Steps = FGizmoView::RingSteps;
		for (int32 K = 0; K < 3; ++K)
		{
			const FVector& U = GizmoAxes[(K + 1) % 3];
			const FVector& V = GizmoAxes[(K + 2) % 3];
			GizmoView.RingOuter[K].Reset();
			GizmoView.RingInner[K].Reset();
			for (int32 Step = 0; Step <= Steps; ++Step)
			{
				const double Angle = UE_DOUBLE_TWO_PI * double(Step) / double(Steps);
				const FVector Out = U * FMath::Cos(Angle) + V * FMath::Sin(Angle);
				GizmoView.Ring[K].Add(Project(GizmoOrigin + Out * (GizmoRingRadius() * Unit1080)));
				if (bEngineLook)
				{
					GizmoView.RingOuter[K].Add(Project(GizmoOrigin + Out * (RingOuter * Unit1080)));
					GizmoView.RingInner[K].Add(Project(GizmoOrigin + Out * (RingInner * Unit1080)));
				}
			}
			// the quarter between the two axes' sides that are nearer the camera (the engine mirrors its quarter ring towards the view)
			const bool bNearU = FVector::DotProduct(U, Sight) <= 0.0;
			const bool bNearV = FVector::DotProduct(V, Sight) <= 0.0;
			GizmoView.Arc[K] = (bNearU ? (bNearV ? 0 : 3) : (bNearV ? 1 : 2)) * FGizmoView::QuarterSteps;
		}
	}
	else if (GizmoMode == EGizmoMode::Scale)
	{
		GizmoView.Box.Reset();
		for (int32 Corner = 0; Corner < 8; ++Corner)
		{
			const FVector At = GizmoAxes[0] * ((Corner & 1) ? 1.0 : -1.0) + GizmoAxes[1] * ((Corner & 2) ? 1.0 : -1.0) + GizmoAxes[2] * ((Corner & 4) ? 1.0 : -1.0);
			GizmoView.Box.Add(Project(GizmoOrigin + At * (BoxHalf * Unit1080)));
		}
	}
}

int32 AMwhSculptPlayerController::PickGizmoPart(const FVector2D& Pixel) const
{
	if (!GizmoView.bShown || IsOverUi())
	{
		return INDEX_NONE;
	}
	const double Tolerance = double(GizmoPickPixels * UiScale);
	int32 Best = INDEX_NONE;
	double BestDistance = Tolerance;
	switch (GizmoView.Mode)
	{
	case EGizmoMode::Translate:
		for (int32 K = 0; K < 3; ++K)
		{
			const double D = DistanceToSegment(Pixel, GizmoView.Origin, GizmoView.Tip[K]);
			if (!GizmoView.bHidden[K] && D < BestDistance)
			{
				BestDistance = D;
				Best = K;
			}
		}
		if (Best == INDEX_NONE)
		{
			for (int32 P = 0; P < 3; ++P)
			{
				if (!GizmoView.bHidden[3 + P] && InsideQuad(Pixel, GizmoView.Plane[P]))
				{
					return 3 + P;
				}
			}
		}
		return Best;
	case EGizmoMode::Rotate:
		for (int32 K = 0; K < 3; ++K)
		{
			// (the engine's look: only the quarter that shows)
			const int32 First = GizmoView.bEngineLook ? GizmoView.Arc[K] : 0;
			const int32 Last = GizmoView.bEngineLook ? First + FGizmoView::QuarterSteps : FGizmoView::RingSteps;
			for (int32 Step = First; !GizmoView.bHidden[K] && Step < Last && Step + 1 < GizmoView.Ring[K].Num(); ++Step)
			{
				const double D = DistanceToSegment(Pixel, GizmoView.Ring[K][Step], GizmoView.Ring[K][Step + 1]);
				if (D < BestDistance)
				{
					BestDistance = D;
					Best = K;
				}
			}
		}
		return Best;
	case EGizmoMode::Scale:
	{
		// the box at the centre (and, in the look before cycle 8, the three boxes at the tips of the stubs): any of them takes the uniform scale
		if (FVector2D::Distance(Pixel, GizmoView.Origin) < 16.0 * UiScale)
		{
			return 6;
		}
		for (int32 K = 0; K < 3 && !GizmoView.bEngineLook; ++K)
		{
			const FVector2D Stub = GizmoView.Origin + (GizmoView.Tip[K] - GizmoView.Origin) * 0.6;
			if (FVector2D::Distance(Pixel, Stub) < 11.0 * UiScale)
			{
				return 6;
			}
		}
		return INDEX_NONE;
	}
	default:
		return INDEX_NONE;
	}
}

namespace
{
	/** The parameter along a line (Point + Axis * s) of its closest point to a ray (Origin + Direction * t); the lines are never parallel here */
	double ClosestLineParameter(const FVector& Point, const FVector& Axis, const FVector& Origin, const FVector& Direction)
	{
		const FVector W0 = Point - Origin;
		const double B = FVector::DotProduct(Axis, Direction);
		const double D = FVector::DotProduct(Axis, W0);
		const double E = FVector::DotProduct(Direction, W0);
		const double Denominator = 1.0 - B * B;
		return FMath::Abs(Denominator) < 1.0e-6 ? 0.0 : (B * E - D) / Denominator;
	}
}

bool AMwhSculptPlayerController::StartGizmoDrag(int32 Part, const FVector2D& Pixel)
{
	AMwhLiveFace* Face = GetFace();
	const uint8 FaceMode = GizmoMode == EGizmoMode::Translate ? 0 : GizmoMode == EGizmoMode::Rotate ? 1 : 2;
	if (!Face || IsHolding() || SelectedGizmo == INDEX_NONE || !Face->BeginDrag(SelectedGizmo, /*bLandmark*/ false, FaceMode))
	{
		return false;
	}
	GizmoView.Active = Part;
	GizmoPressPixel = Pixel;
	GizmoStartOrigin = GizmoOrigin;
	GizmoAccumAngle = 0.0;
	GizmoLastAngle = 0.0;
	FVector RayOrigin, RayDirection;
	if (!DeprojectScreenPositionToWorld(float(Pixel.X), float(Pixel.Y), RayOrigin, RayDirection))
	{
		RayOrigin = OrbitCamera ? OrbitCamera->GetActorLocation() : FVector::ZeroVector;
		RayDirection = OrbitCamera ? OrbitCamera->GetActorForwardVector() : FVector::ForwardVector;
	}
	if (GizmoMode == EGizmoMode::Translate && Part <= 2)
	{
		GizmoStartParam = ClosestLineParameter(GizmoOrigin, GizmoAxes[Part], RayOrigin, RayDirection);
	}
	else if (GizmoMode == EGizmoMode::Translate && Part <= 5)
	{
		// the plane of the pair's two axes: its normal is the third
		const int32 Normal = Part == 3 ? 2 : Part == 4 ? 1 : 0;
		if (!RayToPlane(Pixel, GizmoOrigin, GizmoAxes[Normal], GizmoStartHit))
		{
			GizmoStartHit = GizmoOrigin;
		}
	}
	else if (GizmoMode == EGizmoMode::Rotate && Part <= 2)
	{
		if (!RayToPlane(Pixel, GizmoOrigin, GizmoAxes[Part], GizmoStartHit))
		{
			GizmoStartHit = GizmoOrigin + GizmoAxes[(Part + 1) % 3];
		}
		GizmoTurnAlong = FVector2D::ZeroVector;
		const FVector Sight = OrbitCamera ? (GizmoOrigin - OrbitCamera->GetActorLocation()).GetSafeNormal() : FVector::ZeroVector;
		if (CVarGizmoHideEndOn.GetValueOnGameThread() != 0 && FMath::Abs(FVector::DotProduct(GizmoAxes[Part], Sight)) < RingGrazing)
		{
			// the ring's direction where it was pressed, the way its angle grows (from the next axis to the one after it: right-handed about its own). Its near
			// half goes before its far one, which lies a few pixels behind it and runs the other way
			const TArray<FVector2D>& Ring = GizmoView.Ring[Part];
			double Nearest = TNumericLimits<double>::Max();
			for (int32 K = 0; K + 1 < Ring.Num(); ++K)
			{
				const double Angle = UE_DOUBLE_TWO_PI * (double(K) + 0.5) / double(Ring.Num() - 1);
				const FVector Out = GizmoAxes[(Part + 1) % 3] * FMath::Cos(Angle) + GizmoAxes[(Part + 2) % 3] * FMath::Sin(Angle);
				const double D = DistanceToSegment(Pixel, Ring[K], Ring[K + 1]) + (FVector::DotProduct(Out, Sight) > 0.0 ? double(GizmoPickPixels * UiScale) : 0.0);
				if (D < Nearest)
				{
					Nearest = D;
					GizmoTurnAlong = (Ring[K + 1] - Ring[K]).GetSafeNormal();
				}
			}
		}
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_GIZMO_PRESS mode=%d part=%d region=%d"), int32(GizmoMode), Part, SelectedGizmo));
	return true;
}

void AMwhSculptPlayerController::MoveGizmoDrag(const FVector2D& Pixel)
{
	AMwhLiveFace* Face = GetFace();
	const int32 Part = GizmoView.Active;
	if (!Face || !Face->IsDragging() || Part == INDEX_NONE)
	{
		return;
	}
	FVector RayOrigin, RayDirection;
	const bool bRay = DeprojectScreenPositionToWorld(float(Pixel.X), float(Pixel.Y), RayOrigin, RayDirection);
	switch (GizmoMode)
	{
	case EGizmoMode::Translate:
		if (Part <= 2 && bRay)
		{
			const double Parameter = ClosestLineParameter(GizmoStartOrigin, GizmoAxes[Part], RayOrigin, RayDirection);
			Face->UpdateDrag(GizmoAxes[Part] * (Parameter - GizmoStartParam));
		}
		else if (Part >= 3 && Part <= 5)
		{
			const int32 Normal = Part == 3 ? 2 : Part == 4 ? 1 : 0;
			FVector Hit;
			if (RayToPlane(Pixel, GizmoStartOrigin, GizmoAxes[Normal], Hit))
			{
				Face->UpdateDrag(Hit - GizmoStartHit);
			}
		}
		break;
	case EGizmoMode::Rotate:
	{
		FVector Hit;
		if (Part <= 2 && !GizmoTurnAlong.IsZero())
		{
			// (a ring at a grazing angle: a radius along it on screen is a radian)
			GizmoAccumAngle = FVector2D::DotProduct(Pixel - GizmoPressPixel, GizmoTurnAlong) / (GizmoRingRadius() * double(UiScale));
			FVector Turn = FVector::ZeroVector;
			Turn[Part] = FMath::RadiansToDegrees(GizmoAccumAngle);
			Face->UpdateDragTurn(Turn);
		}
		else if (Part <= 2 && RayToPlane(Pixel, GizmoStartOrigin, GizmoAxes[Part], Hit))
		{
			// the angle the pointer has swept round the ring since the press, right-handed about the axis, followed through every turn
			const FVector From = (GizmoStartHit - GizmoStartOrigin).GetSafeNormal();
			const FVector To = (Hit - GizmoStartOrigin).GetSafeNormal();
			const double Angle = FMath::Atan2(FVector::DotProduct(FVector::CrossProduct(From, To), GizmoAxes[Part]), FVector::DotProduct(From, To));
			double Step = Angle - GizmoLastAngle;
			while (Step > UE_DOUBLE_PI)
			{
				Step -= UE_DOUBLE_TWO_PI;
			}
			while (Step < -UE_DOUBLE_PI)
			{
				Step += UE_DOUBLE_TWO_PI;
			}
			GizmoAccumAngle += Step;
			GizmoLastAngle = Angle;
			FVector Turn = FVector::ZeroVector;
			Turn[Part] = FMath::RadiansToDegrees(GizmoAccumAngle);
			Face->UpdateDragTurn(Turn);
		}
		break;
	}
	case EGizmoMode::Scale:
	{
		// up and to the right grows, down and to the left shrinks (the engine's uniform scale gizmo)
		const double Gain = ((Pixel.X - GizmoPressPixel.X) - (Pixel.Y - GizmoPressPixel.Y)) / double(ScalePixelsPerUnit * UiScale);
		Face->UpdateDragScale(float(Gain));
		break;
	}
	default:
		break;
	}
}

void AMwhSculptPlayerController::EndGizmoDrag()
{
	if (AMwhLiveFace* Face = GetFace())
	{
		Face->EndDrag();
	}
	GizmoView.Active = INDEX_NONE;
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_GIZMO_RELEASE mode=%d turn=%.1f"), int32(GizmoMode), FMath::RadiansToDegrees(GizmoAccumAngle)));
}

void AMwhSculptPlayerController::AlignNeckToBody()
{
	if (AMwhLiveFace* Face = GetFace(); Face && !RefuseEditWhileHolding())
	{
		if (FaceEditWaits([this]() { AlignNeckToBody(); }))
		{
			return;
		}
		BeginEdit(TEXT("Align Neck to Body"), true);
		Face->AlignNeckToBody();
	}
}
