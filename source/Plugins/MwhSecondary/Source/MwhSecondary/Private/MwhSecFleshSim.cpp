#include "MwhSecFleshSim.h"

#include "MwhSecFleshAsset.h"
#include "MwhSecMath.h"

namespace
{
	/** Tissue density, g/cm3 */
	constexpr float Density = 1.f;
	/** Pascals to g/(cm s2) */
	constexpr float PascalToCgs = 10.f;
	/** The exponent of the soft maximum that takes a region's largest protrusion from its handles */
	constexpr float BulgePower = 8.f;

	// ---- The solver's settled numbers (found in the MwhSecondary lab and in Docs/SM_INTEGRATION.md, Docs/CYCLE2.md)

	/**
	 * The clock (the groom solver's: Epic's Niagara solver runs floor(dt * 240) sub-steps of 1/240 s per frame, at least one, at most ten),
	 * and the longest frame the solver is told of (s). A frame runs as many whole sub-steps as fit, each as long as the frame over their number
	 */
	constexpr float StepRate = 240.f;
	constexpr int32 MaxSteps = 10;
	constexpr float MaxDeltaTime = 0.125f;
	/** Constraint iterations per sub-step */
	constexpr int32 Iterations = 2;
	/** The share of the component's own motion in the world the tissue feels (0: none, the body is its own world) */
	constexpr float InertiaShare = 1.f;
	/**
	 * A pose that no motion led to (a clip started or restarted, a pose applied) puts the skin somewhere in one frame and goes on from there: the
	 * handles' velocity changes by a large amount and the next frame changes it back (cm/s2: the acceleration the two frames show). A speed above
	 * JumpSpeedLimit (cm/s) is such a pose by itself. A body's own hard stop or start (a landing, a clip played fast) has the same large change of
	 * velocity but nothing undoes it, so an acceleration above JumpAccelerationLimit is held back one frame: the next frame says which it was, and
	 * the tissue feels a real one a frame late.
	 */
	constexpr float JumpAccelerationLimit = 15000.f;
	constexpr float JumpSpeedLimit = 1000.f;
	/**
	 * A clip's keys and the frames of the game fall in step only now and then, so a body's velocity changes in jumps of its own that can look like a pose that was
	 * set. What tells them apart: a pose that was set is a spike of speed in one frame, many times the speed of the frames beside it (and at least
	 * JumpSpikeSpeed, cm/s, as a floor for a body at rest); a body's own motion is not.
	 */
	constexpr float JumpSpikeRatio = 3.f;
	constexpr float JumpSpikeSpeed = 100.f;
	/** The skin's acceleration reaches the tissue through a low-pass filter of this cutoff, in Hz (two poles) */
	constexpr float ForcingCutoff = 10.f;
	/** Friction of skin on skin at a contact */
	constexpr float Friction = 0.3f;
	/** How far inside a capsule's rest clearance a contact begins (cm) */
	constexpr float ContactSlack = 0.3f;
	/** The fastest a contact pushes a handle, cm/s. A pressing hand is far slower; a limb that an animation swings through the body's
	 *  volume for a frame leaves a shallow dent, not a pop */
	constexpr float ContactSpeed = 60.f;
	/** How far under a limb point the skin is kept (cm), and how near the skin a limb point is followed from frame to frame (cm) */
	constexpr float LimbSkin = 0.05f;
	constexpr float LimbMargin = 1.f;
	/** The steepest a dent's side is: a handle lies no more than this times its distance higher than a neighbour that a limb pressed in */
	constexpr float DentSlope = 0.6f;
	/** A handle this little over where a limb point lets the skin be, or this far under it, goes inward no faster than the point (cm) */
	constexpr float LimbTouch = 0.02f;
	constexpr float LimbNear = 0.5f;
	/**
	 * Within the frames the host names a pose as set, a far smaller cut is that pose: an acceleration over PoseSetAcceleration (cm/s2) is held back a frame, and is the
	 * cut when the next frame undoes it and its speed was a spike over the frames beside it, with PoseSetSpikeSpeed (cm/s) as the floor. A restart of the Idle moves the
	 * skin 2 cm in a frame: under the jump limits, and the tissue twitched by 0.2 to 0.8 cm for a frame (Docs/CYCLE5.md, "Solvers: tissue and cloth")
	 */
	constexpr float PoseSetAcceleration = 1500.f;
	constexpr float PoseSetSpikeSpeed = 10.f;
}

using MwhSec::Lerp3;
using MwhSec::SegmentParameter;

FMwhSecFleshSim::FMwhSecFleshSim() = default;
FMwhSecFleshSim::~FMwhSecFleshSim() = default;

void FMwhSecFleshSim::Init(const UMwhSecFleshAsset& Asset)
{
	NumHandles = Asset.NumHandles();
	NumColliders = Asset.Colliders.Num();
	Regions.Reset();
	HandleRegion.Init(INDEX_NONE, NumHandles);
	ReferenceArea = Asset.HandleAreas;
	ReferenceArea.SetNumZeroed(NumHandles);
	int32 RimFirst = 0;
	for (int32 Index = 0; Index < Asset.Regions.Num(); ++Index)
	{
		const FMwhSecFleshRegion& Source = Asset.Regions[Index];
		FRegion& Region = Regions.AddDefaulted_GetRef();
		Region.Name = Source.Name;
		Region.First = Source.FirstHandle;
		Region.Num = Source.NumHandles;
		Region.RimFirst = RimFirst;
		Region.RimNum = Source.RimVertices.Num();
		RimFirst += Region.RimNum;
		Region.ShearModulus = Source.ShearModulus;
		Region.DampingRatio = Source.DampingRatio;
		Region.StrainLimit = Source.StrainLimit;
		Region.SkinLimit = Source.SkinLimit;
		Region.KneeShare = Source.Knee;
		Region.KneeGain = Source.KneeGain;
		Region.VolumeStiffness = Source.VolumeStiffness;
		Region.BaseDepth = Source.BaseDepth;
		Region.LeanBulge = Source.LeanBulge;
		Region.DepthGain = Source.DepthGain;
		Region.ReferenceSize = Asset.ReferenceSizes.IsValidIndex(Index) ? FMath::Max(Asset.ReferenceSizes[Index], 1.e-3f) : 1.f;
		Region.Film = Source.FilmWeights;
		Region.Collides.Init(true, NumColliders);
		for (int32 Collider = 0; Collider < NumColliders; ++Collider)
		{
			Region.Collides[Collider] = !Source.IgnoredColliders.Contains(Asset.Colliders[Collider].Name);
		}
		for (int32 Handle = Region.First; Handle < Region.First + Region.Num && Handle < NumHandles; ++Handle)
		{
			HandleRegion[Handle] = Index;
		}
	}
	Edges = Asset.Edges;
	bHasRest = false;
	bHasState = false;
	bReset = true;
	BindDisplacements.Init(FVector3f::ZeroVector, NumHandles);
	BindVelocities.Init(FVector3f::ZeroVector, NumHandles);
	Stats = FMwhSecFleshStats();
	Stats.Handles = NumHandles;
}

