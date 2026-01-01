#include "MwhHairSimulation.h"

#include "AnimationRuntime.h"
#include "Async/ParallelFor.h"
#include "Engine/SkinnedAsset.h"
#include "HAL/PlatformTime.h"
#include "MwhHairGroupSim.h"
#include "MwhHairSimAsset.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "ReferenceSkeleton.h"

DEFINE_LOG_CATEGORY_STATIC(LogMwhHairSimulation, Log, All);

namespace
{
	/**
	 * A pose jump: the hair's roots (the tracked target vertices, in the simulation's space) change their velocity by more than
	 * JumpAcceleration (m/s2) from one frame to the next, or move faster than JumpSpeed (m/s). No motion a body makes does that: the
	 * pose was set (a clip restarted or looped, a preset or a pose applied). On such a frame every strand is carried to the new pose
	 * rigidly with its root and keeps no velocity, then goes on from there. A clip played faster than real time has more of both
	 * (FMwhHairSimSettings::TimeScale), and at a high frame rate a motion's acceleration can be that large over a millimetre: an acceleration
	 * is a jump only if it leads the roots JumpLeastWay (cm) off the way their velocity was taking them (FMwhHairSimSettings::bJumpByRate).
	 */
	constexpr float JumpAcceleration = 150.f;
	constexpr float JumpSpeed = 10.f;
	constexpr float JumpLeastWay = 1.5f;
	/** How far inside one of the host's capsules a node may rest unless the capsule says (cm; FMwhHairSimCapsule::RestDepth) */
	constexpr float CapsuleRestDepth = 1.f;

	/**
	 * Whether two entries at one place of the host's lists, a frame apart, are the same body: a slider moves and resizes one by a little, and one
	 * entry more or less puts a neighbour in every later place (those lie centimetres apart)
	 */
	bool IsSameCapsule(const FMwhHairSimCapsule& A, const FMwhHairSimCapsule& B)
	{
		constexpr float Near = 0.5f;
		return A.bSkin == B.bSkin && (A.RestDepth >= 0.f) == (B.RestDepth >= 0.f) && FMath::Abs(A.Radius - B.Radius) < Near && FMath::Abs(A.Length - B.Length) < Near
			&& FVector::DistSquared(A.RestPlace.GetLocation(), B.RestPlace.GetLocation()) < double(Near * Near);
	}
}

struct FMwhHairSimulation::FImpl
{
	struct FBody
	{
		int32 Bone = INDEX_NONE;
		FName BoneName;
		FTransform Local = FTransform::Identity;
		MwhHair::FCollisionElement Element;
		/** The host's capsules stand in for it while there are any (SetReplacedBones); whether it was out of reach last frame */
		bool bReplaced = false;
		bool bWasOff = false;
	};

	const UMwhHairSimAsset* Asset = nullptr;

	// ---- constant
	/** Per asset bone: its index in the mesh's reference skeleton, and the inverse of its reference pose */
	TArray<int32> BoneIndices;
	TArray<FMatrix44f> RefInverse;
	TArray<FBody> Bodies;
	int32 NumAssetCapsules = 0;
	int32 LocalBoneIndex = INDEX_NONE;
	TArray<TUniquePtr<MwhHair::FGroupSim>> Groups;
	/** One per task that may solve at once: its index is the context it gives the groups */
	TArray<int32> Contexts;
	TArray<FVector3f> RestPositions;

	// ---- a frame's input
	/** The host's capsules, and how many of them the last pose had (those have a place of the frame before) */
	TArray<FMwhHairSimCapsule> HostCapsules;
	int32 NumPosedCapsules = 0;
	/** The last pose's list, as it was when it last changed (IsSameCapsule) */
	TArray<FMwhHairSimCapsule> PosedCapsules;
	/** They are not the last pose's (their number, a size or a rest place): the groups take their rest distances again */
	bool bHostChanged = false;
	/** Of those, the body's (not the face's spheres, which a face that is being shaped changes alone: FFramePose::bHostBodyChanged) */
	bool bHostBodyChanged = false;
	TArray<FMatrix44f> SkinMatrices;
	MwhHair::FFramePose Pose;
	FMwhHairSimSettings Settings;
	double WaveTime = 0.0;
	bool bPoseValid = false;

	// ---- the reference bone's motion
	bool bHasPreviousBone = false;
	FTransform PreviousBoneWorld = FTransform::Identity;
	FVector3f PreviousLinearVelocity = FVector3f::ZeroVector;
	FVector3f PreviousAngularVelocity = FVector3f::ZeroVector;

	// ---- the head's own motion (FMwhHairStyle::bStyle): its bone and that bone's rotation in the reference pose (component space); a point above it
	// in simulation space at the last pose and at the pose the hair last saw, that point's velocity and smoothed acceleration; the head's turn the
	// hair last saw
	int32 HeadBoneIndex = INDEX_NONE;
	FQuat HeadRefRotation = FQuat::Identity;
	FVector3f HeadPoint = FVector3f::ZeroVector;
	FVector3f SolvedHeadPoint = FVector3f::ZeroVector;
	FVector3f HeadVelocity = FVector3f::ZeroVector;
	FVector3f HeadAcceleration = FVector3f::ZeroVector;
	FQuat4f SolvedHeadTurn = FQuat4f::Identity;
	bool bHasHeadPoint = false;
	bool bHasHeadVelocity = false;

	void TakeHeadReference(TConstArrayView<FMatrix44f> RefBasesInv)
	{
		HeadRefRotation = RefBasesInv.IsValidIndex(HeadBoneIndex) ? FTransform(FMatrix(RefBasesInv[HeadBoneIndex]).Inverse()).GetRotation() : FQuat::Identity;
	}

	// ---- the roots' motion (pose jumps): a few of the tracked target vertices in the simulation's space, the frame before
	TArray<FVector3f> MotionPositions;
	TArray<FVector3f> MotionVelocities;
	float MotionDeltaTime = 0.f;
	bool bHasMotion = false;
	/** The last frame was a jump or the first one: its velocity is no motion's */
	bool bAfterJump = false;

