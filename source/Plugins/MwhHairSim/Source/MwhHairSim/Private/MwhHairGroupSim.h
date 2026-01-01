// Follows Epic's own code or material graph step by step: under Epic's terms (the Unreal Engine EULA), not under this repository's MIT licence (LICENSE).
#pragma once

#include "CoreMinimal.h"
#include "MwhHairSimAsset.h"
#include "MwhHairStyle.h"
#include "MwhHairWide.h"

/**
 * The guide solver of one hair group, on the CPU. It follows Epic's Niagara groom solver (the "stable" springs and rods
 * systems of the HairStrands plugin) operation by operation, so that the same groom settings give the same kind of motion:
 *  - a guide becomes StrandsSize nodes: one behind the root, one at the root, the others along the guide; the first two
 *    follow the head (the binding's RBF fit of the guide, evaluated from the skinned target mesh), the others are free;
 *  - each frame runs round(dt / StepTime) sub-steps that fill the frame, StepTime = 1 / (24 SubSteps) being their wanted
 *    length, at most SubSteps of them and none longer than 1.5 times it (mwh.HairSim.FitStep; with 0, as Epic's:
 *    floor(dt / StepTime) of them, and the time left over moves the hair rigidly with its root);
 *  - a sub-step: implicit air drag and gravity, then IterationCount passes of XPBD constraints (stretch per edge, an
 *    angular spring that holds each edge at its rest direction in the frame transported from the root, collision with the
 *    physics asset's bodies at the group's collision radius, with friction), then the optional projection passes;
 *  - once a frame the velocities are averaged through a grid over the hair volume (the group's strands viscosity), pulled
 *    by the time simulated and not once whatever the frame's length (mwh.HairSim.GridTime; 0: once, as Epic's);
 *  - the nodes' displacements, taken in the frame of each guide's root triangle, move the guide's points.
 * Since cycle 8 the groomed style is, by default, not held by that solver's means (a gravity preload, a kept distance to
 * the head with friction 1) but by a force towards the groomed shape as the head carries it: MwhHairStyle.h
 * (mwh.HairSim.Style; 0 with FitStep 0, GridTime 0, KeepScale 1, FrictionOwn -1 and FrictionHost -1 is Epic's order again).
 * Strands are solved four at a time (MwhHairWide.h) and in chunks that run on separate tasks.
 */
namespace MwhHair
{
	/** A collision body of the physics asset, in simulation space */
	struct FCollisionElement
	{
		enum EType : uint8 { Box, Sphere, Capsule };

		EType Type = Sphere;
		/** Whether its distance counts as a rest distance (query-and-physics collision) */
		bool bPhysics = true;
		/** Box: its three sizes. Sphere: its radius in X. Capsule: its radius in X and its length in Y (along the body's Z). */
		FVector3f Extent = FVector3f::ZeroVector;
		FTransform3f Current = FTransform3f::Identity;
		FTransform3f Previous = FTransform3f::Identity;
		/** In the target mesh's reference pose, in the groom's space */
		FTransform3f Rest = FTransform3f::Identity;
		/** The same in this head's own reference pose, whose joints moved with its shape (a host's: Rest) */
		FTransform3f RestHere = FTransform3f::Identity;
		/** How far inside it a node may rest (FMwhHairSimCapsule::RestDepth for the host's capsules) */
		float MaxRestDepth = TNumericLimits<float>::Max();
		/** One of the host's capsules (the last FFramePose::NumHost elements): its rest distances are taken in the rest pose */
		bool bHost = false;
		/** One of the host's that is the skin itself: a node inside it at rest has a rest distance of 0, whatever other body it is in */
		bool bSkin = false;
		/** A body of the physics asset the host's capsules stand in for: placed out of reach, no rest distance */
		bool bOff = false;
		/**
		 * One of the host's that keeps each node's own rest distance to it (down to -MaxRestDepth), measured from the hair as the binding fits
		 * it to the head when the solver resets and used when it is the node's nearest body: it is no part of the one rest distance a node
		 * keeps to every other body (a depth allowed inside it is not allowed in the head)
		 */
		bool bOwnRest = false;
		/** One of the host's on the trunk's skin: hair groomed lying on it has a share of its groomed place carried by it (FMwhHairStyle::Chest) */
		bool bCarries = false;
	};

