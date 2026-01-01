// How a garment's cloth starts again after a pose that no motion led to (a clip picked, its time dragged, a garment fitted), and the cloth's own test lines.
//
// Until cycle 8 such a cloth stood in its skinned shape and had the following tenths of a second of the clip to fall into place: a skirt skinned to a thigh that is
// forward is crushed at the hip. More steps in that frame do not help, they divide the same sixtieth of a second: no time passes, nothing falls. The engine gives a cloth
// one update a frame, caps its time (MaxPhysicsDeltaTime) and takes a tenth of a change of it a frame (time step smoothing), so a longer update is no way either.
// Here the cloth gets MORE UPDATES of the same pose in the frames after it started again (UMwhGarmentComponent::SimulateClothNow), until it has had mwh.Cloth.Restart.SettleS
// of its own time, within mwh.Cloth.Restart.BudgetMs a frame. Docs/CYCLE8_CLOTH.md.

#include "ClothCollisionData.h"
#include "ClothPhysicalMeshData.h"
#include "ClothingAsset.h"
#include "ClothingSimulation.h"
#include "ClothingSimulationInstance.h"
#include "ClothingSimulationInteractor.h"
#include "ClothingSimulationInterface.h"
#include "ClothingSystemRuntimeTypes.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "MwhBodyTypes.h"
#include "MwhGarmentComponent.h"
#include "MwhLiveFace.h"
#include "MwhPage.h"
#include "MwhPerf.h"
#include "MwhSecondaryComponent.h"
#include "MwhWardrobeTypes.h"
#include "PointWeightMap.h"
#include "Utils/ClothingMeshUtils.h"

namespace
{
	TAutoConsoleVariable<int32> CVarClothRestartMode(TEXT("mwh.Cloth.Restart"), 4,
		TEXT("How a garment's cloth starts again when the pose jumps (a clip picked, its time dragged) or the garment is fitted. 0: in its skinned shape, in every one of the three "
			"frames after a pose was set, and it settles while the clip plays (before: crushed at the hip for the first tenths of a second). 1: in its skinned shape, then it gets "
			"mwh.Cloth.Restart.SettleS of its own time as more updates of the same pose in the first frames. 2: its particles stay where they are against the pelvis and the "
			"colliders push, then the same time. 3: a hanging garment starts from its shape at rest carried by the pelvis, then the same time (the others as 1). 4: a hanging garment's "
			"cloth is led there with the body, from the pose before or from its shape at rest, whichever is nearer, no further than mwh.Cloth.Restart.LeadCm in an update, then the same "
			"time (the others, and what hangs from the arms, as 1). 5: always from its shape at rest. In 1 to 5 a frame of the three in which the pose did not jump only carries the cloth along"));
	// With 1, the default before, a skirt whose particles start where they are skinned to in a deep bend or a squat has its front between the belly and the thighs, on the wrong
	// side of the colliders, and no time brings it out: two hems one over the other, a roll at the waist. A cloth that goes there with the body keeps the legs inside
	TAutoConsoleVariable<float> CVarClothLeadCm(TEXT("mwh.Cloth.Restart.LeadCm"), 10.f,
		TEXT("mwh.Cloth.Restart 4 and 5: how far a knee, a foot or the pelvis goes in one of the updates that lead a hanging garment's cloth to the new pose (cm; a run's fastest is 12)"));
	TAutoConsoleVariable<int32> CVarClothLeadMost(TEXT("mwh.Cloth.Restart.LeadMost"), 20, TEXT("... and how many such updates there are at most"));
	TAutoConsoleVariable<float> CVarClothLeadMs(TEXT("mwh.Cloth.Restart.LeadMs"), 60.f,
		TEXT("... and the most of the game thread they take in one frame, all garments together (ms). What does not fit is made in the frames that follow, and until then the cloth is drawn "
			"where it has come to"));
	TAutoConsoleVariable<float> CVarClothSettleS(TEXT("mwh.Cloth.Restart.SettleS"), 0.25f,
		TEXT("Seconds of its own time a cloth gets, while the body stands in the new pose, after it started again (mwh.Cloth.Restart 1 to 3)"));
	TAutoConsoleVariable<float> CVarClothSettleBudget(TEXT("mwh.Cloth.Restart.BudgetMs"), 4.f,
		TEXT("... and the most of the game thread these updates take in one frame, all garments together (ms; the update that crosses it is finished, and one is always made). "
			"What does not fit goes into the frames that follow"));
	TAutoConsoleVariable<float> CVarClothSettleFirst(TEXT("mwh.Cloth.Restart.FirstMs"), 8.f,
		TEXT("... and the most they take in the frame in which the cloth started again, the one that would show the skinned shape (ms, all garments together; never less than BudgetMs). "
			"Measured natively: an update of the Flared Skirt takes 1.75 ms, of the Swing Dress 3 to 4.5, and five updates take the folds of the skinned shape out"));
	// (off by default, measured on the Hoodie and the Shirt, Walk and Run picked from Idle: with it the folds two frames after are a tenth to a third fewer and the largest jump
	// is smaller in three of four cases (the Hoodie's in the Run is a quarter larger), but the longest frame is 16 to 18 ms where it is 9 to 10 without, for about ten frames)
	TAutoConsoleVariable<int32> CVarClothSettleFitted(TEXT("mwh.Cloth.Restart.Fitted"), 0,
		TEXT("1: a fitted garment's cloth (a top, trousers) gets that time as a hanging one's does; 0: the hanging garments only (a fitted garment's skinned shape hangs already, and "
			"what its cloth does beyond it comes with the motion)"));
	TAutoConsoleVariable<float> CVarClothCarryShare(TEXT("mwh.Cloth.Restart.CarryShare"), 0.333f,
		TEXT("In the three frames after a pose was set the cloth starts again only in one in which a knee, a foot, an elbow or a hand went further against the pelvis than this share of "
			"what counts as a jump outside them (12 cm, or 700 cm/s at the clip's rate); in the others it is carried along with the body"));
	TAutoConsoleVariable<int32> CVarClothLines(TEXT("mwh.Cloth.Lines"), 0,
		TEXT("A line of numbers for every worn garment with cloth every this many frames (0: none; UE_RUN MWH_CLOTH_FRAME): free particles and those with a limit of 2 cm or more, the "
			"share of these beyond 0.95 of it, the offset from the skinned place (mean, most), offset over limit (99th percentile, most), the largest change of an offset in one "
			"frame, the edges' length over their rest length, folds over 100 degrees, particles inside a collider, the restart's updates and the longest frame since the last line"));