	/**
	 * Measures how the tracked vertices moved since the last frame and says whether that was a pose jump. The velocity's
	 * change is taken over the mean of the two frames' times, so that a long frame beside a short one reads as the same
	 * acceleration.
	 */
	bool MeasureMotion(float& OutSpeed, float& OutAcceleration)
	{
		constexpr int32 MaxSamples = 64;
		const int32 NumTracked = Pose.TrackedPositions.Num();
		const int32 Every = FMath::Max(NumTracked / MaxSamples, 1);
		const int32 NumSamples = NumTracked / Every;
		OutSpeed = 0.f;
		OutAcceleration = 0.f;
		const float DeltaTime = Pose.DeltaTime;
		const bool bCompare = bHasMotion && MotionPositions.Num() == NumSamples && DeltaTime > 0.f && NumSamples > 0;
		if (!bCompare)
		{
			MotionPositions.SetNumUninitialized(NumSamples);
			MotionVelocities.Init(FVector3f::ZeroVector, NumSamples);
			bAfterJump = true;
		}
		double Speed = 0.0, Change = 0.0;
		for (int32 Sample = 0; Sample < NumSamples; ++Sample)
		{
			const FVector3f Now = Pose.GroomToSim.TransformPosition(Pose.TrackedPositions[Sample * Every]);
			if (bCompare)
			{
				const FVector3f Velocity = (Now - MotionPositions[Sample]) / DeltaTime;
				Speed += Velocity.Size();
				Change += (Velocity - MotionVelocities[Sample]).Size();
				MotionVelocities[Sample] = Velocity;
			}
			MotionPositions[Sample] = Now;
		}
		bool bJump = false;
		if (bCompare)
		{
			// (cm to m)
			OutSpeed = float(Speed / double(NumSamples)) * 0.01f;
			OutAcceleration = float(Change / double(NumSamples)) * 0.01f / (0.5f * (DeltaTime + MotionDeltaTime));
			if (Settings.bJumpByRate)
			{
				// (a pose the host has just set is a jump at any play rate, right after another jump too: the pose comes a frame or two after the host's word)
				const float Rate = Settings.bPoseSet ? 1.f : FMath::Max(Settings.TimeScale, 1.f);
				const float OffWay = float(Change / double(NumSamples)) * DeltaTime;
				if (bAfterJump && !Settings.bPoseSet)
				{
					// no velocity to judge this frame's against: its own is what the next one is measured against
					OutAcceleration = 0.f;
				}
				bJump = OutSpeed > JumpSpeed * Rate || (OutAcceleration > JumpAcceleration * Rate * Rate && OffWay > JumpLeastWay);
				bAfterJump = bJump;
			}
			else
			{
				bJump = OutAcceleration > JumpAcceleration || OutSpeed > JumpSpeed;
			}
			if (bJump)
			{
				// the jump was no motion: the next frame's velocity is measured against rest
				for (FVector3f& Velocity : MotionVelocities)
				{
					Velocity = FVector3f::ZeroVector;
				}
			}
		}
		MotionDeltaTime = DeltaTime;
		bHasMotion = true;
		return bJump;
	}

	void ResetGroups()
	{
		bHasMotion = false;
		for (TUniquePtr<MwhHair::FGroupSim>& Group : Groups)
		{
			if (Group)
			{
				Group->RequestReset();
			}
		}
		bHasPreviousBone = false;
		bHasHeadPoint = false;
		bHasHeadVelocity = false;
	}

	/** The feed test: every guide swings about its root (more towards its tip) */
	void Wave(const FMwhHairSimGroup& Group, TArray<FVector3f>& Points) const
	{
		const float Swing = 0.6f * FMath::Sin(float(WaveTime) * 3.f);
		for (int32 Curve = 0; Curve < Group.NumCurves; ++Curve)
		{
			const int32 Begin = Group.CurveOffsets[Curve];
			const int32 End = Group.CurveOffsets[Curve + 1];
			const FVector3f Root = Points[Begin];
			for (int32 Point = Begin + 1; Point < End; ++Point)
			{
				const float Along = float(Point - Begin) / float(FMath::Max(End - Begin - 1, 1));
				const FQuat4f Turn(FVector3f(1.f, 0.f, 0.f), Swing * Along);
				Points[Point] = Root + Turn.RotateVector(Points[Point] - Root);
			}
		}
	}
};

FMwhHairSimulation::FMwhHairSimulation() : Impl(MakeUnique<FImpl>()) {}
FMwhHairSimulation::~FMwhHairSimulation() = default;

