#include "MwhHairBuffers.h"
#include "Components/SkeletalMeshComponent.h"
#include "DynamicResolutionState.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/LocalPlayer.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "GroomAsset.h"
#include "GroomComponent.h"
#include "HAL/IConsoleManager.h"
#include "MwhPage.h"
#include "ReferenceSkeleton.h"
#include "RenderGraphBuilder.h"
#include "RenderingThread.h"
#include "SceneView.h"
#include "UnrealClient.h"

namespace
{
	TAutoConsoleVariable<float> CVarHairSamples(TEXT("mwh.Web.HairSamples"), 3.f,
		TEXT("Where the hair's sample buffers are made for the whole view (mwh.Web.StableHairBuffers): room for this many samples in each pixel of the rectangle "
			"around the hair, rounded up to whole samples a pixel of the view (the default 3: 1 a pixel while the hair takes under 30 % of the view, 2 under 60 %, "
			"above it the 3 that r.HairStrands.Visibility.MSAA.MeanSamplePerPixel gives always). 0: always those 3, as before cycle 8"),
		ECVF_Default);
	TAutoConsoleVariable<int32> CVarPoolRelease(TEXT("mwh.Web.PoolRelease"), 3,
		TEXT("Where the hair's sample buffers are made for the whole view: frames after which a set that another size replaced leaves the renderer's buffer "
			"pool (at least 2). 0: the renderer's own 30"),
		ECVF_Default);

	// (the pool lets go of a buffer that was not asked for in the last 30 of its ticks: RenderGraphResourcePool.cpp, kFramesUntilRelease)
	constexpr int32 PoolFrames = 30;
	// the hair's rectangle with this much room to its sides counts, and a smaller size of the buffers waits until it fits this much better for a while
	constexpr float ShareRoom = 1.1f;
	constexpr float ShareRoomDown = 1.4f;
	constexpr double DownAfterSeconds = 2.0;

	struct FHairBufferState
	{
		float FullMean = -1.f;   // the setting as the project has it
		int32 Samples = 0;       // samples a pixel asked for now; 0: not set yet
		double FitsLessSince = -1.0;
		FIntPoint View = FIntPoint::ZeroValue;
		float Fraction = 0.f;
		int32 ReleaseIn = 0;
	};
	FHairBufferState GHairBuffers;

	/** The box of a worn groom's strands in the world: its rest shape carried by the head */
	bool StrandsBox(const UGroomComponent* Groom, const FTransform& Head, FBox& OutLocal, FTransform& OutToWorld)
	{
		if (!Groom || !Groom->GroomAsset || !Groom->IsVisible())
		{
			return false;
		}
		FBox Box(ForceInit);
		for (const FHairGroupPlatformData& Group : Groom->GroomAsset->GetHairGroupsPlatformData())
		{
			if (Group.Strands.HasValidData())
			{
				Box += Group.Strands.GetBounds();
			}
		}
		if (!Box.IsValid)
		{
			return false;
		}
		// (room for hair that swings and for a head made larger than the one the groom was made on)
		OutLocal = Box.ExpandBy(Box.GetExtent() * 0.1 + FVector(3.0));
		OutToWorld = Groom->GetRelativeTransform() * Head;
		return true;
	}

	/** Where the head's pose puts what was made around its rest place */
	FTransform HeadPoseToWorld(const USkeletalMeshComponent* Face)
	{
		const USkeletalMesh* Mesh = Face ? Face->GetSkeletalMeshAsset() : nullptr;
		if (!Mesh)
		{
			return FTransform::Identity;
		}
		const FReferenceSkeleton& Skeleton = Mesh->GetRefSkeleton();
		const TArray<FTransform>& Pose = Face->GetComponentSpaceTransforms();
		const int32 Head = Skeleton.FindBoneIndex(TEXT("head"));
		if (!Pose.IsValidIndex(Head))
		{
			return Face->GetComponentTransform();
		}
		FTransform Rest = FTransform::Identity;
		for (int32 Bone = Head; Bone != INDEX_NONE; Bone = Skeleton.GetParentIndex(Bone))
		{
			Rest = Rest * Skeleton.GetRefBonePose()[Bone];
		}
		return Rest.Inverse() * Pose[Head] * Face->GetComponentTransform();
	}