	/** The time of its own a garment's cloth gets after it started again (s) */
	float SettleSecondsOf(const UMwhOutfit* Outfit)
	{
		return (Outfit && Outfit->bDrapes) || CVarClothSettleFitted.GetValueOnGameThread() != 0 ? FMath::Clamp(CVarClothSettleS.GetValueOnGameThread(), 0.f, 2.f) : 0.f;
	}

	/** The legs' bones take the pelvis' place in the pose the cloth is told: its skinned shape is then the garment's shape at rest, carried by the pelvis and the spine */
	void HangLegsFromPelvis(const USkeletalMeshComponent& Garment, FClothingSimulationContextCommon& Context)
	{
		const USkeletalMesh* Mesh = Garment.GetSkeletalMeshAsset();
		if (!Mesh)
		{
			return;
		}
		const FReferenceSkeleton& Ref = Mesh->GetRefSkeleton();
		static const FName Thighs[2] = { TEXT("thigh_l"), TEXT("thigh_r") };
		for (const FName& Thigh : Thighs)
		{
			const int32 Top = Ref.FindBoneIndex(Thigh);
			const int32 Carrier = Top != INDEX_NONE ? Ref.GetParentIndex(Top) : INDEX_NONE;
			if (!Context.RefToLocals.IsValidIndex(Carrier))
			{
				continue;
			}
			for (int32 Bone = Top; Bone < Ref.GetNum() && Bone < Context.RefToLocals.Num(); ++Bone)
			{
				if (Bone == Top || Ref.BoneIsChildOf(Bone, Top))
				{
					Context.RefToLocals[Bone] = Context.RefToLocals[Carrier];
				}
			}
		}
	}

	/** The pose of the last update a garment's cloth was given (its own mesh's bones, the component's space), or nothing */
	TArray<FTransform> LastClothPose(USkeletalMeshComponent& Garment)
	{
		for (const FClothingSimulationInstance& Instance : Garment.GetClothingSimulationInstances())
		{
			if (const IClothingSimulationContext* Context = Instance.GetClothingSimulation() ? Instance.GetClothingSimulationContext() : nullptr)
			{
				return static_cast<const FClothingSimulationContextCommon*>(Context)->BoneTransforms;
			}
		}
		return {};
	}

	/** A pose between two of the same skeleton (the component's space): every bone turned and moved against its parent, so that a leg keeps its length on the way */
	void PoseBetween(const FReferenceSkeleton& Ref, TConstArrayView<FTransform> From, TConstArrayView<FTransform> To, float Share, TArray<FTransform>& Out)
	{
		Out.SetNumUninitialized(To.Num());
		for (int32 Bone = 0; Bone < To.Num(); ++Bone)
		{
			const int32 Parent = Ref.GetParentIndex(Bone);
			const bool bParent = Parent != INDEX_NONE && Parent < Bone;
			FTransform A = bParent ? From[Bone].GetRelativeTransform(From[Parent]) : From[Bone];
			const FTransform B = bParent ? To[Bone].GetRelativeTransform(To[Parent]) : To[Bone];
			A.BlendWith(B, Share);
			Out[Bone] = bParent ? A * Out[Parent] : A;
		}
	}

	/** The shape at rest of a skeleton whose bones have these poses against their parents (the component's space) */
	TArray<FTransform> RestPoseOf(const FReferenceSkeleton& Ref, const TArray<FTransform>& Local)
	{
		TArray<FTransform> Out;
		Out.SetNumUninitialized(Local.Num());
		for (int32 Bone = 0; Bone < Local.Num(); ++Bone)
		{
			const int32 Parent = Ref.GetParentIndex(Bone);
			Out[Bone] = Parent != INDEX_NONE && Parent < Bone ? Local[Bone] * Out[Parent] : Local[Bone];
		}
		return Out;
	}

	/** How far the knees, the feet and the pelvis go from one pose to another, in the component's space or against the pelvis: the furthest of them (cm) */
	double WayBetween(const FReferenceSkeleton& Ref, TConstArrayView<FTransform> From, TConstArrayView<FTransform> To)
	{
		static const FName Keys[] = { TEXT("pelvis"), TEXT("calf_l"), TEXT("calf_r"), TEXT("foot_l"), TEXT("foot_r") };
		constexpr int32 NumKeys = UE_ARRAY_COUNT(Keys), Parts = 6;
		const int32 Pelvis = Ref.FindBoneIndex(Keys[0]);
		if (Pelvis == INDEX_NONE)
		{
			return 0.0;
		}
		double Way[NumKeys] = {}, WayOnPelvis[NumKeys] = {}, Furthest = 0.0;
		TArray<FTransform> Before(From), Now;
		for (int32 Part = 1; Part <= Parts; ++Part)
		{
			PoseBetween(Ref, From, To, float(Part) / float(Parts), Now);
			for (int32 Key = 0; Key < NumKeys; ++Key)
			{
				if (const int32 Bone = Ref.FindBoneIndex(Keys[Key]); Bone != INDEX_NONE)
				{
					Way[Key] += FVector::Dist(Now[Bone].GetLocation(), Before[Bone].GetLocation());
					WayOnPelvis[Key] += FVector::Dist(Now[Pelvis].InverseTransformPositionNoScale(Now[Bone].GetLocation()), Before[Pelvis].InverseTransformPositionNoScale(Before[Bone].GetLocation()));
					Furthest = FMath::Max3(Furthest, Way[Key], WayOnPelvis[Key]);
				}
			}
			Swap(Before, Now);
		}
		return Furthest;
	}