bool FMwhHairSimulation::Init(const UMwhHairSimAsset& Asset, const USkinnedAsset& Mesh, const UPhysicsAsset* Physics, FName LocalBone, int32 NumTasks)
{
	FImpl& I = *Impl;
	I = FImpl();
	I.Asset = &Asset;
	I.RestPositions = Asset.TrackedRestPositions;
	const FReferenceSkeleton& RefSkeleton = Mesh.GetRefSkeleton();
	const TArray<FMatrix44f>& RefBasesInv = Mesh.GetRefBasesInvMatrix();
	for (const FName& Bone : Asset.BoneNames)
	{
		const int32 Index = RefSkeleton.FindBoneIndex(Bone);
		I.BoneIndices.Add(Index);
		I.RefInverse.Add(RefBasesInv.IsValidIndex(Index) ? RefBasesInv[Index] : FMatrix44f::Identity);
		if (Index == INDEX_NONE)
		{
			UE_LOGF(LogMwhHairSimulation, Warning, "MWHHAIR %ls: the target mesh has no bone %ls (the hair roots near it will not follow)", *Asset.GetName(), *Bone.ToString());
		}
	}
	I.SkinMatrices.Init(FMatrix44f::Identity, Asset.BoneNames.Num());
	I.LocalBoneIndex = RefSkeleton.FindBoneIndex(LocalBone);
	// (FMwhHairStyle::bStyle: the head carries the groomed shape)
	I.HeadBoneIndex = RefSkeleton.FindBoneIndex(FName(TEXT("head")));
	I.TakeHeadReference(RefBasesInv);

	// the collision bodies, in the order the Niagara physics-asset interface lists them (boxes, spheres, capsules), with their
	// place in the reference pose
	if (Physics)
	{
		TArray<FTransform> RefPose;
		FAnimationRuntime::FillUpComponentSpaceTransforms(RefSkeleton, RefSkeleton.GetRefBonePose(), RefPose);
		TArray<FImpl::FBody> Boxes, Spheres, Capsules;
		for (const USkeletalBodySetup* Body : Physics->SkeletalBodySetups)
		{
			const int32 Bone = Body ? RefSkeleton.FindBoneIndex(Body->BoneName) : INDEX_NONE;
			if (Bone == INDEX_NONE)
			{
				continue;
			}
			auto Add = [&](TArray<FImpl::FBody>& List, MwhHair::FCollisionElement::EType Type, const FTransform& Local, const FVector3f& Extent, ECollisionEnabled::Type Collision)
			{
				UE_LOGF(LogMwhHairSimulation, Verbose, "MWHHAIR body %ls type=%d extent=(%.2f,%.2f,%.2f) collision=%d at=(%.1f,%.1f,%.1f)",
					*Body->BoneName.ToString(), int32(Type), Extent.X, Extent.Y, Extent.Z, int32(Collision),
					(Local * RefPose[Bone]).GetLocation().X, (Local * RefPose[Bone]).GetLocation().Y, (Local * RefPose[Bone]).GetLocation().Z);
				if (!CollisionEnabledHasPhysics(Collision))
				{
					return;
				}
				FImpl::FBody& Out = List.AddDefaulted_GetRef();
				Out.Bone = Bone;
				Out.BoneName = Body->BoneName;
				Out.Local = Local;
				Out.Element.Type = Type;
				Out.Element.Extent = Extent;
				Out.Element.bPhysics = Collision == ECollisionEnabled::QueryAndPhysics;
				Out.Element.Rest = FTransform3f(Local * RefPose[Bone]);
				Out.Element.RestHere = Out.Element.Rest;
			};
			for (const FKBoxElem& Box : Body->AggGeom.BoxElems)
			{
				Add(Boxes, MwhHair::FCollisionElement::Box, FTransform(Box.Rotation, Box.Center), FVector3f(Box.X, Box.Y, Box.Z), Box.GetCollisionEnabled());
			}
			for (const FKSphereElem& Sphere : Body->AggGeom.SphereElems)
			{
				Add(Spheres, MwhHair::FCollisionElement::Sphere, FTransform(Sphere.Center), FVector3f(Sphere.Radius, 0.f, 0.f), Sphere.GetCollisionEnabled());
			}
			for (const FKSphylElem& Capsule : Body->AggGeom.SphylElems)
			{
				Add(Capsules, MwhHair::FCollisionElement::Capsule, FTransform(Capsule.Rotation, Capsule.Center), FVector3f(Capsule.Radius, Capsule.Length, 0.f), Capsule.GetCollisionEnabled());
			}
		}
		I.Pose.NumBoxes = Boxes.Num();
		I.Pose.NumSpheres = Spheres.Num();
		I.Pose.NumCapsules = Capsules.Num();
		I.NumAssetCapsules = Capsules.Num();
		I.Bodies = MoveTemp(Boxes);
		I.Bodies.Append(Spheres);
		I.Bodies.Append(Capsules);
	}
	I.Pose.Elements.SetNum(I.Bodies.Num());

	for (int32 Context = 0; Context < FMath::Clamp(NumTasks, 1, 64); ++Context)
	{
		I.Contexts.Add(Context);
	}
	int32 NumSimulated = 0;
	for (int32 Group = 0; Group < Asset.Groups.Num(); ++Group)
	{
		TUniquePtr<MwhHair::FGroupSim> Sim = MakeUnique<MwhHair::FGroupSim>();
		if (Sim->Init(Asset, Group, I.Contexts.Num()))
		{
			++NumSimulated;
			I.Groups.Add(MoveTemp(Sim));
		}
		else
		{
			I.Groups.Add(nullptr);
		}
	}
	return NumSimulated > 0;
}

void FMwhHairSimulation::SetCapsules(TConstArrayView<FMwhHairSimCapsule> Capsules)
{
	FImpl& I = *Impl;
	bool bChanged = Capsules.Num() != I.HostCapsules.Num();
	for (int32 Index = 0; Index < Capsules.Num() && !bChanged; ++Index)
	{
		const FMwhHairSimCapsule& New = Capsules[Index];
		const FMwhHairSimCapsule& Old = I.HostCapsules[Index];
		// (where one that keeps each node's own rest distance rests is in none of the distances taken again for a change: the face's spheres move with every step of a sculpt drag)
		const bool bOwnRest = !New.bSkin && New.RestDepth >= 0.f;
		bChanged = !FMath::IsNearlyEqual(New.Radius, Old.Radius, 1.e-3f) || !FMath::IsNearlyEqual(New.Length, Old.Length, 1.e-3f) || New.bSkin != Old.bSkin || New.RestDepth != Old.RestDepth
			|| (!bOwnRest && !New.RestPlace.Equals(Old.RestPlace, 1.e-3));
	}
	I.bHostChanged |= bChanged;
	if (bChanged)
	{
		// the bodies that share a node's one rest distance, in their order, whatever changed about the face's spheres between or after them
		auto NextBody = [](TConstArrayView<FMwhHairSimCapsule> List, int32 Index)
		{
			while (Index < List.Num() && !List[Index].bSkin && List[Index].RestDepth >= 0.f)
			{
				++Index;
			}
			return Index;
		};
		auto IsAlike = [](const FMwhHairSimCapsule& A, const FMwhHairSimCapsule& B)
		{
			return FMath::IsNearlyEqual(A.Radius, B.Radius, 1.e-3f) && FMath::IsNearlyEqual(A.Length, B.Length, 1.e-3f) && A.bSkin == B.bSkin && A.RestDepth == B.RestDepth
				&& A.RestPlace.Equals(B.RestPlace, 1.e-3);
		};
		int32 New = NextBody(Capsules, 0), Old = NextBody(I.HostCapsules, 0);
		while (New < Capsules.Num() && Old < I.HostCapsules.Num() && IsAlike(Capsules[New], I.HostCapsules[Old]))
		{
			New = NextBody(Capsules, New + 1);
			Old = NextBody(I.HostCapsules, Old + 1);
		}
		I.bHostBodyChanged |= New < Capsules.Num() || Old < I.HostCapsules.Num();
	}
	// capsules that keep each node's own rest distance (the face's spheres) take it from the hair as fitted to the head while the solver
	// resets: when such capsules come or go, the hair starts again from its groomed shape so their distances are taken
	auto CountOwnRest = [](TConstArrayView<FMwhHairSimCapsule> List)
	{
		int32 Count = 0;
		for (const FMwhHairSimCapsule& Capsule : List)
		{
			Count += !Capsule.bSkin && Capsule.RestDepth >= 0.f ? 1 : 0;
		}
		return Count;
	};
	const bool bOwnRestChanged = CountOwnRest(Capsules) != CountOwnRest(I.HostCapsules);
	I.HostCapsules = Capsules;
	if (bOwnRestChanged)
	{
		I.ResetGroups();
	}
}

