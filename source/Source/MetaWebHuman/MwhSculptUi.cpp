// The viewport toolbar's controls (round 5, UI) and Orbit Selection. The rest of the controller is MwhSculptPlayerController.cpp.
#include "MwhSculptPlayerController.h"
#include "MwhSculptInternal.h"

#include "Camera/CameraActor.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "MwhFaceAppearance.h"
#include "MwhLiveFace.h"
#include "MwhPage.h"
#include "MwhStage.h"
#include "MwhViewportBar.h"
#include "RenderCore.h"
#include "Scalability.h"

namespace
{
	/** The Creator's default lens across its whole viewport: 18.0017 degrees (a 24.89 mm sensor at 78.6 mm) */
	constexpr float SensorWidthMm = 24.89f;
}

// -------------------------------------------------------------------------------------------------------------------
// The toolbar's state

void AMwhSculptPlayerController::SetPreviewMaterial(EPreviewMaterial Material)
{
	PreviewMaterial = Material;
	if (AMwhLiveFace* Face = GetFace())
	{
		Face->SetTopologyPreview(Material == EPreviewMaterial::Topology);
		Face->SetClayPreview(Material == EPreviewMaterial::Clay);
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_PREVIEW_MATERIAL %s"),
		Material == EPreviewMaterial::Topology ? TEXT("Topology") : Material == EPreviewMaterial::Clay ? TEXT("Clay") : TEXT("Skin")));
}

void AMwhSculptPlayerController::ShowSkinMaterial()
{
	if (PreviewMaterial != EPreviewMaterial::Skin)
	{
		SetPreviewMaterial(EPreviewMaterial::Skin);
	}
}

float AMwhSculptPlayerController::GetLightRotation() const
{
	const UMwhStageSubsystem* Stage = GetStage();
	return Stage ? Stage->GetLightRotation() : 0.f;
}

void AMwhSculptPlayerController::SetLightRotation(float Degrees)
{
	if (UMwhStageSubsystem* Stage = GetStage())
	{
		const float Clamped = FMath::Clamp(Degrees, -270.f, 270.f);
		if (!FMath::IsNearlyEqual(Clamped, Stage->GetLightRotation(), 0.01f))
		{
			BeginEnvironmentEdit(TEXT("Light Rotation"));
		}
		Stage->SetLightRotation(Clamped);
	}
}

void AMwhSculptPlayerController::SetBackgroundColor(const FLinearColor& Color)
{
	if (!Color.Equals(BackgroundColor, 0.001f))
	{
		BeginEnvironmentEdit(TEXT("Background Color"));
	}
	BackgroundColor = Color;
	if (UMwhStageSubsystem* Stage = GetStage())
	{
		Stage->SetBackgroundColor(Color);
	}
}

float AMwhSculptPlayerController::GetLensFov() const
{
	return MwhSculpt::CVarEditFov.GetValueOnGameThread();
}

void AMwhSculptPlayerController::SetLensFov(float Degrees)
{
	BeginCameraEdit(TEXT("Lens"));
	// (the lens across the picture beside the panel, as the framings use it: a framing taken after this fits the character to it)
	FieldOfView = FMath::Clamp(Degrees, 5.f, 120.f);
	MwhSculpt::CVarEditFov->Set(FieldOfView, ECVF_SetByCode);
	bCameraFramed = false;
	SmoothCamera();
}

float AMwhSculptPlayerController::GetFocalLengthMm() const
{
	const float Fov = FMath::Clamp(GetLensFov(), 0.01f, 179.f);
	return (SensorWidthMm * 0.5f) / FMath::Max(FMath::Tan(FMath::DegreesToRadians(Fov * 0.5f)), UE_SMALL_NUMBER);
}

void AMwhSculptPlayerController::SetFocalLengthMm(float Mm)
{
	if (Mm > UE_SMALL_NUMBER)
	{
		SetLensFov(FMath::RadiansToDegrees(2.f * FMath::Atan(SensorWidthMm / (2.f * Mm))));
	}
}

void AMwhSculptPlayerController::ResetLens()
{
	SetLensFov(18.0017f);
	SetNearPlane(1.f);
}