	/** How deep a point lies in the colliders a cloth was given (the garment component's space; cm, 0: outside all) */
	float DepthInColliders(const FClothCollisionData* Met, const FVector& P)
	{
		double Deepest = 0.0;
		if (Met)
		{
			TBitArray<> Joined(false, Met->Spheres.Num());
			for (const FClothCollisionPrim_SphereConnection& Link : Met->SphereConnections)
			{
				const FClothCollisionPrim_Sphere& A = Met->Spheres[Link.SphereIndices[0]];
				const FClothCollisionPrim_Sphere& B = Met->Spheres[Link.SphereIndices[1]];
				const FVector Axis = B.LocalPosition - A.LocalPosition;
				const double T = FMath::Clamp(FVector::DotProduct(P - A.LocalPosition, Axis) / FMath::Max(Axis.SizeSquared(), 1.e-6), 0.0, 1.0);
				Deepest = FMath::Max(Deepest, FMath::Lerp(double(A.Radius), double(B.Radius), T) - FVector::Dist(P, A.LocalPosition + Axis * T));
				Joined[Link.SphereIndices[0]] = true;
				Joined[Link.SphereIndices[1]] = true;
			}
			for (int32 Index = 0; Index < Met->Spheres.Num(); ++Index)
			{
				if (!Joined[Index])
				{
					Deepest = FMath::Max(Deepest, double(Met->Spheres[Index].Radius) - FVector::Dist(P, Met->Spheres[Index].LocalPosition));
				}
			}
		}
		return float(Deepest);
	}

	/** The cosine of the angle between the two triangles on an edge A B, whose third corners are C (of A B C) and D (of B A D): 1 flat, -1 folded back on itself */
	float FoldCosine(TConstArrayView<FVector3f> Points, uint32 A, uint32 B, uint32 C, uint32 D)
	{
		const FVector3f N1 = FVector3f::CrossProduct(Points[B] - Points[A], Points[C] - Points[A]).GetSafeNormal();
		const FVector3f N2 = FVector3f::CrossProduct(Points[A] - Points[B], Points[D] - Points[B]).GetSafeNormal();
		return FVector3f::DotProduct(N1, N2);
	}

	/** The value below which this share of a list lies (the list is sorted here) */
	float ClothValueAtShare(TArray<float>& Values, float Share)
	{
		if (Values.IsEmpty())
		{
			return 0.f;
		}
		Values.Sort();
		return Values[FMath::Clamp(FMath::FloorToInt32(Share * float(Values.Num())), 0, Values.Num() - 1)];
	}
}

bool AMwhLiveFace::ClothRestartSettles()
{
	return CVarClothRestartMode.GetValueOnGameThread() != 0;
}

bool AMwhLiveFace::PlanClothRestart(double Jump)
{
	if (!ClothSettleHandle.IsValid())
	{
		ClothSettleHandle = FWorldDelegates::OnWorldPostActorTick.AddUObject(this, &AMwhLiveFace::SettleClothAfterTick);
	}
	// The knees, the feet, the elbows and the hands against the pelvis; then the knees in the body component's space, as the jump rule of GetGarmentMoves has them
	static const FName Keys[] = { TEXT("calf_l"), TEXT("calf_r"), TEXT("foot_l"), TEXT("foot_r"), TEXT("lowerarm_l"), TEXT("lowerarm_r"), TEXT("hand_l"), TEXT("hand_r") };
	constexpr int32 NumKeys = UE_ARRAY_COUNT(Keys);
	TArray<FVector> Now;
	Now.Init(FVector::ZeroVector, NumKeys + 2);
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		// (a cloth that is still on its way there does not see the pose before: the frame's own update stays out, SettleClothAfterTick makes the others)
		if (L.OutfitComponent && ClothRestarts[L.Index].LeadAt < 1.f)
		{
			L.OutfitComponent->bDisableClothSimulation = true;
		}
	}
	if (BodyComponent)
	{
		const TArray<FTransform>& Bones = BodyComponent->GetComponentSpaceTransforms();
		const int32 Pelvis = BodyComponent->GetBoneIndex(TEXT("pelvis"));
		const FTransform ToPelvis = Bones.IsValidIndex(Pelvis) ? Bones[Pelvis] : FTransform::Identity;
		for (int32 Key = 0; Key < NumKeys; ++Key)
		{
			const int32 Bone = BodyComponent->GetBoneIndex(Keys[Key]);
			const FVector Place = Bones.IsValidIndex(Bone) ? Bones[Bone].GetLocation() : FVector::ZeroVector;
			Now[Key] = ToPelvis.InverseTransformPositionNoScale(Place);
			if (Key < 2)
			{
				Now[NumKeys + Key] = Place;
			}
		}
	}
	const bool bKnown = ClothKeyPlaces.Num() == Now.Num();
	double Most = 0.0, MostKnee = 0.0;
	for (int32 Key = 0; bKnown && Key < Now.Num(); ++Key)
	{
		const double Went = FVector::Dist(Now[Key], ClothKeyPlaces[Key]);
		if (Key < NumKeys)
		{
			Most = FMath::Max(Most, Went);
		}
		else
		{
			MostKnee = FMath::Max(MostKnee, Went);
		}
	}
	ClothKeyPlaces = MoveTemp(Now);
	const double Before = ClothKeyWent;
	ClothKeyWent = Most;
	if (!ClothRestartSettles() || !bKnown)
	{
		return true;
	}
	// (a knee that jumped by the rule of the frames outside the three starts the cloth again in any case. Else: further than the share of that rule, and more than twice as far
	// as in the frame before. A run moves its feet 10 cm a frame, every frame: that is its motion and no jump; nor is the first frame of a clip after the one that jumped into it)
	return MostKnee > Jump || (Most > Jump * double(FMath::Clamp(CVarClothCarryShare.GetValueOnGameThread(), 0.05f, 1.f)) && Most > 2.0 * Before);
}