void FMwhHairSimulation::SetReplacedBones(TConstArrayView<FName> Bones)
{
	for (FImpl::FBody& Body : Impl->Bodies)
	{
		Body.bReplaced = Bones.Contains(Body.BoneName);
	}
}

void FMwhHairSimulation::SetSettings(const FMwhHairSimSettings& InSettings)
{
	Impl->Settings = InSettings;
}

void FMwhHairSimulation::Reset()
{
	Impl->ResetGroups();
}

void FMwhHairSimulation::SetTargetReferencePose(const USkinnedAsset& Mesh)
{
	SetTargetReferencePose(MakeArrayView(Mesh.GetRefBasesInvMatrix()));
}

void FMwhHairSimulation::SetTargetReferencePose(TConstArrayView<FMatrix44f> RefBasesInv)
{
	FImpl& I = *Impl;
	for (int32 Bone = 0; Bone < I.BoneIndices.Num(); ++Bone)
	{
		I.RefInverse[Bone] = RefBasesInv.IsValidIndex(I.BoneIndices[Bone]) ? RefBasesInv[I.BoneIndices[Bone]] : FMatrix44f::Identity;
	}
	++I.Pose.RestVersion;
	I.TakeHeadReference(RefBasesInv);
	// (and where that pose has the physics asset's bodies)
	for (FImpl::FBody& Body : I.Bodies)
	{
		Body.Element.RestHere = RefBasesInv.IsValidIndex(Body.Bone) ? FTransform3f(Body.Local * FTransform(FMatrix(RefBasesInv[Body.Bone]).Inverse())) : Body.Element.Rest;
	}
}

void FMwhHairSimulation::SetTargetRestPositions(TConstArrayView<FVector3f> Lod0Positions)
{
	FImpl& I = *Impl;
	I.RestPositions = I.Asset->TrackedRestPositions;
	++I.Pose.RestVersion;
	for (int32 Tracked = 0; Tracked < I.Asset->TrackedVertices.Num() && !Lod0Positions.IsEmpty(); ++Tracked)
	{
		if (Lod0Positions.IsValidIndex(I.Asset->TrackedVertices[Tracked]))
		{
			I.RestPositions[Tracked] = Lod0Positions[I.Asset->TrackedVertices[Tracked]];
		}
	}
}