void FMwhSecFleshSim::SetRest(FMwhSecFleshRest&& InRest)
{
	if (NumHandles == 0 || InRest.HandlePositions.Num() != NumHandles || InRest.HandleNormals.Num() != NumHandles
		|| InRest.InfluenceOffsets.Num() != NumHandles + 1)
	{
		return;
	}
	Rest = MoveTemp(InRest);
	Rest.Capsules.SetNum(NumColliders);
	EdgeLength.SetNumUninitialized(Edges.Num());
	for (int32 Edge = 0; Edge < Edges.Num(); ++Edge)
	{
		EdgeLength[Edge] = Rest.HandlePositions.IsValidIndex(Edges[Edge].X) && Rest.HandlePositions.IsValidIndex(Edges[Edge].Y)
			? FVector3f::Dist(Rest.HandlePositions[Edges[Edge].X], Rest.HandlePositions[Edges[Edge].Y]) : 3.f;
	}
	UpdateBody();
	// A change of shape is not motion: the next step does not read an acceleration from it (bRebase)
	bRebase = bHasRest && bHasState;
	bHasRest = true;
}

void FMwhSecFleshSim::SetRegionSoftness(FName Region, float Scale)
{
	for (FRegion& Item : Regions)
	{
		if (Item.Name == Region && Item.Softness != Scale)
		{
			Item.Softness = FMath::Max(Scale, 0.f);
			if (bHasRest)
			{
				UpdateBody();
			}
		}
	}
}

void FMwhSecFleshSim::UpdateBody()
{
	Depth.SetNumZeroed(NumHandles);
	Area.SetNumZeroed(NumHandles);
	Mass.SetNumZeroed(NumHandles);
	InvMass.SetNumZeroed(NumHandles);
	Stiffness.SetNumZeroed(NumHandles);
	Omega.SetNumZeroed(NumHandles);
	Damping.SetNumZeroed(NumHandles);
	Knee.SetNumZeroed(NumHandles);
	KneeGain.SetNumZeroed(NumHandles);
	Limit.SetNumZeroed(NumHandles);

	TArray<float, TInlineAllocator<256>> Protrusion;
	for (FRegion& Region : Regions)
	{
		if (Region.Num <= 0)
		{
			continue;
		}
		// the rim's size: its RMS radius about its centre
		FVector3f Centre = FVector3f::ZeroVector;
		const int32 RimNum = FMath::Min(Region.RimNum, Rest.RimPositions.Num() - Region.RimFirst);
		for (int32 Rim = 0; Rim < RimNum; ++Rim)
		{
			Centre += Rest.RimPositions[Region.RimFirst + Rim];
		}
		Centre /= float(FMath::Max(RimNum, 1));
		float Radius2 = 0.f;
		for (int32 Rim = 0; Rim < RimNum; ++Rim)
		{
			Radius2 += (Rest.RimPositions[Region.RimFirst + Rim] - Centre).SizeSquared();
		}
		Region.Size = FMath::Sqrt(Radius2 / float(FMath::Max(RimNum, 1)));

		// each handle's protrusion over the film stretched across the rim
		Protrusion.SetNumUninitialized(Region.Num, EAllowShrinking::No);
		double Top = 0.0;
		const bool bFilm = RimNum > 0 && Region.Film.Num() == Region.Num * Region.RimNum && RimNum == Region.RimNum;
		for (int32 Local = 0; Local < Region.Num; ++Local)
		{
			const int32 Handle = Region.First + Local;
			float Value = 0.f;
			if (bFilm)
			{
				FVector3f Film = FVector3f::ZeroVector;
				const float* Row = &Region.Film[Local * Region.RimNum];
				for (int32 Rim = 0; Rim < RimNum; ++Rim)
				{
					Film += Rest.RimPositions[Region.RimFirst + Rim] * Row[Rim];
				}
				Value = FMath::Max(FVector3f::DotProduct(Rest.HandlePositions[Handle] - Film, Rest.HandleNormals[Handle]), 0.f);
			}
			Protrusion[Local] = Value;
			Top += FMath::Pow(double(Value), double(BulgePower));
		}
		const float Largest = float(FMath::Pow(Top / double(Region.Num), 1.0 / double(BulgePower)));
		Region.Bulge = Region.Size > 1.e-3f ? Largest / Region.Size : 0.f;
		// (the depth added to the base where the region stands out most, cm)
		const float Fat = Region.DepthGain * Region.Size * FMath::Max(Region.Bulge - Region.LeanBulge, 0.f);

		const float AreaScale = FMath::Square(Region.Size / Region.ReferenceSize);
		const float Modulus = Region.ShearModulus * PascalToCgs;
		float SumStiffness = 0.f, SumArea = 0.f;
		Region.Deepest = Region.First;
		for (int32 Local = 0; Local < Region.Num; ++Local)
		{
			const int32 Handle = Region.First + Local;
			const float Profile = Largest > 1.e-4f ? FMath::Clamp(Protrusion[Local] / Largest, 0.f, 1.f) : 0.f;
			Depth[Handle] = FMath::Max((Region.BaseDepth + Fat * Profile) * Region.Softness * GlobalSoftness, 0.05f);
			Area[Handle] = FMath::Max(ReferenceArea[Handle] * AreaScale, 0.01f);
			Mass[Handle] = Density * Area[Handle] * Depth[Handle];
			InvMass[Handle] = 1.f / Mass[Handle];
			Stiffness[Handle] = Modulus * Area[Handle] / Depth[Handle];
			Omega[Handle] = FMath::Sqrt(Stiffness[Handle] * InvMass[Handle]);
			// Skin and ligaments: slack over the toe of their curve, then stiff. No handle leaves its skin by more than a
			// share of the tissue's depth, nor by more than the skin over the region stretches.
			Limit[Handle] = FMath::Min(Region.StrainLimit * Depth[Handle], Region.SkinLimit * Region.Size);
			Knee[Handle] = FMath::Clamp(Region.KneeShare, 0.05f, 1.f) * Limit[Handle];
			KneeGain[Handle] = FMath::Max(Region.KneeGain, 1.f);
			SumStiffness += Stiffness[Handle];
			SumArea += Area[Handle];
			if (Depth[Handle] > Depth[Region.Deepest])
			{
				Region.Deepest = Handle;
			}
		}
		// a uniform swelling of the region by x is VolumeStiffness times as stiff as a shear by x
		const float VolumeStiffness = Region.VolumeStiffness * SumStiffness / FMath::Max(SumArea * SumArea, 1.e-6f);
		Region.VolumeCompliance = VolumeStiffness > 0.f ? 1.f / VolumeStiffness : 0.f;
	}

	// neighbouring columns of tissue hold each other in shear over their depth (a square lattice's spring of the layer's
	// G d Laplacian; a handle has about four neighbours)
	EdgeStiffness.SetNumUninitialized(Edges.Num());
	for (int32 Edge = 0; Edge < Edges.Num(); ++Edge)
	{
		const int32 A = Edges[Edge].X, B = Edges[Edge].Y;
		const FRegion& Region = Regions[HandleRegion[A]];
		EdgeStiffness[Edge] = Region.ShearModulus * PascalToCgs * 0.5f * (Depth[A] + Depth[B]);
	}

	// Each region's lowest own frequency: Rayleigh's quotient of the coupled columns with the depth profile as the shape
	// (within a tenth of the true mode on the bodies tried). The region's swing dies at its damping ratio of that
	// frequency; a column that is stiffer than the region (thin tissue at the rim) dies at its own.
	TArray<double, TInlineAllocator<8>> Strain, Kinetic;
	TArray<float, TInlineAllocator<8>> Deepest;
	Strain.Init(0.0, Regions.Num());
	Kinetic.Init(0.0, Regions.Num());
	Deepest.Init(1.e-3f, Regions.Num());
	for (int32 Handle = 0; Handle < NumHandles; ++Handle)
	{
		if (Regions.IsValidIndex(HandleRegion[Handle]))
		{
			Deepest[HandleRegion[Handle]] = FMath::Max(Deepest[HandleRegion[Handle]], Depth[Handle]);
		}
	}
	for (int32 Handle = 0; Handle < NumHandles; ++Handle)
	{
		const int32 Index = HandleRegion[Handle];
		if (!Regions.IsValidIndex(Index))
		{
			continue;
		}
		const double Shape = Depth[Handle] / Deepest[Index];
		Strain[Index] += Stiffness[Handle] * Shape * Shape;
		Kinetic[Index] += Mass[Handle] * Shape * Shape;
	}
	for (int32 Edge = 0; Edge < Edges.Num(); ++Edge)
	{
		const int32 A = Edges[Edge].X, B = Edges[Edge].Y;
		const int32 Index = HandleRegion[A];
		if (!Regions.IsValidIndex(Index))
		{
			continue;
		}
		const double Difference = (Depth[A] - Depth[B]) / Deepest[Index];
		Strain[Index] += EdgeStiffness[Edge] * Difference * Difference;
	}
	for (int32 Index = 0; Index < Regions.Num(); ++Index)
	{
		FRegion& Region = Regions[Index];
		Region.Frequency = Kinetic[Index] > 0.0 ? float(FMath::Sqrt(Strain[Index] / Kinetic[Index])) : 0.f;
		for (int32 Handle = Region.First; Handle < Region.First + Region.Num && Handle < NumHandles; ++Handle)
		{
			Damping[Handle] = 2.f * Region.DampingRatio * FMath::Max(Region.Frequency, Omega[Handle]);
		}
	}

	// how far each handle is from each capsule at rest
	RestDistance.SetNumUninitialized(NumHandles * NumColliders);
	for (int32 Handle = 0; Handle < NumHandles; ++Handle)
	{
		for (int32 Collider = 0; Collider < NumColliders; ++Collider)
		{
			const FMwhSecRestCapsule& Capsule = Rest.Capsules[Collider];
			float Distance = BIG_NUMBER;
			if (Capsule.BoneSlot != INDEX_NONE)
			{
				const float T = SegmentParameter(Rest.HandlePositions[Handle], Capsule.A, Capsule.B);
				Distance = (Rest.HandlePositions[Handle] - Lerp3(Capsule.A, Capsule.B, T)).Size();
			}
			RestDistance[Handle * NumColliders + Collider] = Distance;
		}
	}
}