	/** What every group of a groom shares for one frame (read-only while the chunks run) */
	struct FFramePose
	{
		/** The tracked target-mesh vertices, skinned, in the groom's space */
		TArray<FVector3f> TrackedPositions;
		/** The same vertices in this head's reference pose, in the groom's space (FSolverOverrides::bRestUpright) */
		TConstArrayView<FVector3f> TrackedRest;
		/** Another number whenever that pose changed (the head's shape, its joints) */
		uint32 RestVersion = 0;
		/** Groom space to simulation space (the simulation's reference bone), and back */
		FTransform3f GroomToSim = FTransform3f::Identity;
		FTransform3f SimToGroom = FTransform3f::Identity;
		/** Elements in the order the Niagara interface lists them: boxes, spheres, capsules */
		TArray<FCollisionElement> Elements;
		int32 NumBoxes = 0;
		int32 NumSpheres = 0;
		int32 NumCapsules = 0;
		/** The host's capsules: the last elements. Changed: they are not last frame's (another number, other sizes or rest
		 *  places), so every node's rest distance to them is taken again */
		int32 NumHost = 0;
		bool bHostChanged = false;
		/** Of those, one whose rest distances are taken in the rest pose (any but the bOwnRest ones, the face's spheres) */
		bool bHostBodyChanged = false;
		/** World gravity direction turned into simulation space (a unit rotation: applied to the group's gravity vector) */
		FQuat4f WorldToSimRotation = FQuat4f::Identity;
		/** The reference bone's motion, for the fictitious forces of a simulation done in its space */
		FVector3f BoneLinearAcceleration = FVector3f::ZeroVector;
		FVector3f BoneAngularVelocity = FVector3f::ZeroVector;
		FVector3f BoneAngularAcceleration = FVector3f::ZeroVector;
		float DeltaTime = 0.f;
		float TimeDilation = 1.f;
		/**
		 * The pose jumped since the last frame (a clip restarted, a pose was set): no motion led there, so every strand goes
		 * to the new pose rigidly with its root and keeps no velocity, instead of being pulled there in one frame
		 */
		bool bPoseJump = false;
		/**
		 * FMwhHairStyle::bStyle. The head's turn from its reference pose, as a rotation from the groom's space (the head in that pose) to simulation
		 * space: now, and as the hair last saw it (the same at a first pose, after a reset and at a pose jump); and the head's own acceleration in
		 * simulation space (cm/s2, smoothed; the reference bone's own is BoneLinearAcceleration)
		 */
		FQuat4f HeadTurn = FQuat4f::Identity;
		FQuat4f HeadTurnPrev = FQuat4f::Identity;
		FVector3f HeadAcceleration = FVector3f::ZeroVector;
		/**
		 * FMwhHairStyle::bCarry. The head's own velocity over this frame in simulation space (cm/s; that of a point above its bone, as the roots
		 * move with it), and how it changed from the frame before (not smoothed; both zero where no motion led to this pose)
		 */
		FVector3f HeadVelocity = FVector3f::ZeroVector;
		FVector3f HeadVelocityChange = FVector3f::ZeroVector;
	};

