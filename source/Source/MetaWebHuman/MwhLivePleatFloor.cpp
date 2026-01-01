// The skin beside a pleated skirt, posed each frame, and the ring of its knife edges put outside it before it is folded (mwh.Cloth.PleatFloor).
// The sewn part of the skirt goes with the pelvis, the hip under it with the thigh: in a squat or a deep bend the front of a heavy hip stood up to 3.7 cm outside the rows that
// are held and the first ones that hang, and the panels came out of it crosswise, as light shards beside the jumper's hem. The colliders cannot help: a held row does not
// move for them, and they lie deeper than the skin there. In the squat the lower rows lie on the raised thighs, whose skin came out between the pleats there: the skin is asked
// for along the whole skirt, and below the hem what a raised thigh brings under it.

#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/IConsoleManager.h"
#include "MwhBodyTypes.h"
#include "MwhGarmentComponent.h"
#include "MwhLiveFace.h"
#include "MwhOutfitFit.h"
#include "MwhPage.h"

namespace
{
	TAutoConsoleVariable<int32> CVarPleatFloor(TEXT("mwh.Cloth.PleatFloor"), 1,
		TEXT("1: a pleated skirt is drawn outside the skin of hips and thighs where a raised thigh brings it out through the pleats (MwhOutfitFit::PleatsOverSkin; read each frame). 0: as "
			"simulated: the upper rows lay up to 3.7 cm inside a heavy hip in the squat, and the pleats came out of it as shards. 2: with a line of what it costs (UE_RUN MWH_PLEAT_FLOOR). "
			"3: only beside the upper 22 cm of the skirt, as before (read when a garment is fitted)"));
	/** How far below the hem the skin is asked for (cm at rest); before, with mode 3: only the rows this far under the first one */
	constexpr float PleatFloorBeyondCm = 14.f, PleatFloorDownCm = 22.f;
}

void AMwhLiveFace::MakePleatFloor(TConstArrayView<FVector3f> Body, TConstArrayView<uint32> BodyIndices, TConstArrayView<FSkelMeshSkinWeightInfo> BodyWeights, TConstArrayView<FMatrix44f> Reference,
	const MwhOutfitFit::FPleats* Pleats, TConstArrayView<FVector3f> Particles, MwhOutfitFit::FPleatSkin& Skin)
{
	if (Pleats && BodyWeights.Num() == Body.Num() && !BodyIndices.IsEmpty() && !Reference.IsEmpty())
	{
		const bool bUpper = CVarPleatFloor.GetValueOnAnyThread() == 3;
		MwhOutfitFit::MakePleatSkin(*Pleats, Particles, bUpper ? PleatFloorDownCm : TNumericLimits<float>::Max(), bUpper ? 0.f : PleatFloorBeyondCm, Body, BodyIndices, Skin);
		TMap<int32, int32> Known;
		for (const int32 V : Skin.Vertices)
		{
			const FSkelMeshSkinWeightInfo& W = BodyWeights[V];
			float Sum = 0.f;
			const int32 First = Skin.Shares.Num();
			for (int32 I = 0; I < MAX_TOTAL_INFLUENCES && W.Weights[I] > 0; ++I)
			{
				const int32 Bone = W.Bones[I];
				if (!Reference.IsValidIndex(Bone))
				{
					continue;
				}
				int32* At = Known.Find(Bone);
				if (!At)
				{
					At = &Known.Add(Bone, Skin.Bones.Add(Bone));
					Skin.RefInverse.Add(Reference[Bone].Inverse());
				}
				Skin.Shares.Emplace(*At, float(W.Weights[I]));
				Sum += float(W.Weights[I]);
			}
			for (int32 I = First; I < Skin.Shares.Num(); ++I)
			{
				Skin.Shares[I].Value /= FMath::Max(Sum, 1.f);
			}
			Skin.Ends.Add(Skin.Shares.Num());
		}
	}
}

void AMwhLiveFace::UpdatePleatFloor(UMwhGarmentComponent& Garment)
{
	const int32 Mode = CVarPleatFloor.GetValueOnGameThread();
	const MwhOutfitFit::FPleatSkin& Skin = Garment.GetClothPleatSkin();
	TArray<FVector3f> Points, Normals;
	const double Start = FPlatformTime::Seconds();
	if (Mode != 0 && BodyComponent && !Skin.Vertices.IsEmpty())
	{
		const TArray<FTransform>& Pose = BodyComponent->GetComponentSpaceTransforms();
		TArray<FMatrix44f, TInlineAllocator<48>> Now;
		for (int32 At = 0; At < Skin.Bones.Num() && Pose.IsValidIndex(Skin.Bones[At]); ++At)
		{
			Now.Add(Skin.RefInverse[At] * FMatrix44f(Pose[Skin.Bones[At]].ToMatrixWithScale()));
		}
		if (Now.Num() == Skin.Bones.Num())
		{
			Points.SetNumUninitialized(Skin.Vertices.Num());
			Normals.SetNumUninitialized(Skin.Vertices.Num());
			int32 At = 0;
			for (int32 P = 0; P < Points.Num(); ++P)
			{
				FVector3f Place = FVector3f::ZeroVector, Out = FVector3f::ZeroVector;
				for (; At < Skin.Ends[P]; ++At)
				{
					const FMatrix44f& M = Now[Skin.Shares[At].Key];
					Place += FVector3f(M.TransformPosition(Skin.Points[P])) * Skin.Shares[At].Value;
					Out += FVector3f(M.TransformVector(Skin.Normals[P])) * Skin.Shares[At].Value;
				}
				Points[P] = Place;
				Normals[P] = Out.GetSafeNormal();
			}
		}
	}
	const int32 Num = Points.Num();
	Garment.SetClothFloor(MoveTemp(Points), MoveTemp(Normals));
	if (Mode == 2 && Num > 0)
	{
		static double Sum = 0.0;
		static int32 Frames = 0;
		Sum += FPlatformTime::Seconds() - Start;
		if (++Frames == 120)
		{
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_PLEAT_FLOOR points=%d bones=%d pose_ms=%.4f push_ms=%.4f moved=%d most_cm=%.2f"), Num, Skin.Bones.Num(), 1000.0 * Sum / Frames, Garment.GetFloorMs(),
				Garment.GetFloorMoved(), Garment.GetFloorMostCm()));
			Sum = 0.0;
			Frames = 0;
		}
	}
}