	/** The share of the view that the rectangle around the worn strands takes: 0 without any, 1 when it cannot be said */
	float HairShareOfView(const UWorld* World, TConstArrayView<UGroomComponent*> Grooms, const USkeletalMeshComponent* Face)
	{
		const UGameViewportClient* Client = World ? World->GetGameViewport() : nullptr;
		const ULocalPlayer* Player = Client ? GEngine->GetFirstGamePlayer(Client) : nullptr;
		FSceneViewProjectionData Projection;
		if (!Player || !Client->Viewport || !Player->GetProjectionData(Client->Viewport, Projection))
		{
			return 1.f;
		}
		const FMatrix ToClip = Projection.ComputeViewProjectionMatrix();
		const FTransform Head = HeadPoseToWorld(Face);
		FBox2D Rect(ForceInit);
		for (const UGroomComponent* Groom : Grooms)
		{
			FBox Local;
			FTransform ToWorld;
			if (!StrandsBox(Groom, Head, Local, ToWorld))
			{
				continue;
			}
			FVector Corners[8];
			Local.GetVertices(Corners);
			for (const FVector& Corner : Corners)
			{
				const FVector4 Clip = ToClip.TransformFVector4(FVector4(ToWorld.TransformPosition(Corner), 1.0));
				if (Clip.W <= 1.0)
				{
					return 1.f;   // (beside or behind the camera)
				}
				Rect += FVector2D(Clip.X / Clip.W, Clip.Y / Clip.W);
			}
		}
		if (!Rect.bIsValid)
		{
			return 0.f;
		}
		const FVector2D Min(FMath::Clamp(Rect.Min.X, -1.0, 1.0), FMath::Clamp(Rect.Min.Y, -1.0, 1.0));
		const FVector2D Max(FMath::Clamp(Rect.Max.X, -1.0, 1.0), FMath::Clamp(Rect.Max.Y, -1.0, 1.0));
		return float((Max.X - Min.X) * (Max.Y - Min.Y) / 4.0);
	}

	/** The fewest samples a pixel of the view that hold PerHairPixel in every pixel of the hair's rectangle, at most what the project asks for (which gives a
	 *  view that is all hair FullSamples in each pixel: the measure for PerHairPixel) */
	int32 SamplesFor(float Share, float PerHairPixel, int32 FullSamples)
	{
		return FMath::Clamp(FMath::CeilToInt(Share * PerHairPixel), 1, FullSamples);
	}