	/** Developer overrides of a group's settings (0 or less: the asset's value) */
	struct FSolverOverrides
	{
		int32 SubSteps = 0;
		int32 Iterations = 0;
		/** The cheaper mode (0: no limit): a group with more iterations than MaxIterations runs that many */
		int32 MaxIterations = 0;
		/**
		 * Longer sub-steps (1: the groom solver's). The time the groom solver's clock gives a frame's sub-steps is run in
		 * that many times fewer, equal ones: the same share of every frame at any frame rate.
		 */
		float StepScale = 1.f;
		/** Each iteration solves the edges in order from the root to the tip (see FMwhHairSimSettings::bSweep) */
		bool bSweep = false;
		/** 0: the full solver. 1: no dynamics, every node follows its target (the kinematic pose only). */
		int32 Mode = 0;
		bool bViscosity = true;
		bool bCollision = true;
		/** Air besides the group's own: a world-space wind (cm/s) added to its Air Velocity, and a scale on its Air Drag */
		FVector3f ExternalWind = FVector3f::ZeroVector;
		float AirDragScale = 1.f;
		/** Scales on the group's Bend Stiffness and Bend Damping (1: the asset's) */
		float BendStiffnessScale = 1.f;
		float BendDampingScale = 1.f;
		/** A scale on the group's Strands Viscosity (1: the asset's; a strand's pull is at most 1) */
		float ViscosityScale = 1.f;
		/** The strands' makeup (FMwhHairSimSettings::Makeup and the fields after it) */
		float Makeup = 0.f;
		float MakeupLength = 0.f;
		float MakeupRodsFloor = 1.f;
		/** A rods groom runs on the springs solver (FMwhHairSimSettings::bRodsAsSprings) */
		bool bRodsAsSprings = true;
		/** Measure where the time goes (FGroupStats::SectionMs) */
		bool bProfile = false;
		/** Gather what a debug view shows: which bodies pushed a node this frame, and which nodes (GetDebugBodyHits, GetDebugNodeHits) */
		bool bDebug = false;
		/** A node's nearest body is searched among the bodies of its place in a grid (FGroupSim::FNearestGrid; off: among all of them; the same body either way) */
		bool bNearestGrid = true;
		/** A node inside one of the skin's spheres (FCollisionElement::bSkin) has the nearest of those as its body and keeps no depth in it (FMwhHairSimSettings::bSkinKeepsOut) */
		bool bSkinKeepsOut = true;
		/** The distance a node keeps from one of the host's bodies at most (FMwhHairSimSettings::HostContact; under 0: its rest distance, the collision radius at most) */
		float HostContact = -1.f;
		/** A node that has moved far within the frame takes its nearest body again at the next sub-step (FMwhHairSimSettings::bNearestPerStep) */
		bool bNearestPerStep = true;
		/** The rest state is taken in the head's reference pose, not in the pose the hair is reset in (FMwhHairSimSettings::bRestUpright) */
		bool bRestUpright = true;
		/** A reset takes the rest state on its first frame (and on its last, if something changed since), not on each (FMwhHairSimSettings::bResetOnce) */
		bool bResetOnce = true;
		/** For how long (s) a strand may hang over two sides of a body before it is laid on one (FMwhHairSimSettings::MendAfter; 0: for good) */
		float MendAfter = 0.f;
		/** How the hair moves beyond the groom solver's own rules (FMwhHairSimSettings::Style) */
		FMwhHairStyle Style;
	};

	/** The parts of a frame's work that a profile tells apart */
	enum ESection : int32
	{
		Section_Targets,
		Section_GridSample,
		Section_Nearest,
		Section_Constraints,
		Section_Gather,
		Section_GridSplat,
		Section_Points,
		Section_Count
	};

	struct FGroupStats
	{
		int32 NumSteps = 0;
		int32 Iterations = 0;
		/** The time this frame's sub-steps simulate (s) */
		float SimulatedTime = 0.f;
		int32 Collisions = 0;
		/** With FSolverOverrides::MendAfter: the strands that have an edge of more than twice its rest length, and those laid anew this frame */
		int32 Caught = 0;
		int32 Laid = 0;
		/** The strands that hung far off their groomed place for long and are coming home (FMwhHairStyle::bHome) */
		int32 Home = 0;
		/** With FSolverOverrides::bProfile: the CPU time of each part of the frame, summed over the chunks (ms) */
		float SectionMs[Section_Count] = {};
	};

	class FGroupSim
	{
	public:
		/** Prepares the group from its asset; false when the group cannot be simulated (no guides or no binding) */
		bool Init(const UMwhHairSimAsset& Asset, int32 InGroupIndex, int32 InNumContexts);