void AMwhLiveFace::RestartLayerCloth(const FMwhOutfitLayer& Layer, bool bAgain)
{
	USkeletalMeshComponent* Component = Layer.OutfitComponent;
	if (!Component)
	{
		return;
	}
	if (UMwhGarmentComponent* Garment = bAgain ? Cast<UMwhGarmentComponent>(Component) : nullptr)
	{
		Garment->ForgetClothSteady();
	}
	const int32 Mode = CVarClothRestartMode.GetValueOnGameThread();
	FClothRestart& State = ClothRestarts[FMath::Clamp(Layer.Index, 0, MwhWardrobe::NumOutfitLayers - 1)];
	if (Mode == 0)
	{
		Component->ForceClothNextUpdateTeleportAndReset();
		// (for the test line only)
		State.FramesSince = 0;
		return;
	}
	if (!bAgain)
	{
		// (the pose did not jump in this frame: the cloth keeps its shape and goes with the body, whatever the body did as a whole, a turn in one frame or a step of its root)
		Component->ForceClothNextUpdateTeleport();
		return;
	}
	if (LeadsCloth(Layer))
	{
		// (from where its last update had the body; one made anew has had none yet, and begins in its shape at rest)
		if (!State.bLeadFromRest)
		{
			State.LeadFrom = LastClothPose(*Component);
			State.bLeadFromRest = Mode == 5;
		}
		State.LeadAt = 0.f;
		State.LeadStep = 0.f;
		Component->bDisableClothSimulation = true;
	}
	else if (Mode == 2)
	{
		Component->ForceClothNextUpdateTeleport();
	}
	else
	{
		Component->ForceClothNextUpdateTeleportAndReset();
	}
	State.SettleLeft = SettleSecondsOf(Layer.ShownOutfit);
	State.bHangFirst = Mode == 3 && Layer.ShownOutfit && Layer.ShownOutfit->bDrapes;
	State.FramesSince = 0;
}

void AMwhLiveFace::NoteClothMade(const FMwhOutfitLayer& Layer)
{
	FClothRestart& State = ClothRestarts[FMath::Clamp(Layer.Index, 0, MwhWardrobe::NumOutfitLayers - 1)];
	State.Offsets.Reset();
	State.bHangFirst = false;
	State.FramesSince = 0;
	// (a cloth made anew stands in its skinned shape, as one that started again)
	State.SettleLeft = ClothRestartSettles() ? SettleSecondsOf(Layer.WornOutfit) : 0.f;
	State.bLeadFromRest = Layer.WornOutfit && Layer.WornOutfit->bDrapes && CVarClothRestartMode.GetValueOnGameThread() >= 4;
	State.LeadAt = State.bLeadFromRest ? 0.f : 1.f;
	State.LeadStep = 0.f;
	State.LeadFrom.Reset();
	if (UMwhGarmentComponent* Garment = Cast<UMwhGarmentComponent>(Layer.OutfitComponent))
	{
		Garment->ForgetClothSteady();
	}
}

bool AMwhLiveFace::LeadsCloth(const FMwhOutfitLayer& Layer) const
{
	return CVarClothRestartMode.GetValueOnGameThread() >= 4 && Layer.ShownOutfit && Layer.ShownOutfit->bDrapes && Secondary && Cast<UMwhGarmentComponent>(Layer.OutfitComponent)
		&& Secondary->GetClothOuterCollisions(Layer.OutfitComponent) && !Secondary->ClothHangsFromArms(Layer.OutfitComponent);
}

bool AMwhLiveFace::LeadCloth(UMwhGarmentComponent& Garment, FClothRestart& State, float Step, double MostMs)
{
	const USkeletalMesh* Mesh = Garment.GetSkeletalMeshAsset();
	const FClothCollisionData* Outer = Secondary ? Secondary->GetClothOuterCollisions(&Garment) : nullptr;
	if (!Mesh || !Outer || Garment.GetClothingSimulationInstances().IsEmpty())
	{
		State.LeadAt = 1.f;
		return false;
	}
	const FReferenceSkeleton& Ref = Mesh->GetRefSkeleton();
	// (the component's own rest pose when a fit gave it one, as its skinning uses)
	const FSkelMeshRefPoseOverride* Own = Garment.GetRefPoseOverride().Get();
	const bool bOwn = Own && Own->RefBasesInvMatrix.Num() == Mesh->GetRefBasesInvMatrix().Num() && Own->RefBonePoses.Num() == Ref.GetNum();
	const TArray<FMatrix44f>& RefInverse = bOwn ? Own->RefBasesInvMatrix : Mesh->GetRefBasesInvMatrix();
	const int32 Pelvis = Ref.FindBoneIndex(TEXT("pelvis"));
	TArray<FTransform> There, Between;
	FClothCollisionData Moved;
	double Used = 0.0, Last = 0.0;
	int32 Made = 0;
	bool bMade = true;
	while (bMade && State.LeadAt < 1.f && (Made == 0 || Used + Last <= MostMs))
	{
		const double Start = FPlatformTime::Seconds();
		bool bBegins = false, bPlaced = false;
		Garment.ResetClothTeleportMode();
		bMade = Garment.SimulateClothNow(Step, [&](FClothingSimulationContextCommon& Context)
			{
				There = Context.BoneTransforms;
				if (There.Num() != Ref.GetNum())
				{
					State.LeadAt = 1.f;
					return;
				}
				if (State.LeadStep <= 0.f)
				{
					// (from the pose before, or from the shape at rest when that is nearer: the cloth begins there anew, whatever the pose before had done to it)
					const TArray<FTransform> Rest = RestPoseOf(Ref, bOwn ? Own->RefBonePoses : Ref.GetRefBonePose());
					const double WayFromRest = WayBetween(Ref, Rest, There);
					const double WayFromLast = State.bLeadFromRest || State.LeadFrom.Num() != There.Num() ? TNumericLimits<double>::Max() : WayBetween(Ref, State.LeadFrom, There);
					bBegins = WayFromRest < WayFromLast;
					if (bBegins)
					{
						// one update in the shape at rest: the cloth hangs, and its colliders are where that shape has them
						State.LeadFrom = Rest;
						State.bLeadFromRest = false;
					}
					State.LeadStep = 1.f / float(FMath::Clamp(FMath::CeilToInt32(FMath::Min(WayFromRest, WayFromLast) / double(FMath::Max(CVarClothLeadCm.GetValueOnGameThread(), 1.f))), 1,
						FMath::Clamp(CVarClothLeadMost.GetValueOnGameThread(), 1, 60)));
				}
				if (bBegins)
				{
					Context.TeleportMode = EClothingTeleportMode::TeleportAndReset;
					Context.VelocityScale = 0.f;
				}
				if (!bPlaced)
				{
					// (once an update, however many simulations the garment has)
					bPlaced = true;
					State.LeadAt = bBegins ? 0.f : State.LeadAt + State.LeadStep > 0.999f ? 1.f : State.LeadAt + State.LeadStep;
				}
				if (State.LeadAt < 1.f)
				{
					PoseBetween(Ref, State.LeadFrom, There, State.LeadAt, Between);
					Context.BoneTransforms = Between;
					for (int32 Bone = 0; Bone < Between.Num() && Bone < Context.RefToLocals.Num() && Bone < RefInverse.Num(); ++Bone)
					{
						Context.RefToLocals[Bone] = RefInverse[Bone] * FMatrix44f(Between[Bone].ToMatrixWithScale());
					}
				}
			},
			[&](FClothingSimulationInstance& Instance)
			{
				// (the arms and the balls of the soft regions are given in their places in the pose that is: they go with the pelvis on the way)
				if (There.Num() != Ref.GetNum() || Pelvis == INDEX_NONE)
				{
					return;
				}
				const TArray<FTransform>& Now = State.LeadAt < 1.f ? Between : There;
				Moved.Reset();
				Moved.Append(*Outer);
				for (FClothCollisionPrim_Sphere& Sphere : Moved.Spheres)
				{
					Sphere.LocalPosition = Now[Pelvis].TransformPositionNoScale(There[Pelvis].InverseTransformPositionNoScale(Sphere.LocalPosition));
				}
				Instance.ClearExternalCollisions();
				if (!Moved.IsEmpty())
				{
					Instance.AddExternalCollisions(Moved);
				}
			});
		Last = (FPlatformTime::Seconds() - Start) * 1000.0;
		Used += Last;
		++Made;
	}
	State.LeadAt = bMade ? State.LeadAt : 1.f;
	State.UpdatesNow += Made;
	State.Updates += Made;
	State.UpdateMs += float(Used);
	return Made > 0;
}