bool FMwhHairSimulation::SetPose(TFunctionRef<FTransform(int32)> BoneComponentSpace, const FTransform& ComponentToWorld, float DeltaTime, float TimeDilation, float TeleportDistance)
{
	FImpl& I = *Impl;
	// the reference bone's space is the simulation's space
	const FTransform BoneComponent = I.LocalBoneIndex != INDEX_NONE ? BoneComponentSpace(I.LocalBoneIndex) : FTransform::Identity;
	FTransform BoneWorld = BoneComponent * ComponentToWorld;
	BoneWorld.NormalizeRotation();
	if (I.bHasPreviousBone && FVector::Dist(BoneWorld.GetLocation(), I.PreviousBoneWorld.GetLocation()) > TeleportDistance)
	{
		I.ResetGroups();
	}
	const FTransform GroomToSim = BoneComponent.Inverse();
	I.Pose.GroomToSim = FTransform3f(GroomToSim);
	I.Pose.SimToGroom = FTransform3f(BoneComponent);
	I.Pose.WorldToSimRotation = FQuat4f(BoneWorld.GetRotation().Inverse());
	// (FMwhHairStyle::bStyle) the head's turn from its reference pose, as a rotation from the groom's space to the simulation's, and a point above its bone
	{
		constexpr double HeadPointHeight = 8.0;
		const bool bHead = I.HeadBoneIndex != INDEX_NONE;
		const FTransform HeadComponent = bHead ? BoneComponentSpace(I.HeadBoneIndex) : FTransform::Identity;
		const FQuat HeadTurn = bHead ? (GroomToSim.GetRotation() * HeadComponent.GetRotation() * I.HeadRefRotation.Inverse()).GetNormalized() : GroomToSim.GetRotation();
		I.Pose.HeadTurn = FQuat4f(HeadTurn);
		I.HeadPoint = FVector3f(GroomToSim.TransformPosition(HeadComponent.GetLocation()) + HeadTurn.RotateVector(FVector(0.0, 0.0, HeadPointHeight)));
	}
	I.Pose.DeltaTime = DeltaTime;
	I.Pose.TimeDilation = TimeDilation;
	// the skinning matrices of the bones the groom hangs on, and where the bodies are
	for (int32 Bone = 0; Bone < I.BoneIndices.Num(); ++Bone)
	{
		I.SkinMatrices[Bone] = I.BoneIndices[Bone] != INDEX_NONE
			? I.RefInverse[Bone] * FMatrix44f(BoneComponentSpace(I.BoneIndices[Bone]).ToMatrixWithScale())
			: FMatrix44f::Identity;
	}
	const int32 NumHost = I.Settings.bCollision ? I.HostCapsules.Num() : 0;
	// (out of every node's reach: never the nearest body, no rest distance)
	const FTransform3f OutOfReach(FVector3f(1.e6f, 1.e6f, 1.e6f));
	for (int32 Body = 0; Body < I.Bodies.Num(); ++Body)
	{
		MwhHair::FCollisionElement& Element = I.Pose.Elements[Body];
		// a body the host's capsules stand in for is out of reach while there are any
		const bool bOff = I.Bodies[Body].bReplaced && NumHost > 0;
		const FTransform3f Now = bOff ? OutOfReach : FTransform3f(I.Bodies[Body].Local * BoneComponentSpace(I.Bodies[Body].Bone) * GroomToSim);
		// (a body that comes back did not move there)
		const FTransform3f Before = I.bHasPreviousBone && !bOff && !I.Bodies[Body].bWasOff ? Element.Current : Now;
		Element = I.Bodies[Body].Element;
		Element.bOff = bOff;
		Element.Current = Now;
		Element.Previous = Before;
		I.Bodies[Body].bWasOff = bOff;
	}
	// the host's capsules after them (capsules are the last kind of the list)
	I.bHostChanged |= NumHost != I.NumPosedCapsules;
	I.Pose.NumHost = NumHost;
	I.Pose.bHostChanged = I.bHostChanged;
	I.bHostChanged = false;
	// (none of them, or all of them back: the collision switched off and on)
	I.Pose.bHostBodyChanged = I.bHostBodyChanged || (NumHost == 0) != (I.NumPosedCapsules == 0);
	I.bHostBodyChanged = false;
	I.Pose.Elements.SetNum(I.Bodies.Num() + NumHost);
	for (int32 Index = 0; Index < NumHost; ++Index)
	{
		const FMwhHairSimCapsule& Capsule = I.HostCapsules[Index];
		MwhHair::FCollisionElement& Element = I.Pose.Elements[I.Bodies.Num() + Index];
		const FTransform3f Now(Capsule.Place * GroomToSim);
		// (one that was another body in the last pose has no place of its own there: it did not move)
		const bool bWasThere = Index < I.NumPosedCapsules && (!I.Pose.bHostChanged || !I.Settings.bNewBodiesStill
			|| (I.PosedCapsules.IsValidIndex(Index) && IsSameCapsule(Capsule, I.PosedCapsules[Index])));
		const FTransform3f Before = I.bHasPreviousBone && bWasThere ? Element.Current : Now;
		Element = MwhHair::FCollisionElement();
		Element.bHost = true;
		Element.Type = MwhHair::FCollisionElement::Capsule;
		Element.Extent = FVector3f(Capsule.Radius, Capsule.Length, 0.f);
		Element.Rest = FTransform3f(Capsule.RestPlace);
		Element.RestHere = Element.Rest;
		Element.MaxRestDepth = Capsule.bSkin ? 0.f : (Capsule.RestDepth >= 0.f ? Capsule.RestDepth : CapsuleRestDepth);
		Element.bSkin = Capsule.bSkin;
		Element.bCarries = Capsule.bCarries;
		Element.bOwnRest = !Capsule.bSkin && Capsule.RestDepth >= 0.f;
		Element.Current = Now;
		Element.Previous = Before;
	}
	I.NumPosedCapsules = NumHost;
	if (I.Pose.bHostChanged)
	{
		I.PosedCapsules = MakeArrayView(I.HostCapsules).Left(NumHost);
	}
	I.Pose.NumCapsules = I.NumAssetCapsules + NumHost;
	// the reference bone's own motion in the world (felt as fictitious forces in its space), as the groom solver takes it
	I.Pose.BoneLinearAcceleration = FVector3f::ZeroVector;
	I.Pose.BoneAngularVelocity = FVector3f::ZeroVector;
	I.Pose.BoneAngularAcceleration = FVector3f::ZeroVector;
	FVector3f LinearVelocity = FVector3f::ZeroVector;
	if (I.bHasPreviousBone && DeltaTime > 0.f)
	{
		const FTransform Delta(BoneWorld.ToMatrixWithScale() * I.PreviousBoneWorld.ToMatrixWithScale().Inverse());
		const FQuat DeltaRotation = Delta.GetRotation();
		LinearVelocity = FVector3f(Delta.GetTranslation() / DeltaTime);
		I.Pose.BoneLinearAcceleration = (LinearVelocity - I.PreviousLinearVelocity) / DeltaTime;
		I.Pose.BoneAngularVelocity = FVector3f(BoneWorld.TransformVector(DeltaRotation.GetRotationAxis() * DeltaRotation.GetAngle())) / DeltaTime;
		I.Pose.BoneAngularAcceleration = (I.Pose.BoneAngularVelocity - I.PreviousAngularVelocity) / DeltaTime;
	}
	I.PreviousBoneWorld = BoneWorld;
	I.PreviousLinearVelocity = LinearVelocity;
	I.PreviousAngularVelocity = I.Pose.BoneAngularVelocity;
	I.bHasPreviousBone = true;
	I.bPoseValid = DeltaTime > 0.f;
	if (I.bPoseValid)
	{
		I.WaveTime += DeltaTime;
	}
	return I.bPoseValid;
}

