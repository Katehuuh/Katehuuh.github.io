// Head Transform's gizmo modes and Head Sculpt's landmark clicks (round 6, tools): the Creator's Move tool puts a transform gizmo on the
// region a visitor picked (Q: the screen-space move of the dots as before, W: Translate, E: Rotate, R: Uniform Scale), and its Sculpt tool
// moves landmarks and adds or removes them with Ctrl. The rest of the controller is MwhSculptPlayerController.cpp.
#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Engine/Engine.h"
#include "InputCoreTypes.h"
#include "MwhLiveFace.h"
#include "MwhPage.h"
#include "MwhSculptPlayerController.h"

namespace
{
	/** The gizmo's reach on a 1080-line screen: an arrow's length, a ring's radius is 0.85 of it */
	constexpr float GizmoPixels = 84.f;
	/** How near the pointer must be to a line or a ring to hold it */
	constexpr float GizmoPickPixels = 9.f;
	/** A uniform scale drag: this many pixels (right or up) double the scale it began with */
	constexpr float ScalePixelsPerUnit = 150.f;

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

bool AMwhSculptPlayerController::IsLandmarkToggleHeld() const
{
	return Panel == EMwhPanel::HeadSculpt && (IsInputKeyDown(EKeys::LeftControl) || IsInputKeyDown(EKeys::RightControl)) && !(IsInputKeyDown(EKeys::LeftAlt) || IsInputKeyDown(EKeys::RightAlt));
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
	if (Mode == EMode::Transform)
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
	if (!IsScriptRunning() && Panel == EMwhPanel::Sculpt)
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
	const double Reach = double(GizmoPixels * UiScale) / FMath::Max(PixelsPerCm, 1.0e-6);
	auto Project = [this, &Origin](const FVector& Point)
	{
		FVector2D Screen;
		float D = 0.f;
		return ProjectToScreen(Point, Screen, D) ? Screen : Origin;
	};
	GizmoView.bShown = true;
	GizmoView.Mode = GizmoMode;
	GizmoView.Origin = Origin;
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
			const double Lo = 0.3 * Reach, Hi = 0.6 * Reach;
			GizmoView.Plane[P][0] = Project(GizmoOrigin + A * Lo + B * Lo);
			GizmoView.Plane[P][1] = Project(GizmoOrigin + A * Hi + B * Lo);
			GizmoView.Plane[P][2] = Project(GizmoOrigin + A * Hi + B * Hi);
			GizmoView.Plane[P][3] = Project(GizmoOrigin + A * Lo + B * Hi);
		}
	}
	else if (GizmoMode == EGizmoMode::Rotate)
	{
		constexpr int32 Steps = 48;
		for (int32 K = 0; K < 3; ++K)
		{
			const FVector& U = GizmoAxes[(K + 1) % 3];
			const FVector& V = GizmoAxes[(K + 2) % 3];
			for (int32 Step = 0; Step <= Steps; ++Step)
			{
				const double Angle = UE_DOUBLE_TWO_PI * double(Step) / double(Steps);
				GizmoView.Ring[K].Add(Project(GizmoOrigin + (U * FMath::Cos(Angle) + V * FMath::Sin(Angle)) * (0.85 * Reach)));
			}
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
			if (D < BestDistance)
			{
				BestDistance = D;
				Best = K;
			}
		}
		if (Best == INDEX_NONE)
		{
			for (int32 P = 0; P < 3; ++P)
			{
				if (InsideQuad(Pixel, GizmoView.Plane[P]))
				{
					return 3 + P;
				}
			}
		}
		return Best;
	case EGizmoMode::Rotate:
		for (int32 K = 0; K < 3; ++K)
		{
			for (int32 Step = 0; Step + 1 < GizmoView.Ring[K].Num(); ++Step)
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
		// the box at the centre, and the three boxes at the tips of the stubs: any of them takes the uniform scale
		if (FVector2D::Distance(Pixel, GizmoView.Origin) < 16.0 * UiScale)
		{
			return 6;
		}
		for (int32 K = 0; K < 3; ++K)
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
	if (!Face || SelectedGizmo == INDEX_NONE || !Face->BeginDrag(SelectedGizmo, /*bLandmark*/ false, FaceMode))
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
		if (Part <= 2 && RayToPlane(Pixel, GizmoStartOrigin, GizmoAxes[Part], Hit))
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
	if (AMwhLiveFace* Face = GetFace())
	{
		BeginEdit(TEXT("Align Neck to Body"), true);
		Face->AlignNeckToBody();
	}
}
