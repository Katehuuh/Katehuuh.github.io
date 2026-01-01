#include "MwhSecContact.h"

#include "Animation/AnimNodeBase.h"
#include "BonePose.h"
#include "TwoBoneIK.h"

namespace
{
	/** Wendland's C2 kernel of a distance over its reach: 1 at 0, 0 from 1 on */
	FORCEINLINE float Kernel(float Q)
	{
		const float T = FMath::Max(1.f - Q, 0.f);
		const float T2 = T * T;
		return T2 * T2 * (4.f * Q + 1.f);
	}

	/** Linear blend skinning of points (and their normals), as the GPU skins the vertices they sit on */
	void SkinPoints(TConstArrayView<FVector3f> Rest, const FMwhSecContactRest::FSkin& Skin, TConstArrayView<FMatrix44f> Matrices, TArray<FVector3f>& OutPositions,
		TConstArrayView<FVector3f> RestNormals = TConstArrayView<FVector3f>(), TArray<FVector3f>* OutNormals = nullptr)
	{
		OutPositions.SetNumUninitialized(Rest.Num(), EAllowShrinking::No);
		if (OutNormals)
		{
			OutNormals->SetNumUninitialized(Rest.Num(), EAllowShrinking::No);
		}
		for (int32 Point = 0; Point < Rest.Num(); ++Point)
		{
			FMatrix44f Sum(ForceInitToZero);
			for (int32 Influence = Skin.Offsets[Point]; Influence < Skin.Offsets[Point + 1]; ++Influence)
			{
				const int32 Slot = Skin.Slots[Influence];
				if (Matrices.IsValidIndex(Slot))
				{
					Sum += Matrices[Slot] * Skin.Weights[Influence];
				}
			}
			if (Sum.M[3][3] < 1.e-4f)
			{
				Sum = FMatrix44f::Identity;
			}
			OutPositions[Point] = FVector3f(Sum.TransformPosition(Rest[Point]));
			if (OutNormals)
			{
				(*OutNormals)[Point] = FVector3f(Sum.TransformVector(RestNormals[Point])).GetSafeNormal();
			}
		}
	}
}

void FMwhSecSkinField::Update(const FMwhSecContactRest& Rest, TConstArrayView<FMatrix44f> SkinMatrices)
{
	SkinPoints(Rest.ProxyPositions, Rest.ProxySkin, SkinMatrices, Positions, Rest.ProxyNormals, &Normals);
	SkinPoints(Rest.LimbPositions, Rest.LimbSkin, SkinMatrices, Limb);
}

void FMwhSecSkinField::Gather(const FVector3f& Center, float Radius, TArray<int32>& Out) const
{
	const float Radius2 = Radius * Radius;
	for (int32 Index = 0; Index < Positions.Num(); ++Index)
	{
		if (FVector3f::DistSquared(Positions[Index], Center) < Radius2)
		{
			Out.Add(Index);
		}
	}
}