void FMwhHairSimulation::Solve(FMwhHairSimFrame& Out)
{
	FImpl& I = *Impl;
	const double Start = FPlatformTime::Seconds();
	Out.Points.SetNum(I.Groups.Num());
	Out.Bounds.SetNum(I.Groups.Num());
	Out.Collisions = 0;
	Out.BadPoints = 0;
	Out.Caught = Out.Laid = Out.Home = 0;
	Out.FirstBad.Reset();
	Out.SolveMs = 0.0;
	// (the frame may have served an earlier solve, UMwhHairSimComponent reuses them: nothing of that solve is left in it)
	Out.SimulatedMs = 0.f;
	Out.MotionSpeed = Out.MotionAcceleration = 0.f;
	Out.bPoseJump = false;
	FMemory::Memzero(Out.PhaseMs);
	FMemory::Memzero(Out.ProfileMs);
	for (TArray<FVector3f>& Points : Out.Points)
	{
		Points.Reset();
	}
	if (!I.bPoseValid)
	{
		return;
	}
	const UMwhHairSimAsset& Asset = *I.Asset;
	// the tracked target vertices where the pose puts them (linear blend skinning, as the GPU skins the mesh)
	const int32 NumTracked = Asset.TrackedVertices.Num();
	I.Pose.TrackedPositions.SetNumUninitialized(NumTracked);
	// (a thousand or two vertices: not worth a task)
	for (int32 Vertex = 0; Vertex < NumTracked; ++Vertex)
	{
		const FVector3f& Rest = I.RestPositions[Vertex];
		FVector3f Sum = FVector3f::ZeroVector;
		for (int32 Influence = Asset.InfluenceOffsets[Vertex]; Influence < Asset.InfluenceOffsets[Vertex + 1]; ++Influence)
		{
			const FMatrix44f& M = I.SkinMatrices[Asset.InfluenceBones[Influence]];
			Sum += FVector3f(M.TransformPosition(Rest)) * Asset.InfluenceWeights[Influence];
		}
		I.Pose.TrackedPositions[Vertex] = Sum;
	}
	I.Pose.TrackedRest = I.RestPositions;
	// a pose jump: the strands are carried to the new pose, and the bodies did not move there either
	I.Pose.bPoseJump = I.MeasureMotion(Out.MotionSpeed, Out.MotionAcceleration) && I.Settings.Mode == 0;
	Out.bPoseJump = I.Pose.bPoseJump;
	if (I.Pose.bPoseJump)
	{
		for (MwhHair::FCollisionElement& Element : I.Pose.Elements)
		{
			Element.Previous = Element.Current;
		}
	}
	// (FMwhHairStyle::bStyle) The head's own acceleration in the simulation's space, from the point above its bone at this pose and at the pose of the
	// solve before, smoothed; and the head's turn as the hair last saw it. Neither after a first pose, a reset or a pose jump: no motion led there
	{
		constexpr float SmoothTime = 0.03f;
		constexpr float MostAcceleration = 4.f * 981.f;
		const float PoseTime = I.Pose.DeltaTime;
		I.Pose.HeadVelocity = FVector3f::ZeroVector;
		I.Pose.HeadVelocityChange = FVector3f::ZeroVector;
		if (!I.bHasHeadPoint || I.Pose.bPoseJump || PoseTime <= 0.f)
		{
			I.HeadAcceleration = FVector3f::ZeroVector;
			I.bHasHeadVelocity = false;
			I.Pose.HeadTurnPrev = I.Pose.HeadTurn;
		}
		else
		{
			const FVector3f HeadVelocityNow = (I.HeadPoint - I.SolvedHeadPoint) / PoseTime;
			if (I.bHasHeadVelocity)
			{
				const FVector3f Raw = (HeadVelocityNow - I.HeadVelocity) / PoseTime;
				I.HeadAcceleration += (Raw - I.HeadAcceleration) * (1.f - FMath::Exp(-PoseTime / SmoothTime));
				I.HeadAcceleration = I.HeadAcceleration.GetClampedToMaxSize(MostAcceleration);
				// (FMwhHairStyle::bCarry: the change itself, as the roots have it from the frame before to this one; not smoothed, so not late)
				I.Pose.HeadVelocityChange = (HeadVelocityNow - I.HeadVelocity).GetClampedToMaxSize(MostAcceleration * FMath::Max(PoseTime, I.Settings.Style.CarryWindow));
			}
			I.HeadVelocity = HeadVelocityNow;
			I.bHasHeadVelocity = true;
			I.Pose.HeadVelocity = HeadVelocityNow;
			I.Pose.HeadTurnPrev = I.SolvedHeadTurn;
		}
		I.SolvedHeadPoint = I.HeadPoint;
		I.SolvedHeadTurn = I.Pose.HeadTurn;
		I.bHasHeadPoint = true;
		I.Pose.HeadAcceleration = I.HeadAcceleration;
	}

	// The work: every group's packets in small ranges, taken by as many tasks as there are contexts. Small ranges even out
	// the load (a task that starts late or runs on a slower core takes fewer).
	struct FJob
	{
		int32 Group;
		int32 First;
		int32 Last;
	};
	const double Prepared = FPlatformTime::Seconds();
	MwhHair::FSolverOverrides Overrides;
	Overrides.SubSteps = I.Settings.SubSteps;
	Overrides.Iterations = I.Settings.Iterations;
	Overrides.MaxIterations = I.Settings.MaxIterations;
	Overrides.StepScale = I.Settings.StepScale;
	Overrides.bSweep = I.Settings.bSweep;
	Overrides.Mode = I.Settings.Mode == 0 ? 0 : 1;
	Overrides.bViscosity = I.Settings.bViscosity;
	Overrides.bCollision = I.Settings.bCollision;
	Overrides.ExternalWind = I.Settings.ExternalWind;
	Overrides.AirDragScale = I.Settings.AirDragScale;
	Overrides.BendStiffnessScale = I.Settings.BendStiffnessScale;
	Overrides.BendDampingScale = I.Settings.BendDampingScale;
	Overrides.ViscosityScale = I.Settings.ViscosityScale;
	Overrides.Makeup = I.Settings.Makeup;
	Overrides.MakeupLength = I.Settings.MakeupLength;
	Overrides.MakeupRodsFloor = I.Settings.MakeupRodsFloor;
	Overrides.bRodsAsSprings = I.Settings.bRodsAsSprings;
	Overrides.bProfile = I.Settings.bProfile;
	Overrides.bDebug = I.Settings.bDebug;
	Overrides.bNearestGrid = I.Settings.bNearestGrid;
	Overrides.bSkinKeepsOut = I.Settings.bSkinKeepsOut;
	Overrides.HostContact = I.Settings.HostContact;
	Overrides.bNearestPerStep = I.Settings.bNearestPerStep;
	Overrides.bRestUpright = I.Settings.bRestUpright;
	Overrides.bResetOnce = I.Settings.bResetOnce;
	Overrides.MendAfter = I.Settings.MendAfter;
	Overrides.Style = I.Settings.Style;
	constexpr int32 PacketsPerJob = 16;
	TArray<FJob, TInlineAllocator<128>> Jobs;
	for (int32 Group = 0; Group < I.Groups.Num(); ++Group)
	{
		if (I.Groups[Group])
		{
			I.Groups[Group]->BeginFrame(I.Pose, Overrides);
			for (int32 First = 0; First < I.Groups[Group]->GetNumPackets(); First += PacketsPerJob)
			{
				Jobs.Add({ Group, First, First + PacketsPerJob });
			}
		}
	}
	ParallelForWithExistingTaskContext(TEXT("MwhHairSimSolve"), MakeArrayView(I.Contexts), Jobs.Num(), 1, [&I, &Jobs](int32& Context, int32 Job)
		{
			I.Groups[Jobs[Job].Group]->RunPackets(Context, Jobs[Job].First, Jobs[Job].Last, I.Pose);
		});
	const double Solved = FPlatformTime::Seconds();
	for (int32 Group = 0; Group < I.Groups.Num(); ++Group)
	{
		if (I.Groups[Group])
		{
			I.Groups[Group]->EndFrame();
		}
	}
	const double Merged = FPlatformTime::Seconds();
	for (int32 Group = 0; Group < I.Groups.Num(); ++Group)
	{
		if (!I.Groups[Group])
		{
			continue;
		}
		Out.Collisions += I.Groups[Group]->GetStats().Collisions;
		Out.Caught += I.Groups[Group]->GetStats().Caught;
		Out.Home += I.Groups[Group]->GetStats().Home;
		Out.Laid += I.Groups[Group]->GetStats().Laid;
		Out.SimulatedMs = FMath::Max(Out.SimulatedMs, I.Groups[Group]->GetStats().SimulatedTime * 1000.f);
		TArray<FVector3f>& Points = Out.Points[Group];
		Points = I.Groups[Group]->GetPoints();
		const FMwhHairSimGroup& GroupAsset = I.Groups[Group]->GetGroup();
		if (I.Settings.Mode == 2)
		{
			I.Wave(GroupAsset, Points);
		}
		// A point that is no number, or that left the point before it by more than three of its rest segments (4 cm at least), is put back on that point's
		// line at its rest length: a strand stood straight up out of the parting on the web page (fix round 2). Counted for the host to say so
		if (GroupAsset.RestPositions.Num() == Points.Num() && GroupAsset.CurveOffsets.Num() == GroupAsset.NumCurves + 1)
		{
			for (int32 Curve = 0; Curve < GroupAsset.NumCurves; ++Curve)
			{
				for (int32 Point = GroupAsset.CurveOffsets[Curve]; Point < GroupAsset.CurveOffsets[Curve + 1]; ++Point)
				{
					const FVector3f P = Points[Point];
					const bool bFinite = FMath::IsFinite(P.X) && FMath::IsFinite(P.Y) && FMath::IsFinite(P.Z);
					if (Point == GroupAsset.CurveOffsets[Curve])
					{
						if (!bFinite)
						{
							Points[Point] = GroupAsset.RestPositions[Point];
							Out.BadPoints++;
						}
						continue;
					}
					const FVector3f RestStep = GroupAsset.RestPositions[Point] - GroupAsset.RestPositions[Point - 1];
					const float RestLength = RestStep.Size();
					const float Most = FMath::Max(3.f * RestLength, 4.f);
					const FVector3f Step = P - Points[Point - 1];
					if (bFinite && Step.SizeSquared() <= Most * Most)
					{
						continue;
					}
					if (Out.BadPoints++ == 0)
					{
						Out.FirstBad = FString::Printf(TEXT("group=%d curve=%d point=%d of %d at=(%.1f,%.1f,%.1f) before=(%.1f,%.1f,%.1f) rest_cm=%.2f"), Group, Curve,
							Point - GroupAsset.CurveOffsets[Curve], GroupAsset.CurveOffsets[Curve + 1] - GroupAsset.CurveOffsets[Curve], P.X, P.Y, P.Z,
							Points[Point - 1].X, Points[Point - 1].Y, Points[Point - 1].Z, RestLength);
					}
					const FVector3f Way = bFinite && !Step.IsNearlyZero() ? Step.GetSafeNormal() : RestStep.GetSafeNormal();
					Points[Point] = Points[Point - 1] + Way * RestLength;
				}
			}
		}
		if (GroupAsset.bExtraEndingPoint)
		{
			// the guide-cache input takes these guides without each curve's last point
			int32 Write = 0;
			for (int32 Curve = 0; Curve < GroupAsset.NumCurves; ++Curve)
			{
				for (int32 Point = GroupAsset.CurveOffsets[Curve]; Point < GroupAsset.CurveOffsets[Curve + 1] - 1; ++Point)
				{
					Points[Write++] = Points[Point];
				}
			}
			Points.SetNum(Write, EAllowShrinking::No);
		}
		FBox3f Bounds = I.Groups[Group]->GetPointBounds();
		if (I.Settings.Mode == 2)
		{
			// (the wave moved the points after the solver measured them)
			Bounds = FBox3f(Points.GetData(), Points.Num());
		}
		Out.Bounds[Group] = Bounds.IsValid ? FBox(FVector(Bounds.Min), FVector(Bounds.Max)) : FBox(ForceInit);
	}
	const double End = FPlatformTime::Seconds();
	Out.SolveMs = (End - Start) * 1000.0;
	Out.PhaseMs[0] = (Prepared - Start) * 1000.0;
	Out.PhaseMs[1] = (Solved - Prepared) * 1000.0;
	Out.PhaseMs[2] = (Merged - Solved) * 1000.0;
	Out.PhaseMs[3] = (End - Merged) * 1000.0;
	if (I.Settings.bProfile)
	{
		GetProfile(Out.ProfileMs);
	}
}

