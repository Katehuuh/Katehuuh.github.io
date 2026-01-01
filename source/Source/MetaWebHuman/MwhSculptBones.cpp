// The Debug menu's Bones: the face's and the body's skeleton over the picture, as the Creator's viewport shows them through the engine's skeletal debug
// drawing: a sphere at each joint, a cone from it to each bone that hangs from it, every bone in a colour of its own, in front of the character. Here the
// outlines of both, on the canvas. The rest of the overlay is MwhSculptHUD.cpp.
#include "MwhSculptHUD.h"

#include "BatchedElements.h"
#include "CanvasTypes.h"
#include "Engine/Canvas.h"
#include "GlobalRenderResources.h"
#include "MwhLiveFace.h"
#include "MwhSculptPlayerController.h"

namespace
{
	/** Strokes with soft edges, all in one batch and with shared corners: the two skeletons have some 1200 bones */
	struct FMwhBoneStrokes
	{
		explicit FMwhBoneStrokes(FCanvas& InCanvas)
			: Batch(InCanvas.GetBatchedElements(FCanvas::ET_Triangle, nullptr, GWhiteTexture, SE_BLEND_Translucent)), HitProxy(InCanvas.GetHitProxyId())
		{
		}

		/** Half: how far the stroke reaches to either side, fading out */
		void Line(const FVector2D& A, const FVector2D& B, const FLinearColor& Color, double Half)
		{
			const FVector2D Along = (B - A).GetSafeNormal();
			const FVector2D Across = FVector2D(-Along.Y, Along.X) * Half;
			const FLinearColor Clear(Color.R, Color.G, Color.B, 0.f);
			const FIntVector FromA(Corner(A - Across, Clear), Corner(A, Color), Corner(A + Across, Clear));
			const FIntVector ToB(Corner(B - Across, Clear), Corner(B, Color), Corner(B + Across, Clear));
			Join(FromA, ToB);
		}

		void Ring(const FVector2D& At, double Radius, const FLinearColor& Color, double Half)
		{
			const int32 Sides = FMath::Clamp(FMath::CeilToInt32(Radius * 0.8), 6, 20);
			const FLinearColor Clear(Color.R, Color.G, Color.B, 0.f);
			FIntVector First(0, 0, 0), Last(0, 0, 0);
			for (int32 Step = 0; Step < Sides; ++Step)
			{
				const double Angle = UE_DOUBLE_TWO_PI * double(Step) / double(Sides);
				const FVector2D Out(FMath::Cos(Angle), FMath::Sin(Angle));
				const FIntVector Now(Corner(At + Out * FMath::Max(Radius - Half, 0.0), Clear), Corner(At + Out * Radius, Color), Corner(At + Out * (Radius + Half), Clear));
				if (Step == 0)
				{
					First = Now;
				}
				else
				{
					Join(Last, Now);
				}
				Last = Now;
			}
			Join(Last, First);
		}

	private:
		int32 Corner(const FVector2D& At, const FLinearColor& Color)
		{
			return Batch->AddVertexf(FVector4f(float(At.X), float(At.Y), 0.f, 1.f), FVector2f::ZeroVector, Color, HitProxy);
		}
		/** The two bands between one cut across a stroke (edge, middle, edge) and the next */
		void Join(const FIntVector& From, const FIntVector& To)
		{
			for (int32 Band = 0; Band < 2; ++Band)
			{
				Batch->AddTriangle(From[Band], From[Band + 1], To[Band + 1], GWhiteTexture, SE_BLEND_Translucent);
				Batch->AddTriangle(From[Band], To[Band + 1], To[Band], GWhiteTexture, SE_BLEND_Translucent);
			}
		}

		FBatchedElements* Batch;
		FHitProxyId HitProxy;
	};
}

void AMwhSculptHUD::DrawBones(const AMwhSculptPlayerController& PC, const AMwhLiveFace& Face, float Scale)
{
	if (!Canvas || !Canvas->Canvas || !(PC.bDebugFaceBones || PC.bDebugBodyBones))
	{
		return;
	}
	struct FJoint
	{
		FVector2D At = FVector2D::ZeroVector;
		double Radius = 0.0;
		bool bShown = false;
	};
	FMwhBoneStrokes Strokes(*Canvas->Canvas);
	const double Half = 1.5 * double(Scale) + 0.4;
	const FBox2D Picture(FVector2D::ZeroVector, FVector2D(Canvas->ClipX, Canvas->ClipY));
	TArray<AMwhLiveFace::FDebugBone> Bones;
	TArray<FJoint> Joints;
	for (const bool bBody : { false, true })
	{
		if (!(bBody ? PC.bDebugBodyBones : PC.bDebugFaceBones))
		{
			continue;
		}
		// (the engine's size: the sphere's radius in cm. At 0 the bones are lines)
		const double Cm = double(FMath::Clamp(bBody ? PC.DebugBodyBoneSize : PC.DebugFaceBoneSize, 0.f, 1.f));
		Face.GetDebugBones(Bones, bBody);
		Joints.Reset(Bones.Num());
		for (const AMwhLiveFace::FDebugBone& Bone : Bones)
		{
			FJoint& Joint = Joints.AddDefaulted_GetRef();
			float Depth = 0.f;
			Joint.bShown = PC.ProjectToScreen(Bone.At, Joint.At, Depth);
			Joint.Radius = Joint.bShown ? Cm * PC.PixelsPerCmAt(Depth) : 0.0;
		}
		for (int32 Index = 0; Index < Bones.Num(); ++Index)
		{
			const FJoint& Joint = Joints[Index];
			if (!Joint.bShown)
			{
				continue;
			}
			// (the engine's colours: GetSemiRandomColorForBone)
			auto ColorOf = [](int32 Bone) { return FLinearColor::IntToDistinctColor(Bone, 0.75f, 1.f, 90.f); };
			if (Joint.Radius > 0.5 && Picture.ExpandBy(Joint.Radius + Half).IsInside(Joint.At))
			{
				Strokes.Ring(Joint.At, Joint.Radius, ColorOf(Bones[Index].Bone), Half);
			}
			const int32 Above = Bones[Index].Parent;
			if (!Joints.IsValidIndex(Above) || !Joints[Above].bShown)
			{
				continue;
			}
			const FJoint& Parent = Joints[Above];
			FBox2D Around(ForceInit);
			Around += Joint.At;
			Around += Parent.At;
			if (!Picture.Intersect(Around.ExpandBy(Parent.Radius + Half)))
			{
				continue;
			}
			// the cone, in its parent's colour: from the parent's sphere, as wide as that, to a point at this one's; two joints whose spheres touch have a line between them
			const FLinearColor Color = ColorOf(Bones[Above].Bone);
			const double Length = FVector::Dist(Bones[Above].At, Bones[Index].At);
			const FVector2D Way = Joint.At - Parent.At;
			if (Length > 2.0 * Cm && Parent.Radius > 0.5 && !Way.IsNearlyZero())
			{
				const double Share = Cm / Length;
				const FVector2D From = Parent.At + Way * Share, Tip = Joint.At - Way * Share;
				const FVector2D Wide = FVector2D(-Way.Y, Way.X).GetSafeNormal() * Parent.Radius;
				Strokes.Line(From + Wide, Tip, Color, Half);
				Strokes.Line(From - Wide, Tip, Color, Half);
			}
			else
			{
				Strokes.Line(Parent.At, Joint.At, Color, Half);
			}
		}
	}
}
