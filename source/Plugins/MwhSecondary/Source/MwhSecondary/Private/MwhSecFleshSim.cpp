#include "MwhSecFleshSim.h"

#include "MwhSecFleshAsset.h"
#include "MwhSecMath.h"

namespace
{
	/** Tissue density, g/cm3 */
	constexpr float Density = 1.f;
	/** Pascals to g/(cm s2) */
	constexpr float PascalToCgs = 10.f;
	/** A handle hangs (FMwhSecFleshRegion::Sway) from this share of its region's deepest column's depth, wholly from the second on */
	constexpr float HangsFromDepth = 0.1f;
	constexpr float HangsToDepth = 0.4f;
	/** The exponent of the soft maximum that takes a region's largest protrusion from its handles */
	constexpr float BulgePower = 8.f;

	// ---- The solver's settled numbers (found in the MwhSecondary lab and in Docs/SM_INTEGRATION.md, Docs/CYCLE2.md)

	/**
	 * The clock: sub-steps of about 1/240 s, at least one, at most ten in a frame, and the longest frame the solver is told of (s). A frame runs the whole
	 * number of sub-steps nearest to its length over 1/240 s, each as long as the frame over their number. (Nearest, not as many as fit: a browser's frame
	 * of 16.67 ms is four sub-steps to the last digit, and as many as fit made it three in two frames of three and four in the rest, Docs/CYCLE7A.md)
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
	/** A region's coherence is the share of a handle's difference from its region's mean that is taken off in one of this many parts of a second (the frame
	 *  rate the asset's numbers were set at, when the share was taken once a frame) */
	constexpr float CoherenceRate = 60.f;
	/**
	 * The lift of slow motion (FMwhSecFleshRegion::Lift; Docs/CYCLE7A.md, Tissue). A slow clip (the Body ROM) pushes the tissue 12 times less than a walk and
	 * 36 times less than a run, and a tissue that answers each push in proportion shows nothing in the first whatever it does in the others. So the slow
	 * part of what the skin's motion does to the tissue (its filtered acceleration through one more pole at DefaultLiftCutoff, Hz) is felt Gain times, the
	 * gain set per region by how quiet that part is: (the region's wanted push / the level) to the power DefaultLiftPower, at most the region's Lift, and 1 from
	 * the wanted push on, which is under a walk's level for every body: a walk, a run and a jump are felt as they are. The level is the size of the push at
	 * the region's deepest handle in a wider band (one pole at DefaultLiftLevelCutoff, Hz: a walk's strides are in it whole, so a walk reads well over a slow
	 * clip's liveliest second), held at its peaks: it rises within DefaultLiftAttack and falls within DefaultLiftRelease (s). Under DefaultLiftFloor (cm/s2:
	 * over the Idle's level) nothing is lifted, from twice it on the whole gain; the floor is read from the same push held for LiftGateRelease only (s), so
	 * that what is lifted is motion that is there now. The wanted push is the one at which the region's sway is its LiftRoom of the farthest it goes, and at
	 * most DefaultLiftCeiling (cm/s2). This is a choice for the eye, not physics: quiet motion shown larger than a tissue of these numbers moves
	 */
	constexpr float DefaultLiftCutoff = 1.f;
	constexpr float DefaultLiftLevelCutoff = 3.f;
	constexpr float DefaultLiftPower = 1.f;
	constexpr float DefaultLiftAttack = 0.05f;
	constexpr float DefaultLiftRelease = 1.f;
	constexpr float LiftGateRelease = 0.3f;
	constexpr float DefaultLiftFloor = 30.f;
	constexpr float DefaultLiftCeiling = 360.f;
}

using MwhSec::Lerp3;
using MwhSec::SegmentParameter;

FMwhSecFleshSim::FMwhSecFleshSim()
	: LiftCutoff(DefaultLiftCutoff), LiftLevelCutoff(DefaultLiftLevelCutoff), LiftPower(DefaultLiftPower), LiftAttack(DefaultLiftAttack), LiftRelease(DefaultLiftRelease),
	LiftFloor(DefaultLiftFloor), LiftCeiling(DefaultLiftCeiling)
{
}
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
		Region.DepthExponent = Source.DepthExponent;
		Region.ReferenceDepth = Source.ReferenceDepth;
		Region.FlatBulge = Source.FlatBulge;
		Region.FullBulge = Source.FullBulge;
		Region.FlatStiffening = Source.FlatStiffening;

		Region.UpLimit = Source.UpLimit;
		Region.LimitFloor = Source.LimitFloor;
		Region.Coherence = Source.Coherence;
		Region.GravityGain = Source.GravityGain;
		Region.Sway = Source.Sway;
		Region.SwayBulge = Source.SwayBulge;
		Region.SwayDamping = Source.SwayDamping;
		Region.SwayRoom = Source.SwayRoom;
		Region.Lift = Source.Lift;
		Region.LiftRoom = Source.LiftRoom;
		Region.Neck = Source.Neck;
		Region.PoseVolume = Source.PoseVolume;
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
	// (per handle the pairs it is in, for the regions' own frequencies: LowestMode)
	NeighbourOffsets.Init(0, NumHandles + 1);
	for (const FIntPoint& Edge : Edges)
	{
		if (Edge.X >= 0 && Edge.X < NumHandles && Edge.Y >= 0 && Edge.Y < NumHandles)
		{
			++NeighbourOffsets[Edge.X + 1];
			++NeighbourOffsets[Edge.Y + 1];
		}
	}
	for (int32 Handle = 0; Handle < NumHandles; ++Handle)
	{
		NeighbourOffsets[Handle + 1] += NeighbourOffsets[Handle];
	}
	NeighbourEdges.SetNumUninitialized(NeighbourOffsets[NumHandles]);
	{
		TArray<int32> Next(NeighbourOffsets.GetData(), NumHandles);
		for (int32 Edge = 0; Edge < Edges.Num(); ++Edge)
		{
			if (Edges[Edge].X >= 0 && Edges[Edge].X < NumHandles && Edges[Edge].Y >= 0 && Edges[Edge].Y < NumHandles)
			{
				NeighbourEdges[Next[Edges[Edge].X]++] = Edge;
				NeighbourEdges[Next[Edges[Edge].Y]++] = Edge;
			}
		}
	}
	SlowForcing.Reset();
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
	const FMwhSecRegionHold One{ Region, Scale, false };
	SetRegionSoftnesses(MakeArrayView(&One, 1));
}

void FMwhSecFleshSim::SetRegionSoftnesses(TConstArrayView<FMwhSecRegionHold> Holds)
{
	bool bChanged = false;
	for (const FMwhSecRegionHold& Hold : Holds)
	{
		const float Softness = FMath::Max(Hold.Softness, 0.f);
		for (FRegion& Item : Regions)
		{
			if (Item.Name != Hold.Region)
			{
				continue;
			}
			// (what lies on the region is read by the volume step alone: it changes nothing of the region's body)
			Item.bCovered = Hold.bCovered;
			if (Item.Softness != Softness)
			{
				Item.Softness = Softness;
				bChanged = true;
			}
		}
	}
	if (bChanged && bHasRest)
	{
		UpdateBody();
	}
}