	void ApplySamples(const UWorld* World, TConstArrayView<UGroomComponent*> Grooms, const USkeletalMeshComponent* Face)
	{
		static IConsoleVariable* Mean = IConsoleManager::Get().FindConsoleVariable(TEXT("r.HairStrands.Visibility.MSAA.MeanSamplePerPixel"));
		static const IConsoleVariable* Most = IConsoleManager::Get().FindConsoleVariable(TEXT("r.HairStrands.Visibility.MSAA.SamplePerPixel"));
		if (!Mean || !Most)
		{
			return;
		}
		if (GHairBuffers.FullMean < 0.f)
		{
			GHairBuffers.FullMean = Mean->GetFloat();
		}
		const int32 MaxSamples = FMath::Max(Most->GetInt(), 1);
		const int32 FullSamples = FMath::Max(1, FMath::FloorToInt(float(MaxSamples) * FMath::Clamp(GHairBuffers.FullMean, 0.f, 1.f)));
		float Share = 1.f;
		int32 Want = FullSamples;
		if (const float PerHairPixel = CVarHairSamples.GetValueOnGameThread(); PerHairPixel > 0.f)
		{
			Share = HairShareOfView(World, Grooms, Face);
			Want = SamplesFor(Share * ShareRoom, PerHairPixel, FullSamples);
			// more room at once, less only when the view has been calm about it for a while: each change makes the set again
			if (GHairBuffers.Samples > 0 && Want < GHairBuffers.Samples)
			{
				const double Now = World ? double(World->GetRealTimeSeconds()) : 0.0;   // (the game's clock: a run at a fixed step plays faster than the wall's)
				if (SamplesFor(Share * ShareRoomDown, PerHairPixel, FullSamples) >= GHairBuffers.Samples)
				{
					GHairBuffers.FitsLessSince = -1.0;
				}
				else if (GHairBuffers.FitsLessSince < 0.0)
				{
					GHairBuffers.FitsLessSince = Now;
				}
				if (GHairBuffers.FitsLessSince < 0.0 || Now - GHairBuffers.FitsLessSince < DownAfterSeconds)
				{
					Want = GHairBuffers.Samples;
				}
			}
			else
			{
				GHairBuffers.FitsLessSince = -1.0;
			}
		}
		if (Want == GHairBuffers.Samples)
		{
			return;
		}
		GHairBuffers.Samples = Want;
		GHairBuffers.FitsLessSince = -1.0;
		GHairBuffers.ReleaseIn = CVarPoolRelease.GetValueOnGameThread();
		// (a hundredth over the whole number: the renderer rounds the product down)
		Mean->Set(Want == FullSamples ? GHairBuffers.FullMean : (float(Want) + 0.01f) / float(MaxSamples), ECVF_SetByCode);
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HAIR_SAMPLES per_pixel=%d of %d share=%.3f"), Want, MaxSamples, Share));
	}

	void ReleaseReplaced(const UWorld* World)
	{
		const UGameViewportClient* Client = World ? World->GetGameViewport() : nullptr;
		const FIntPoint View = Client && Client->Viewport ? Client->Viewport->GetSizeXY() : FIntPoint::ZeroValue;
		FDynamicResolutionStateInfos Infos;
		GEngine->GetDynamicResolutionCurrentStateInfos(Infos);
		const float Fraction = Infos.Status == EDynamicResolutionStatus::Enabled ? Infos.ResolutionFractionApproximations[GDynamicPrimaryResolutionFraction] : 1.f;
		if (View != GHairBuffers.View || !FMath::IsNearlyEqual(Fraction, GHairBuffers.Fraction, 1e-4f))
		{
			GHairBuffers.View = View;
			GHairBuffers.Fraction = Fraction;
			GHairBuffers.ReleaseIn = CVarPoolRelease.GetValueOnGameThread();
		}
		if (GHairBuffers.ReleaseIn <= 0 || --GHairBuffers.ReleaseIn > 0)
		{
			return;
		}
		// The pool ticks once a frame; the ticks added here make what the last frames did not ask for old enough to go. What they did ask for stays
		// young enough and is young again with the next frame
		const int32 Ticks = PoolFrames + 2 - FMath::Clamp(CVarPoolRelease.GetValueOnGameThread(), 2, PoolFrames);
		ENQUEUE_RENDER_COMMAND(MwhReleaseReplacedBuffers)([Ticks](FRHICommandListImmediate&)
		{
			for (int32 Tick = 0; Tick < Ticks; ++Tick)
			{
				FRDGBuilder::TickPoolElements();
			}
		});
	}
}

void MwhHairBuffers::Tick(const UWorld* World, TConstArrayView<UGroomComponent*> Grooms, const USkeletalMeshComponent* Face)
{
	static const IConsoleVariable* Rect = IConsoleManager::Get().FindConsoleVariable(TEXT("r.HairStrands.RectLightingOptim"));
	if (!GEngine || !Rect || Rect->GetInt() != 0)
	{
		return;   // (the buffers follow the hair's rectangle: the share of the view is in their size already)
	}
	ApplySamples(World, Grooms, Face);
	ReleaseReplaced(World);
}