void FMwhSecFleshSim::SkinHandles(const FMwhSecFleshPose& Pose, TArray<FVector3f>& OutTargets, TArray<FMatrix44f>& OutBlend) const
{
	OutTargets.SetNumUninitialized(NumHandles, EAllowShrinking::No);
	OutBlend.SetNumUninitialized(NumHandles, EAllowShrinking::No);
	for (int32 Handle = 0; Handle < NumHandles; ++Handle)
	{
		// linear blend skinning, as the GPU skins the vertex the handle sits on
		FMatrix44f Sum(ForceInitToZero);
		for (int32 Influence = Rest.InfluenceOffsets[Handle]; Influence < Rest.InfluenceOffsets[Handle + 1]; ++Influence)
		{
			const int32 Slot = Rest.InfluenceSlots[Influence];
			if (Pose.SkinMatrices.IsValidIndex(Slot))
			{
				Sum += Pose.SkinMatrices[Slot] * Rest.InfluenceWeights[Influence];
			}
		}
		if (Sum.M[3][3] < 1.e-4f)
		{
			Sum = FMatrix44f::Identity;
		}
		OutBlend[Handle] = Sum;
		OutTargets[Handle] = FVector3f(Sum.TransformPosition(Rest.HandlePositions[Handle]));
	}
}

void FMwhSecFleshSim::PlaceCapsules(const FMwhSecFleshPose& Pose, TArray<FCapsule>& Out) const
{
	Out.SetNumUninitialized(NumColliders, EAllowShrinking::No);
	for (int32 Collider = 0; Collider < NumColliders; ++Collider)
	{
		const FMwhSecRestCapsule& Source = Rest.Capsules[Collider];
		FCapsule& Capsule = Out[Collider];
		Capsule.bValid = Pose.SkinMatrices.IsValidIndex(Source.BoneSlot) && Source.RadiusA > 0.f;
		Capsule.RadiusA = Source.RadiusA;
		Capsule.RadiusB = Source.RadiusB;
		if (Capsule.bValid)
		{
			const FMatrix44f& M = Pose.SkinMatrices[Source.BoneSlot];
			Capsule.A = FVector3f(M.TransformPosition(Source.A));
			Capsule.B = FVector3f(M.TransformPosition(Source.B));
		}
		else
		{
			Capsule.A = Capsule.B = FVector3f::ZeroVector;
		}
	}
}