void AMwhSculptPlayerController::SetNearPlane(float Cm)
{
	// The Creator's viewport draws with its camera menu's near plane (UE::MetaHuman::ViewportDefaults::DefaultNearClippingPlane, 1 cm). The near
	// plane is not only where the view is cut: the hair strands pass writes its fully covered pixels into the scene depth a fixed step of device
	// depth behind the strands (HairStrandsVisibilityDepthPS.usf, 0.001), which is 1 mm of distance at the engine's 10 cm and 12 mm at 1 cm, at
	// the eye's 34 cm. At 10 cm the lashes stayed in front of the cornea in that depth, and the contact shadow ray every light casts from an eye
	// pixel (DeferredLightingCommon.ush, 0.5 cm for the Eye shading model) met them: a hatch of dark dots in the catchlight that the Creator
	// does not have (Docs/RIG_ROUND.md, Parity round)
	NearPlane = FMath::Clamp(Cm, 0.1f, 500.f);
	SetNearClipPlaneGlobals(NearPlane);
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_NEAR_PLANE cm=%.2f"), NearPlane));
}

void AMwhSculptPlayerController::FrameCreator(EMwhFraming InFraming)
{
	AMwhLiveFace* Face = GetFace();
	if (!Face)
	{
		return;
	}
	BeginCameraEdit(TEXT("Camera"));
	if (InFraming == EMwhFraming::Face || InFraming == EMwhFraming::Body)
	{
		FocusFrame(InFraming == EMwhFraming::Body);
		Framing = InFraming;
		return;
	}
	if (Face->GetBodyStatus() != AMwhLiveFace::EBodyStatus::Ready)
	{
		FocusFrame(true);
		return;
	}
	bBodyFramePending = false;
	bBodyFrameRotate = false;
	FrameView(InFraming);
}

void AMwhSculptPlayerController::TurnView(float NewYaw)
{
	BeginCameraEdit(TEXT("Camera"));
	// (a visitor who panned to the legs and asks for the front is looking at the character: the pan since the look goes, the zoom stays)
	Target -= PanOffset;
	PanOffset = FVector::ZeroVector;
	Yaw = NewYaw;
	Pitch = 0.f;
	bCameraFramed = false;
	SmoothCamera();
}

void AMwhSculptPlayerController::SetQualityProfile(int32 Index)
{
	// The Creator's rendering quality profiles Epic, High and Medium, as scalability levels: Epic is the page's own start (Cinematic), High and
	// Medium the levels under it
	QualityProfile = FMath::Clamp(Index, 0, 2);
	const int32 Level = QualityProfile == 0 ? 4 : QualityProfile == 1 ? 3 : 2;
	Scalability::FQualityLevels Levels = Scalability::GetQualityLevels();
	Levels.SetFromSingleQualityLevel(Level);
	Scalability::SetQualityLevels(Levels, /*bForce*/ true);
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_QUALITY_PROFILE %d level=%d"), QualityProfile, Level));
}

void AMwhSculptPlayerController::SetFpsShown(bool bOn)
{
	bShowFps = bOn;
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SHOW_FPS %d"), bOn ? 1 : 0));
}

void AMwhSculptPlayerController::SetStatsShown(bool bOn)
{
	bShowStats = bOn;
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SHOW_STATS %d"), bOn ? 1 : 0));
}

int32 AMwhSculptPlayerController::GetSkinDetail() const
{
	return int32(UMwhFaceAppearance::GetSkinDetail());
}

void AMwhSculptPlayerController::SetSkinDetail(int32 Detail)
{
	UMwhFaceAppearance::SetSkinDetail(UMwhFaceAppearance::ESkinDetail(FMath::Clamp(Detail, 0, 2)));
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SKIN_DETAIL %d"), FMath::Clamp(Detail, 0, 2)));
}