void AMwhLiveFace::SettleClothAfterTick(UWorld* World, ELevelTick TickType, float DeltaSeconds)
{
	if (World != GetWorld() || DeltaSeconds <= 0.f)
	{
		return;
	}
	const int32 Lines = CVarClothLines.GetValueOnGameThread();
	const bool bSettles = ClothRestartSettles();
	int32 Owed = 0;
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		Owed += ClothRestarts[L.Index].SettleLeft > 0.f && IsLayerShown(L) ? 1 : 0;
	}
	// (each garment its share of the frame's budget; an update takes the frame's own time, as the one the engine made)
	const double Later = double(FMath::Max(CVarClothSettleBudget.GetValueOnGameThread(), 0.f)) / double(FMath::Max(Owed, 1));
	const double First = double(FMath::Max(CVarClothSettleFirst.GetValueOnGameThread(), 0.f)) / double(FMath::Max(Owed, 1));
	const float Step = FMath::Clamp(DeltaSeconds, 1.f / 120.f, 1.f / 30.f);
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		FClothRestart& State = ClothRestarts[L.Index];
		State.UpdatesNow = 0;
		const bool bShown = IsLayerShown(L);
		UMwhGarmentComponent* Garment = bShown ? Cast<UMwhGarmentComponent>(L.OutfitComponent) : nullptr;
		if (L.OutfitComponent)
		{
			L.OutfitComponent->bDisableClothSimulation = false;
		}
		State.LeadAt = LeadsCloth(L) ? State.LeadAt : bShown ? 1.f : State.LeadAt;
		if (!bSettles)
		{
			State.SettleLeft = 0.f;
			State.bHangFirst = false;
		}
		// (a garment that is not shown yet keeps what it is owed)
		double Used = 0.0;
		if (Garment && State.SettleLeft > 0.f)
		{
			// (the frame in which a cloth starts again has more steps, for the legs that jumped: these updates have a body that stands, and take the usual ones.
			// GetGarmentMoves sets the next frame's)
			if (UClothingSimulationInteractor* Interactor = Garment->GetClothingSimulationInteractor())
			{
				Interactor->SetNumSubsteps(ClothStepsOf(L, /*bReset*/ false, 1.0));
			}
		}
		// (the frame in which it started again is the one that shows the skinned shape: it may take more. An update is made only if one more of the last one's cost still fits;
		// the first is always made)
		const double Share = State.FramesSince == 0 ? FMath::Max(First, Later) : Later;
		double Last = 0.0;
		const bool bLed = Garment && State.LeadAt < 1.f && LeadCloth(*Garment, State, Step, double(FMath::Max(CVarClothLeadMs.GetValueOnGameThread(), 0.f)) / double(FMath::Max(Owed, 1)));
		if (bLed)
		{
			// (in the frame it arrives in too: the one before drew the folds of a pose on the way)
			Garment->ForgetClothSteady();
		}
		if (bLed && State.LeadAt < 1.f)
		{
			// (not there yet: this frame draws the garment as it is skinned, the legs inside; UpdateClothBlend sets the weight again in the next tick)
			Garment->ClothBlendWeight = 0.f;
		}
		while (Garment && !bLed && State.SettleLeft > 0.f && (State.UpdatesNow == 0 || Used + Last <= Share))
		{
			const double Start = FPlatformTime::Seconds();
			bool bUpdated = false;
			if (State.bHangFirst)
			{
				State.bHangFirst = false;
				Garment->ForceClothNextUpdateTeleportAndReset();
				bUpdated = Garment->SimulateClothNow(Step, [Garment](FClothingSimulationContextCommon& Context) { HangLegsFromPelvis(*Garment, Context); });
			}
			else
			{
				bUpdated = Garment->SimulateClothNow(Step, [](FClothingSimulationContextCommon&) {});
			}
			if (!bUpdated)
			{
				State.SettleLeft = 0.f;
				break;
			}
			const double Ms = (FPlatformTime::Seconds() - Start) * 1000.0;
			State.SettleLeft -= Step;
			++State.UpdatesNow;
			++State.Updates;
			State.UpdateMs += float(Ms);
			Used += Ms;
			Last = Ms;
		}
		if (Lines > 0 && bShown)
		{
			++State.Frames;
			State.FrameMsMost = FMath::Max(State.FrameMsMost, FMwhPerf::Get().LastFrameMs());
			TraceClothFrame(L, State, State.Frames >= Lines);
		}
		else if (Lines <= 0 && (State.Frames > 0 || !State.Offsets.IsEmpty()))
		{
			// (the lines are off: the next ones count from when they are asked for)
			State.Frames = 0;
			State.StepMost = 0.f;
			State.FrameMsMost = 0.f;
			State.Updates = 0;
			State.UpdateMs = 0.f;
			State.Offsets.Reset();
			State.Low.Reset();
			State.High.Reset();
		}
		if (State.FramesSince >= 0 && bShown)
		{
			++State.FramesSince;
		}
	}
}