int32 FMwhSecFleshSim::SolveContacts(float Alpha, float PreviousAlpha, float MaxPush, float H, bool bHold, TConstArrayView<FVector3f> Start)
{
	int32 Count = 0;
	DebugContacts.Reset();
	for (const FRegion& Region : Regions)
	{
		for (int32 Collider = 0; Collider < NumColliders; ++Collider)
		{
			if (!Region.Collides[Collider] || !Capsules[Collider].bValid || !PreviousCapsules[Collider].bValid)
			{
				continue;
			}
			const FCapsule& Now = Capsules[Collider];
			const FCapsule& Before = PreviousCapsules[Collider];
			// the capsule at this sub-step, and where it was at the sub-step's start (for friction)
			const FVector3f A = Lerp3(Before.A, Now.A, Alpha), B = Lerp3(Before.B, Now.B, Alpha);
			const FVector3f A0 = Lerp3(Before.A, Now.A, PreviousAlpha), B0 = Lerp3(Before.B, Now.B, PreviousAlpha);
			const float Reach = FMath::Max(Now.RadiusA, Now.RadiusB);
			for (int32 Handle = Region.First; Handle < Region.First + Region.Num; ++Handle)
			{
				FVector3f& X = Positions[Handle];
				const float T = SegmentParameter(X, A, B);
				const FVector3f Axis = Lerp3(A, B, T);
				const FVector3f Offset = X - Axis;
				const float Distance2 = Offset.SizeSquared();
				if (Distance2 >= Reach * Reach)
				{
					continue;
				}
				// never further out than the handle is at rest: skin that lies against a limb in the rest pose is not a contact
				const float Radius = FMath::Min(FMath::Lerp(Now.RadiusA, Now.RadiusB, T), RestDistance[Handle * NumColliders + Collider] - ContactSlack);
				if (Radius <= 0.f || Distance2 >= Radius * Radius)
				{
					continue;
				}
				const float Distance = FMath::Sqrt(Distance2);
				const FVector3f Normal = Distance > 1.e-5f ? Offset / Distance : FVector3f(0.f, 0.f, 1.f);
				// (no faster than the contact's speed: ContactSpeed)
				const float Pressed = FMath::Min(Radius - Distance, MaxPush);
				X += Normal * Pressed;
				if (bHold)
				{
					// (what the velocities' pass at the sub-step's end needs: the push's way and how fast the capsule itself goes that way)
					PushWay[Handle] = Normal;
					PushSpeed[Handle] = FVector3f::DotProduct(Axis - Lerp3(A0, B0, T), Normal) / H;
				}
				// friction: the handle's slide along the capsule in this sub-step is held back by how hard it is pressed
				const FVector3f Slide = (X - Start[Handle]) - (Axis - Lerp3(A0, B0, T));
				const FVector3f Tangential = Slide - Normal * FVector3f::DotProduct(Slide, Normal);
				const float Length = Tangential.Size();
				if (Length > 1.e-6f)
				{
					X -= Tangential * FMath::Min(1.f, Friction * Pressed / Length);
				}
				++Count;
				if (bDebug)
				{
					DebugContacts.Add(FIntPoint(Handle, Collider));
				}
			}
		}
	}
	return Count;
}

void FMwhSecFleshSim::GatherLimbContacts(const FMwhSecFleshPose& Pose, const FMwhSecFleshSettings& Settings)
{
	LimbContacts.Reset();
	LimbWeights.Reset();
	DebugLimbPoints.Reset();
	const FMwhSecContactRest* Contact = Rest.Contact.Get();
	if (!Contact || !Contact->IsValid() || !Settings.bLimbContacts)
	{
		PreviousLimbDistance.Reset();
		return;
	}
	Field.Update(*Contact, Pose.SkinMatrices);
	const TConstArrayView<FVector3f> Limb = Field.GetLimbPoints();
	LimbDistance.Init(BIG_NUMBER, Limb.Num());
	if (PreviousLimbDistance.Num() != Limb.Num())
	{
		PreviousLimbDistance.Init(BIG_NUMBER, Limb.Num());
	}
	const float Reach = 2.f * Contact->Spacing;
	TArray<TPair<int32, float>, TInlineAllocator<32>> Weights;
	for (const FMwhSecContactRest::FArm& Arm : Contact->Arms)
	{
		for (int32 Part = 0; Part < 3; ++Part)
		{
			if (!(Settings.LimbParts & (1 << Part)) || !Pose.SkinMatrices.IsValidIndex(Arm.Slots[Part]))
			{
				continue;
			}
			FieldCandidates.Reset();
			Field.Gather(FVector3f(Pose.SkinMatrices[Arm.Slots[Part]].TransformPosition(Arm.Center[Part])), Arm.Radius[Part] + Reach + 1.f, FieldCandidates);
			if (FieldCandidates.IsEmpty())
			{
				continue;
			}
			for (int32 Point = Arm.First[Part]; Point < Arm.First[Part + 1]; ++Point)
			{
				FMwhSecSkinField::FSample Sample;
				if (!Field.Sample(*Contact, Limb[Point], FieldCandidates, Reach, Sample))
				{
					continue;
				}
				// (never further out than the point is at rest: skin that lies against a limb in the rest pose is no contact)
				const float Distance = Sample.Distance - FMath::Min(Contact->LimbRestDistance[Point] - ContactSlack, 0.f);
				LimbDistance[Point] = Distance;
				if (Distance >= LimbMargin && PreviousLimbDistance[Point] >= 0.f)
				{
					continue;
				}
				// the handles that move the skin there (none: the body is firm there, and the limb fix keeps limbs off it)
				Field.HandleWeights(*Contact, Limb[Point], FieldCandidates, Reach, Weights);
				float Yielding = 0.f;
				for (const TPair<int32, float>& Item : Weights)
				{
					Yielding += Item.Value * Item.Value * Depth[Item.Key];
				}
				if (Yielding < 1.e-3f)
				{
					continue;
				}
				FLimbContact& Out = LimbContacts.AddDefaulted_GetRef();
				Out.Normal = Sample.Normal;
				Out.FirstWeight = LimbWeights.Num();
				Out.NumWeights = Weights.Num();
				Out.Distance = Distance;
				// (a point that was not near a frame ago came from at least the margin away)
				Out.Previous = FMath::Min(PreviousLimbDistance[Point], FMath::Max(Distance, 0.f) + LimbMargin);
				LimbWeights.Append(Weights);
				if (bDebug)
				{
					DebugLimbPoints.Add(Limb[Point]);
				}
			}
		}
	}
	Swap(PreviousLimbDistance, LimbDistance);
}

void FMwhSecFleshSim::StartLimbStep(const FMwhSecFleshSettings& Settings, float Alpha, float PreviousAlpha)
{
	// How high over the skin (as the body's shape has it) the skin under each limb point may be in this sub-step, and might at its start. A limb deeper than
	// the dent's depth is the limb fix's to keep out: the skin goes no further down
	const float Floor = Settings.LimbMaxDent > 0.f ? -Settings.LimbMaxDent : -BIG_NUMBER;
	for (FLimbContact& Contact : LimbContacts)
	{
		Contact.Target = FMath::Max(FMath::Lerp(Contact.Previous, Contact.Distance, Alpha) - LimbSkin, Floor);
		Contact.TargetStart = FMath::Max(FMath::Lerp(Contact.Previous, Contact.Distance, PreviousAlpha) - LimbSkin, Floor);
	}
	if (Settings.bContactsHold)
	{
		LimbPushed.Init(0.f, NumHandles);
	}
}

void FMwhSecFleshSim::EndLimbStep(float H)
{
	// What a limb point moved goes with it, and no further: a handle still over the point's depth goes down at a contact's speed at most, one on the point or
	// just under it inward no faster than the point itself (which gives the skin no speed when it holds still or moves away: the skin follows by itself)
	for (const FLimbContact& Contact : LimbContacts)
	{
		const float Limb = FMath::Clamp((Contact.TargetStart - Contact.Target) / H, 0.f, ContactSpeed);
		for (int32 At = Contact.FirstWeight; At < Contact.FirstWeight + Contact.NumWeights; ++At)
		{
			const int32 Handle = LimbWeights[At].Key;
			const float Own = FVector3f::DotProduct(Normals[Handle], Displacements[Handle]);
			if (Own < Contact.Target - LimbNear)
			{
				continue;
			}
			const float Most = Own > Contact.Target + LimbTouch ? ContactSpeed : Limb;
			const float Inward = -FVector3f::DotProduct(Normals[Handle], Velocities[Handle]);
			if (Inward > Most)
			{
				Velocities[Handle] += Normals[Handle] * (Inward - Most);
			}
		}
	}
}