		/** Restarts the simulation from the kinematic pose on the next frames (as the Niagara solver does on a reset) */
		void RequestReset()
		{
			// (asked for again while it resets, as a face drag does every few frames: the rest state it has taken serves until its last frame)
			bRestTaken = bRestTaken && ResetCountdown > 0;
			ResetCountdown = ResetFrames;
			bRestStale = true;
		}

		/** Strands are solved four at a time: a packet. The frame's work is any split of the packets into ranges. */
		int32 GetNumPackets() const { return NumPackets; }
		int32 GetNumStrands() const { return NumStrands; }
		int32 GetNumNodes() const { return NumStrands * S; }
		int32 GetStrandSize() const { return S; }
		const FMwhHairSimGroup& GetGroup() const { return *Group; }

		/** Single-threaded start of a frame: the step count, the RBF weights of the pose, the velocity grids */
		void BeginFrame(const FFramePose& Pose, const FSolverOverrides& Overrides);
		/**
		 * A range of packets for the frame begun. Ranges may run on different threads at once, each thread with its own
		 * context (0 to the count given to Init): what a thread gathers over the frame is kept per context.
		 */
		void RunPackets(int32 Context, int32 First, int32 Last, const FFramePose& Pose);
		/** Single-threaded end of a frame: the contexts' velocity grids merged, their bounds and counts */
		void EndFrame();

		/** The guides' points after the frame, in the groom's space (as the groom's guide buffer takes them) */
		const TArray<FVector3f>& GetPoints() const { return OutPoints; }
		const FBox3f& GetPointBounds() const { return OutBounds; }
		const FGroupStats& GetStats() const { return Stats; }

		/** The kinematic pose of the guides for a pose: every point where the binding's fit puts it, no dynamics */
		void ComputeKinematicPoints(const FFramePose& Pose, TArray<FVector3f>& Out) const;
		/** What the group is made of and what the makeup settings made of it (one line, for a log) */
		FString DescribeMakeup() const;
		/**
		 * For a debug view, after a frame: every node's place in the groom's space and the body it took as its nearest this frame (none:
		 * INDEX_NONE), strand by strand, StrandSize each; and per collision body one more for every node that took it. With
		 * FSolverOverrides::bDebug also: per body how many times a node was pushed off it (every iteration of every sub-step counts), and per
		 * node whether a body pushed it
		 */
		void GetDebugNodes(const FFramePose& Pose, TArray<FVector3f>& OutNodes, TArray<int32>& OutBodies, TArrayView<int32> InOutNearest) const;
		TConstArrayView<int32> GetDebugBodyHits() const { return DebugBodyHits; }
		TConstArrayView<uint8> GetDebugNodeHits() const { return MakeArrayView(DebugNodeHits.GetData(), FMath::Min(DebugNodeHits.Num(), NumStrands * S)); }
		TConstArrayView<float> GetDebugNodeDepths() const { return MakeArrayView(DebugNodeDepth.GetData(), FMath::Min(DebugNodeDepth.Num(), NumStrands * S)); }

	private:
		static constexpr int32 MaxStrandSize = 32;
		static constexpr int32 ResetFrames = 5;

		/**
		 * A staggered grid: each velocity component lives on the faces across its own axis. A face holds two values, side by
		 * side: the mass it saw and that component's momentum (fixed point while the strands write them; the mass and the
		 * velocity as floats once merged).
		 */
		struct FGridLayout
		{
			FIntVector Size = FIntVector::ZeroValue;
			int32 NumFaces() const { return 3 * (Size.X + 1) * (Size.Y + 1) * (Size.Z + 1); }
			int32 Face(int32 X, int32 Y, int32 Z, int32 Component) const
			{
				return ((X + Component * (Size.X + 1)) * (Size.Y + 1) + Y) * (Size.Z + 1) + Z;
			}
		};

		/** The cells of each velocity component that were written (inclusive; Min above Max: none) */
		struct FGridRange
		{
			FIntVector Min[3];
			FIntVector Max[3];