bool FMwhHairSimulation::IsGroupSimulated(int32 Group) const { return Impl->Groups.IsValidIndex(Group) && Impl->Groups[Group].IsValid(); }
int32 FMwhHairSimulation::NumBodies() const { return Impl->Bodies.Num(); }
int32 FMwhHairSimulation::NumCapsules() const { return Impl->NumPosedCapsules; }

int32 FMwhHairSimulation::NumSimulatedGroups() const
{
	int32 Count = 0;
	for (const TUniquePtr<MwhHair::FGroupSim>& Group : Impl->Groups)
	{
		Count += Group ? 1 : 0;
	}
	return Count;
}

int32 FMwhHairSimulation::NumStrands() const
{
	int32 Count = 0;
	for (const TUniquePtr<MwhHair::FGroupSim>& Group : Impl->Groups)
	{
		Count += Group ? Group->GetNumStrands() : 0;
	}
	return Count;
}

int32 FMwhHairSimulation::NumNodes() const
{
	int32 Count = 0;
	for (const TUniquePtr<MwhHair::FGroupSim>& Group : Impl->Groups)
	{
		Count += Group ? Group->GetNumNodes() : 0;
	}
	return Count;
}

int32 FMwhHairSimulation::NumPoints() const
{
	int32 Count = 0;
	for (const TUniquePtr<MwhHair::FGroupSim>& Group : Impl->Groups)
	{
		Count += Group ? Group->GetGroup().NumPoints : 0;
	}
	return Count;
}