int32 FMwhSecFleshSim::SolveLimbContacts(const FMwhSecFleshSettings& Settings, float MaxStep)
{
	// The skin under a limb point may be no higher than the point: its height there is the handles' displacements along
	// the skin's normal, by the weights the skin there takes of each. What is too high goes down by the handles about
	// it, the deeper the tissue under a handle the more.
	int32 Count = 0;
	float Deepest = 0.f;
	for (const FLimbContact& Contact : LimbContacts)
	{
		const float Distance = Contact.Target;
		float Height = 0.f, Yielding = 0.f;
		for (int32 At = Contact.FirstWeight; At < Contact.FirstWeight + Contact.NumWeights; ++At)
		{
			const TPair<int32, float>& Item = LimbWeights[At];
			Height += Item.Value * FVector3f::DotProduct(Contact.Normal, Displacements[Item.Key]);
			Yielding += Item.Value * Item.Value * Depth[Item.Key];
		}
		Deepest = FMath::Max(Deepest, -Distance);
		const float Error = Distance - Height;
		if (Error >= 0.f || Yielding < 1.e-6f)
		{
			continue;
		}
		const float Scale = Error / Yielding;
		for (int32 At = Contact.FirstWeight; At < Contact.FirstWeight + Contact.NumWeights; ++At)
		{
			const TPair<int32, float>& Item = LimbWeights[At];
			// (no handle goes further than the point is under the skin: at a region's rim the skin takes little of any
			// handle, and it stays where it is there rather than the handles going any length to lower it)
			float Push = FMath::Max(Scale * Item.Value * Depth[Item.Key], Error);
			if (!Settings.bContactsHold)
			{
				Displacements[Item.Key] += Contact.Normal * Push;
				continue;
			}
			// A handle goes down its own skin's normal (the normal found at a point deep in the body, a hand on its way through before the limb fix has it out,
			// is no skin's, and the pushes of several such points added up across the skin); over all its pushes no lower under its own skin than the point is
			// under the skin (at a rim the skin under the point stays too high whatever its handles do, and each iteration of each sub-step pushed them again
			// by what was left: 4 cm in two frames under a 1.5 cm dent); and in a sub-step no further than a contact pushes (a hand that slides onto a handle at
			// its depth took it there at once, and the tissue went on with that speed)
			const FVector3f& Way = Normals[Item.Key];
			Push = FMath::Min(FMath::Max3(Push, Distance - FVector3f::DotProduct(Way, Displacements[Item.Key]), -MaxStep - LimbPushed[Item.Key]), 0.f);
			LimbPushed[Item.Key] += Push;
			Displacements[Item.Key] += Way * Push;
		}
		++Count;
	}
	Stats.LimbDepth = Deepest;
	return Count;
}