			FGridRange() { Reset(); }
			void Reset()
			{
				for (int32 Component = 0; Component < 3; ++Component)
				{
					Min[Component] = FIntVector(MAX_int32, MAX_int32, MAX_int32);
					Max[Component] = FIntVector(MIN_int32, MIN_int32, MIN_int32);
				}
			}
			bool IsEmpty(int32 Component) const { return Min[Component].X > Max[Component].X; }
			void Add(int32 Component, const FIntVector& Low, const FIntVector& High)
			{
				Min[Component] = Min[Component].ComponentMin(Low);
				Max[Component] = Max[Component].ComponentMax(High);
			}
			void Add(const FGridRange& Other)
			{
				for (int32 Component = 0; Component < 3; ++Component)
				{
					if (!Other.IsEmpty(Component))
					{
						Add(Component, Other.Min[Component], Other.Max[Component]);
					}
				}
			}
		};

		struct FChunkScratch
		{
			TArray<int32> Grid;
			/** What the context wrote into its grid the last time it worked (cleared from the grid when it works again) */
			FGridRange Written;
			/** Whether that was this frame */
			bool bGridFresh = false;
			FBox3f Bounds = FBox3f(ForceInit);
			FBox3f PointBounds = FBox3f(ForceInit);
			int32 Collisions = 0;
			int32 Caught = 0;
			int32 Laid = 0;
			int32 Home = 0;
			uint64 Cycles[Section_Count] = {};
			/** FSolverOverrides::bDebug: per collision body, how many times this context's nodes were pushed off it this frame */
			TArray<int32> BodyHits;
			/** Every body's distance to four cells' centres, while the context fills them (FillNearestCells) */
			TArray<float> BodyDistances;
		};

		/**
		 * A point in the staggered grid: per axis its cell and its place in the cell, counted from the cell faces across
		 * that axis (index 0) and from the cell centres (index 1). A velocity component reads the first along its own axis
		 * and the second along the two others.
		 */
		struct FGridPlace
		{
			int32 Base[3][2];
			float Fraction[3][2];
		};

		struct FStrandFrame
		{
			FVector3f TrianglePosition;
			FQuat4f TriangleRotation;
		};

		void BuildRestNodes();
		/** Each strand's length and the hair's density about its middle, from the guides at rest (Init) */
		void MeasureStrands();
		/** Each strand's bend scale, gravity preloading and viscosity from the makeup settings; a change restarts the hair (BeginFrame) */
		void UpdateMakeup();
		/** The group runs the rods solver: its asset's choice, unless rods grooms run on the springs solver */
		bool IsRods() const { return Group->Solver == EMwhHairSolver::CosseratRods && !Overrides.bRodsAsSprings; }
		/** The binding's fit to the tracked vertices in one pose */
		struct FRbfFit
		{
			/** Its weights, one array per axis, PhiStride long (zero filled) */
			TArray<float> Weights[3];
			FVector3f RestOffset = FVector3f::ZeroVector;
			FVector3f DeformedOffset = FVector3f::ZeroVector;
		};
		void ComputeRbfWeights(TConstArrayView<FVector3f> Tracked, FRbfFit& Out) const;
		FVector3f EvalRbf(const FRbfFit& Fit, const FVector3f& RestPoint, const float* PhiRow) const;
		FVector3f EvalRbfDirect(const FRbfFit& Fit, const FVector3f& RestPoint) const;
		FStrandFrame DeformedTriangle(int32 Strand, TConstArrayView<FVector3f> Tracked) const;
		void StepPacket(int32 Packet, const FFramePose& Pose, FChunkScratch& Scratch);
		void WritePoints(int32 Strand, const FStrandFrame& Frame, const FVector3f* GroomNodes, FBox3f& InOutBounds);
		void BuildElementTables(const FFramePose& Pose);
		/** Four points' distances to a body (negative inside it), from the frame's tables */
		FWide WideElementDistance(int32 Index, const FWide3& Where) const;
		void PrepareNearestGrid(const FFramePose& Pose);
		void FillNearestCells(int32 Row, FChunkScratch& Chunk) const;
		/** The nearest body of each of four nodes (INDEX_NONE: no body) */
		void ClosestElements(const FWide3& Where, const FFramePose& Pose, FChunkScratch& Chunk, int32* OutLanes) const;
		float ElementDistance(const FCollisionElement& Element, const FVector3f& Local, FVector3f& OutPosition, FVector3f& OutNormal) const;
		/** The distance from a point of the groom at rest to the nearest of the physics asset's bodies, or of the host's capsules */
		float RestDistance(const FVector3f& RestPosition, const FFramePose& Pose, bool bHost) const;
		/** The same to the nearest of the physics asset's bodies that the host's capsules stand in for now (FCollisionElement::bOff), where it was at rest */
		float RestDistanceToReplaced(const FVector3f& RestPosition, const FFramePose& Pose) const;
		bool GridPlace(const FVector3f& GridPosition, float InvLength, FGridPlace& Out) const;
		void MergeGrid();
		void SampleGrid(const FVector3f& Position, float& OutMass, FVector3f& OutVelocity, FVector3f OutGradient[3]) const;
		void SplatGrid(FChunkScratch& Chunk, const FVector3f& Position, float Mass, const FVector3f& Velocity, const FVector3f Gradient[3]) const;