bool FMwhSecFleshSim::TuneRegions(const FString& NameStart, const FString& Parameter, float Value)
{
	bool bFound = false;
	if (NameStart == TEXT("solver"))
	{
		// (the solver's own numbers, the same for every region)
		float* Number = Parameter == TEXT("lift_cutoff") ? &LiftCutoff : Parameter == TEXT("lift_level_cutoff") ? &LiftLevelCutoff : Parameter == TEXT("lift_release") ? &LiftRelease : Parameter == TEXT("lift_attack") ? &LiftAttack
			: Parameter == TEXT("lift_floor") ? &LiftFloor : Parameter == TEXT("lift_ceiling") ? &LiftCeiling : Parameter == TEXT("lift_power") ? &LiftPower : nullptr;
		if (!Number)
		{
			// (cycle 8, the lift of firm regions: UpdateFirmLift)
			Number = Parameter == TEXT("lift_firm_from") ? &LiftFirmFrom : Parameter == TEXT("lift_firm_most") ? &LiftFirmMost : Parameter == TEXT("lift_firm_gain") ? &LiftFirmGain
				: Parameter == TEXT("lift_fade_from") ? &LiftFadeFrom : Parameter == TEXT("lift_fade_to") ? &LiftFadeTo : Parameter == TEXT("lift_firm_wait") ? &LiftFirmWait
				// (... and the limits of the volume step: DrawVolume)
				: Parameter == TEXT("neck_out_cloth") ? &NeckOutCloth : Parameter == TEXT("neck_out_held") ? &NeckOutHeld : nullptr;
		}
		if (Number)
		{
			*Number = Value;
			if (bHasRest)
			{
				UpdateBody();
			}
		}
		return Number != nullptr;
	}
	for (FRegion& Region : Regions)
	{
		if (!Region.Name.ToString().StartsWith(NameStart))
		{
			continue;
		}
		float* Number = Parameter == TEXT("shear_modulus") ? &Region.ShearModulus : Parameter == TEXT("damping") ? &Region.DampingRatio
			: Parameter == TEXT("strain_limit") ? &Region.StrainLimit : Parameter == TEXT("skin_limit") ? &Region.SkinLimit
			: Parameter == TEXT("knee") ? &Region.KneeShare : Parameter == TEXT("knee_gain") ? &Region.KneeGain
			: Parameter == TEXT("volume") ? &Region.VolumeStiffness : Parameter == TEXT("base_depth") ? &Region.BaseDepth
			: Parameter == TEXT("lean_bulge") ? &Region.LeanBulge : Parameter == TEXT("depth_gain") ? &Region.DepthGain
			: Parameter == TEXT("depth_exponent") ? &Region.DepthExponent : Parameter == TEXT("reference_depth") ? &Region.ReferenceDepth
			: Parameter == TEXT("flat_bulge") ? &Region.FlatBulge : Parameter == TEXT("full_bulge") ? &Region.FullBulge
			: Parameter == TEXT("flat_stiffening") ? &Region.FlatStiffening : Parameter == TEXT("up_limit") ? &Region.UpLimit : Parameter == TEXT("gravity_gain") ? &Region.GravityGain : Parameter == TEXT("limit_floor") ? &Region.LimitFloor : Parameter == TEXT("coherence") ? &Region.Coherence
			: Parameter == TEXT("sway") ? &Region.Sway : Parameter == TEXT("sway_bulge") ? &Region.SwayBulge : Parameter == TEXT("sway_damping") ? &Region.SwayDamping : Parameter == TEXT("sway_room") ? &Region.SwayRoom
			: Parameter == TEXT("lift") ? &Region.Lift : Parameter == TEXT("lift_room") ? &Region.LiftRoom : nullptr;
		if (!Number)
		{
			// (cycle 8, the volume step: FMwhSecFleshRegion::Neck)
			Number = Parameter == TEXT("neck") ? &Region.Neck : Parameter == TEXT("neck_from") ? &Region.NeckFrom : Parameter == TEXT("neck_to") ? &Region.NeckTo
				// (... and the fold of the trunk: FMwhSecFleshRegion::PoseVolume)
				: Parameter == TEXT("pose_volume") ? &Region.PoseVolume : nullptr;
		}
		if (Number)
		{
			*Number = Value;
			bFound = true;
		}
	}
	if (bFound && bHasRest)
	{
		UpdateBody();
	}
	return bFound;
}

namespace
{
	/**
	 * How many times as stiff as a sheared layer of its depth a column is (FMwhSecFleshRegion::DepthExponent): 1 at the reference depth, and with the
	 * exponent under 1 more for deeper tissue and less for thinner, so that the column's own frequency falls as its depth to the minus the exponent
	 */
	float DepthStiffening(float Depth, float Exponent, float ReferenceDepth)
	{
		return Exponent == 1.f || ReferenceDepth <= 0.f ? 1.f : FMath::Pow(FMath::Max(Depth, 0.05f) / ReferenceDepth, 2.f - 2.f * FMath::Clamp(Exponent, 0.f, 2.f));
	}
}

float FMwhSecFleshSim::LowestMode(int32 First, int32 Num, TConstArrayView<float> Tether, TConstArrayView<float> Hold, TArrayView<float> Shape) const
{
	// Inverse iteration of (K + L) u = w2 M u, K the handles' tethers and L their neighbours' hold: each round solves (K + L) x = M u by Gauss-Seidel
	// sweeps (the matrix is diagonally dominant) and takes x as the next shape; the frequency is the shape's Rayleigh quotient
	constexpr int32 Rounds = 12, Sweeps = 16;
	if (Num <= 0 || Shape.Num() < Num || NeighbourOffsets.Num() != NumHandles + 1)
	{
		return 0.f;
	}
	TArray<double, TInlineAllocator<64>> Right, X;
	Right.SetNumUninitialized(Num);
	X.SetNumUninitialized(Num);
	const auto Normalise = [&X, Num]()
	{
		double Top = 0.0;
		for (int32 Local = 0; Local < Num; ++Local)
		{
			Top = FMath::Max(Top, FMath::Abs(X[Local]));
		}
		for (int32 Local = 0; Local < Num; ++Local)
		{
			X[Local] = Top > 0.0 ? X[Local] / Top : 1.0;
		}
	};
	const auto Quotient = [this, &X, &Tether, &Hold, First, Num]()
	{
		double Strain = 0.0, Kinetic = 0.0;
		for (int32 Local = 0; Local < Num; ++Local)
		{
			Strain += double(Tether[First + Local]) * X[Local] * X[Local];
			Kinetic += double(Mass[First + Local]) * X[Local] * X[Local];
		}
		for (int32 Edge = 0; Edge < Edges.Num(); ++Edge)
		{
			const int32 A = Edges[Edge].X - First, B = Edges[Edge].Y - First;
			if (A >= 0 && A < Num && B >= 0 && B < Num)
			{
				Strain += double(Hold[Edge]) * FMath::Square(X[A] - X[B]);
			}
		}
		return Kinetic > 0.0 ? Strain / Kinetic : 0.0;
	};
	for (int32 Local = 0; Local < Num; ++Local)
	{
		X[Local] = Shape[Local];
	}
	Normalise();
	double Square = Quotient();
	for (int32 Round = 0; Round < Rounds && Square > 0.0; ++Round)
	{
		for (int32 Local = 0; Local < Num; ++Local)
		{
			Right[Local] = double(Mass[First + Local]) * X[Local];
			// (a start near the answer)
			X[Local] /= Square;
		}
		for (int32 Sweep = 0; Sweep < Sweeps; ++Sweep)
		{
			for (int32 Local = 0; Local < Num; ++Local)
			{
				const int32 Handle = First + Local;
				double Sum = Right[Local], Diagonal = Tether[Handle];
				for (int32 At = NeighbourOffsets[Handle]; At < NeighbourOffsets[Handle + 1]; ++At)
				{
					const int32 Edge = NeighbourEdges[At];
					const int32 Other = (Edges[Edge].X == Handle ? Edges[Edge].Y : Edges[Edge].X) - First;
					if (Other >= 0 && Other < Num)
					{
						Sum += double(Hold[Edge]) * X[Other];
						Diagonal += Hold[Edge];
					}
				}
				X[Local] = Diagonal > 0.0 ? Sum / Diagonal : 0.0;
			}
		}
		Normalise();
		const double Next = Quotient();
		const bool bSettled = FMath::Abs(Next - Square) <= 1.e-4 * Next;
		Square = Next;
		if (bSettled)
		{
			break;
		}
	}
	for (int32 Local = 0; Local < Num; ++Local)
	{
		Shape[Local] = float(X[Local]);
	}
	return FMath::IsFinite(Square) && Square > 0.0 ? float(FMath::Sqrt(Square)) : 0.f;
}