void FMwhSecFleshSim::Step(const FMwhSecFleshPose& Pose, const FMwhSecFleshSettings& Settings)
{
	if (!bHasRest || NumHandles == 0)
	{
		return;
	}
	const double StartSeconds = FPlatformTime::Seconds();
	bDebug = Settings.bDebug;
	if (!FMath::IsNearlyEqual(Settings.Softness, GlobalSoftness))
	{
		GlobalSoftness = FMath::Max(Settings.Softness, 0.01f);
		UpdateBody();
	}
	// The frame's own time measures the skin's motion; the clock says how many sub-steps the frame is solved in: as many whole
	// ones as fit. The tissue's state lives in the skin's frame, so the sub-steps fill the (clamped) frame and nothing is left over.
	constexpr float StepTime = 1.f / StepRate;
	const float FrameTime = FMath::Max(Pose.DeltaTime, 1.e-4f);
	const float SolvedTime = FMath::Min(Pose.DeltaTime, MaxDeltaTime);
	const int32 NumSteps = int32(FMath::Clamp(FMath::FloorToFloat(SolvedTime / StepTime + 1.e-4f), 1.f, float(MaxSteps)));
	const float H = FMath::Max(SolvedTime, 1.e-4f) / float(NumSteps);

	// (the frame before's; both are written whole below)
	Swap(PreviousTargets, Targets);
	Swap(PreviousCapsules, Capsules);
	SkinHandles(Pose, Targets, Blend);
	PlaceCapsules(Pose, Capsules);
	GatherLimbContacts(Pose, Settings);
	Normals.SetNumUninitialized(NumHandles, EAllowShrinking::No);
	for (int32 Handle = 0; Handle < NumHandles; ++Handle)
	{
		Normals[Handle] = FVector3f(Blend[Handle].TransformVector(Rest.HandleNormals[Handle])).GetSafeNormal();
	}
	Stats = FMwhSecFleshStats();
	Stats.Handles = NumHandles;
	Stats.SubSteps = NumSteps;
	Stats.Iterations = Iterations;
	Time += SolvedTime;

	Displacements.SetNumUninitialized(NumHandles, EAllowShrinking::No);
	Velocities.SetNumUninitialized(NumHandles, EAllowShrinking::No);
	Acceleration.SetNumUninitialized(NumHandles, EAllowShrinking::No);
	const bool bStart = bReset || !bHasState || PreviousTargets.Num() != NumHandles || SkinVelocities.Num() != NumHandles;
	if (bStart)
	{
		BindDisplacements.Init(FVector3f::ZeroVector, NumHandles);
		BindVelocities.Init(FVector3f::ZeroVector, NumHandles);
		SkinVelocities.Init(FVector3f::ZeroVector, NumHandles);
		SkinWorldVelocities.Init(FVector3f::ZeroVector, NumHandles);
		ForcingStage.Init(FVector3f::ZeroVector, NumHandles);
		Forcing.Init(FVector3f::ZeroVector, NumHandles);
		PreviousWorldTargets.SetNumUninitialized(NumHandles);
		PreviousTargets = Targets;
		PreviousCapsules = Capsules;
		HistoryFrames = 0;
		bHeld = false;
		bHasState = true;
		bReset = false;
		bRebase = false;
	}
	// the tissue turns with its skin
	for (int32 Handle = 0; Handle < NumHandles; ++Handle)
	{
		Displacements[Handle] = FVector3f(Blend[Handle].TransformVector(BindDisplacements[Handle]));
		Velocities[Handle] = FVector3f(Blend[Handle].TransformVector(BindVelocities[Handle]));
	}

	// The skin's acceleration, from this frame and the two before it: the body's own motion in component space, and by
	// InertiaShare the motion the component adds to it in the world.
	const bool bTeleport = HistoryFrames > 0
		&& (Pose.ComponentToWorld.GetTranslation() - PreviousComponentToWorld.GetTranslation()).Size() > Settings.TeleportDistance;
	const float InvTime = 1.f / FrameTime;
	const float InvMeanTime = 1.f / (0.5f * (FrameTime + (PreviousDeltaTime > 0.f ? PreviousDeltaTime : FrameTime)));
	float MaxSpeed = 0.f, MaxAcceleration = 0.f;
	ThisSpeed.Init(0.f, NumHandles);
	ThisSpeedBefore.Init(0.f, NumHandles);
	const float RateScale = FMath::Max(Settings.TimeScale, 1.f);
	const float JumpAcceleration = JumpAccelerationLimit * RateScale * RateScale, JumpSpeed = JumpSpeedLimit * RateScale;
	for (int32 Handle = 0; Handle < NumHandles; ++Handle)
	{
		const FVector World = Pose.ComponentToWorld.TransformPosition(FVector(Targets[Handle]));
		FVector3f Raw = FVector3f::ZeroVector;
		if (HistoryFrames >= 1)
		{
			const FVector3f Local = (Targets[Handle] - PreviousTargets[Handle]) * InvTime;
			const FVector3f InWorld = FVector3f((World - PreviousWorldTargets[Handle]) * double(InvTime));
			if (Local.SizeSquared() > MaxSpeed * MaxSpeed)
			{
				MaxSpeed = Local.Size();
				Stats.MotionHandle = Handle;
			}
			if (HistoryFrames >= 2)
			{
				const FVector3f LocalRaw = (Local - SkinVelocities[Handle]) * InvMeanTime;
				const FVector3f WorldRaw = FVector3f(Pose.ComponentToWorld.InverseTransformVectorNoScale(FVector((InWorld - SkinWorldVelocities[Handle]) * InvMeanTime)));
				Raw = Lerp3(LocalRaw, WorldRaw, InertiaShare);
				MaxAcceleration = FMath::Max(MaxAcceleration, Raw.Size());
			}
			ThisSpeedBefore[Handle] = SkinVelocities[Handle].Size();
			ThisSpeed[Handle] = Local.Size();
			SkinVelocities[Handle] = Local;
			SkinWorldVelocities[Handle] = InWorld;
		}
		PreviousWorldTargets[Handle] = World;
		Acceleration[Handle] = Raw;
	}
	Stats.MotionSpeed = MaxSpeed;
	Stats.MotionAcceleration = MaxAcceleration;
	// A pose that no motion led to (a clip restarted, a pose applied), a rest shape that changed or a teleport: nothing is
	// read from it as acceleration, and the frames after it start a new history. After a jump the tissue is where it was
	// against its skin, at rest against it.
	// A speed above JumpSpeed is such a pose at once. An acceleration above JumpAcceleration is one only if the next frame undoes it (the velocity goes
	// back: a pose that was set), which this frame says about the frame before; a hard stop or start of the body's own (a landing, a clip played
	// fast: the same change of velocity, nothing undoes it) is held back that one frame and then felt by the tissue.
	bool bJump = !bRebase && (MaxSpeed > JumpSpeed || (Settings.bPoseSet && MaxAcceleration > JumpAccelerationLimit));
	// (within the frames the host names a pose as set, the limits a frame is held back by are the small cut's)
	const bool bSmallCuts = Settings.bPoseSet && Settings.bSmallPoseCuts;
	const float HoldLimit = bSmallCuts ? FMath::Min(JumpAcceleration, PoseSetAcceleration) : JumpAcceleration;
	const bool bBigNow = !bRebase && !bTeleport && MaxAcceleration > HoldLimit;
	if (bHeld && HeldAcceleration.Num() == NumHandles && HeldSpeed.Num() == NumHandles && !bJump && !bRebase && !bTeleport)
	{
		const float Low = 0.5f * HeldLimit;
		for (int32 Handle = 0; Handle < NumHandles && !bJump; ++Handle)
		{
			const float Before = HeldAcceleration[Handle].Size(), Now = Acceleration[Handle].Size();
			// (undone: the velocity goes back, and the held frame's speed was a spike over the frames beside it)
			const float Beside = FMath::Max3(HeldSpeedBefore[Handle], ThisSpeed[Handle], HeldSpike);
			bJump = Before > HeldLimit && Now > Low && FVector3f::DotProduct(HeldAcceleration[Handle], Acceleration[Handle]) < -0.5f * Before * Now
				&& HeldSpeed[Handle] > JumpSpikeRatio * Beside;
		}
	}
	if (!bJump && !bRebase && !bTeleport && (bHeld || bBigNow))
	{
		// what the tissue feels this frame: the frame held back before, and this frame's own unless it is held back in turn
		ThisAcceleration = Acceleration;
		for (int32 Handle = 0; Handle < NumHandles; ++Handle)
		{
			Acceleration[Handle] = (bHeld && HeldAcceleration.Num() == NumHandles ? HeldAcceleration[Handle] : FVector3f::ZeroVector) + (bBigNow ? FVector3f::ZeroVector : ThisAcceleration[Handle]);
		}
		HeldAcceleration = ThisAcceleration;
		HeldSpeed = ThisSpeed;
		HeldSpeedBefore = ThisSpeedBefore;
		bHeld = bBigNow;
		HeldLimit = HoldLimit;
		HeldSpike = bSmallCuts ? PoseSetSpikeSpeed : JumpSpikeSpeed;
	}
	else
	{
		bHeld = false;
	}
	if (bJump || bRebase || bTeleport)
	{
		for (int32 Handle = 0; Handle < NumHandles; ++Handle)
		{
			Acceleration[Handle] = FVector3f::ZeroVector;
			if (bJump)
			{
				Velocities[Handle] = FVector3f::ZeroVector;
				ForcingStage[Handle] = FVector3f::ZeroVector;
				Forcing[Handle] = FVector3f::ZeroVector;
			}
		}
		PreviousTargets = Targets;
		PreviousCapsules = Capsules;
		HistoryFrames = 0;
		TotalPoseJumps += bJump ? 1 : 0;
		bRebase = false;
	}
	HistoryFrames = FMath::Min(HistoryFrames + 1, 2);
	Stats.PoseJumps = TotalPoseJumps;
	PreviousComponentToWorld = Pose.ComponentToWorld;
	PreviousDeltaTime = FrameTime;

	if (Settings.Mode != 0)
	{
		// 1: the skin alone. 2: an analytic wave along the normals (1 cm, 1 Hz), to test the feed without the solver
		for (int32 Handle = 0; Handle < NumHandles; ++Handle)
		{
			const float Wave = Settings.Mode == 2 ? FMath::Sin(2.f * UE_PI * Time + 0.35f * float(Handle)) : 0.f;
			Displacements[Handle] = Normals[Handle] * Wave;
			Velocities[Handle] = FVector3f::ZeroVector;
		}
		WriteOutput();
		Stats.SolveMs = float((FPlatformTime::Seconds() - StartSeconds) * 1000.0);
		return;
	}

	// What moves the tissue against its skin: minus the skin's acceleration, through two one-pole low-pass filters (a
	// motion sampled once a frame, and a 30 Hz clip played at 60, has its acceleration in spikes: unfiltered, thin tissue
	// rings at them), and gravity as its change against the rest pose (the body's shape is the shape it has standing).
	const float FilterBlend = 1.f - FMath::Exp(-FrameTime * 2.f * UE_PI * ForcingCutoff);
	const FVector3f GravityNow(Pose.ComponentToWorld.InverseTransformVectorNoScale(FVector(Pose.Gravity)));
	const float GravitySize = GravityNow.Size();
	const FVector3f GravityRest(0.f, 0.f, -GravitySize);
	for (int32 Handle = 0; Handle < NumHandles; ++Handle)
	{
		ForcingStage[Handle] += (Acceleration[Handle] - ForcingStage[Handle]) * FilterBlend;
		Forcing[Handle] += (ForcingStage[Handle] - Forcing[Handle]) * FilterBlend;
		// (the skin's rotation of the rest gravity: the blend's linear part, kept at gravity's size)
		const FVector3f Turned = FVector3f(Blend[Handle].TransformVector(GravityRest)).GetSafeNormal() * GravitySize;
		Acceleration[Handle] = GravityNow - Turned - Forcing[Handle];
	}

	const float InvH = 1.f / H, InvH2 = InvH * InvH;
	const bool bCollide = NumColliders > 0;
	const bool bHold = bCollide && Settings.bContactsHold;
	if (bHold)
	{
		PushWay.SetNumUninitialized(NumHandles, EAllowShrinking::No);
		PushSpeed.SetNumUninitialized(NumHandles, EAllowShrinking::No);
	}
	const float MaxPush = ContactSpeed * H / float(Iterations);
	StepTargets.SetNumUninitialized(NumHandles, EAllowShrinking::No);
	StepStart.SetNumUninitialized(NumHandles, EAllowShrinking::No);
	DisplacementStart.SetNumUninitialized(NumHandles, EAllowShrinking::No);
	Positions.SetNumUninitialized(NumHandles, EAllowShrinking::No);
	TetherLambda.SetNumUninitialized(NumHandles, EAllowShrinking::No);
	KneeLambda.SetNumUninitialized(NumHandles, EAllowShrinking::No);
	EdgeLambda.SetNumUninitialized(Edges.Num(), EAllowShrinking::No);
	int32 Contacts = 0, LimbCount = 0;
	float PreviousAlpha = 0.f;
	for (int32 Step = 0; Step < NumSteps; ++Step)
	{
		const float Alpha = float(Step + 1) / float(NumSteps);
		for (int32 Handle = 0; Handle < NumHandles; ++Handle)
		{
			// (where the skin is at this sub-step, and where the tissue was at its start: contacts are met in the body's space)
			StepStart[Handle] = Lerp3(PreviousTargets[Handle], Targets[Handle], PreviousAlpha) + Displacements[Handle];
			StepTargets[Handle] = Lerp3(PreviousTargets[Handle], Targets[Handle], Alpha);
			DisplacementStart[Handle] = Displacements[Handle];
			Velocities[Handle] += Acceleration[Handle] * H;
			Displacements[Handle] += Velocities[Handle] * H;
			TetherLambda[Handle] = FVector3f::ZeroVector;
			KneeLambda[Handle] = 0.f;
		}
		FMemory::Memzero(EdgeLambda.GetData(), EdgeLambda.Num() * sizeof(FVector3f));
		for (FRegion& Region : Regions)
		{
			Region.VolumeLambda = 0.f;
		}
		Contacts = 0;
		if (!LimbContacts.IsEmpty())
		{
			StartLimbStep(Settings, Alpha, PreviousAlpha);
		}
		if (bHold)
		{
			FMemory::Memzero(PushWay.GetData(), NumHandles * sizeof(FVector3f));
		}
		for (int32 Iteration = 0; Iteration < Iterations; ++Iteration)
		{
			// the tether to the skin (one constraint per axis)
			for (int32 Handle = 0; Handle < NumHandles; ++Handle)
			{
				const float Compliance = InvH2 / Stiffness[Handle];
				const FVector3f Delta = (-Displacements[Handle] - TetherLambda[Handle] * Compliance) / (InvMass[Handle] + Compliance);
				TetherLambda[Handle] += Delta;
				Displacements[Handle] += Delta * InvMass[Handle];
			}
			// neighbours in shear: a column's displacement from its skin is its neighbour's (one constraint per axis). This is
			// what makes a region move as one mass, along its skin and across it, and not handle by handle.
			for (int32 Edge = 0; Edge < Edges.Num(); ++Edge)
			{
				const int32 A = Edges[Edge].X, B = Edges[Edge].Y;
				const FVector3f C = Displacements[A] - Displacements[B];
				const float Compliance = InvH2 / EdgeStiffness[Edge];
				const FVector3f Delta = (-C - EdgeLambda[Edge] * Compliance) / (InvMass[A] + InvMass[B] + Compliance);
				EdgeLambda[Edge] += Delta;
				Displacements[A] += Delta * InvMass[A];
				Displacements[B] -= Delta * InvMass[B];
			}
			// the region's volume: what is pressed in comes out around
			for (FRegion& Region : Regions)
			{
				if (Region.VolumeCompliance <= 0.f || Region.Num < 2)
				{
					continue;
				}
				float C = 0.f, Gradient2 = 0.f;
				for (int32 Handle = Region.First; Handle < Region.First + Region.Num; ++Handle)
				{
					C += Area[Handle] * FVector3f::DotProduct(Normals[Handle], Displacements[Handle]);
					Gradient2 += InvMass[Handle] * Area[Handle] * Area[Handle];
				}
				const float Compliance = Region.VolumeCompliance * InvH2;
				const float Delta = (-C - Region.VolumeLambda * Compliance) / (Gradient2 + Compliance);
				Region.VolumeLambda += Delta;
				for (int32 Handle = Region.First; Handle < Region.First + Region.Num; ++Handle)
				{
					Displacements[Handle] += Normals[Handle] * (Delta * InvMass[Handle] * Area[Handle]);
				}
			}
			// skin and ligaments: past the knee the tether is KneeGain times as stiff (it only pulls back); never past the limit
			for (int32 Handle = 0; Handle < NumHandles; ++Handle)
			{
				const float Length2 = Displacements[Handle].SizeSquared();
				if (Length2 > Knee[Handle] * Knee[Handle] && Length2 > 1.e-12f)
				{
					const float Length = FMath::Sqrt(Length2);
					const float Compliance = InvH2 / (Stiffness[Handle] * KneeGain[Handle]);
					const float Delta = FMath::Min((-(Length - Knee[Handle]) - KneeLambda[Handle] * Compliance) / (InvMass[Handle] + Compliance), -KneeLambda[Handle]);
					KneeLambda[Handle] += Delta;
					Displacements[Handle] *= FMath::Min(Length + Delta * InvMass[Handle], Limit[Handle]) / Length;
				}
			}
			// the last word: no handle inside another body part
			if (bCollide)
			{
				for (int32 Handle = 0; Handle < NumHandles; ++Handle)
				{
					Positions[Handle] = StepTargets[Handle] + Displacements[Handle];
				}
				Contacts = SolveContacts(Alpha, PreviousAlpha, MaxPush, H, bHold, StepStart);
				for (int32 Handle = 0; Handle < NumHandles; ++Handle)
				{
					Displacements[Handle] = Positions[Handle] - StepTargets[Handle];
				}
			}
			// ... nor skin above an arm or a hand that lies on it
			if (!LimbContacts.IsEmpty())
			{
				LimbCount = SolveLimbContacts(Settings, ContactSpeed * H);
				// A dent has no walls: skin pressed in takes the skin beside it along, so a handle lies no more than a
				// slope's worth higher than its neighbour (what a fingertip presses is a bowl a few centimetres wide, not
				// a hole one handle wide, which the morph basis would draw as a crease)
				if (EdgeLength.Num() == Edges.Num())
				{
					for (int32 Sweep = 0; Sweep < 2; ++Sweep)
					{
						for (int32 Edge = 0; Edge < Edges.Num(); ++Edge)
						{
							const int32 A = Edges[Edge].X, B = Edges[Edge].Y;
							const float DepthA = -FVector3f::DotProduct(Normals[A], Displacements[A]), DepthB = -FVector3f::DotProduct(Normals[B], Displacements[B]);
							const float Most = DentSlope * EdgeLength[Edge];
							if (DepthA > DepthB + Most && DepthA > 0.1f)
							{
								Displacements[B] -= Normals[B] * (DepthA - DepthB - Most);
							}
							else if (DepthB > DepthA + Most && DepthB > 0.1f)
							{
								Displacements[A] -= Normals[A] * (DepthB - DepthA - Most);
							}
						}
					}
				}
			}
		}
		// velocities from positions; the swing dies at the region's damping ratio
		for (int32 Handle = 0; Handle < NumHandles; ++Handle)
		{
			Velocities[Handle] = (Displacements[Handle] - DisplacementStart[Handle]) * (InvH * FMath::Exp(-Damping[Handle] * H));
		}
		if (bHold)
		{
			// A handle a collider pushed leaves it no faster than the collider's own surface moves: the push takes the handle out of the collider at the
			// contact's speed, and is not a speed the tissue goes on with (each sub-step's push added to the last one's)
			for (int32 Handle = 0; Handle < NumHandles; ++Handle)
			{
				const float Along = FVector3f::DotProduct(PushWay[Handle], Velocities[Handle]);
				if (!PushWay[Handle].IsZero() && Along > FMath::Max(PushSpeed[Handle], 0.f))
				{
					Velocities[Handle] -= PushWay[Handle] * (Along - FMath::Max(PushSpeed[Handle], 0.f));
				}
			}
		}
		if (Settings.bContactsHold && !LimbContacts.IsEmpty())
		{
			EndLimbStep(H);
		}
		PreviousAlpha = Alpha;
	}
	Stats.Contacts = Contacts + LimbCount;
	Stats.LimbContacts = LimbCount;
	// a value that is not a number never leaves the solver: the body falls back to its skin
	bool bFinite = true;
	for (int32 Handle = 0; Handle < NumHandles && bFinite; ++Handle)
	{
		bFinite = !Displacements[Handle].ContainsNaN() && !Velocities[Handle].ContainsNaN();
	}
	if (!bFinite)
	{
		Displacements.Init(FVector3f::ZeroVector, NumHandles);
		Velocities.Init(FVector3f::ZeroVector, NumHandles);
		ForcingStage.Init(FVector3f::ZeroVector, NumHandles);
		Forcing.Init(FVector3f::ZeroVector, NumHandles);
	}
	WriteOutput();
	Stats.SolveMs = float((FPlatformTime::Seconds() - StartSeconds) * 1000.0);
}

