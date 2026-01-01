#include "MwhLocalPlayer.h"

#include "Engine/Engine.h"
#include "HAL/IConsoleManager.h"
#include "MwhPage.h"
#include "RenderingThread.h"
#include "RHIGlobals.h"
#include "Scalability.h"
#include "SceneView.h"

DEFINE_LOG_CATEGORY_STATIC(LogMwhView, Log, All);

namespace
{
	TAutoConsoleVariable<int32> CVarStartScalability(TEXT("mwh.Scalability"), 4,
		TEXT("The scalability level (sg.* 0-4) the game sets at start: 4 = Cinematic, as the MetaHuman Creator captures were taken "
			"(the Creator's Epic rendering profile with Cinematic scalability); -1 = leave the engine's, the page's or the saved one"),
		ECVF_Default);

	TAutoConsoleVariable<float> CVarViewBackground(TEXT("mwh.View.Background"), 0.05f,
		TEXT("The view's clear colour, a linear grey (the Creator viewport's preview-scene background is 0.05); negative: black"),
		ECVF_Default);

	TAutoConsoleVariable<int32> CVarShadowDepthBufferSize(TEXT("mwh.Shadow.DepthBufferSize"), 0,
		TEXT("The largest shadow depth buffer the renderer may allocate, when the RHI leaves it at the engine's 2048 default (the "
			"WebGPU RHI does; D3D12, Vulkan and Metal set it to their largest texture): 0 = the RHI's largest texture, as those do; "
			"N = N; -1 = leave the RHI's value. Below r.Shadow.MaxResolution (4096 at Cinematic and Epic) every spot light's shadow map "
			"is drawn at half the resolution it is natively, so it shadows the surface that casts it (the face and the garment drew "
			"10-24 % darker in the browser under the shadow-casting spot lights). Read once, at the first view"));

	/** Raises GMaxShadowDepthBufferSizeX/Y once to what the RHI's textures allow (never lowers them) */
	void RaiseShadowDepthBufferLimit()
	{
		static bool bDone = false;
		if (bDone)
		{
			return;
		}
		bDone = true;
		const int32 Setting = CVarShadowDepthBufferSize.GetValueOnGameThread();
		if (Setting < 0)
		{
			return;
		}
		const int32 Wanted = FMath::Min<int32>(Setting > 0 ? Setting : int32(GMaxTextureDimensions), int32(GMaxTextureDimensions));
		if (Wanted <= GMaxShadowDepthBufferSizeX && Wanted <= GMaxShadowDepthBufferSizeY)
		{
			return;
		}
		UE_LOGF(LogMwhView, Display, "MWH shadow depth buffer limit %d x %d -> %d (the RHI's largest texture %d)", int32(GMaxShadowDepthBufferSizeX),
			int32(GMaxShadowDepthBufferSizeY), Wanted, int32(GMaxTextureDimensions));
		// (the renderer reads it on the render thread)
		ENQUEUE_RENDER_COMMAND(MwhShadowDepthBufferLimit)([Wanted](FRHICommandListImmediate&)
			{
				GMaxShadowDepthBufferSizeX = FMath::Max<int32>(GMaxShadowDepthBufferSizeX, Wanted);
				GMaxShadowDepthBufferSizeY = FMath::Max<int32>(GMaxShadowDepthBufferSizeY, Wanted);
			});
	}
}

void MwhApplyStartScalability()
{
	const int32 Level = CVarStartScalability.GetValueOnGameThread();
	if (Level < 0)
	{
		return;
	}
	Scalability::FQualityLevels Levels = Scalability::GetQualityLevels();
	Levels.SetFromSingleQualityLevel(FMath::Clamp(Level, 0, 4));
	Scalability::SetQualityLevels(Levels, /*bForce*/ true);
	const Scalability::FQualityLevels Now = Scalability::GetQualityLevels();
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SCALABILITY level=%d shadows=%d textures=%d effects=%d postprocess=%d resolution=%.0f"), Level,
		Now.ShadowQuality, Now.TextureQuality, Now.EffectsQuality, Now.PostProcessQuality, Now.ResolutionQuality));
}

namespace
{
	float GViewCentreShift = 0.f;
	int32 GNeutralMaterials = 0;
	float GFarPlane = 0.f;
}

void MwhSetFarPlane(float Cm)
{
	GFarPlane = Cm;
}

void MwhSetNeutralMaterials(int32 Mode)
{
	GNeutralMaterials = FMath::Clamp(Mode, 0, 2);
}

FSceneView* UMwhLocalPlayer::CalcSceneView(FSceneViewFamily* ViewFamily, FVector& OutViewLocation, FRotator& OutViewRotation, FViewport* Viewport, FViewElementDrawer* ViewDrawer,
	int32 StereoViewIndex)
{
	FSceneView* const View = Super::CalcSceneView(ViewFamily, OutViewLocation, OutViewRotation, Viewport, ViewDrawer, StereoViewIndex);
	if (View && GNeutralMaterials != 0 && GEngine)
	{
		// (the values UGameViewportClient::Draw gives the view for VMI_Lit_DetailLighting and VMI_LightingOnly; w 0: nothing of the material's own is left)
		const FLinearColor& Grey = GEngine->LightingOnlyBrightness;
		const float Gloss = GNeutralMaterials == 1 ? 0.1f : 0.f;
		View->DiffuseOverrideParameter = FVector4f(Grey.R, Grey.G, Grey.B, 0.f);
		View->SpecularOverrideParameter = FVector4f(Gloss, Gloss, Gloss, 0.f);
	}
	return View;
}

void MwhSetViewCentreShift(float NdcX)
{
	GViewCentreShift = FMath::Clamp(NdcX, -0.9f, 0.9f);
}

bool UMwhLocalPlayer::GetProjectionData(FViewport* Viewport, FSceneViewProjectionData& ProjectionData, int32 StereoViewIndex) const
{
	if (!Super::GetProjectionData(Viewport, ProjectionData, StereoViewIndex))
	{
		return false;
	}
	// the picture's centre moved sideways (an off-centre projection: x / w shifts by the amount); rendering and deprojection both read
	// this projection, so a click still finds what is under it
	if (GViewCentreShift != 0.f && ProjectionData.IsPerspectiveProjection())
	{
		ProjectionData.ProjectionMatrix.M[2][0] += GViewCentreShift;
	}
	return true;
}

bool UMwhLocalPlayer::CalcSceneViewInitOptions(FSceneViewInitOptions& OutInitOptions, FViewport* Viewport, FViewElementDrawer* ViewDrawer,
	int32 StereoViewIndex)
{
	if (!Super::CalcSceneViewInitOptions(OutInitOptions, Viewport, ViewDrawer, StereoViewIndex))
	{
		return false;
	}
	RaiseShadowDepthBufferLimit();
	const float Grey = CVarViewBackground.GetValueOnGameThread();
	if (Grey >= 0.f)
	{
		OutInitOptions.BackgroundColor = FLinearColor(Grey, Grey, Grey);
	}
	if (GFarPlane > 0.f)
	{
		OutInitOptions.OverrideFarClippingPlaneDistance = GFarPlane;
	}
	return true;
}