bool FMwhSecSkinField::Sample(const FMwhSecContactRest& Rest, const FVector3f& X, TConstArrayView<int32> Candidates, float Reach, FSample& Out, TConstArrayView<float> PerProxy) const
{
	if (Candidates.IsEmpty())
	{
		return false;
	}
	// how near the nearest proxy point is
	float NearestDistance2 = MAX_flt;
	int32 Nearest = Candidates[0];
	for (const int32 Index : Candidates)
	{
		const float Distance2 = FVector3f::DistSquared(X, Positions[Index]);
		if (Distance2 < NearestDistance2)
		{
			NearestDistance2 = Distance2;
			Nearest = Index;
		}
	}
	const float NearestDistance = FMath::Sqrt(NearestDistance2);
	// A point further from the skin than the field's reach, far outside or deep inside (the sign tells which), is read
	// with a reach that grows with its distance: nothing switches as a point goes deeper, the surface it is measured
	// against only gets smoother. Not past the proxy's edge (the points there say nothing of what lies beyond: a hand
	// beside the neck is not inside the trunk), and not from further off than a trunk is deep.
	if (NearestDistance > Reach && ((Rest.ProxyRim.IsValidIndex(Nearest) && Rest.ProxyRim[Nearest] != 0) || NearestDistance > 25.f))
	{
		return false;
	}
	const float Use = FMath::Max(Reach, 1.6f * NearestDistance);
	const float Use2 = Use * Use, InvUse = 1.f / Use;
	float SumWeight = 0.f, SumDistance = 0.f, SumValue = 0.f;
	FVector3f SumNormal = FVector3f::ZeroVector;
	// (the bowls' bend is taken where the point is near: far from the skin a bowl is no better than its plane)
	const float Bend = FMath::Clamp(2.f - NearestDistance / Reach, 0.f, 1.f);
	for (const int32 Index : Candidates)
	{
		const FVector3f Delta = X - Positions[Index];
		const float Distance2 = Delta.SizeSquared();
		if (Distance2 >= Use2)
		{
			continue;
		}
		// the bowl through the proxy point: its tangent plane, bent by the surface's curvature there
		const float Weight = Kernel(FMath::Sqrt(Distance2) * InvUse);
		const FVector3f& Normal = Normals[Index];
		const float Height = FVector3f::DotProduct(Delta, Normal);
		const FVector3f Tangent = Delta - Normal * Height;
		const float Curvature = Rest.ProxyCurvature[Index] * Bend;
		SumDistance += Weight * (Height + 0.5f * Curvature * Tangent.SizeSquared());
		SumNormal += (Normal + Tangent * Curvature) * Weight;
		SumWeight += Weight;
		if (!PerProxy.IsEmpty())
		{
			SumValue += Weight * PerProxy[Index];
		}
	}
	if (SumWeight > 1.e-6f && SumNormal.Normalize())
	{
		Out.Distance = SumDistance / SumWeight;
		Out.Normal = SumNormal;
		Out.Value = SumValue / SumWeight;
		return true;
	}
	Out.Distance = FVector3f::DotProduct(X - Positions[Nearest], Normals[Nearest]);
	Out.Normal = Normals[Nearest];
	Out.Value = PerProxy.IsEmpty() ? 0.f : PerProxy[Nearest];
	return true;
}
void FMwhSecSkinField::HandleWeights(const FMwhSecContactRest& Rest, const FVector3f& X, TConstArrayView<int32> Candidates, float Reach,
	TArray<TPair<int32, float>, TInlineAllocator<32>>& Out) const
{
	Out.Reset();
	const float Reach2 = Reach * Reach, InvReach = 1.f / Reach;
	float SumWeight = 0.f;
	for (const int32 Index : Candidates)
	{
		const float Distance2 = FVector3f::DistSquared(X, Positions[Index]);
		if (Distance2 >= Reach2)
		{
			continue;
		}
		const float Weight = Kernel(FMath::Sqrt(Distance2) * InvReach);
		SumWeight += Weight;
		for (int32 At = Rest.ProxyHandleOffsets[Index]; At < Rest.ProxyHandleOffsets[Index + 1]; ++At)
		{
			const int32 Handle = Rest.ProxyHandles[At];
			const float Share = Weight * Rest.ProxyHandleWeights[At];
			bool bFound = false;
			for (TPair<int32, float>& Item : Out)
			{
				if (Item.Key == Handle)
				{
					Item.Value += Share;
					bFound = true;
					break;
				}
			}
			if (!bFound)
			{
				Out.Add({ Handle, Share });
			}
		}
	}
	if (SumWeight > 1.e-4f)
	{
		for (TPair<int32, float>& Item : Out)
		{
			Item.Value /= SumWeight;
		}
	}
	else
	{
		Out.Reset();
	}
}