void FMwhSecFleshSim::WriteOutput()
{
	BindDisplacements.SetNumUninitialized(NumHandles, EAllowShrinking::No);
	BindVelocities.SetNumUninitialized(NumHandles, EAllowShrinking::No);
	float Max = 0.f, Sum = 0.f, MaxSpeed = 0.f;
	for (int32 Handle = 0; Handle < NumHandles; ++Handle)
	{
		// to bind space: the inverse of what skinning does to a delta at this vertex
		const FMatrix44f ToBind = Blend[Handle].Inverse();
		BindDisplacements[Handle] = FVector3f(ToBind.TransformVector(Displacements[Handle]));
		BindVelocities[Handle] = FVector3f(ToBind.TransformVector(Velocities[Handle]));
		const float Size = Displacements[Handle].Size();
		Max = FMath::Max(Max, Size);
		Sum += Size;
		MaxSpeed = FMath::Max(MaxSpeed, Velocities[Handle].Size());
	}
	Stats.MaxDisplacement = Max;
	Stats.MeanDisplacement = NumHandles > 0 ? Sum / float(NumHandles) : 0.f;
	Stats.MaxSpeed = MaxSpeed;
}

int32 FMwhSecFleshSim::FindRegion(FName Name) const
{
	return Regions.IndexOfByPredicate([Name](const FRegion& Region) { return Region.Name == Name; });
}