int32 FMwhHairSimulation::LastSubSteps() const
{
	for (const TUniquePtr<MwhHair::FGroupSim>& Group : Impl->Groups)
	{
		if (Group)
		{
			return Group->GetStats().NumSteps;
		}
	}
	return 0;
}

int32 FMwhHairSimulation::LastIterations() const
{
	for (const TUniquePtr<MwhHair::FGroupSim>& Group : Impl->Groups)
	{
		if (Group)
		{
			return Group->GetStats().Iterations;
		}
	}
	return 0;
}

const TArray<FVector3f>* FMwhHairSimulation::GetPoints(int32 Group) const
{
	return IsGroupSimulated(Group) ? &Impl->Groups[Group]->GetPoints() : nullptr;
}

bool FMwhHairSimulation::GetKinematicPoints(int32 Group, TArray<FVector3f>& Out) const
{
	if (!IsGroupSimulated(Group) || !Impl->bPoseValid)
	{
		return false;
	}
	Impl->Groups[Group]->ComputeKinematicPoints(Impl->Pose, Out);
	return true;
}

FString FMwhHairSimulation::DescribeMakeup(int32 Group) const
{
	return IsGroupSimulated(Group) ? Impl->Groups[Group]->DescribeMakeup() : FString();
}

void FMwhHairSimulation::GetDebug(FMwhHairSimDebug& Out, TFunctionRef<FTransform(int32)> BoneComponentSpace, TConstArrayView<FMwhHairSimCapsule> Capsules) const
{
	const FImpl& I = *Impl;
	const int32 NumBodies = I.Pose.Elements.Num();
	TArray<int32, TInlineAllocator<512>> Nearest, Hits;
	Nearest.Init(0, NumBodies);
	Hits.Init(0, NumBodies);
	int32 NumGroups = 0;
	for (const TUniquePtr<MwhHair::FGroupSim>& Group : I.Groups)
	{
		if (!Group)
		{
			continue;
		}
		if (Out.Groups.Num() <= NumGroups)
		{
			Out.Groups.AddDefaulted();
		}
		FMwhHairSimDebug::FGroup& To = Out.Groups[NumGroups++];
		To.StrandSize = Group->GetStrandSize();
		To.SubSteps = Group->GetStats().NumSteps;
		To.Iterations = Group->GetStats().Iterations;
		Group->GetDebugNodes(I.Pose, To.Nodes, To.Body, Nearest);
		To.Hit = Group->GetDebugNodeHits();
		To.Keeps = Group->GetDebugNodeDepths();
		const TConstArrayView<int32> GroupHits = Group->GetDebugBodyHits();
		for (int32 Body = 0; Body < NumBodies && Body < GroupHits.Num(); ++Body)
		{
			Hits[Body] += GroupHits[Body];
		}
	}
	Out.Groups.SetNum(NumGroups, EAllowShrinking::No);
	Out.Bodies.SetNum(NumBodies, EAllowShrinking::No);
	for (int32 Body = 0; Body < NumBodies; ++Body)
	{
		const MwhHair::FCollisionElement& Element = I.Pose.Elements[Body];
		FMwhHairSimDebug::FBody& To = Out.Bodies[Body];
		To.Name = I.Bodies.IsValidIndex(Body) ? I.Bodies[Body].BoneName : (I.HostCapsules.IsValidIndex(Body - I.Bodies.Num()) ? I.HostCapsules[Body - I.Bodies.Num()].Name : FName());
		To.Type = Element.Type == MwhHair::FCollisionElement::Box ? 0 : Element.Type == MwhHair::FCollisionElement::Sphere ? 1 : 2;
		To.Extent = Element.Extent;
		To.Place = Element.Current * I.Pose.SimToGroom;
		To.Before = Element.Previous * I.Pose.SimToGroom;
		To.bHost = Element.bHost;
		To.bSkin = Element.bSkin;
		To.bOwnRest = Element.bOwnRest;
		To.bOff = Element.bOff;
		To.Nearest = Nearest[Body];
		To.Hits = Hits[Body];
		// (its bone's place now against the solve's, both in the groom's space; a body out of reach has none)
		To.Lag = 0.f;
		if (I.Bodies.IsValidIndex(Body))
		{
			if (!Element.bOff)
			{
				To.Lag = float(FVector::Dist((I.Bodies[Body].Local * BoneComponentSpace(I.Bodies[Body].Bone)).GetLocation(), FVector(To.Place.GetLocation())));
			}
		}
		else if (Capsules.IsValidIndex(Body - I.Bodies.Num()))
		{
			To.Lag = float(FVector::Dist(Capsules[Body - I.Bodies.Num()].Place.GetLocation(), FVector(To.Place.GetLocation())));
		}
	}
}

void FMwhHairSimulation::GetProfile(float OutMs[ProfileSections]) const
{
	static_assert(ProfileSections == MwhHair::Section_Count, "the public count follows the solver's sections");
	for (int32 Section = 0; Section < ProfileSections; ++Section)
	{
		OutMs[Section] = 0.f;
		for (const TUniquePtr<MwhHair::FGroupSim>& Group : Impl->Groups)
		{
			OutMs[Section] += Group ? Group->GetStats().SectionMs[Section] : 0.f;
		}
	}
}