bool FMwhSecLimbFix::Solve(const FMwhSecLimbFixData& Data, const FMwhSecLimbFixSettings& Settings, TFunctionRef<FTransform(int32)> BoneTransform)
{
	TArray<FArmPose>& Out = Arms;
	Out.Reset();
	if (!Data.Rest.IsValid() || !Data.Rest->IsValid() || Data.Allowance.Num() != Data.Rest->ProxyPositions.Num())
	{
		return false;
	}
	const FMwhSecContactRest& Rest = *Data.Rest;
	Out.SetNum(Rest.Arms.Num());
	const float Reach = 2.f * Rest.Spacing;
	auto SlotMatrix = [&Rest, &BoneTransform](int32 Slot)
	{
		return Rest.SlotRefInverse[Slot] * FMatrix44f(BoneTransform(Rest.SlotBones[Slot]).ToMatrixWithScale());
	};

	// which arms are near the trunk at all: the spheres about their parts against the spheres about the proxy's points
	TArray<FVector3f, TInlineAllocator<64>> Centers;
	for (const FMwhSecContactRest::FBoneSphere& Sphere : Rest.ProxySpheres)
	{
		Centers.Add(FVector3f(SlotMatrix(Sphere.Slot).TransformPosition(Sphere.Center)));
	}
	TArray<bool, TInlineAllocator<4>> Near;
	bool bAnyNear = false;
	for (int32 ArmIndex = 0; ArmIndex < Rest.Arms.Num(); ++ArmIndex)
	{
		const FMwhSecContactRest::FArm& Arm = Rest.Arms[ArmIndex];
		Out[ArmIndex].Upper = BoneTransform(Arm.Bones[0]);
		Out[ArmIndex].Lower = BoneTransform(Arm.Bones[1]);
		Out[ArmIndex].Hand = BoneTransform(Arm.Bones[2]);
		bool bNear = false;
		for (int32 Part = 0; Part < 3 && !bNear; ++Part)
		{
			const FVector3f Center(SlotMatrix(Arm.Slots[Part]).TransformPosition(Arm.Center[Part]));
			for (int32 Sphere = 0; Sphere < Centers.Num() && !bNear; ++Sphere)
			{
				bNear = FVector3f::DistSquared(Center, Centers[Sphere]) < FMath::Square(Arm.Radius[Part] + Rest.ProxySpheres[Sphere].Radius + Reach);
			}
		}
		// (an arm that has left the trunk's neighbourhood with some of the fix still on it is let go at the fix's own rate)
		bNear = bNear || (States.IsValidIndex(ArmIndex) && States[ArmIndex].bActive);
		Near.Add(bNear);
		bAnyNear |= bNear;
	}
	if (!bAnyNear)
	{
		return false;
	}

	SkinMatrices.SetNumUninitialized(Rest.SlotBones.Num(), EAllowShrinking::No);
	for (int32 Slot = 0; Slot < Rest.SlotBones.Num(); ++Slot)
	{
		SkinMatrices[Slot] = SlotMatrix(Slot);
	}
	Field.Update(Rest, SkinMatrices);
	bool bChanged = false;
	for (int32 ArmIndex = 0; ArmIndex < Rest.Arms.Num(); ++ArmIndex)
	{
		if (Near[ArmIndex])
		{
			SolveArm(Data, Settings, ArmIndex, Out[ArmIndex]);
			bChanged |= Out[ArmIndex].bChanged;
		}
	}
	return bChanged;
}