FVector3f FMwhSecFleshSim::GetApexDisplacement(int32 Region) const
{
	return Regions.IsValidIndex(Region) && Displacements.IsValidIndex(Regions[Region].Deepest) ? Displacements[Regions[Region].Deepest] : FVector3f::ZeroVector;
}

FVector3f FMwhSecFleshSim::GetApexVelocity(int32 Region) const
{
	return Regions.IsValidIndex(Region) && Velocities.IsValidIndex(Regions[Region].Deepest) ? Velocities[Regions[Region].Deepest] : FVector3f::ZeroVector;
}

TArray<FMwhSecRegionState> FMwhSecFleshSim::GetRegionStates() const
{
	TArray<FMwhSecRegionState> Out;
	Out.Reserve(Regions.Num());
	for (int32 Index = 0; Index < Regions.Num(); ++Index)
	{
		const FRegion& Region = Regions[Index];
		FMwhSecRegionState& State = Out.AddDefaulted_GetRef();
		State.Name = Region.Name;
		State.Size = Region.Size;
		State.Bulge = Region.Bulge;
		State.ApexDisplacement = GetApexDisplacement(Index);
		for (int32 Handle = Region.First; Handle < Region.First + Region.Num && Handle < Depth.Num(); ++Handle)
		{
			State.MaxDepth = FMath::Max(State.MaxDepth, Depth[Handle]);
			State.Mass += Mass[Handle];
		}
		// (read when asked for, not in every step: the displacements are the last step's until the next one)
		for (int32 Handle = Region.First; Handle < Region.First + Region.Num && Handle < Displacements.Num(); ++Handle)
		{
			const float Size = Displacements[Handle].Size();
			State.MaxDisplacement = FMath::Max(State.MaxDisplacement, Size);
			State.LimitShare = FMath::Max(State.LimitShare, Limit.IsValidIndex(Handle) && Limit[Handle] > 0.f ? Size / Limit[Handle] : 0.f);
			State.MaxSpeed = FMath::Max(State.MaxSpeed, Velocities.IsValidIndex(Handle) ? Velocities[Handle].Size() : 0.f);
		}
		State.Frequency = Region.Frequency / (2.f * UE_PI);
	}
	return Out;
}