		const FMwhHairSimGroup* Group = nullptr;
		bool bRbfLocalSpace = true;
		int32 S = 0;
		int32 NumStrands = 0;
		int32 NumPackets = 0;
		int32 ResetCountdown = ResetFrames;

		// ---- constant per strand or per node
		/** Rest nodes in the groom's rest space, StrandsSize per strand */
		TArray<FVector3f> RestNodes;
		/** The rest nodes and the rest guide points in the frame of the strand's rest root triangle */
		TArray<FVector3f> RestNodeLocal;
		TArray<FVector3f> RestPointLocal;
		TArray<FStrandFrame> RestTriangles;
		/** Per guide point: the node before it (0 is the root node) and how far towards the next */
		TArray<uint8> PointNode;
		TArray<float> PointAlpha;
		/** RBF basis values of each strand's two kinematic nodes: SampleCount + 4 per node, in rows of PhiStride (a multiple of four, zero filled) */
		TArray<float> RootPhi;
		int32 PhiStride = 0;

		// ---- per frame (set by BeginFrame)
		/** The fit to this frame's pose, and (while the solver resets) to the head's reference pose */
		FRbfFit PoseFit;
		FRbfFit RestFit;
		/**
		 * The collision bodies as tables of affine maps, 12 floats each (the images of x, y and z, then of the origin): per
		 * body its world-to-local map now; per sub-step and body the world-to-local then the local-to-world map at that
		 * sub-step's time; per body the rate of its local-to-world map over the frame (how fast a point of it moves)
		 */
		TArray<float> ElementInverse;
		TArray<float> ElementStep;
		TArray<float> ElementRate;
		/** Per body: a capsule's half length (0: a sphere) in X and its radius in Y, and 1 in Z for one of the skin's spheres (FCollisionElement::bSkin); or a box's half sizes, W 1 */
		TArray<FVector4f> ElementShape;
		bool bAnyBox = false;
		bool bAnySkin = false;
		bool IsSkinElement(int32 Index) const { return ElementShape[Index].W == 0.f && ElementShape[Index].Z != 0.f; }