void FMwhSecLimbFix::SolveArm(const FMwhSecLimbFixData& Data, const FMwhSecLimbFixSettings& Settings, int32 ArmIndex, FArmPose& Out)
{
	const FMwhSecContactRest& Rest = *Data.Rest;
	const FMwhSecContactRest::FArm& Arm = Rest.Arms[ArmIndex];
	const float Reach = 2.f * Rest.Spacing;
	const TConstArrayView<FVector3f> Limb = Field.GetLimbPoints();
	const FTransform Upper0 = Out.Upper, Lower0 = Out.Lower, Hand0 = Out.Hand;
	const FVector Shoulder = Upper0.GetLocation(), Elbow0 = Lower0.GetLocation(), Wrist0 = Hand0.GetLocation();

	// The arm's points in their part's own space (a part moves as one piece here: the twist joints that share its skin
	// follow when the helper joints are evaluated again), and how far along its part each lies
	const int32 FirstPoint = Arm.First[0];
	Local.SetNumUninitialized(Arm.First[3] - FirstPoint, EAllowShrinking::No);
	Along.SetNumUninitialized(Arm.First[3] - FirstPoint, EAllowShrinking::No);
	const FTransform* Starts[3] = { &Upper0, &Lower0, &Hand0 };
	const FVector Ends[3] = { Elbow0, Wrist0, Wrist0 };
	FVector PartCenter[3];
	for (int32 Part = 0; Part < 3; ++Part)
	{
		const FVector Axis = Ends[Part] - Starts[Part]->GetLocation();
		const double Length2 = FMath::Max(Axis.SizeSquared(), 1.e-4);
		for (int32 Point = Arm.First[Part]; Point < Arm.First[Part + 1]; ++Point)
		{
			const FVector X(Limb[Point]);
			Local[Point - FirstPoint] = Starts[Part]->InverseTransformPosition(X);
			Along[Point - FirstPoint] = Part < 2 ? float(FMath::Clamp(FVector::DotProduct(X - Starts[Part]->GetLocation(), Axis) / Length2, 0.0, 1.0)) : 1.f;
		}
		// (the middle of the part's points, in the part's space)
		PartCenter[Part] = Starts[Part]->InverseTransformPosition(FVector(FVector3f(SkinMatrices[Arm.Slots[Part]].TransformPosition(Arm.Center[Part]))));
	}

	// What the fix may change: where the wrist is, how far the elbow is swung about the line from the shoulder to the
	// wrist, and how the hand is turned. The arm's two bones follow from the first two by the engine's two-bone IK.
	FTransform Upper = Upper0, Lower = Lower0, Hand = Hand0;
	FVector WristGoal = Wrist0;
	double Swivel = 0.0;
	const double UpperLength = FVector::Dist(Shoulder, Elbow0), LowerLength = FVector::Dist(Elbow0, Wrist0);
	// (how much of the wrist's move the elbow makes, for a nearly straight arm)
	const double ElbowFollows = UpperLength / FMath::Max(UpperLength + LowerLength, 1.e-3);
	const double Lever2 = FMath::Square(FMath::Max(double(Settings.HandLever), 1.0));
	const double ElbowEase = FMath::Max(double(Settings.ElbowEase), 0.0);
	// The side of the shoulder-wrist line the elbow is on: as the pose has it at first (a straight arm has none: its
	// elbow bends back), then carried from round to round. Each round it is set across the line as the line now runs
	// and turned by that round's swing: it never has to be found again from the pose, where a wrist moved far could
	// put the line along the pose's upper arm and leave the side to chance.
	FVector ElbowSide = (Elbow0 - Shoulder) - (Wrist0 - Shoulder).GetSafeNormal() * FVector::DotProduct(Elbow0 - Shoulder, (Wrist0 - Shoulder).GetSafeNormal());
	if (ElbowSide.SizeSquared() < 1.e-4)
	{
		ElbowSide = FVector(0.0, -1.0, 0.0);
	}
	ElbowSide.Normalize();
	double SwivelStep = 0.0;
	auto Resolve = [&]()
	{
		const FVector Axis = (WristGoal - Shoulder).GetSafeNormal();
		FVector Side = ElbowSide - Axis * FVector::DotProduct(ElbowSide, Axis);
		if (Side.Normalize())
		{
			ElbowSide = FQuat(Axis, SwivelStep).RotateVector(Side);
		}
		SwivelStep = 0.0;
		Upper = Upper0;
		Lower = Lower0;
		FTransform End = Hand0;
		AnimationCore::SolveTwoBoneIK(Upper, Lower, End, (Shoulder + WristGoal) * 0.5 + ElbowSide * 100.0, WristGoal, /*bAllowStretching*/ false, 1.0, 1.0);
		Hand.SetLocation(End.GetLocation());
	};
	// how far a limb point is under what the skin and the limb's own flesh yield there (above 0: too far), and the way out
	auto Violation = [&](int32 Part, int32 Point, const FVector& X, FVector& OutNormal)
	{
		FMwhSecSkinField::FSample Sample;
		// (a worn garment: the forearm and the hand stay out of it, their sleeve's thickness off it besides)
		const bool bCovered = Part > 0 && Data.CoveredAllowance.Num() == Data.Allowance.Num();
		if (!Field.Sample(Rest, FVector3f(X), Candidates, Reach, Sample, bCovered ? Data.CoveredAllowance : Data.Allowance))
		{
			return 0.f;
		}
		OutNormal = FVector(Sample.Normal);
		// (never further out than the point is at rest: skin that lies against the limb in the rest pose is no contact)
		const float Sleeve = bCovered && Data.LimbClearance.IsValidIndex(Point) ? Data.LimbClearance[Point] : 0.f;
		return FMath::Min(Settings.Clearance + Sleeve - Sample.Value - Settings.PartYield[Part], Rest.LimbRestDistance[Point] - Settings.RestSlack) - Sample.Distance;
	};
	// a part's points are looked at where the part is now: the proxy points about them
	auto GatherPart = [&](int32 Part, const FTransform& Now)
	{
		Candidates.Reset();
		Field.Gather(FVector3f(Now.TransformPosition(PartCenter[Part])), Arm.Radius[Part] + Reach + 1.f, Candidates);
		return !Candidates.IsEmpty();
	};

	float Deepest = 0.f, Residual = 0.f;
	for (int32 Iteration = 0; Iteration <= Settings.Iterations; ++Iteration)
	{
		// (the last round only measures what is left)
		const bool bMeasure = Iteration == Settings.Iterations;
		if (Iteration > 0)
		{
			Resolve();
		}
		float Worst = 0.f;
		FVector Normal = FVector::UpVector;
		const FVector WristBefore = Hand.GetLocation();

		// the hand: moved, and turned about the wrist, until none of its points is too far in
		if (GatherPart(2, Hand))
		{
			for (int32 Point = Arm.First[2]; Point < Arm.First[3]; ++Point)
			{
				const FVector X = Hand.TransformPosition(Local[Point - FirstPoint]);
				const float Depth = Violation(2, Point, X, Normal);
				Worst = FMath::Max(Worst, Depth);
				if (Depth <= 0.f || bMeasure)
				{
					continue;
				}
				const FVector Torque = FVector::CrossProduct(X - Hand.GetLocation(), Normal);
				const double Push = FMath::Min(double(Settings.Relaxation) * Depth / (1.0 + Torque.SizeSquared() / Lever2), 2.0 * double(Settings.MaxStep));
				Hand.AddToTranslation(Normal * Push);
				const FVector Turn = Torque * (Push / Lever2);
				const double Angle = Turn.Size();
				if (Angle > 1.e-7)
				{
					Hand.SetRotation((FQuat(Turn / Angle, Angle) * Hand.GetRotation()).GetNormalized());
				}
			}
			if (!bMeasure)
			{
				// (the hand's turn against the pose's is bounded: a wrist does not bend any way)
				FQuat Delta = Hand.GetRotation() * Hand0.GetRotation().Inverse();
				Delta.Normalize();
				FVector Axis;
				double Angle = 0.0;
				Delta.ToAxisAndAngle(Axis, Angle);
				if (Angle > UE_DOUBLE_PI)
				{
					Angle = UE_DOUBLE_TWO_PI - Angle;
					Axis = -Axis;
				}
				const double MaxAngle = FMath::DegreesToRadians(double(Settings.MaxHandTurn));
				if (Angle > MaxAngle)
				{
					Hand.SetRotation((FQuat(Axis, MaxAngle) * Hand0.GetRotation()).GetNormalized());
				}
			}
		}

		// The forearm and the upper arm. A point of them moves with the wrist (by its share of the way from the shoulder)
		// and with the elbow's swing about the line from the shoulder to the wrist, which is the cheaper of the two: the
		// hand stays where the pose put it while the elbow can make room. Each point that is too far in takes its part
		// of both, one point after the other, the later ones seeing what the earlier ones did (to first order).
		const FVector ArmAxis = (Hand.GetLocation() - Shoulder).GetSafeNormal();
		const FVector ElbowNow = Lower.GetLocation();
		const FVector ElbowOff = (ElbowNow - Shoulder) - ArmAxis * FVector::DotProduct(ElbowNow - Shoulder, ArmAxis);
		const double ElbowRadius = ElbowOff.Size();
		const bool bSwings = ElbowRadius > 2.0;
		const FVector Swing = bSwings ? FVector::CrossProduct(ArmAxis, ElbowOff) / ElbowRadius : FVector::ZeroVector;
		FVector WristMove = Hand.GetLocation() - WristBefore;
		double ElbowMove = 0.0;
		for (int32 Part = 1; Part >= 0; --Part)
		{
			const FTransform& Bone = Part == 1 ? Lower : Upper;
			if (!GatherPart(Part, Bone))
			{
				continue;
			}
			for (int32 Point = Arm.First[Part]; Point < Arm.First[Part + 1]; ++Point)
			{
				const double Share = Along[Point - FirstPoint];
				// (the armpit's part of the upper arm: flesh lies on flesh there in every pose, and the lever is short)
				if (Part == 0 && Share < Settings.ArmpitShare)
				{
					continue;
				}
				// how much of the wrist's move and of the elbow's swing the point makes
				const double WithWrist = Part == 1 ? Share + (1.0 - Share) * ElbowFollows : Share * ElbowFollows;
				const double WithElbow = Part == 1 ? 1.0 - Share : Share;
				const FVector X = Bone.TransformPosition(Local[Point - FirstPoint]) + WristMove * WithWrist + Swing * (ElbowMove * WithElbow);
				const float Depth = Violation(Part, Point, X, Normal);
				Worst = FMath::Max(Worst, Depth);
				if (Depth <= 0.f || bMeasure)
				{
					continue;
				}
				// (a point near the shoulder moves little whatever the wrist does: it is not allowed to send the hand far for
				// its own centimetre; and no point moves the wrist or the elbow further than a step in one round)
				const double AlongSwing = bSwings ? WithElbow * FVector::DotProduct(Swing, Normal) : 0.0;
				const double Give = FMath::Max(WithWrist * WithWrist + ElbowEase * AlongSwing * AlongSwing, double(Settings.LeastGive));
				const double Push = double(Settings.Relaxation) * Depth / Give;
				WristMove += Normal * FMath::Min(Push * WithWrist, double(Settings.MaxStep));
				ElbowMove += FMath::Clamp(ElbowEase * AlongSwing * Push, -double(Settings.MaxStep), double(Settings.MaxStep));
			}
		}
		if (Iteration == 0)
		{
			Deepest = Worst;
		}
		Residual = Worst;
		if (Worst <= 0.02f || bMeasure)
		{
			break;
		}
		// (the wrist is never taken further from where the pose put it than a hand's breadth or so: what that does not
		// solve is left, and seen, rather than an arm sent anywhere)
		WristGoal = Wrist0 + (WristBefore + WristMove - Wrist0).GetClampedToMaxSize(double(Settings.MaxWristMove));
		Hand.SetLocation(WristGoal);
		if (bSwings)
		{
			// (the elbow's move along its swing as an angle about the arm's line, bounded: an elbow does not go round)
			const double Before = Swivel;
			Swivel = FMath::Clamp(Swivel + FMath::Clamp(ElbowMove / ElbowRadius, -double(Settings.MaxSwivelStep), double(Settings.MaxSwivelStep)), -double(Settings.MaxSwivel), double(Settings.MaxSwivel));
			SwivelStep = Swivel - Before;
		}
	}
	Out.Deepest = FMath::Max(Deepest, 0.f);
	Out.Residual = FMath::Max(Residual, 0.f);

	// What the rounds found, against what the fix did a frame ago. The rounds have no memory, and where a pose puts a
	// limb deeper into the body than the bounds let it be taken out, what they find can change much from one frame to
	// the next. So the fix itself changes no faster than a hand moves: the wrist's offset from the pose, the elbow's
	// swing and the hand's turn each go towards what was found at a bounded rate. This is the fix's only memory.
	const bool bFound = Deepest > 0.02f;
	if (States.Num() <= ArmIndex)
	{
		States.SetNum(ArmIndex + 1);
	}
	FArmState& State = States[ArmIndex];
	FVector Offset = bFound ? Hand.GetLocation() - Wrist0 : FVector::ZeroVector;
	double Swung = bFound ? Swivel : 0.0;
	FQuat Turn = bFound ? (Hand.GetRotation() * Hand0.GetRotation().Inverse()).GetNormalized() : FQuat::Identity;
	if (State.bValid && Settings.DeltaTime > 0.f)
	{
		const double Step = double(Settings.DeltaTime);
		Offset = State.Offset + (Offset - State.Offset).GetClampedToMaxSize(double(Settings.MaxRate) * Step);
		Swung = State.Swivel + FMath::Clamp(Swung - State.Swivel, -double(Settings.MaxSwivelRate) * Step, double(Settings.MaxSwivelRate) * Step);
		const double Apart = State.Turn.AngularDistance(Turn);
		const double Most = double(Settings.MaxTurnRate) * Step;
		Turn = Apart > Most ? FQuat::Slerp(State.Turn, Turn, Most / Apart).GetNormalized() : Turn;
	}
	State.Offset = Offset;
	State.Swivel = Swung;
	State.Turn = Turn;
	State.bValid = true;
	State.bActive = Offset.SizeSquared() > 1.e-6 || FMath::Abs(Swung) > 1.e-4 || Turn.GetAngle() > 1.e-4;
	Out.bChanged = State.bActive;
	if (Out.bChanged)
	{
		// the arm for that wrist, that swing and that turn
		WristGoal = Wrist0 + Offset;
		SwivelStep = Swung - Swivel;
		Resolve();
		Hand.SetRotation((Turn * Hand0.GetRotation()).GetNormalized());
		Out.Upper = Upper;
		Out.Lower = Lower;
		Out.Hand = Hand;
		Out.WristMove = float(FVector::Dist(Hand.GetLocation(), Wrist0));
	}
	Out.Shown = Out.Deepest;
	if (Settings.bMeasureShown && Out.bChanged)
	{
		const FTransform* Now[3] = { &Upper, &Lower, &Hand };
		FVector Normal = FVector::UpVector;
		float Worst = 0.f;
		for (int32 Part = 0; Part < 3; ++Part)
		{
			if (!GatherPart(Part, *Now[Part]))
			{
				continue;
			}
			for (int32 Point = Arm.First[Part]; Point < Arm.First[Part + 1]; ++Point)
			{
				// (the armpit's part is left alone, as above)
				if (Part > 0 || Along[Point - FirstPoint] >= Settings.ArmpitShare)
				{
					Worst = FMath::Max(Worst, Violation(Part, Point, Now[Part]->TransformPosition(Local[Point - FirstPoint]), Normal));
				}
			}
		}
		Out.Shown = Worst;
	}
}
bool MwhSec::FixLimbs(FPoseContext& Output, const FMwhSecLimbFixData& Data, const FMwhSecLimbFixSettings& Settings, FMwhSecLimbFix& Solver)
{
	const FBoneContainer& Bones = Output.Pose.GetBoneContainer();
	auto CompactIndex = [&Bones](int32 MeshBone)
	{
		return MeshBone != INDEX_NONE ? Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(MeshBone)) : FCompactPoseBoneIndex(INDEX_NONE);
	};
	bool bChanged = false;
	{
		// (read from a pose of its own: a bone once read in component space no longer follows its parent)
		FCSPose<FCompactPose> Probe;
		Probe.InitPose(Output.Pose);
		bChanged = Solver.Solve(Data, Settings, [&](int32 MeshBone)
		{
			const FCompactPoseBoneIndex Index = CompactIndex(MeshBone);
			return Index != INDEX_NONE ? Probe.GetComponentSpaceTransform(Index) : FTransform::Identity;
		});
	}
	if (bChanged)
	{
		const TConstArrayView<FMwhSecLimbFix::FArmPose> Arms = Solver.GetArms();
		FCSPose<FCompactPose> Pose;
		Pose.InitPose(Output.Pose);
		for (int32 ArmIndex = 0; ArmIndex < Arms.Num(); ++ArmIndex)
		{
			const FMwhSecContactRest::FArm& Arm = Data.Rest->Arms[ArmIndex];
			const FCompactPoseBoneIndex Upper = CompactIndex(Arm.Bones[0]), Lower = CompactIndex(Arm.Bones[1]), Hand = CompactIndex(Arm.Bones[2]);
			if (Arms[ArmIndex].bChanged && Upper != INDEX_NONE && Lower != INDEX_NONE && Hand != INDEX_NONE)
			{
				// (read first: that puts the bones above them in component space too, which the way back to local poses asks for)
				Pose.GetComponentSpaceTransform(Upper);
				Pose.GetComponentSpaceTransform(Lower);
				Pose.GetComponentSpaceTransform(Hand);
				Pose.SetComponentSpaceTransform(Upper, Arms[ArmIndex].Upper);
				Pose.SetComponentSpaceTransform(Lower, Arms[ArmIndex].Lower);
				Pose.SetComponentSpaceTransform(Hand, Arms[ArmIndex].Hand);
			}
		}
		FCSPose<FCompactPose>::ConvertComponentPosesToLocalPoses(MoveTemp(Pose), Output.Pose);
	}
	return bChanged;
}