void FMwhSecFleshSim::UpdateBody()
{
	Depth.SetNumZeroed(NumHandles);
	Area.SetNumZeroed(NumHandles);
	Mass.SetNumZeroed(NumHandles);
	InvMass.SetNumZeroed(NumHandles);
	Stiffness.SetNumZeroed(NumHandles);
	Omega.SetNumZeroed(NumHandles);
	AcrossStiffness.SetNumZeroed(NumHandles);
	// (zero for every handle, not only the new ones: the solver lives across bodies, and a region that no longer hangs kept the last body's room)
	AcrossSlack.Init(0.f, NumHandles);
	bAnySway = false;
	Knee.SetNumZeroed(NumHandles);
	KneeGain.SetNumZeroed(NumHandles);
	Limit.SetNumZeroed(NumHandles);
	Flank.Init(0.f, NumHandles);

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
		// (a region that hardly stands out over its rim is a layer on what is under it, not a mass that hangs in its skin: stiffer by FlatStiffening at
		// FlatBulge and under, not at all from FullBulge on)
		Region.Stiffening = 1.f;
		// (how much of it hangs, for its sway: evenly from the bulge of a region that only just hangs, the flat rule's FullBulge or a lean body's, to SwayBulge)
		float HangsFrom = Region.LeanBulge;
		if (Region.FlatStiffening != 1.f && Region.FlatStiffening > 0.f && Region.FullBulge > Region.FlatBulge)
		{
			const float Hangs = FMath::SmoothStep(Region.FlatBulge, Region.FullBulge, Region.Bulge);
			Region.Stiffening = FMath::Pow(Region.FlatStiffening, 1.f - Hangs);
			HangsFrom = Region.FullBulge;
		}
		Region.Hangs = Region.SwayBulge > HangsFrom ? FMath::Clamp((Region.Bulge - HangsFrom) / (Region.SwayBulge - HangsFrom), 0.f, 1.f) : (Region.Bulge > HangsFrom ? 1.f : 0.f);
		const float Modulus = Region.ShearModulus * PascalToCgs * Region.Stiffening;
		float SumStiffness = 0.f, SumArea = 0.f;
		Region.Deepest = Region.First;
		Region.Volume = 0.f;
		for (int32 Local = 0; Local < Region.Num; ++Local)
		{
			const int32 Handle = Region.First + Local;
			const float Profile = Largest > 1.e-4f ? FMath::Clamp(Protrusion[Local] / Largest, 0.f, 1.f) : 0.f;
			Depth[Handle] = FMath::Max((Region.BaseDepth + Fat * Profile) * Region.Softness * GlobalSoftness, 0.05f);
			Area[Handle] = FMath::Max(ReferenceArea[Handle] * AreaScale, 0.01f);
			// (the region's own volume as the mesh has it: what stands out over the film, per handle its patch of skin times its height over the film)
			Region.Volume += Area[Handle] * Protrusion[Local];
			Mass[Handle] = Density * Area[Handle] * Depth[Handle];
			InvMass[Handle] = 1.f / Mass[Handle];
			Stiffness[Handle] = Modulus * Area[Handle] / Depth[Handle] * DepthStiffening(Depth[Handle], Region.DepthExponent, Region.ReferenceDepth);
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
		// (a breast moves as one mass: every handle may go LimitFloor of the farthest; its thin rim held to millimetres while the apex went centimetres drew a tube)
		if (Region.LimitFloor > 0.f)
		{
			float Farthest = 0.f;
			for (int32 Handle = Region.First; Handle < Region.First + Region.Num; ++Handle)
			{
				Farthest = FMath::Max(Farthest, Limit[Handle]);
			}
			for (int32 Handle = Region.First; Handle < Region.First + Region.Num; ++Handle)
			{
				Limit[Handle] = FMath::Max(Limit[Handle], FMath::Min(Region.LimitFloor, 1.f) * Farthest);
				Knee[Handle] = FMath::Clamp(Region.KneeShare, 0.05f, 1.f) * Limit[Handle];
			}
		}
		UpdateFlank(Region, Protrusion);
		UpdatePoseVolume(Region);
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

		const float Between = 0.5f * (Depth[A] + Depth[B]);
		EdgeStiffness[Edge] = Region.ShearModulus * PascalToCgs * Region.Stiffening * Between * DepthStiffening(Between, Region.DepthExponent, Region.ReferenceDepth);
	}

	// Across gravity a mass that hangs sways as a pendulum does, softer than it stretches along gravity: by the square of the region's sway share
	// (a share of the frequency), as far as the handle hangs. Thin tissue round the rim is a layer on what is under it and keeps its own stiffness
	// (from HangsFromDepth to HangsToDepth of the deepest column's depth), and so does a region that hardly stands out (Region.Hangs: a man's chest, a lean belly)
	TArray<float, TInlineAllocator<256>> HandleHangs;
	HandleHangs.Init(0.f, NumHandles);
	for (const FRegion& Region : Regions)
	{
		float Deepest = 1.e-3f;
		for (int32 Handle = Region.First; Handle < Region.First + Region.Num && Handle < NumHandles; ++Handle)
		{
			Deepest = FMath::Max(Deepest, Depth[Handle]);
		}
		const float Share = FMath::Clamp(Region.Sway, 0.1f, 1.f);
		for (int32 Handle = Region.First; Handle < Region.First + Region.Num && Handle < NumHandles; ++Handle)
		{
			AcrossStiffness[Handle] = Stiffness[Handle];
			if (Share < 1.f && Region.Hangs > 0.f)
			{
				const float Hangs = Region.Hangs * FMath::SmoothStep(HangsFromDepth, HangsToDepth, Depth[Handle] / Deepest);
				HandleHangs[Handle] = Hangs;
				AcrossStiffness[Handle] = Stiffness[Handle] * FMath::Lerp(1.f, Share * Share, Hangs);
				// (and has that much more room across gravity, as far as it hangs)
				const float Room = FMath::Lerp(1.f, FMath::Max(Region.SwayRoom, 1.f), Hangs);
				AcrossSlack[Handle] = 1.f - 1.f / (Room * Room);
				bAnySway |= AcrossStiffness[Handle] < Stiffness[Handle];
			}
		}
	}
	// (the neighbours' hold across gravity: softer as both ends are)
	EdgeAcrossStiffness.SetNumUninitialized(Edges.Num());
	for (int32 Edge = 0; Edge < Edges.Num(); ++Edge)
	{
		const int32 A = Edges[Edge].X, B = Edges[Edge].Y;
		EdgeAcrossStiffness[Edge] = EdgeStiffness[Edge] * FMath::Sqrt((AcrossStiffness[A] / Stiffness[A]) * (AcrossStiffness[B] / Stiffness[B]));
	}

	// Each region's lowest own frequency, along gravity (its bounce) and across it (its sway): the lowest mode of its columns held to the skin and to each
	// other (LowestMode). The region's swing dies at its damping ratio of that frequency; a column that is stiffer than the region (thin tissue at the rim)
	// dies at its own. (Until cycle 7a this was Rayleigh's quotient with the depth profile as the shape, an upper bound: 3.55 Hz where the breast swung at
	// 2.7, so the asset's damping ratio of 0.2 was 0.3 in the motion, Docs/CYCLE7A.md)
	DampingFrequency.SetNumZeroed(NumHandles);
	DampingRatio.SetNumZeroed(NumHandles);
	AcrossDampingFrequency.SetNumZeroed(NumHandles);
	AcrossDampingRatio.SetNumZeroed(NumHandles);
	TArray<float, TInlineAllocator<64>> Shape;
	for (FRegion& Region : Regions)
	{
		const int32 Num = FMath::Min(Region.Num, NumHandles - Region.First);
		if (Num <= 0)
		{
			Region.Frequency = Region.SwayFrequency = 0.f;
			continue;
		}
		Shape.SetNumUninitialized(Num, EAllowShrinking::No);
		for (int32 Local = 0; Local < Num; ++Local)
		{
			Shape[Local] = Depth[Region.First + Local];
		}
		Region.Frequency = LowestMode(Region.First, Num, Stiffness, EdgeStiffness, Shape);
		// (the sway's shape starts from the bounce's)
		Region.SwayFrequency = Region.Hangs > 0.f && Region.Sway < 1.f ? LowestMode(Region.First, Num, AcrossStiffness, EdgeAcrossStiffness, Shape) : Region.Frequency;
		for (int32 Handle = Region.First; Handle < Region.First + Num; ++Handle)
		{
			DampingFrequency[Handle] = FMath::Max(Region.Frequency, Omega[Handle]);
			DampingRatio[Handle] = Region.DampingRatio;
			// (the sway dies at its own ratio of its own, lower frequency, as far as the handle hangs)
			AcrossDampingFrequency[Handle] = FMath::Max(Region.SwayFrequency, Omega[Handle] * FMath::Sqrt(AcrossStiffness[Handle] / Stiffness[Handle]));
			AcrossDampingRatio[Handle] = Region.SwayDamping > 0.f ? FMath::Lerp(Region.DampingRatio, Region.SwayDamping, HandleHangs[Handle]) : Region.DampingRatio;
		}
		// The lift of slow motion (FMwhSecFleshRegion::Lift): the push at which the region's sway is LiftRoom of the farthest its deepest handle goes, and no
		// more than LiftCeiling: under it the slow part of the body's motion is lifted towards it
		Region.LiftWant = Region.Lift > 1.f && Region.LiftRoom > 0.f && Limit.IsValidIndex(Region.Deepest)
			? FMath::Min(Region.LiftRoom * Limit[Region.Deepest] * FMath::Square(Region.SwayFrequency), LiftCeiling) : 0.f;
		UpdateFirmLift(Region);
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

FVector3f FMwhSecFleshSim::FeelMotion(const FMwhSecFleshPose& Pose, float FrameTime, float H)
{
	// What moves the tissue against its skin: minus the skin's acceleration, through two one-pole low-pass filters (a
	// motion sampled once a frame, and a 30 Hz clip played at 60, has its acceleration in spikes: unfiltered, thin tissue
	// rings at them), and gravity as its change against the rest pose (the body's shape is the shape it has standing).
	const float FilterBlend = 1.f - FMath::Exp(-FrameTime * 2.f * UE_PI * ForcingCutoff);
	const FVector3f GravityNow(Pose.ComponentToWorld.InverseTransformVectorNoScale(FVector(Pose.Gravity)));
	const float GravitySize = GravityNow.Size();
	const FVector3f GravityRest(0.f, 0.f, -GravitySize);
	// (the lift of slow motion: the slow part of the skin's acceleration, and per region the gain its level gives: DefaultLiftCutoff)
	const float SlowBlend = 1.f - FMath::Exp(-FrameTime * 2.f * UE_PI * FMath::Max(LiftCutoff, 0.01f));
	const float LevelBlend = 1.f - FMath::Exp(-FrameTime * 2.f * UE_PI * FMath::Max(LiftLevelCutoff, 0.01f));
	for (int32 Handle = 0; Handle < NumHandles; ++Handle)
	{
		ForcingStage[Handle] += (Acceleration[Handle] - ForcingStage[Handle]) * FilterBlend;
		Forcing[Handle] += (ForcingStage[Handle] - Forcing[Handle]) * FilterBlend;
		SlowForcing[Handle] += (Forcing[Handle] - SlowForcing[Handle]) * SlowBlend;
	}
	for (FRegion& Region : Regions)
	{
		Region.LiftGain = 1.f;
		if (Region.LiftWant <= 0.f || !Forcing.IsValidIndex(Region.Deepest))
		{
			Region.LiftLevel = Region.LiftNow = Region.LiftSlowTime = 0.f;
			Region.LiftBand = FVector3f::ZeroVector;
			continue;
		}
		Region.LiftBand += (Forcing[Region.Deepest] - Region.LiftBand) * LevelBlend;
		const float Size = Region.LiftBand.Size();
		const float Attack = 1.f - FMath::Exp(-FrameTime / FMath::Max(LiftAttack, 1.e-3f));
		Region.LiftLevel = Size > Region.LiftLevel ? Region.LiftLevel + (Size - Region.LiftLevel) * Attack
			: FMath::Max(Size, Region.LiftLevel * FMath::Exp(-FrameTime / FMath::Max(LiftRelease, 1.e-3f)));
		// (what is lifted is motion that is there now: the level held for the gain falls slowly, and on its way down after a run it passed through the
		// levels that are lifted while the body stood; the level the floor is read from falls within LiftGateRelease)
		Region.LiftNow = Size > Region.LiftNow ? Region.LiftNow + (Size - Region.LiftNow) * Attack : FMath::Max(Size, Region.LiftNow * FMath::Exp(-FrameTime / LiftGateRelease));
		if (Region.LiftNow > LiftFloor && Region.LiftLevel < Region.LiftWant)
		{
			const float Gain = FMath::Min(FMath::Pow(Region.LiftWant / FMath::Max(Region.LiftLevel, 1.e-3f), FMath::Clamp(LiftPower, 0.f, 1.f)), Region.Lift);
			Region.LiftGain = 1.f + (Gain - 1.f) * FMath::SmoothStep(LiftFloor, 2.f * LiftFloor, Region.LiftNow);
		}
		// (cycle 8: a firm region is lifted towards a higher push while the motion is slow, and has been for a while: UpdateFirmLift)
		FeelSlowTime(Region, FrameTime);
		if (Region.LiftFirm > 1.f && Region.LiftNow > LiftFloor)
		{
			Region.LiftGain = 1.f + (FirmLiftGain(Region) - 1.f) * FMath::SmoothStep(LiftFloor, 2.f * LiftFloor, Region.LiftNow);
		}
	}
	for (int32 Handle = 0; Handle < NumHandles; ++Handle)
	{
		// (the skin's rotation of the rest gravity: the blend's linear part, kept at gravity's size)
		const FVector3f Turned = FVector3f(Blend[Handle].TransformVector(GravityRest)).GetSafeNormal() * GravitySize;
		// (a region gives more to a pull that stays than to a shake: FMwhSecFleshRegion::GravityGain)
		const bool bRegion = Regions.IsValidIndex(HandleRegion[Handle]);
		const float Gain = bRegion ? Regions[HandleRegion[Handle]].GravityGain : 1.f;
		FVector3f Change = GravityNow - Turned;
		if (bAnySway && AcrossStiffness.IsValidIndex(Handle) && AcrossStiffness[Handle] < Stiffness[Handle] && GravitySize > 0.f)
		{
			// (across gravity a handle that hangs is soft already, by its sway: the gain is the stretch's, along gravity)
			const FVector3f Down = GravityNow / GravitySize;
			Change += Down * (FVector3f::DotProduct(Change, Down) * (Gain - 1.f));
		}
		else
		{
			Change *= Gain;
		}
		// (minus the skin's acceleration, its slow part by the region's lift)
		Acceleration[Handle] = Change - Forcing[Handle] - SlowForcing[Handle] * (bRegion ? Regions[HandleRegion[Handle]].LiftGain - 1.f : 0.f);
	}
	// The swing dies at its damping ratio of its frequency. The sub-step itself takes w H / 2 of a ratio off a swing at w (the spring is solved implicitly, the
	// velocity read from the positions), so that much less is taken here: the ratio the asset names is the one the motion shows, at every length of sub-step
	Decay.SetNumUninitialized(NumHandles, EAllowShrinking::No);
	AcrossDecay.SetNumUninitialized(NumHandles, EAllowShrinking::No);
	for (int32 Handle = 0; Handle < NumHandles; ++Handle)
	{
		const float Along = DampingFrequency[Handle], Across = AcrossDampingFrequency[Handle];
		Decay[Handle] = FMath::Exp(-2.f * FMath::Max(DampingRatio[Handle] - 0.5f * Along * H, 0.f) * Along * H);
		AcrossDecay[Handle] = FMath::Exp(-2.f * FMath::Max(AcrossDampingRatio[Handle] - 0.5f * Across * H, 0.f) * Across * H);
	}
	return GravityNow;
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
	// The frame's own time measures the skin's motion; the clock says how many sub-steps the frame is solved in: the whole number
	// nearest to its length. The tissue's state lives in the skin's frame, so the sub-steps fill the (clamped) frame and nothing is left over.
	constexpr float StepTime = 1.f / StepRate;
	const float FrameTime = FMath::Max(Pose.DeltaTime, 1.e-4f);
	const float SolvedTime = FMath::Min(Pose.DeltaTime, MaxDeltaTime);
	const int32 NumSteps = int32(FMath::Clamp(FMath::RoundToFloat(SolvedTime / StepTime), 1.f, float(MaxSteps)));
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
		SlowForcing.Init(FVector3f::ZeroVector, NumHandles);
		for (FRegion& Region : Regions)
		{
			Region.LiftLevel = Region.LiftNow = Region.LiftSlowTime = 0.f;
			Region.LiftGain = 1.f;
			Region.LiftBand = FVector3f::ZeroVector;
		}
		PreviousWorldTargets.SetNumUninitialized(NumHandles);
		PreviousTargets = Targets;
		PreviousCapsules = Capsules;
		HistoryFrames = 0;
		bHeld = false;
		Touch.Reset();
		bHasState = true;
		bReset = false;
		bRebase = false;
	}
	// (cycle 8: what the pose took of the height of a region that folds with the trunk, the belly)
	FeelPoseVolume(Pose, FrameTime, bStart);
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
				SlowForcing[Handle] = FVector3f::ZeroVector;
			}
		}
		if (bJump)
		{
			// (the lift's level stays as it is held: the pose that was set is no motion, and what was felt before it is not undone)
			for (FRegion& Region : Regions)
			{
				Region.LiftBand = FVector3f::ZeroVector;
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
	if (Settings.bPoseSet || bJump || bTeleport)
	{
		// (another clip began, or the body was put somewhere: how slow the motion before it was says nothing about the motion now: FeelSlowTime)
		for (FRegion& Region : Regions)
		{
			Region.LiftSlowTime = 0.f;
		}
	}
	PreviousComponentToWorld = Pose.ComponentToWorld;
	PreviousDeltaTime = FrameTime;

	if (Settings.Mode != 0)
	{
		// 1: the skin alone. 2: an analytic wave along the normals (1 cm, 1 Hz), to test the feed without the solver
		for (int32 Handle = 0; Handle < NumHandles; ++Handle)
		{
			const float Wave = Settings.Mode == 2 ? FMath::Sin(2.f * UE_PI * Time + 0.35f * float(Handle)) : 0.f;
			Displacements[Handle] = Normals[Handle] * Wave;
			if (Settings.Mode >= 3 && Settings.Mode <= 5)
			{
				// (every handle 3 cm along one axis of the body's space: what of a displacement the mesh shows)
				Displacements[Handle] = FVector3f::ZeroVector;
				Displacements[Handle][Settings.Mode - 3] = 3.f;
			}
			Velocities[Handle] = FVector3f::ZeroVector;
		}
		WriteOutput();
		Stats.SolveMs = float((FPlatformTime::Seconds() - StartSeconds) * 1000.0);
		return;
	}

	// what moves the tissue against its skin in this frame, and what a sub-step leaves of its swing
	const FVector3f GravityNow = FeelMotion(Pose, FrameTime, H);

	const float InvH = 1.f / H, InvH2 = InvH * InvH;
	const FVector3f UpWay = -GravityNow.GetSafeNormal();
	// (across gravity a hanging region is softer than along it: FMwhSecFleshRegion::Sway; no gravity, no way across it)
	const bool bSway = bAnySway && !UpWay.IsNearlyZero() && AcrossStiffness.Num() == NumHandles && AcrossSlack.Num() == NumHandles && EdgeAcrossStiffness.Num() == Edges.Num();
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
				FVector3f Delta;
				if (bSway && AcrossStiffness[Handle] < Stiffness[Handle])
				{
					// (a mass that hangs: along gravity the skin's stretch, across gravity the pendulum's sway)
					const float Along = FVector3f::DotProduct(Displacements[Handle], UpWay), LambdaAlong = FVector3f::DotProduct(TetherLambda[Handle], UpWay);
					const float AcrossCompliance = InvH2 / AcrossStiffness[Handle];
					Delta = UpWay * ((-Along - LambdaAlong * Compliance) / (InvMass[Handle] + Compliance))
						+ (-(Displacements[Handle] - UpWay * Along) - (TetherLambda[Handle] - UpWay * LambdaAlong) * AcrossCompliance) / (InvMass[Handle] + AcrossCompliance);
				}
				else
				{
					Delta = (-Displacements[Handle] - TetherLambda[Handle] * Compliance) / (InvMass[Handle] + Compliance);
				}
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
				FVector3f Delta;
				if (bSway && EdgeAcrossStiffness[Edge] < EdgeStiffness[Edge])
				{
					// (the part that hangs sways as one mass: the neighbours' hold across gravity is softer with the tethers')
					const float Along = FVector3f::DotProduct(C, UpWay), LambdaAlong = FVector3f::DotProduct(EdgeLambda[Edge], UpWay);
					const float AcrossCompliance = InvH2 / EdgeAcrossStiffness[Edge];
					const float Inverse = InvMass[A] + InvMass[B];
					Delta = UpWay * ((-Along - LambdaAlong * Compliance) / (Inverse + Compliance))
						+ (-(C - UpWay * Along) - (EdgeLambda[Edge] - UpWay * LambdaAlong) * AcrossCompliance) / (Inverse + AcrossCompliance);
				}
				else
				{
					Delta = (-C - EdgeLambda[Edge] * Compliance) / (InvMass[A] + InvMass[B] + Compliance);
				}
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
				// (cycle 8: a region whose pose took of its height is held to standing out by that much, not to its skin: FeelPoseVolume)
				if (Region.PoseBulge != 0.f)
				{
					C -= Region.PoseBulge * Region.PoseArea;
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
				// (against gravity a region's handles go UpLimit of the way they go any other way: the knee and the limit are met as if the way up were that much
				// longer. A breast that rides up the chest by centimetres has nowhere to go on a mesh whose skin above it stays: it showed as a ledge)
				float Length2 = Displacements[Handle].SizeSquared();
				const float Share = Regions.IsValidIndex(HandleRegion[Handle]) ? Regions[HandleRegion[Handle]].UpLimit : 1.f;
				if (Share < 1.f && Share > 0.f)
				{
					const float Rise = FVector3f::DotProduct(Displacements[Handle], UpWay);
					if (Rise > 0.f)
					{
						Length2 += Rise * Rise * (1.f / (Share * Share) - 1.f);
					}
				}
				if (bSway && AcrossSlack[Handle] > 0.f)
				{
					// (a handle that hangs has more room across gravity: that part of the way counts less, FMwhSecFleshRegion::SwayRoom)
					const float Along = FVector3f::DotProduct(Displacements[Handle], UpWay);
					Length2 -= FMath::Max(Displacements[Handle].SizeSquared() - Along * Along, 0.f) * AcrossSlack[Handle];
				}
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
			if (bSway && AcrossStiffness[Handle] < Stiffness[Handle])
			{
				// (the sway dies at the same ratio of its own, lower frequency)
				const FVector3f Raw = (Displacements[Handle] - DisplacementStart[Handle]) * InvH;
				const float Along = FVector3f::DotProduct(Raw, UpWay);
				Velocities[Handle] = UpWay * (Along * Decay[Handle]) + (Raw - UpWay * Along) * AcrossDecay[Handle];
			}
			else
			{
				Velocities[Handle] = (Displacements[Handle] - DisplacementStart[Handle]) * (InvH * Decay[Handle]);
			}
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
		// A region's coherence (FMwhSecFleshRegion::Coherence): its handles are drawn towards their common displacement and speed (the mass-weighted mean), so that
		// it moves more as one mass. In the solve, at a rate: after 1/60 s, 1 - Coherence of a handle's difference from the mean is left, whatever the frame's or
		// the sub-step's length. (Until cycle 7a it was the whole share once a frame: the tissue was stiffer the faster the screen, Docs/CYCLE7A.md)
		for (const FRegion& Region : Regions)
		{
			if (Region.Coherence <= 0.f || Region.Num < 2 || Region.First + Region.Num > NumHandles)
			{
				continue;
			}
			FVector3f Mean = FVector3f::ZeroVector, MeanSpeed = FVector3f::ZeroVector;
			float Weight = 0.f;
			for (int32 Handle = Region.First; Handle < Region.First + Region.Num; ++Handle)
			{
				Mean += Displacements[Handle] * Mass[Handle];
				MeanSpeed += Velocities[Handle] * Mass[Handle];
				Weight += Mass[Handle];
			}
			if (Weight <= 0.f)
			{
				continue;
			}
			Mean /= Weight;
			MeanSpeed /= Weight;
			const float Share = 1.f - FMath::Pow(1.f - FMath::Min(Region.Coherence, 0.999f), H * CoherenceRate);
			for (int32 Handle = Region.First; Handle < Region.First + Region.Num; ++Handle)
			{
				Displacements[Handle] = FMath::Lerp(Displacements[Handle], Mean, Share);
				Velocities[Handle] = FMath::Lerp(Velocities[Handle], MeanSpeed, Share);
			}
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
	DrawVolume(SolvedTime, Settings);
	Stats.SolveMs = float((FPlatformTime::Seconds() - StartSeconds) * 1000.0);
}

namespace
{
	// ---- the volume step (cycle 8; FMwhSecFleshRegion::Neck, Docs/CYCLE8.md, Tissue)
	/** The flank goes at most this share of the farthest a handle of its region goes */
	constexpr float NeckReach = 0.6f;
	/** The step works whole while the flank can give at least NeckFull of the volume its handles could give with none of them held, and not at all under NeckNone */
	constexpr float NeckNone = 0.1f;
	constexpr float NeckFull = 0.3f;
	/** A handle a limb holds takes no part in the flank's way: taken out over this time and let back in as slowly (s); held whole from this share of the skin under the limb's point */
	constexpr float NeckTouchTime = 0.1f;
	constexpr float NeckTouchShare = 0.25f;
	/** A pause in slow motion takes back what LiftSlowTime has counted at this share of the time it was counted in: the short rests of a slow clip cost the firm lift nothing,
	 *  and after a few seconds at rest a motion that begins is a beginning again */
	constexpr float SlowPauseRate = 0.25f;
}

void FMwhSecFleshSim::UpdateFirmLift(FRegion& Region)
{
	// A firm region (a slim breast, the seat: its sway several times faster than a slow clip moves) hardly shows a slow clip even with its push lifted to
	// LiftCeiling: its sway at that push is millimetres. It is lifted towards a higher push instead, as many times LiftCeiling as its sway is faster than
	// LiftFirmFrom (LiftFirmMost times at most), and only while the motion is slow (FirmLiftGain). A region that is not firm (the average, the heavy and the
	// very large breast) is lifted as in cycle 7a, to the last digit: LiftFirm is 1 and nothing below is used
	const float Hertz = Region.SwayFrequency / (2.f * UE_PI);
	Region.LiftFirm = Region.LiftWant > 0.f && LiftFirmFrom > 0.f ? FMath::Clamp(Hertz / LiftFirmFrom, 1.f, FMath::Max(LiftFirmMost, 1.f)) : 1.f;
	Region.LiftWantFirm = Region.LiftFirm > 1.f && Limit.IsValidIndex(Region.Deepest)
		? FMath::Min(Region.LiftRoom * Limit[Region.Deepest] * FMath::Square(Region.SwayFrequency), LiftCeiling * Region.LiftFirm) : Region.LiftWant;
}

float FMwhSecFleshSim::FirmLiftGain(const FRegion& Region) const
{
	// The gain of cycle 7a for the level (1 from LiftWant on), and the firm one towards the higher push, which may be LiftFirm times as large (LiftFirmGain at
	// most). What the firm one adds fades out between the levels LiftFadeFrom and LiftFadeTo: at the Walk's level (416 cm/s2 and up) and the Run's nothing is added
	const float Level = FMath::Max(Region.LiftLevel, 1.e-3f);
	const float Power = FMath::Clamp(LiftPower, 0.f, 1.f);
	const float Before = Region.LiftLevel < Region.LiftWant ? FMath::Min(FMath::Pow(Region.LiftWant / Level, Power), Region.Lift) : 1.f;
	const float Most = FMath::Min(Region.Lift * Region.LiftFirm, FMath::Max(LiftFirmGain, Region.Lift));
	const float Firm = FMath::Min(FMath::Max(FMath::Pow(Region.LiftWantFirm / Level, Power), 1.f), Most);
	// (... and it waits until the motion has been slow for LiftFirmWait: a Walk that begins is lifted as in cycle 7a, to the last digit)
	const float Waited = LiftFirmWait > 0.f ? FMath::SmoothStep(LiftFirmWait, 2.f * LiftFirmWait, Region.LiftSlowTime) : 1.f;
	return Before + FMath::Max(Firm - Before, 0.f) * Waited * (1.f - FMath::SmoothStep(LiftFadeFrom, FMath::Max(LiftFadeTo, LiftFadeFrom + 1.f), Region.LiftLevel));
}

void FMwhSecFleshSim::FeelSlowTime(FRegion& Region, float FrameTime) const
{
	// Counted while the region is in motion (LiftNow over the floor) and its level is under the one the firm part fades out at; from that level on the motion is not
	// slow, and the count starts again. (Step sets it to 0 too when another clip begins or the body is put somewhere)
	if (Region.LiftLevel >= LiftFadeTo)
	{
		Region.LiftSlowTime = 0.f;
	}
	else if (Region.LiftNow > LiftFloor)
	{
		Region.LiftSlowTime = FMath::Min(Region.LiftSlowTime + FrameTime, 2.f * FMath::Max(LiftFirmWait, 0.f));
	}
	else
	{
		Region.LiftSlowTime = FMath::Max(Region.LiftSlowTime - SlowPauseRate * FrameTime, 0.f);
	}
}

namespace
{
	// ---- the fold of the trunk (cycle 8; FMwhSecFleshRegion::PoseVolume, Docs/CYCLE8.md, Tissue)
	/** The height a pose took of a region is followed this fast (Hz, one pole): a fold comes over tenths of a second, and a pose that is set is no kick */
	constexpr float PoseVolumeCutoff = 3.f;
	/** The mean height that is answered (cm): from this much gained by the pose (a trunk that stretches) to this much lost (one that folds) */
	constexpr float PoseVolumeGained = -0.5f;
	constexpr float PoseVolumeLost = 3.f;
}

void FMwhSecFleshSim::UpdatePoseVolume(FRegion& Region)
{
	// (the region's skin on the body at hand; a region whose film cannot be followed in a pose, FMwhSecFleshRest::FilmOffsets, is not asked: its area stays 0)
	Region.PoseArea = 0.f;
	if (Rest.FilmOffsets.Num() != NumHandles + 1 || Rest.FilmSlots.Num() != Rest.FilmPoints.Num() || Region.Num <= 0 || Region.First < 0
		|| Region.First + Region.Num > NumHandles || Area.Num() < NumHandles || Rest.FilmOffsets[Region.First + Region.Num] <= Rest.FilmOffsets[Region.First])
	{
		return;
	}
	for (int32 Handle = Region.First; Handle < Region.First + Region.Num; ++Handle)
	{
		Region.PoseArea += Area[Handle];
	}
}

void FMwhSecFleshSim::FeelPoseVolume(const FMwhSecFleshPose& Pose, float FrameTime, bool bStart)
{
	// Linear skinning loses volume where the trunk folds: in a crouch the belly's skin sinks towards the film across its rim, and a third and more of what
	// stood out over it is gone, where real tissue is pushed outward. Per frame the mean height the pose took of the region's skin is read, each handle's
	// height over the film's point under it in the pose against the same at rest (Region.Volume is that sum at rest), and the region is asked to stand out
	// by PoseVolume of it: the solve's volume constraint holds the tissue to that, so it comes with the tissue's own spring and damping, within the handles'
	// limits, at every frame rate. A region that does not ask (PoseVolume 0, every one but the belly) costs nothing and is solved as before, to the last digit
	const float Follow = 1.f - FMath::Exp(-FMath::Max(FrameTime, 0.f) * 2.f * UE_PI * PoseVolumeCutoff);
	for (FRegion& Region : Regions)
	{
		float Wanted = 0.f;
		if (Region.PoseVolume > 0.f && Region.PoseArea > 0.f && Targets.Num() == NumHandles && Normals.Num() == NumHandles)
		{
			float Stands = 0.f;
			bool bWhole = true;
			for (int32 Handle = Region.First; Handle < Region.First + Region.Num && bWhole; ++Handle)
			{
				// (the film's point under the handle as the pose has it: one weighted point per bone of the rim)
				FVector4f Under(0.f, 0.f, 0.f, 0.f);
				for (int32 At = Rest.FilmOffsets[Handle]; At < Rest.FilmOffsets[Handle + 1]; ++At)
				{
					const int32 Slot = Rest.FilmSlots[At];
					if (Pose.SkinMatrices.IsValidIndex(Slot))
					{
						Under += Pose.SkinMatrices[Slot].TransformFVector4(Rest.FilmPoints[At]);
					}
				}
				// (the weights of a film's point sum to 1; a pose without the rim's bones: nothing is asked of the region)
				bWhole = Under.W > 0.5f;
				if (bWhole)
				{
					Stands += Area[Handle] * FMath::Max(FVector3f::DotProduct(Targets[Handle] - FVector3f(Under.X, Under.Y, Under.Z) / Under.W, Normals[Handle]), 0.f);
				}
			}
			if (bWhole)
			{
				Wanted = FMath::Clamp((Region.Volume - Stands) / Region.PoseArea, PoseVolumeGained, PoseVolumeLost) * Region.PoseVolume * FMath::Min(Region.Softness * GlobalSoftness, 1.f);
			}
		}
		// (a region that no longer asks lets go as slowly as a fold comes; a start is at the pose's number at once: the tissue starts at its skin anyway)
		Region.PoseBulge = bStart ? Wanted : Region.PoseBulge + (Wanted - Region.PoseBulge) * Follow;
		if (FMath::Abs(Region.PoseBulge) < 1.e-5f && Wanted == 0.f)
		{
			Region.PoseBulge = 0.f;
		}
	}
}

void FMwhSecFleshSim::UpdateFlank(FRegion& Region, TConstArrayView<float> Protrusion)
{
	// The flank is what stands out least over the film across the rim, the apex what stands out most: a handle takes the whole of the flank's way up to NeckFrom
	// of the region's largest protrusion and none of it from NeckTo on, so the apex stays where the solver has it (the Walk and the Run keep their swing)
	float Top = 0.f, Farthest = 0.f;
	const int32 Num = FMath::Min3(Region.Num, Protrusion.Num(), NumHandles - Region.First);
	for (int32 Local = 0; Local < Num; ++Local)
	{
		Top = FMath::Max(Top, Protrusion[Local]);
		Farthest = FMath::Max(Farthest, Limit[Region.First + Local]);
	}
	Region.NeckLimit = NeckReach * Farthest;
	for (int32 Local = 0; Local < Num; ++Local)
	{
		const float Profile = Top > 1.e-4f ? Protrusion[Local] / Top : 0.f;
		Flank[Region.First + Local] = Region.Neck > 0.f ? 1.f - FMath::SmoothStep(Region.NeckFrom, FMath::Max(Region.NeckTo, Region.NeckFrom + 1.e-3f), Profile) : 0.f;
	}
}

void FMwhSecFleshSim::DrawVolume(float FrameTime, const FMwhSecFleshSettings& Settings)
{
	// What the handles' field draws of a swing does not keep the region's volume: a breast drawn forward by its apex swells by a third, one pressed back loses
	// as much (Docs/CYCLE8.md, Tissue). After the solve the region's flank goes in or out along its skin's normals by the one way that takes the drawn volume's
	// first-order change back: C = sum of gradient . displacement, E = what a centimetre of the flank's way gives, way = -C / E. In bind space, where the morph
	// targets act. It is only drawn: the solver's state (BindDisplacements) is never changed by it, so the tissue's motion is the same with it and without
	if (DrawnBind.Num() != NumHandles)
	{
		return;
	}
	// a handle under a limb's point that is at the skin or in it is held by the limb: it takes no part (the skin would go back into the hand); eased both ways
	if (Touch.Num() != NumHandles)
	{
		Touch.Init(0.f, NumHandles);
	}
	TArray<float, TInlineAllocator<256>> Held;
	Held.Init(0.f, NumHandles);
	if (Settings.bLimbContacts)
	{
		for (const FLimbContact& Contact : LimbContacts)
		{
			if (Contact.Distance > LimbSkin + LimbNear)
			{
				continue;
			}
			for (int32 At = Contact.FirstWeight; At < Contact.FirstWeight + Contact.NumWeights && LimbWeights.IsValidIndex(At); ++At)
			{
				const TPair<int32, float>& Item = LimbWeights[At];
				if (Held.IsValidIndex(Item.Key))
				{
					Held[Item.Key] = FMath::Max(Held[Item.Key], FMath::Clamp(Item.Value / NeckTouchShare, 0.f, 1.f));
				}
			}
		}
	}
	const float Ease = 1.f - FMath::Exp(-FMath::Max(FrameTime, 0.f) / NeckTouchTime);
	for (int32 Handle = 0; Handle < NumHandles; ++Handle)
	{
		Touch[Handle] += (Held[Handle] - Touch[Handle]) * Ease;
	}
	const bool bGradient = Rest.VolumeGradient.Num() == NumHandles && Flank.Num() == NumHandles && Rest.HandleNormals.Num() == NumHandles;
	for (FRegion& Region : Regions)
	{
		Region.NeckMove = Region.DrawnBefore = Region.DrawnAfter = 0.f;
		if (!bGradient || Region.Neck <= 0.f || Region.Num < 2 || Region.First < 0 || Region.First + Region.Num > NumHandles)
		{
			continue;
		}
		// (Most: what a centimetre of the flank's way could give at most, no handle held and every gradient along its normal)
		float C = 0.f, E = 0.f, Most = 0.f;
		for (int32 Handle = Region.First; Handle < Region.First + Region.Num; ++Handle)
		{
			const FVector3f& Gradient = Rest.VolumeGradient[Handle];
			C += FVector3f::DotProduct(Gradient, BindDisplacements[Handle]);
			E += Flank[Handle] * (1.f - Touch[Handle]) * FVector3f::DotProduct(Gradient, Rest.HandleNormals[Handle]);
			Most += Flank[Handle] * Gradient.Size();
		}
		Region.DrawnBefore = Region.DrawnAfter = C;
		const float Share = Most > 1.e-3f ? FMath::SmoothStep(NeckNone, NeckFull, E / Most) : 0.f;
		if (Share <= 0.f || E <= 1.e-3f)
		{
			continue;
		}
		float Way = FMath::Clamp(-Region.Neck * Share * C / E, -Region.NeckLimit, Region.NeckLimit);
		// (outwards no further than what lies on the region allows: a garment, not the underwear printed on the skin, which only makes the region firmer)
		const float MostOut = Region.bCovered ? NeckOutCloth : Region.Softness < 1.f ? NeckOutHeld : 0.f;
		if (MostOut > 0.f)
		{
			Way = FMath::Min(Way, MostOut);
		}
		for (int32 Handle = Region.First; Handle < Region.First + Region.Num; ++Handle)
		{
			DrawnBind[Handle] += Rest.HandleNormals[Handle] * (Way * Flank[Handle] * (1.f - Touch[Handle]));
		}
		Region.NeckMove = Way;
		Region.DrawnAfter = C + Way * E;
	}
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
	// (what is drawn: as solved, until DrawVolume moves the flanks)
	DrawnBind = BindDisplacements;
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
		State.Volume = Region.Volume;
		State.ApexDisplacement = GetApexDisplacement(Index);
		for (int32 Handle = Region.First; Handle < Region.First + Region.Num && Handle < Depth.Num(); ++Handle)
		{
			State.MaxDepth = FMath::Max(State.MaxDepth, Depth[Handle]);
			State.Mass += Mass[Handle];
			State.MaxLimit = FMath::Max(State.MaxLimit, Limit.IsValidIndex(Handle) ? Limit[Handle] : 0.f);
		}
		// (read when asked for, not in every step: the displacements are the last step's until the next one)
		for (int32 Handle = Region.First; Handle < Region.First + Region.Num && Handle < Displacements.Num(); ++Handle)
		{
			const float Size = Displacements[Handle].Size();
			State.MaxDisplacement = FMath::Max(State.MaxDisplacement, Size);
			State.LimitShare = FMath::Max(State.LimitShare, Limit.IsValidIndex(Handle) && Limit[Handle] > 0.f ? Size / Limit[Handle] : 0.f);
			State.MaxSpeed = FMath::Max(State.MaxSpeed, Velocities.IsValidIndex(Handle) ? Velocities[Handle].Size() : 0.f);
		}
		// (how much the region's own volume changed: per handle its patch of skin times how far it stands out or in)
		float Swollen = 0.f;
		for (int32 Handle = Region.First; Handle < Region.First + Region.Num && Handle < Displacements.Num() && Handle < Normals.Num() && Handle < Area.Num(); ++Handle)
		{
			Swollen += Area[Handle] * FVector3f::DotProduct(Normals[Handle], Displacements[Handle]);
		}
		State.VolumeChange = Region.Volume > 1.f ? Swollen / Region.Volume : 0.f;
		State.NeckMove = Region.NeckMove;
		State.DrawnVolumeBefore = Region.Volume > 1.f ? Region.DrawnBefore / Region.Volume : 0.f;
		State.DrawnVolumeChange = Region.Volume > 1.f ? Region.DrawnAfter / Region.Volume : 0.f;
		State.PoseBulge = Region.PoseBulge;
		State.Frequency = Region.Frequency / (2.f * UE_PI);
		State.SwayFrequency = Region.SwayFrequency / (2.f * UE_PI);
		State.Lift = Region.LiftGain;
		State.LiftLevel = Region.LiftLevel;
		State.LiftWant = Region.LiftWant;
	}
	return Out;
}