		/**
		 * The search for a node's nearest body. A grid of cubic cells over the nodes' bounds (simulation space); a cell holds, as a set of bits, the
		 * bodies one of which is the nearest body of any point in it: every other body is farther from each of its points than some body is (a
		 * body's distance changes by at most as much as the point moves, times the body's stretch). The cells are filled four in a row along X at
		 * once, by the first node that comes there in the frame; the tasks claim a row with an atomic state, and a node that finds a row being
		 * filled tests every body. ClosestElements tests the bodies of its four nodes' cells in the order it tests all of them, so the same body
		 * wins: the grid changes the cost only.
		 */
		struct FNearestGrid
		{
			FVector3f Origin = FVector3f::ZeroVector;
			float Cell = 0.f;
			float InvCell = 0.f;
			/** Cells per axis (X: a multiple of four) */
			FIntVector Size = FIntVector::ZeroValue;
			/** 64-bit words of a cell's set: a bit per body */
			int32 Words = 0;
			bool bValid = false;
		};
		static constexpr int8 NearestEmpty = 0, NearestFilling = 1, NearestFilled = 2;
		FNearestGrid NearestGrid;
		/** Per four cells in a row: not filled this frame, being filled, filled (read and written atomically) */
		mutable TArray<int8> NearestState;
		mutable TArray<uint64> NearestBits;
		/** Per body: how much its distance changes at most per cm a point moves (1 over the smallest scale of its map) */
		TArray<float> ElementStretch;
		FSolverOverrides Overrides;
		float DeltaTime = 0.f;
		float StepTime = 0.f;
		float TimeOffset = 0.f;
		/** The share of its strands viscosity a strand takes from the velocity grid this frame (FMwhHairStyle::GridTime) */
		float GridShare = 1.f;
		int32 NumSteps = 0;
		int32 Iterations = 0;
		bool bFrameReset = false;
		/** This frame takes the rest state (a frame of a reset), and the rest distances to the host's bodies */
		bool bFrameRestState = false;
		bool bFrameHostRest = false;
		/** What they were taken from has changed since */
		bool bRestStale = true;
		bool bHostRestStale = true;
		/** The reset under way has taken the rest state, and there were bodies that keep their own rest distances then (the face's spheres) */
		bool bRestTaken = false;
		bool bRestTakenWithOwn = false;
		uint32 TakenRestVersion = 0;
		bool bFrameRestUpdate = false;
		FVector3f Gravity = FVector3f::ZeroVector;
		FVector3f AirVelocity = FVector3f::ZeroVector;
		/**
		 * FMwhHairStyle::bStyle, this frame: the size of the support of a groomed strand's weight (cm/s2), the head's up axis before and after the
		 * frame (simulation space), and how far that axis is off the line of the gravity felt at the head (the size of the two unit vectors' sum:
		 * 0 with the head upright)
		 */
		float SupportSize = 0.f;
		FVector3f SupportUp0 = FVector3f(0.f, 0.f, 1.f);
		FVector3f SupportUp1 = FVector3f(0.f, 0.f, 1.f);
		float HomeTilt = 0.f;
		/**
		 * FMwhHairStyle::bCarry, this frame: the velocity every free node takes at the first sub-step (the head's change of velocity along the line
		 * of gravity, less Bounce), the acceleration it takes at every sub-step (the same of the reference bone's own motion, which the node feels at
		 * every sub-step too), and the velocity of the air that goes with the head (FMwhHairStyle::Air)
		 */
		FVector3f CarryVelocity = FVector3f::ZeroVector;
		FVector3f CarryAcceleration = FVector3f::ZeroVector;
		FVector3f AirCarried = FVector3f::ZeroVector;
		/** How much more of the head's change of velocity the hair may take now, downward and upward (cm/s; the limits over FMwhHairStyle::CarryWindow) */
		float CarryRoomDown = 0.f;
		float CarryRoomUp = 0.f;