void AMwhLiveFace::TraceClothFrame(const FMwhOutfitLayer& Layer, FClothRestart& State, bool bLine)
{
	USkeletalMeshComponent* Component = Layer.OutfitComponent;
	const USkeletalMesh* Mesh = Component ? Component->GetSkeletalMeshAsset() : nullptr;
	if (!Mesh || Mesh->GetMeshClothingAssets().IsEmpty())
	{
		return;
	}
	const TMap<int32, FClothSimulData>& Simulated = Component->GetCurrentClothingData_AnyThread();
	const auto& Assets = Mesh->GetMeshClothingAssets();
	const FTransform ToWorld = Component->GetComponentTransform();
	TArray<FMatrix44f> RefToLocals;
	Component->GetCurrentRefToLocalMatrices(RefToLocals, Component->GetPredictedLODLevel());
	const FClothCollisionData* Met = Secondary ? Secondary->GetClothCollisions(Component) : nullptr;
	TArray<FVector3f> Skinned, SkinnedNormals, Placed, Offsets;
	TArray<float> ReachOfLimit, Stretches, HeldOff;
	int32 Particles = 0, Free = 0, Wide = 0, OnLimit = 0, Folds = 0, InCollider = 0;
	float OffsetSum = 0.f, OffsetMost = 0.f, HeldWorst = 0.f;
	FVector3f HeldWorstAt = FVector3f::ZeroVector;
	// (the drawn weights name the body's bones: each one's bone of the garment's mesh, by name, or the nearest ancestor it has, as ApplyOutfitCloth has them)
	TArray<int32> OutfitBoneOf;
	if (BodyKit && BodyKit->Mesh)
	{
		const FReferenceSkeleton& OutfitRef = Mesh->GetRefSkeleton();
		const FReferenceSkeleton& BodyRef = BodyKit->Mesh->GetRefSkeleton();
		OutfitBoneOf.SetNumUninitialized(BodyRef.GetRawBoneNum());
		for (int32 Bone = 0; Bone < BodyRef.GetRawBoneNum(); ++Bone)
		{
			int32 Walk = Bone, Found = INDEX_NONE;
			while (Walk != INDEX_NONE && Found == INDEX_NONE)
			{
				Found = OutfitRef.FindRawBoneIndex(BodyRef.GetBoneName(Walk));
				Walk = BodyRef.GetRawParentIndex(Walk);
			}
			OutfitBoneOf[Bone] = FMath::Max(Found, 0);
		}
	}
	if (State.NearSerial != Layer.OutfitLod0Serial)
	{
		State.NearSerial = Layer.OutfitLod0Serial;
		State.NearVertex.Reset();
	}
	for (const TPair<int32, FClothSimulData>& Pair : Simulated)
	{
		const UClothingAssetCommon* Asset = Assets.IsValidIndex(Pair.Key) ? Cast<UClothingAssetCommon>(Assets[Pair.Key]) : nullptr;
		if (!Asset || Asset->LodData.IsEmpty() || Pair.Value.Positions.Num() != Asset->LodData[0].PhysicalMeshData.Vertices.Num())
		{
			continue;
		}
		const FClothPhysicalMeshData& Physical = Asset->LodData[0].PhysicalMeshData;
		const FPointWeightMap* Limits = Physical.FindWeightMap(EWeightMapTargetCommon::MaxDistance);
		// (each particle in the garment component's space, and its skinned place there, skinned as the cloth's own animation target is)
		ClothingMeshUtils::SkinPhysicsMesh(Asset->UsedBoneIndices, Physical, FTransform::Identity, RefToLocals.GetData(), RefToLocals.Num(), Skinned, SkinnedNormals);
		const int32 Num = Pair.Value.Positions.Num();
		Placed.SetNumUninitialized(Num, EAllowShrinking::No);
		for (int32 Particle = 0; Particle < Num; ++Particle)
		{
			Placed[Particle] = FVector3f(ToWorld.InverseTransformPosition(Pair.Value.Transform.TransformPosition(FVector(Pair.Value.Positions[Particle]))));
		}
		Particles += Num;
		// The held particles against the garment drawn round them: each one's skinned place against where the drawn vertex nearest to it as fitted would take it. The held cloth
		// of the simulation should stand where the garment is drawn (mwh.Cloth.DrawnWeights)
		if (Layer.OutfitLod0.Num() == Layer.OutfitOwnWeights.Num() && !Layer.OutfitLod0.IsEmpty() && !OutfitBoneOf.IsEmpty() && Limits)
		{
			TArray<int32>& Near = State.NearVertex.FindOrAdd(Pair.Key);
			if (Near.Num() != Num)
			{
				Near.SetNumUninitialized(Num);
				for (int32 Particle = 0; Particle < Num; ++Particle)
				{
					float Best = TNumericLimits<float>::Max();
					Near[Particle] = 0;
					for (int32 V = 0; V < Layer.OutfitLod0.Num(); ++V)
					{
						const float D = FVector3f::DistSquared(Layer.OutfitLod0[V], Physical.Vertices[Particle]);
						if (D < Best)
						{
							Best = D;
							Near[Particle] = V;
						}
					}
				}
			}
			for (int32 Particle = 0; Particle < Num && Particle < Skinned.Num(); ++Particle)
			{
				if (!Limits->Values.IsValidIndex(Particle) || Limits->Values[Particle] >= 0.16f)
				{
					continue;
				}
				FVector3f As = FVector3f::ZeroVector;
				float Sum = 0.f;
				for (const TPair<int32, float>& W : Layer.OutfitOwnWeights[Near[Particle]])
				{
					const int32 Bone = OutfitBoneOf.IsValidIndex(W.Key) ? OutfitBoneOf[W.Key] : INDEX_NONE;
					if (RefToLocals.IsValidIndex(Bone))
					{
						As += FVector3f(RefToLocals[Bone].TransformPosition(Physical.Vertices[Particle])) * W.Value;
						Sum += W.Value;
					}
				}
				if (Sum > 0.5f)
				{
					HeldOff.Add(FVector3f::Dist(As / Sum, Skinned[Particle]));
					if (HeldOff.Last() > HeldWorst)
					{
						// (where on the garment as fitted the one furthest off is: an armpit, the crotch)
						HeldWorst = HeldOff.Last();
						HeldWorstAt = Physical.Vertices[Particle];
					}
				}
			}
		}
		for (int32 Particle = 0; Particle < Num && Particle < Skinned.Num(); ++Particle)
		{
			// (a particle with less than a millimetre of freedom is held: the engine draws it from its skinned place)
			const float Limit = Limits && Limits->Values.IsValidIndex(Particle) ? Limits->Values[Particle] : 0.f;
			if (Limit < 0.1f)
			{
				continue;
			}
			++Free;
			const FVector3f Offset = Placed[Particle] - Skinned[Particle];
			const float Size = Offset.Size();
			OffsetSum += Size;
			OffsetMost = FMath::Max(OffsetMost, Size);
			ReachOfLimit.Add(Size / Limit);
			if (Limit >= 2.f)
			{
				++Wide;
				OnLimit += Size > 0.95f * Limit ? 1 : 0;
			}
			const int32 Slot = Offsets.Num();
			if (State.Offsets.IsValidIndex(Slot))
			{
				State.StepMost = FMath::Max(State.StepMost, (Offset - State.Offsets[Slot]).Size());
			}
			if (State.Low.IsValidIndex(Slot) && State.High.IsValidIndex(Slot))
			{
				State.Low[Slot] = State.Low[Slot].ComponentMin(Offset);
				State.High[Slot] = State.High[Slot].ComponentMax(Offset);
			}
			else
			{
				State.Low.SetNum(Slot + 1);
				State.High.SetNum(Slot + 1);
				State.Low[Slot] = State.High[Slot] = Offset;
			}
			Offsets.Add(Offset);
			InCollider += DepthInColliders(Met, FVector(Placed[Particle])) > 0.1f ? 1 : 0;
		}
		// Every edge's length over its length at rest, and the edges two triangles meet at: folded when they make more than 100 degrees and made less than 60 at rest
		TMap<uint64, uint32> Across;
		Across.Reserve(Physical.Indices.Num());
		for (int32 At = 0; At + 2 < Physical.Indices.Num(); At += 3)
		{
			for (int32 E = 0; E < 3; ++E)
			{
				const uint32 A = Physical.Indices[At + E], B = Physical.Indices[At + (E + 1) % 3], C = Physical.Indices[At + (E + 2) % 3];
				if (!Placed.IsValidIndex(int32(A)) || !Placed.IsValidIndex(int32(B)) || !Placed.IsValidIndex(int32(C)) || int32(FMath::Max3(A, B, C)) >= Num)
				{
					continue;
				}
				const uint64 Key = (uint64(FMath::Min(A, B)) << 32) | uint64(FMath::Max(A, B));
				if (const uint32* Other = Across.Find(Key))
				{
					Folds += FoldCosine(Placed, A, B, C, *Other) < -0.1736f && FoldCosine(Physical.Vertices, A, B, C, *Other) > 0.5f ? 1 : 0;
				}
				else
				{
					Across.Add(Key, C);
					const float Rest = FVector3f::Dist(Physical.Vertices[A], Physical.Vertices[B]);
					if (Rest > 0.01f)
					{
						Stretches.Add(FVector3f::Dist(Placed[A], Placed[B]) / Rest);
					}
				}
			}
		}
	}
	// The same count on the cloth as it is drawn (its creases opened and eased, its pleats put in order: UMwhGarmentComponent::GetUpdateClothSimulationData_AnyThread)
	int32 DrawnFolds = 0;
	double DrawnMs = 0.0;
	// (and how much further than the solver any particle of it went since the last line's frame)
	float DrawnJump = 0.f;
	if (const UMwhGarmentComponent* Garment = bLine ? Cast<UMwhGarmentComponent>(Component) : nullptr)
	{
		TMap<int32, FClothSimulData> Drawn;
		FMatrix DrawnToWorld;
		float DrawnWeight = 1.f;
		const double DrawnStart = FPlatformTime::Seconds();
		Garment->GetUpdateClothSimulationData_AnyThread(Drawn, DrawnToWorld, DrawnWeight);
		DrawnMs = 1000.0 * (FPlatformTime::Seconds() - DrawnStart);
		if (const FClothSimulData* Solver = Drawn.Num() == 1 ? Garment->GetCurrentClothingData_AnyThread().Find((*Drawn.begin()).Key) : nullptr)
		{
			const TConstArrayView<FVector3f> Now = (*Drawn.begin()).Value.Positions;
			const bool bKnown = State.Went.Num() == Now.Num() && Solver->Positions.Num() == Now.Num();
			State.Went.SetNumZeroed(Now.Num());
			for (int32 P = 0; P < Now.Num() && P < Solver->Positions.Num(); ++P)
			{
				const FVector3f To = Now[P] - Solver->Positions[P];
				DrawnJump = bKnown ? FMath::Max(DrawnJump, (To - State.Went[P]).Size()) : 0.f;
				State.Went[P] = To;
			}
		}
		for (const TPair<int32, FClothSimulData>& Pair : Drawn)
		{
			const UClothingAssetCommon* Asset = Assets.IsValidIndex(Pair.Key) ? Cast<UClothingAssetCommon>(Assets[Pair.Key]) : nullptr;
			if (!Asset || Asset->LodData.IsEmpty() || Pair.Value.Positions.Num() != Asset->LodData[0].PhysicalMeshData.Vertices.Num())
			{
				continue;
			}
			const FClothPhysicalMeshData& Physical = Asset->LodData[0].PhysicalMeshData;
			TMap<uint64, uint32> Across;
			Across.Reserve(Physical.Indices.Num());
			for (int32 Corner = 0; Corner < Physical.Indices.Num() - Physical.Indices.Num() % 3; ++Corner)
			{
				const int32 First = Corner - Corner % 3;
				const uint32 A = Physical.Indices[Corner], B = Physical.Indices[First + (Corner + 1) % 3], C = Physical.Indices[First + (Corner + 2) % 3];
				const uint64 Key = (uint64(FMath::Min(A, B)) << 32) | uint64(FMath::Max(A, B));
				if (const uint32* Other = Across.Find(Key))
				{
					DrawnFolds += FoldCosine(Pair.Value.Positions, A, B, C, *Other) < -0.1736f && FoldCosine(Physical.Vertices, A, B, C, *Other) > 0.5f ? 1 : 0;
				}
				else
				{
					Across.Add(Key, C);
				}
			}
		}
	}
	// (the next frame's steps are against this frame's offsets; a garment with another count of free particles starts anew)
	State.Offsets = MoveTemp(Offsets);
	if (!bLine)
	{
		return;
	}
	// (the steps are the clock's: the simulation's own count is the one it was made with, whatever was set since)
	const int32 SubSteps = ClothStepsOf(Layer, /*bReset*/ false, 1.0);
	float Ms = 0.f;
	for (const FClothingSimulationInstance& Instance : Component->GetClothingSimulationInstances())
	{
		if (const IClothingSimulationInterface* Simulation = Instance.GetClothingSimulation())
		{
			Ms += Simulation->GetSimulationTime();
		}
	}
	const float StretchMost = Stretches.IsEmpty() ? 0.f : FMath::Max(Stretches);
	const float ReachMost = ReachOfLimit.IsEmpty() ? 0.f : FMath::Max(ReachOfLimit);
	// (how far each free particle swung against its skinned place since the last line: the middle one and the one a tenth swing further than)
	TArray<float> Swings;
	for (int32 Slot = 0; Slot < State.Low.Num() && Slot < State.High.Num() && Slot < State.Offsets.Num(); ++Slot)
	{
		Swings.Add((State.High[Slot] - State.Low[Slot]).Size());
	}
	const float SwingMiddle = ClothValueAtShare(Swings, 0.5f), SwingWide = ClothValueAtShare(Swings, 0.9f);
	const float HeldOffMost = HeldOff.IsEmpty() ? 0.f : FMath::Max(HeldOff);
	State.Low.Reset();
	State.High.Reset();
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_CLOTH_FRAME layer=%d outfit=%s restart=%d frames=%d since=%d particles=%d free=%d wide=%d on_limit=%.3f off_mean=%.3f off_max=%.3f reach_p99=%.2f "
		"reach_max=%.2f step_max=%.3f swing_med=%.3f swing_p90=%.3f held=%d held_off_p99=%.3f held_off_max=%.3f held_worst_at=%.0f,%.0f,%.0f stretch_p99=%.3f stretch_max=%.3f folds=%d drawn_folds=%d drawn_ms=%.3f in_collider=%d more=%d more_all=%d more_ms=%.3f drawn_jump=%.2f frame_ms=%.2f substeps=%d ms=%.3f"),
		Layer.Index, *Mesh->GetName(), CVarClothRestartMode.GetValueOnGameThread(), State.Frames, State.FramesSince, Particles, Free, Wide, Wide > 0 ? float(OnLimit) / float(Wide) : 0.f, Free > 0 ? OffsetSum / float(Free) : 0.f, OffsetMost,
		ClothValueAtShare(ReachOfLimit, 0.99f), ReachMost, State.StepMost, SwingMiddle, SwingWide, HeldOff.Num(), ClothValueAtShare(HeldOff, 0.99f), HeldOffMost, HeldWorstAt.X, HeldWorstAt.Y, HeldWorstAt.Z, ClothValueAtShare(Stretches, 0.99f), StretchMost, Folds, DrawnFolds, DrawnMs, InCollider, State.UpdatesNow, State.Updates, State.UpdateMs,
		DrawnJump, State.FrameMsMost, SubSteps, Ms));
	for (const FClothingSimulationInstance& Instance : Component->GetClothingSimulationInstances())
	{
		// (what the solver has to do in a step: its time goes with the free particles times the colliders)
		if (const IClothingSimulationInterface* Simulation = Instance.GetClothingSimulation())
		{
			const FClothCollisionCounts Counts = Simulation->GetColliderCounts();
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_CLOTH_WORK layer=%d outfit=%s dynamic=%d kinematic=%d iterations=%d substeps=%d spheres=%d capsules=%d convexes=%d boxes=%d extruded=%d ms=%.3f"), Layer.Index,
				*Mesh->GetName(), Simulation->GetNumDynamicParticles(), Simulation->GetNumKinematicParticles(), Simulation->GetNumIterations(), SubSteps, Counts.NumSpheres, Counts.NumSphereConnections,
				Counts.NumConvexes, Counts.NumBoxes, Counts.NumExtrudedTaperedCapsules, Simulation->GetSimulationTime()));
		}
	}
	State.Frames = 0;
	State.StepMost = 0.f;
	State.FrameMsMost = 0.f;
	State.Updates = 0;
	State.UpdateMs = 0.f;
}