bool AMwhSculptPlayerController::IsCameraNearFace() const
{
	// The skin's 4k maps show nothing a camera far from the face can see. Near enough: the camera is at the Creator's face framing's distance from the
	// head or closer (times mwh.Skin.Auto4kRange: a little over, so the default view, which is that framing, is inside)
	static TAutoConsoleVariable<float> CVarRange(TEXT("mwh.Skin.Auto4kRange"), 1.05f,
		TEXT("Auto 4K skin: the largest distance of the camera from the head, as a share of the Creator's face framing's, at which the 4K set of the face is fetched"));
	const AMwhLiveFace* Face = GetFace();
	if (!Face || !OrbitCamera)
	{
		return true;
	}
	// (asked every frame: the head's bounds, which read every head vertex, once)
	const FBox Head = Face->GetHeadBounds();
	FVector Framed;
	float FaceDistance = 0.f;
	if (!Head.IsValid || !CreatorFraming(EMwhFraming::Face, Framed, FaceDistance, &Head))
	{
		return true;
	}
	return FVector::Dist(OrbitCamera->GetActorLocation(), Head.GetCenter()) <= double(FaceDistance) * double(CVarRange.GetValueOnGameThread());
}

bool AMwhSculptPlayerController::IsSkin4kShown() const
{
	const AMwhLiveFace* Face = GetFace();
	return Face && Face->GetAppearance() && Face->GetAppearance()->IsShowing4k();
}

FString AMwhSculptPlayerController::GetSkin4kWhyNot() const
{
	FString Why;
	UMwhFaceAppearance::Auto4kAllowed(&Why);
	if (Why.IsEmpty() && UMwhFaceAppearance::GetSkinDetail() == UMwhFaceAppearance::ESkinDetail::Auto && !IsSkin4kShown() && !IsCameraNearFace())
	{
		Why = TEXT("the camera is far from the face");
	}
	return Why;
}

FString AMwhSculptPlayerController::GetSkin4kStatus() const
{
	const AMwhLiveFace* Face = GetFace();
	return Face && Face->GetAppearance() ? Face->GetAppearance()->FourKStatusText() : FString();
}

void AMwhSculptPlayerController::SetViewMode(int32 Index)
{
	ViewModeChoice = FMath::Clamp(Index, 0, 4);
	if (UGameViewportClient* Viewport = GEngine ? GEngine->GameViewport : nullptr)
	{
		static const EViewModeIndex Modes[] = { VMI_Lit, VMI_Unlit, VMI_Lit_DetailLighting, VMI_LightingOnly, VMI_ReflectionOverride };
		Viewport->ViewModeIndex = int32(Modes[ViewModeChoice]);
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_VIEW_MODE %d"), ViewModeChoice));
}

bool AMwhSculptPlayerController::IsOverUi() const
{
	if (!bHudShown)
	{
		return false;
	}
	return (PanelWidget.IsValid() && PanelWidget->IsHovered()) || (ViewportBar.IsValid() && ViewportBar->IsPointerOver());
}

// -------------------------------------------------------------------------------------------------------------------
// Orbit Selection (Ctrl + Alt + left click)

void AMwhSculptPlayerController::OrbitSelection(const FVector2D& Pixel)
{
	if (!OrbitCamera)
	{
		return;
	}
	// the point of the character's mesh under the pointer (the face's or the body's triangle the ray meets first): the orbit goes round it from
	// here on, the picture glides so that point is in the middle. Where the ray meets no mesh (the background) it is the point on the plane
	// through the orbit's centre facing the camera
	FVector Hit = FVector::ZeroVector;
	bool bOnMesh = false;
	bool bBody = false;
	FVector RayOrigin, RayDirection;
	if (const AMwhLiveFace* Face = GetFace())
	{
		if (DeprojectScreenPositionToWorld(float(Pixel.X), float(Pixel.Y), RayOrigin, RayDirection))
		{
			bOnMesh = Face->RaycastMeshes(RayOrigin, RayDirection, Hit, &bBody);
		}
	}
	if (!bOnMesh && !RayToPlane(Pixel, Target, -OrbitCamera->GetActorForwardVector(), Hit))
	{
		return;
	}
	BeginCameraEdit(TEXT("Orbit Selection"));
	PanOffset += Hit - Target;
	Target = Hit;
	bCameraFramed = false;
	bAbsoluteCamera = false;
	SmoothCamera();
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_ORBIT_SELECTION mesh=%d body=%d target=(%.1f,%.1f,%.1f)"), bOnMesh ? 1 : 0, bBody ? 1 : 0, Target.X, Target.Y, Target.Z));
}