		// ---- state, StrandsSize wide values per packet of four strands (simulation space)
		TArray<FWide3> Position;
		TArray<FWide3> Velocity;
		TArray<FWideQuat> Orientation;
		TArray<FWide3> AngularVelocity;
		/** Velocity gradient sampled from the grid (three rows), carried to the next splat */
		TArray<FWide3> GradientX;
		TArray<FWide3> GradientY;
		TArray<FWide3> GradientZ;
		TArray<FWide> Mass;
		/** Rods: each node's inertia across and along its edge */
		TArray<FWide> InertiaRadial;
		TArray<FWide> InertiaAxial;
		TArray<FWide> RestLength;
		TArray<FWide3> RestDirection;
		TArray<FWideQuat> RestRotation;
		TArray<FWide> RestDistanceToBodies;
		/** The same to the host's capsules, in the rest pose (taken again whenever those change) */
		TArray<FWide> RestDistanceToHost;
		/** Each node's rest distance to the host's bodies that keep their own (FCollisionElement::bOwnRest, the face's spheres): from the
		 *  strand as the binding fits it to this head, taken while the solver resets */
		TArray<FWide> RestDistanceToOwn;
		/** Rest orientation of each strand's nodes in the frame of its rest root triangle */
		TArray<FWideQuat> RestOrientationLocal;
		/** Per node and strand (not wide): the collision body picked for the frame */
		TArray<int32> Closest;
		/** Per strand: for how long it has had an edge of more than twice its rest length (s; under 0: a node is no number) */
		TArray<float> StrandCaught;
		/**
		 * FMwhHairStyle::bStyle. Per node: its place in the groomed shape from the strand's root node on, in the head's frame at rest (in the root's
		 * own with bGoalFromRoot), and its way along the strand from the scalp (cm). Per strand: for how long it has hung far off its groomed
		 * place (s; FMwhHairStyle::bHome)
		 */
		TArray<FWide3> GoalLocal;
		TArray<FWide> GoalArc;
		/** Per node: the share of its weight the style carries (FMwhHairStyle::bFade: 1, down to 0 where the body the hair was groomed on is gone under it) */
		TArray<FWide> GoalSupport;
		/**
		 * FMwhHairStyle::Chest. Per strand: its root node's groomed place (the groom's space, the head in its reference pose). Per node and strand (not
		 * wide, as Closest): the host's skin sphere that carries a share of the node's groomed place (INDEX_NONE: none), that place in the sphere's
		 * rest frame, and the share. Per packet: whether any of its nodes has one
		 */
		TArray<FVector3f> GoalRoot;
		TArray<int32> ChestElement;
		TArray<FVector3f> ChestLocal;
		TArray<float> ChestShare;
		TArray<uint8> ChestAny;
		TArray<float> StrandFar;
		float Thickness[MaxStrandSize];

		// ---- the strands' makeup
		/** Per strand: its length at rest (cm), and how many guides pass near its middle against the group's median (1: as dense) */
		TArray<float> RestStrandLength;
		TArray<float> RestStrandDensity;
		/** Per packet: the scale on each strand's bend stiffness and its gravity preloading; per strand: its strands viscosity */
		TArray<FWide> StrandBendScale;
		TArray<FWide> StrandPreloading;
		TArray<float> StrandPull;
		bool bAnyPreload = false;
		/** The settings the three were made from */
		float MakeupKey[12] = {};
		bool bMakeupMade = false;

		// ---- velocity grid (strands viscosity)
		FGridLayout Grid;
		/** What a node reads: per face its mass and its velocity */
		TArray<float> FaceSamples;
		/** The cells the last merge left values in */
		FGridRange MergedRange;
		bool bCurrentGridValid = false;
		/** Bounds of the nodes after each of the last two frames (the grid built this frame spans the older one) */
		FBox3f BoundsPrev = FBox3f(ForceInit);
		FBox3f BoundsPrev2 = FBox3f(ForceInit);
		FVector3f SampleOrigin = FVector3f::ZeroVector;
		float SampleLength = 0.f;
		bool bSampleGrid = false;
		FVector3f BuildOrigin = FVector3f::ZeroVector;
		float BuildLength = 0.f;
		bool bBuildGrid = false;
		TArray<FChunkScratch> Scratch;

		TArray<FVector3f> OutPoints;
		FBox3f OutBounds = FBox3f(ForceInit);
		FGroupStats Stats;
		/** FSolverOverrides::bDebug: the contexts' BodyHits summed, and per strand and node (strand by strand) whether a body pushed it this frame */
		TArray<int32> DebugBodyHits;
		TArray<uint8> DebugNodeHits;
		/** FSolverOverrides::bDebug: per strand and node the distance the node keeps from its nearest body this frame (under 0: that deep inside it) */
		TArray<float> DebugNodeDepth;
	};
}
