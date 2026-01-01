#include "MwhHairSimComponent.h"

#include "Components/SkinnedMeshComponent.h"
#include "Engine/SkinnedAsset.h"
#include "Engine/World.h"
#include "GameFramework/WorldSettings.h"
#include "GroomAsset.h"
#include "GroomBindingAsset.h"
#include "GroomCacheData.h"
#include "GroomComponent.h"
#include "GroomInstance.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/App.h"
#include "MwhHairSimAsset.h"
#include "MwhHairSimQuality.h"
#include "MwhHairSimulation.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "RenderGraphResources.h"
#include "RenderingThread.h"
#include "Rendering/SkeletalMeshLODRenderData.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "Tasks/Task.h"

#include <atomic>
#include <cstdio>

DEFINE_LOG_CATEGORY_STATIC(LogMwhHairSim, Log, All);

namespace
{
	TAutoConsoleVariable<int32> CVarEnable(TEXT("mwh.HairSim.Enable"), 1,
		TEXT("Simulate grooms that have a UMwhHairSimComponent on the CPU (0: off, the grooms show their rest guides)"));
	TAutoConsoleVariable<int32> CVarMode(TEXT("mwh.HairSim.Mode"), 0,
		TEXT("0: the solver. 1: the kinematic pose only (every node where the head puts it). 2: an analytic wave on the kinematic pose (feed test)."));
	TAutoConsoleVariable<int32> CVarSubSteps(TEXT("mwh.HairSim.SubSteps"), 0, TEXT("Sub-steps per 1/24 s instead of the groom asset's (0: the asset's)"));
	TAutoConsoleVariable<int32> CVarIterations(TEXT("mwh.HairSim.Iterations"), 0, TEXT("Constraint iterations per sub-step instead of the groom asset's (0: the asset's)"));
	TAutoConsoleVariable<int32> CVarTasks(TEXT("mwh.HairSim.Tasks"), 12, TEXT("Tasks that solve a groom at once, at most (read when a simulation starts)"));
	TAutoConsoleVariable<int32> CVarViscosity(TEXT("mwh.HairSim.Viscosity"), 1, TEXT("The velocity grid of the groom's strands viscosity (0: off)"));
	TAutoConsoleVariable<int32> CVarCollision(TEXT("mwh.HairSim.Collision"), 1, TEXT("Collision with the physics asset's bodies and the host's capsules (0: off)"));
	// (1 and NearestPerStep 1 again since cycle 6, with mwh.Hair.SkinSpheres 2: the first release had 0, 0 and 1, the cycle-4 hair, because cycle 5's rules threw long
	// hair up over the shoulders of average and slim bodies. What threw it was neither rule: the skin spheres stood centimetres out of the skin beside their points
	// (mwh.Hair.SkinFit) and every node kept its groomed distance from them (mwh.HairSim.HostContact). Docs/CYCLE6.md, Tissue and hair)
	TAutoConsoleVariable<int32> CVarSkinKeepsOut(TEXT("mwh.HairSim.SkinKeepsOut"), 1,
		TEXT("A hair node inside one of the skin's spheres has the nearest of them as its collision body and keeps no depth there (0: its body is the one it is deepest in, often a capsule under the skin where it keeps up to 1 cm of depth)"));
	TAutoConsoleVariable<int32> CVarNearestPerStep(TEXT("mwh.HairSim.NearestPerStep"), 1,
		TEXT("A hair node that has moved more than half a centimetre within a frame takes its nearest collision body again at the next sub-step (0: once a frame, as the groom solver does)"));
	TAutoConsoleVariable<float> CVarHostContact(TEXT("mwh.HairSim.HostContact"), 0.3f,
		TEXT("The most a hair node keeps from a body of the body under the head (its skin spheres and capsules), in cm: the hair lies on the body as it is. Under 0: the groom "
			"solver's rule there too (a node keeps the distance it has in the groomed rest shape, up to the groom's collision radius: 5 and 10 cm on the long grooms, which held "
			"long hair centimetres off a slim body's shoulders and back)"));
	TAutoConsoleVariable<int32> CVarPoseStep(TEXT("mwh.HairSim.PoseStep"), 1,
		TEXT("1 (the default): the head's pose a frame shows is the one the frame before's time step made, and the solver gets that time step with it. 0: this frame's (after a long "
			"frame the next, short one showed the long frame's way, and the head's speed read several times too high for a frame)"));
	TAutoConsoleVariable<int32> CVarRestUpright(TEXT("mwh.HairSim.RestUpright"), 1,
		TEXT("The shape the hair rests in is taken with the head in its reference pose, whatever pose it is reset in (0: in the pose of the reset: hair put on while a clip bends the "
			"head then rests centimetres off to one side)"));
	TAutoConsoleVariable<int32> CVarResetOnce(TEXT("mwh.HairSim.ResetOnce"), 1,
		TEXT("A reset of the hair works out its rest state once (0: on each of the reset's five frames, a hitch each time a face edit is let go)"));
	TAutoConsoleVariable<float> CVarMendCaught(TEXT("mwh.HairSim.MendCaught"), 0.15f,
		TEXT("A strand that hangs over two sides of the neck or a shoulder, drawn out between them, for this long (s) is laid along one side; a clip switch lays the strands it put into "
			"the body at once (0: they stay so until the hair is reset)"));
	TAutoConsoleVariable<int32> CVarNewBodiesStill(TEXT("mwh.HairSim.NewBodiesStill"), 1,
		TEXT("When the list of the body's collision spheres changes, one that is new at its place in the list starts where it is (0: from where the sphere before it in the list was, "
			"swept through the hair within a frame)"));
	TAutoConsoleVariable<int32> CVarJumpByRate(TEXT("mwh.HairSim.JumpByRate"), 1,
		TEXT("Pose jumps are told from a fast clip's own motion: the limits go with its play rate, a jump is at least 1.5 cm, and the frame after one is not judged (0: the same "
			"limits at every rate, which took a fast Run for a chain of jumps and held the hair stiff)"));
	TAutoConsoleVariable<int32> CVarNearestGrid(TEXT("mwh.HairSim.NearestGrid"), 1,
		TEXT("A node's nearest collision body is searched through a grid over the hair (0: among every body, as the groom solver does: the same body either way, at a higher cost)"));
	TAutoConsoleVariable<int32> CVarCapsules(TEXT("mwh.HairSim.Capsules"), 1,
		TEXT("Collision with the capsules the host gave besides the physics asset's bodies: the body under the head (0: off)"));
	TAutoConsoleVariable<int32> CVarDebug(TEXT("mwh.HairSim.Debug"), 0, TEXT("Log the solver's numbers every this many frames (0: never)"));
	TAutoConsoleVariable<int32> CVarDump(TEXT("mwh.HairSim.Dump"), 0,
		TEXT("A test (with mwh.HairSim.Debug): a new number writes the solved and then the kinematic guide points to Saved/MwhP2/hairpts_<asset>_<number>_<group>.bin, the curves' offsets beside it"));
	TAutoConsoleVariable<int32> CVarProfile(TEXT("mwh.HairSim.Profile"), 0,
		TEXT("Measure the CPU time of the solver's parts (FMwhHairSimStats::ProfileMs; logged with mwh.HairSim.Debug)"));

	/** The longest frame the solver is told of (s): Niagara gives the groom solver no more than its MaxDeltaTimePerTick */
	constexpr float MaxDeltaTime = 0.125f;
	TAutoConsoleVariable<float> CVarTestSlowdown(TEXT("mwh.HairSim.TestSlowdown"), 1.f,
		TEXT("A test of the quality ladder: every solve takes this many times its wall time, as on a machine that much slower (1: as it is)"));
	TAutoConsoleVariable<int32> CVarFeed(TEXT("mwh.HairSim.Feed"), 1,
		TEXT("Give the solved guides to the groom (0: solve only, the groom keeps its own guides; for measurements against the engine's)"));
	TAutoConsoleVariable<float> CVarBendScale(TEXT("mwh.HairSim.BendScale"), 1.f, TEXT("A scale on every group's Bend Stiffness (1: the asset's; a test)"));
	TAutoConsoleVariable<float> CVarBendDampingScale(TEXT("mwh.HairSim.BendDampingScale"), 1.f, TEXT("A scale on every group's Bend Damping (1: the asset's; a test)"));
	TAutoConsoleVariable<float> CVarViscosityScale(TEXT("mwh.HairSim.ViscosityScale"), 1.f,
		TEXT("A scale on every group's Strands Viscosity, the velocity grid's pull of a strand to the hair about it (1: the asset's; at most 1 per strand)"));
	TAutoConsoleVariable<float> CVarMakeup(TEXT("mwh.HairSim.Makeup"), 1.f,
		TEXT("0 to 1: each strand's bend stiffness and the velocity grid's pull on it follow what it is made of (its length against its stiffness, the density of the hair about it); "
			"0: every strand as its groom asset's group, as the Creator's solver runs it (FMwhHairSimSettings::Makeup)"));
	TAutoConsoleVariable<float> CVarMakeupLength(TEXT("mwh.HairSim.MakeupLength"), 30.f,
		TEXT("The makeup: a strand that a motion bends less than one this long (cm) of 0.1 GPa bend stiffness is softened to it (down to 5 % of its own)"));
	TAutoConsoleVariable<float> CVarMakeupRodsFloor(TEXT("mwh.HairSim.MakeupRodsFloor"), 1.f,
		TEXT("The makeup: the same for the rods solver's grooms, which have no gravity preloading to keep a softer strand's groomed shape (1: not softened)"));
	TAutoConsoleVariable<int32> CVarRodsAsSprings(TEXT("mwh.HairSim.RodsAsSprings"), 1,
		TEXT("A groom made for the rods solver runs on the springs solver, with the makeup and the gravity preloading that keeps its groomed shape (1, default; 0: the rods solver, as the Creator)"));
	/** A line for the page's console (the test tools read it): a Shipping build has no log, so on the web it is written out as the game's own lines are */
	void PageLine(const FString& Text)
	{
#if NO_LOGGING
#if PLATFORM_WASM
		printf("%s\n", TCHAR_TO_UTF8(*Text));
		fflush(stdout);
#endif
#else
		UE_LOGF(LogMwhHairSim, Display, "%ls", *Text);
#endif
	}

	/**
	 * The inverse reference matrices the GPU skins a mesh component with: its reference pose override where it has one of the
	 * asset's size (as the skinning does, SkeletalRender.cpp), else the asset's
	 */
	TConstArrayView<FMatrix44f> SkinningRefBasesInv(const USkinnedMeshComponent& Mesh)
	{
		const TArray<FMatrix44f>& FromAsset = Mesh.GetSkinnedAsset()->GetRefBasesInvMatrix();
		const FSkelMeshRefPoseOverride* Override = Mesh.GetRefPoseOverride().Get();
		return Override && Override->RefBasesInvMatrix.Num() == FromAsset.Num() ? MakeArrayView(Override->RefBasesInvMatrix) : MakeArrayView(FromAsset);
	}

	/** Render thread: the groom's instances go back to their own guides */
	void EnqueueDetach(TArray<TRefCountPtr<FHairGroupInstance>> Instances, TSharedPtr<IGroomCacheBuffers, ESPMode::ThreadSafe> Feed)
	{
		ENQUEUE_RENDER_COMMAND(MwhHairSimDetach)([Instances = MoveTemp(Instances), Feed = MoveTemp(Feed)](FRHICommandListImmediate&)
			{
				for (const TRefCountPtr<FHairGroupInstance>& Instance : Instances)
				{
					if (Instance && Instance->Debug.GroomCacheBuffers == Feed)
					{
						Instance->Debug.GroomCacheBuffers.Reset();
						Instance->Debug.GroomCacheType = EGroomCacheType::None;
						Instance->Guides.bIsSimulationCacheEnable = false;
						if (Instance->HairGroupPublicData)
						{
							Instance->HairGroupPublicData->bIsSimulationCacheEnable = false;
						}
					}
				}
			});
	}
}

/**
 * The groom's guide-cache input, fed from memory: the current frame is the solver's last result, the next frame a constant
 * (the interpolation factor is 0), so one position buffer is uploaded per group and frame.
 */
class FMwhHairSimFeed : public IGroomCacheBuffers
{
public:
	virtual const FGroomCacheAnimationData& GetCurrentFrameBuffer() override { return Current; }
	virtual const FGroomCacheAnimationData& GetNextFrameBuffer() override { return Next; }
	virtual int32 GetCurrentFrameIndex() const override { return FrameIndex; }
	virtual int32 GetNextFrameIndex() const override { return FrameIndex; }
	virtual float GetInterpolationFactor() const override { return 0.f; }

	/** Render thread: takes a frame's points */
	void Update(FMwhHairSimFrame& Frame)
	{
		FScopeLock Lock(GetCriticalSection());
		const int32 NumGroups = Frame.Points.Num();
		if (Current.GroupsData.Num() != NumGroups)
		{
			Current.GroupsData.SetNum(NumGroups);
			Next.GroupsData.SetNum(NumGroups);
			Current.Attributes = Next.Attributes = EGroomCacheAttributes::Position;
			Current.Version = Next.Version = 0;
		}
		for (int32 Group = 0; Group < NumGroups; ++Group)
		{
			if (Frame.Points[Group].IsEmpty())
			{
				continue;
			}
			FGroomCacheGroupData& Now = Current.GroupsData[Group];
			FGroomCacheGroupData& Later = Next.GroupsData[Group];
			if (Later.VertexData.PointsPosition.Num() != Frame.Points[Group].Num())
			{
				Later.VertexData.PointsPosition = Frame.Points[Group];
				Later.VertexData.PositionBuffer = nullptr;
				Later.BoundingBox = Frame.Bounds[Group];
			}
			// (the frame keeps the array of the points before, for a later solve to fill: UMwhHairSimComponent reuses its frames)
			Swap(Now.VertexData.PointsPosition, Frame.Points[Group]);
			// (the engine keeps a frame's buffer once made: a new frame needs a new one)
			Now.VertexData.PositionBuffer = nullptr;
			Now.BoundingBox = Frame.Bounds[Group];
		}
		++FrameIndex;
	}

	/** Whether a group has points to give (render thread) */
	bool HasGroup(int32 Group) const
	{
		return Current.GroupsData.IsValidIndex(Group) && !Current.GroupsData[Group].VertexData.PointsPosition.IsEmpty();
	}

private:
	FGroomCacheAnimationData Current;
	FGroomCacheAnimationData Next;
	int32 FrameIndex = 0;
};

/** What a component keeps for the groom it drives */
struct FMwhHairSimRuntime
{
	TWeakObjectPtr<const UMwhHairSimAsset> Asset;
	TWeakObjectPtr<const USkinnedAsset> MeshAsset;
	TWeakObjectPtr<const UPhysicsAsset> PhysicsAsset;

	FMwhHairSimulation Simulation;
	UE::Tasks::FTask Task;
	TSharedPtr<FMwhHairSimFeed, ESPMode::ThreadSafe> Feed;
	/** The groom's instances seen on the last tick (a rebuilt one restarts the simulation) */
	TArray<TRefCountPtr<FHairGroupInstance>> Instances;
	/** The host's capsules as placed this tick (kept from tick to tick: no allocation) */
	TArray<FMwhHairSimCapsule> Placed;
	/** The frames the render thread is done with (their points given on): the next solves fill them again */
	FCriticalSection FramesLock;
	TArray<TSharedPtr<FMwhHairSimFrame, ESPMode::ThreadSafe>> FreeFrames;
	bool bAttached = false;
	bool bSimulated = false;
	/** The last finished solve's numbers (written by its task) */
	std::atomic<float> LastSolveMs{ 0.f };
	/** How long the render thread's feed command last waited for its solve (written on the render thread) */
	std::atomic<float> LastRenderWaitMs{ 0.f };
	std::atomic<float> LastSimulatedMs{ 0.f };
	std::atomic<float> LastMotionSpeed{ 0.f };
	std::atomic<float> LastMotionAcceleration{ 0.f };
	std::atomic<int32> PoseJumps{ 0 };
	std::atomic<int32> LastCollisions{ 0 };
	/** The strands hanging over two sides of a body, and all those laid anew so far (FMwhHairSimSettings::MendAfter) */
	std::atomic<int32> LastCaught{ 0 };
	std::atomic<int32> Laid{ 0 };
	std::atomic<int32> LastHome{ 0 };
	std::atomic<float> LastPhaseMs[FMwhHairSimFrame::NumPhases];
	std::atomic<float> LastProfileMs[FMwhHairSimulation::ProfileSections];
};

UMwhHairSimComponent::UMwhHairSimComponent()
{
	PrimaryComponentTick.bCanEverTick = true;
	PrimaryComponentTick.bStartWithTickEnabled = true;
	// after the target mesh's animation (a prerequisite is added too) and before the frame is sent to the renderer
	PrimaryComponentTick.TickGroup = TG_PostPhysics;
	bTickInEditor = true;
	bAutoActivate = true;
}

UMwhHairSimComponent::~UMwhHairSimComponent() = default;

void UMwhHairSimComponent::SetGroom(UGroomComponent* InGroom, UMwhHairSimAsset* InAsset)
{
	if (Groom == InGroom && SimAsset == InAsset)
	{
		return;
	}
	Detach();
	Groom = InGroom;
	SimAsset = InAsset;
	if (Groom)
	{
		AddTickPrerequisiteComponent(Groom);
		if (USkinnedMeshComponent* Mesh = Cast<USkinnedMeshComponent>(Groom->GetAttachParent()))
		{
			AddTickPrerequisiteComponent(Mesh);
		}
	}
}

void UMwhHairSimComponent::SetExternalAir(const FVector& WindCmPerSecond, float AirDragScale, float BendStiffnessScale, float BendDampingScale)
{
	ExternalWind = WindCmPerSecond;
	ExternalAirDragScale = FMath::Max(AirDragScale, 0.f);
	ExternalBendStiffnessScale = FMath::Max(BendStiffnessScale, 0.f);
	ExternalBendDampingScale = FMath::Max(BendDampingScale, 0.f);
}

void UMwhHairSimComponent::SetBodyCapsules(USkinnedMeshComponent* Body, TConstArrayView<FMwhHairSimBoneCapsule> Capsules, TConstArrayView<FName> ReplacedAssetBones)
{
	if (USkinnedMeshComponent* Before = CapsuleBody.Get(); Before && Before != Body)
	{
		RemoveTickPrerequisiteComponent(Before);
	}
	CapsuleBody = Body;
	BodyCapsules = Capsules;
	ReplacedBodyBones = ReplacedAssetBones;
	if (Body && !Capsules.IsEmpty())
	{
		// (their bones are read when this component ticks)
		AddTickPrerequisiteComponent(Body);
	}
}

void UMwhHairSimComponent::MoveTargetSpheres(TConstArrayView<FVector3f> Centres)
{
	int32 Next = 0;
	for (FMwhHairSimBoneCapsule& Capsule : BodyCapsules)
	{
		if (Capsule.bOnTarget && Centres.IsValidIndex(Next))
		{
			Capsule.A = Capsule.B = Centres[Next++];
		}
	}
}

void UMwhHairSimComponent::ResetSimulation()
{
	if (Runtime)
	{
		WaitForSolve();
		Runtime->Simulation.Reset();
	}
}

void UMwhHairSimComponent::SetTargetRestPositions(TConstArrayView<FVector3f> Lod0Positions)
{
	TargetRestPositions = Lod0Positions;
	if (Runtime)
	{
		WaitForSolve();
		Runtime->Simulation.SetTargetRestPositions(TargetRestPositions);
	}
}

void UMwhHairSimComponent::RefreshTargetReferencePose()
{
	USkinnedMeshComponent* Mesh = Groom ? Cast<USkinnedMeshComponent>(Groom->GetAttachParent()) : nullptr;
	if (Runtime && Mesh && Mesh->GetSkinnedAsset())
	{
		WaitForSolve();
		Runtime->Simulation.SetTargetReferencePose(SkinningRefBasesInv(*Mesh));
	}
}

void UMwhHairSimComponent::WaitForSolve()
{
	if (Runtime && Runtime->Task.IsValid())
	{
		Runtime->Task.Wait();
	}
}

bool UMwhHairSimComponent::GetFedPoints(int32 GroupIndex, TArray<FVector3f>& Out)
{
	if (!Runtime)
	{
		return false;
	}
	WaitForSolve();
	const TArray<FVector3f>* Points = Runtime->Simulation.GetPoints(GroupIndex);
	if (Points)
	{
		Out = *Points;
	}
	return Points != nullptr;
}

bool UMwhHairSimComponent::GetKinematicPoints(int32 GroupIndex, TArray<FVector3f>& Out)
{
	if (!Runtime)
	{
		return false;
	}
	WaitForSolve();
	return Runtime->Simulation.GetKinematicPoints(GroupIndex, Out);
}

FString UMwhHairSimComponent::DescribeMakeup(int32 GroupIndex)
{
	if (!Runtime)
	{
		return FString();
	}
	WaitForSolve();
	return Runtime->Simulation.DescribeMakeup(GroupIndex);
}

bool UMwhHairSimComponent::GetDebug(FMwhHairSimDebug& Out)
{
	USkinnedMeshComponent* Mesh = nullptr;
	if (!Runtime || !Runtime->bSimulated || !WantsToSimulate(Mesh))
	{
		return false;
	}
	WaitForSolve();
	// (where the bodies' bones are now, for each body's lag: the same reads as the tick's)
	TArray<FMwhHairSimCapsule> Now;
	PlaceCapsules(*Mesh, Now);
	Runtime->Simulation.GetDebug(Out, [Mesh](int32 Bone) { return Mesh->GetBoneTransform(Bone, FTransform::Identity); }, Now);
	return true;
}

void UMwhHairSimComponent::OnUnregister()
{
	Detach();
	Super::OnUnregister();
}

void UMwhHairSimComponent::Detach()
{
	if (!Runtime)
	{
		return;
	}
	WaitForSolve();
	if (Runtime->bAttached)
	{
		EnqueueDetach(MoveTemp(Runtime->Instances), Runtime->Feed);
	}
	// (a frame's render command may still hold the runtime: it is shared)
	Runtime.Reset();
	Stats = FMwhHairSimStats();
}

bool UMwhHairSimComponent::WantsToSimulate(USkinnedMeshComponent*& OutMesh) const
{
	OutMesh = nullptr;
	if (CVarEnable.GetValueOnGameThread() == 0 || !FApp::CanEverRender() || !Groom || !SimAsset || !SimAsset->IsUsable() || !Groom->IsRegistered())
	{
		return false;
	}
	if (Groom->GroomAsset != SimAsset->Groom || Groom->BindingAsset != SimAsset->Binding || int32(Groom->GetGroupCount()) != SimAsset->Groups.Num())
	{
		return false;
	}
	USkinnedMeshComponent* Mesh = Cast<USkinnedMeshComponent>(Groom->GetAttachParent());
	if (!Mesh || !Mesh->GetSkinnedAsset() || !Groom->IsVisible())
	{
		return false;
	}
	// the groom's LOD: the forced one, as the Creator's viewport sets it (0 when it is not forced)
	const int32 Lod = FMath::Max(Groom->GetForcedLOD(), 0);
	if (!SimAsset->SimulatesAtLOD(Lod))
	{
		return false;
	}
	OutMesh = Mesh;
	return true;
}

void UMwhHairSimComponent::PlaceCapsules(const USkinnedMeshComponent& Mesh, TArray<FMwhHairSimCapsule>& Placed) const
{
	Placed.Reset();
	// (FMwhHairStyle::Chest: the trunk's skin spheres carry a share of the groomed place of the hair that lies on them, and turn with their bones for it)
	const FMwhHairStyle PlacedStyle = FMwhHairStyle::FromConsole();
	const bool bCarry = PlacedStyle.bStyle && PlacedStyle.Chest > 0.f;
	const USkinnedMeshComponent* Body = CapsuleBody.IsValid() ? CapsuleBody.Get() : &Mesh;
	if (!BodyCapsules.IsEmpty() && CVarCapsules.GetValueOnGameThread() != 0 && Body->GetSkinnedAsset())
	{
		const FReferenceSkeleton& BodyBones = Body->GetSkinnedAsset()->GetRefSkeleton();
		const TConstArrayView<FMatrix44f> BodyRefInverse = SkinningRefBasesInv(*Body);
		const FTransform ToTarget = Body->GetComponentTransform().GetRelativeTransform(Mesh.GetComponentTransform());
		const TConstArrayView<FMatrix44f> TargetRefInverse = SkinningRefBasesInv(Mesh);
		for (const FMwhHairSimBoneCapsule& Capsule : BodyCapsules)
		{
			if (Capsule.bOnTarget)
			{
				// a sphere on the target mesh's skin (the face): skinned every frame as a vertex there is, from its centre in the reference pose
				FVector Centre = FVector::ZeroVector;
				float Sum = 0.f;
				for (int32 Influence = 0; Influence < int32(UE_ARRAY_COUNT(Capsule.TargetBones)); ++Influence)
				{
					const int32 TargetBone = Capsule.TargetBones[Influence];
					if (TargetBone >= 0 && TargetRefInverse.IsValidIndex(TargetBone) && Capsule.TargetWeights[Influence] > 0.f)
					{
						const FVector3f BoneLocal(TargetRefInverse[TargetBone].TransformPosition(Capsule.A));
						Centre += Mesh.GetBoneTransform(TargetBone, FTransform::Identity).TransformPosition(FVector(BoneLocal)) * Capsule.TargetWeights[Influence];
						Sum += Capsule.TargetWeights[Influence];
					}
				}
				if (Sum > 0.f && Capsule.Radius > 0.f)
				{
					FMwhHairSimCapsule& Out = Placed.AddDefaulted_GetRef();
					Out.Place = FTransform(Centre / Sum);
					Out.RestPlace = FTransform(FVector(Capsule.A));
					Out.Radius = Capsule.Radius;
					Out.RestDepth = Capsule.RestDepth;
					Out.Name = Capsule.Name.IsNone() ? Capsule.Bone : Capsule.Name;
				}
				continue;
			}
			if (Capsule.bSkinned)
			{
				// a sphere under the body's skin: its skin point and its centre go where the body's bones take them as vertices; the centre is then
				// set as far under the skin point as at rest (a blend of bones brings two points nearer)
				FVector Skin = FVector::ZeroVector, Centre = FVector::ZeroVector;
				float Sum = 0.f;
				// (cycle 8: the skin under it is moved by the body's soft tissue, in the reference pose as a morph target moves the vertex: the sphere goes along)
				const FVector3f Shift = CapsuleOffsets.IsValidIndex(Capsule.Offset) ? CapsuleOffsets[Capsule.Offset] : FVector3f::ZeroVector;
				for (int32 Influence = 0; Influence < int32(UE_ARRAY_COUNT(Capsule.TargetBones)); ++Influence)
				{
					const int32 SkinBone = Capsule.TargetBones[Influence];
					if (SkinBone >= 0 && BodyRefInverse.IsValidIndex(SkinBone) && Capsule.TargetWeights[Influence] > 0.f)
					{
						const FTransform Now = Body->GetBoneTransform(SkinBone, FTransform::Identity);
						Skin += Now.TransformPosition(FVector(FVector3f(BodyRefInverse[SkinBone].TransformPosition(Capsule.A + Shift)))) * Capsule.TargetWeights[Influence];
						Centre += Now.TransformPosition(FVector(FVector3f(BodyRefInverse[SkinBone].TransformPosition(Capsule.B + Shift)))) * Capsule.TargetWeights[Influence];
						Sum += Capsule.TargetWeights[Influence];
					}
				}
				if (Sum > 0.f && Capsule.Radius > 0.f)
				{
					Skin /= Sum;
					Centre /= Sum;
					FMwhHairSimCapsule& Out = Placed.AddDefaulted_GetRef();
					// (a sphere that carries hair turns as its first bone has turned from the reference pose: what lies on it goes round with the trunk)
					FQuat Turned = FQuat::Identity;
					if (bCarry && Capsule.bCarries && BodyRefInverse.IsValidIndex(Capsule.TargetBones[0]))
					{
						Turned = (Body->GetBoneTransform(Capsule.TargetBones[0], FTransform::Identity).GetRotation()
							* FTransform(FMatrix(BodyRefInverse[Capsule.TargetBones[0]]).Inverse()).GetRotation().Inverse()).GetNormalized();
					}
					Out.Place = FTransform(Turned, Skin + (Centre - Skin).GetSafeNormal() * double(FVector3f::Dist(Capsule.A, Capsule.B))) * ToTarget;
					Out.RestPlace = FTransform(FVector(Capsule.B)) * ToTarget;
					Out.Radius = Capsule.Radius;
					Out.bSkin = Capsule.bSkin;
					Out.bCarries = Capsule.bCarries;
					Out.RestDepth = Capsule.RestDepth;
					Out.Name = Capsule.Name.IsNone() ? Capsule.Bone : Capsule.Name;
				}
				continue;
			}
			const int32 Bone = BodyBones.FindBoneIndex(Capsule.Bone);
			if (Bone == INDEX_NONE || !BodyRefInverse.IsValidIndex(Bone) || Capsule.Radius <= 0.f)
			{
				continue;
			}
			// (a capsule lies along its own Z axis)
			const FVector Axis(Capsule.B - Capsule.A);
			const double Length = Axis.Size();
			const FTransform Local(Length > 1.e-4 ? FRotationMatrix::MakeFromZ(Axis).ToQuat() : FQuat::Identity, FVector(Capsule.A + Capsule.B) * 0.5);
			FMwhHairSimCapsule& Out = Placed.AddDefaulted_GetRef();
			Out.Place = Local * Body->GetBoneTransform(Bone, FTransform::Identity) * ToTarget;
			if (CapsuleOffsets.IsValidIndex(Capsule.Offset))
			{
				// (cycle 8: a capsule that stands for a soft region, a breast's ball, goes where the tissue is: the offset is in the body's component space)
				Out.Place.AddToTranslation(ToTarget.TransformVector(FVector(CapsuleOffsets[Capsule.Offset])));
			}
			Out.RestPlace = Local * FTransform(FMatrix(BodyRefInverse[Bone]).Inverse()) * ToTarget;
			Out.Radius = Capsule.Radius;
			Out.Length = float(Length);
			Out.bSkin = Capsule.bSkin;
			Out.bCarries = Capsule.bCarries;
			Out.Name = Capsule.Name.IsNone() ? Capsule.Bone : Capsule.Name;
		}
	}
}

void UMwhHairSimComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);
	const double TickStart = FPlatformTime::Seconds();
	USkinnedMeshComponent* Mesh = nullptr;
	if (!WantsToSimulate(Mesh))
	{
		Detach();
		return;
	}
	const USkinnedAsset* MeshAsset = Mesh->GetSkinnedAsset();
	const UPhysicsAsset* Physics = MeshAsset->GetPhysicsAsset();
	if (Runtime && (Runtime->Asset.Get() != SimAsset.Get() || Runtime->MeshAsset.Get() != MeshAsset || Runtime->PhysicsAsset.Get() != Physics))
	{
		Detach();
	}

	// ---- once per groom, asset and mesh: the solver's constant data
	if (!Runtime)
	{
		Runtime = MakeShared<FMwhHairSimRuntime, ESPMode::ThreadSafe>();
		Runtime->Asset = SimAsset;
		Runtime->MeshAsset = MeshAsset;
		Runtime->PhysicsAsset = Physics;
		Runtime->Feed = MakeShared<FMwhHairSimFeed, ESPMode::ThreadSafe>();
		Runtime->bSimulated = Runtime->Simulation.Init(*SimAsset, *MeshAsset, Physics, LocalBone, CVarTasks.GetValueOnGameThread());
		// (the mesh as the GPU skins it: a reference pose override set on the component counts)
		Runtime->Simulation.SetTargetReferencePose(SkinningRefBasesInv(*Mesh));
		if (!TargetRestPositions.IsEmpty())
		{
			Runtime->Simulation.SetTargetRestPositions(TargetRestPositions);
		}
		const FMwhHairSimulation& Sim = Runtime->Simulation;
		Stats = FMwhHairSimStats();
		Stats.Groups = Sim.NumSimulatedGroups();
		Stats.Strands = Sim.NumStrands();
		Stats.Nodes = Sim.NumNodes();
		Stats.Points = Sim.NumPoints();
		UE_LOGF(LogMwhHairSim, Display, "MWHHAIR %ls on %ls: groups=%d strands=%d nodes=%d points=%d bones=%d bodies=%d",
			*SimAsset->GetName(), *Mesh->GetName(), Stats.Groups, Stats.Strands, Stats.Nodes, Stats.Points, SimAsset->BoneNames.Num(), Sim.NumBodies());
	}
	FMwhHairSimRuntime& R = *Runtime;
	if (!R.bSimulated)
	{
		return;
	}
	// one solve at a time: the last frame's has long ended unless the frame was very short
	WaitForSolve();

	// ---- the groom's instances: a rebuilt one (new groom, binding, LOD or cards setting) restarts the simulation
	TArray<TRefCountPtr<FHairGroupInstance>, TInlineAllocator<4>> Instances;
	bool bSameInstances = SimAsset->Groups.Num() == R.Instances.Num();
	for (int32 Group = 0; Group < SimAsset->Groups.Num(); ++Group)
	{
		FHairGroupInstance* Instance = Groom->GetGroupInstance(Group);
		if (!Instance)
		{
			return;
		}
		bSameInstances = bSameInstances && R.Instances[Group] == Instance;
		Instances.Add(Instance);
	}
	if (!bSameInstances)
	{
		R.Simulation.Reset();
		R.Instances.Reset();
		R.Instances.Append(Instances);
	}

	// ---- the pose of the bones the groom depends on, then the solve on workers
	const bool bFeed = CVarFeed.GetValueOnGameThread() != 0;
	FMwhHairSimSettings Settings;
	Settings.SubSteps = CVarSubSteps.GetValueOnGameThread();
	Settings.Iterations = CVarIterations.GetValueOnGameThread();
	Settings.Mode = CVarMode.GetValueOnGameThread();
	Settings.bViscosity = CVarViscosity.GetValueOnGameThread() != 0;
	Settings.bCollision = CVarCollision.GetValueOnGameThread() != 0;
	Settings.ExternalWind = FVector3f(ExternalWind);
	Settings.AirDragScale = ExternalAirDragScale;
	Settings.BendStiffnessScale = ExternalBendStiffnessScale * FMath::Max(CVarBendScale.GetValueOnGameThread(), 0.f);
	Settings.BendDampingScale = ExternalBendDampingScale * FMath::Max(CVarBendDampingScale.GetValueOnGameThread(), 0.f);
	Settings.ViscosityScale = FMath::Max(CVarViscosityScale.GetValueOnGameThread(), 0.f);
	Settings.Makeup = FMath::Clamp(CVarMakeup.GetValueOnGameThread(), 0.f, 1.f);
	Settings.MakeupLength = CVarMakeupLength.GetValueOnGameThread();
	Settings.MakeupRodsFloor = CVarMakeupRodsFloor.GetValueOnGameThread();
	Settings.bRodsAsSprings = CVarRodsAsSprings.GetValueOnGameThread() != 0;
	Settings.bProfile = CVarProfile.GetValueOnGameThread() != 0;
	Settings.bDebug = bDebug;
	Settings.bNearestGrid = CVarNearestGrid.GetValueOnGameThread() != 0;
	Settings.bSkinKeepsOut = CVarSkinKeepsOut.GetValueOnGameThread() != 0;
	Settings.HostContact = CVarHostContact.GetValueOnGameThread();
	Settings.bNearestPerStep = CVarNearestPerStep.GetValueOnGameThread() != 0;
	Settings.bRestUpright = CVarRestUpright.GetValueOnGameThread() != 0;
	Settings.bResetOnce = CVarResetOnce.GetValueOnGameThread() != 0;
	Settings.MendAfter = FMath::Max(CVarMendCaught.GetValueOnGameThread(), 0.f);
	Settings.bNewBodiesStill = CVarNewBodiesStill.GetValueOnGameThread() != 0;
	Settings.bJumpByRate = CVarJumpByRate.GetValueOnGameThread() != 0;
	Settings.TimeScale = TimeScale;
	Settings.bPoseSet = PoseSetFrames > 0;
	Settings.Style = FMwhHairStyle::FromConsole();
	Settings.Style.bGoalFromRoot = bGoalFromRoot;
	// (the quality ladder: the groom's own settings unless the solver holds the frames back)
	Stats.Quality = FMwhHairSimQuality::Get().Report(R.LastSolveMs.load(std::memory_order_relaxed),
		bFeed ? R.LastRenderWaitMs.load(std::memory_order_relaxed) : 0.f);
	FMwhHairSimQuality::Apply(Stats.Quality, Settings);
	R.Simulation.SetSettings(Settings);
	const float TimeDilation = GetWorld() && GetWorld()->GetWorldSettings() ? GetWorld()->GetWorldSettings()->GetEffectiveTimeDilation() : 1.f;
	// (the frame's time as the groom solver gets it: Niagara clamps its systems' time step)
	// (and the pose's own time step: mwh.HairSim.PoseStep)
	const float SolverDeltaTime = FMath::Min(CVarPoseStep.GetValueOnGameThread() != 0 && LastTickDeltaTime > 0.f ? LastTickDeltaTime : DeltaTime, MaxDeltaTime);
	LastTickDeltaTime = DeltaTime;
	// ---- the host's capsules, where their bones are now (in the target mesh's component space)
	TArray<FMwhHairSimCapsule>& Placed = R.Placed;
	PlaceCapsules(*Mesh, Placed);
	R.Simulation.SetReplacedBones(ReplacedBodyBones);
	R.Simulation.SetCapsules(Placed);
	const bool bPose = R.Simulation.SetPose([Mesh](int32 Bone) { return Mesh->GetBoneTransform(Bone, FTransform::Identity); },
		Mesh->GetComponentTransform(), SolverDeltaTime, TimeDilation, TeleportDistance);
	if (!bPose)
	{
		// a paused world: the groom keeps the last frame's guides
		return;
	}
	PoseSetFrames = FMath::Max(PoseSetFrames - 1, 0);
	// (a frame the render thread is done with, its arrays as large as the solve needs; a new one while none has come back)
	TSharedPtr<FMwhHairSimFrame, ESPMode::ThreadSafe> Frame;
	{
		FScopeLock Lock(&R.FramesLock);
		if (!R.FreeFrames.IsEmpty())
		{
			Frame = R.FreeFrames.Pop(EAllowShrinking::No);
		}
	}
	if (!Frame)
	{
		Frame = MakeShared<FMwhHairSimFrame, ESPMode::ThreadSafe>();
	}
	TSharedPtr<FMwhHairSimRuntime, ESPMode::ThreadSafe> Shared = Runtime;
	const float TestSlowdown = CVarTestSlowdown.GetValueOnGameThread();
	R.Task = UE::Tasks::Launch(TEXT("MwhHairSimFrame"), [Shared, Frame, TestSlowdown]()
		{
			Shared->Simulation.Solve(*Frame);
			if (Frame->BadPoints > 0)
			{
				static std::atomic<double> LastSaid{ 0.0 };
				if (FPlatformTime::Seconds() - LastSaid.load(std::memory_order_relaxed) > 1.0)
				{
					LastSaid.store(FPlatformTime::Seconds(), std::memory_order_relaxed);
					PageLine(FString::Printf(TEXT("UE_RUN MWH_HAIRSIM_BAD_POINT points=%d %s"), Frame->BadPoints, *Frame->FirstBad));
				}
			}
			if (TestSlowdown > 1.f)
			{
				// (a slower machine, for a test: the solve ends that much later)
				const double ExtraMs = Frame->SolveMs * double(TestSlowdown - 1.f);
				const double Until = FPlatformTime::Seconds() + ExtraMs / 1000.0;
				while (FPlatformTime::Seconds() < Until)
				{
				}
				Frame->SolveMs += ExtraMs;
			}
			Shared->LastSolveMs.store(float(Frame->SolveMs), std::memory_order_relaxed);
			Shared->LastSimulatedMs.store(Frame->SimulatedMs, std::memory_order_relaxed);
			Shared->LastMotionSpeed.store(Frame->MotionSpeed, std::memory_order_relaxed);
			Shared->LastMotionAcceleration.store(Frame->MotionAcceleration, std::memory_order_relaxed);
			if (Frame->bPoseJump)
			{
				Shared->PoseJumps.fetch_add(1, std::memory_order_relaxed);
			}
			Shared->LastCollisions.store(Frame->Collisions, std::memory_order_relaxed);
			Shared->LastCaught.store(Frame->Caught, std::memory_order_relaxed);
			Shared->LastHome.store(Frame->Home, std::memory_order_relaxed);
			Shared->Laid.fetch_add(Frame->Laid, std::memory_order_relaxed);
			for (int32 Phase = 0; Phase < FMwhHairSimFrame::NumPhases; ++Phase)
			{
				Shared->LastPhaseMs[Phase].store(float(Frame->PhaseMs[Phase]), std::memory_order_relaxed);
			}
			for (int32 Section = 0; Section < FMwhHairSimulation::ProfileSections; ++Section)
			{
				Shared->LastProfileMs[Section].store(Frame->ProfileMs[Section], std::memory_order_relaxed);
			}
		});

	// ---- the render thread takes the result before the frame's hair update (it waits for the solve: no frame of delay)
	if (bFeed)
	{
		ENQUEUE_RENDER_COMMAND(MwhHairSimFeed)([Task = R.Task, Feed = R.Feed, Frame, Shared, Instances = MoveTemp(Instances)](FRHICommandListImmediate&) mutable
			{
				const double WaitStart = FPlatformTime::Seconds();
				Task.Wait();
				Shared->LastRenderWaitMs.store(float((FPlatformTime::Seconds() - WaitStart) * 1000.0), std::memory_order_relaxed);
				Feed->Update(*Frame);
				const TSharedPtr<IGroomCacheBuffers, ESPMode::ThreadSafe> Buffers = Feed;
				for (int32 Group = 0; Group < Instances.Num(); ++Group)
				{
					FHairGroupInstance* Instance = Instances[Group];
					if (!Feed->HasGroup(Group) || !Instance->Guides.IsValid() || !Instance->HairGroupPublicData)
					{
						continue;
					}
					// what UGroomComponent::SetGroomCache sets for a guide cache: the guides come from the cache's buffers
					Instance->Debug.GroomCacheBuffers = Buffers;
					Instance->Debug.GroomCacheType = EGroomCacheType::Guides;
					Instance->HairGroupPublicData->bIsSimulationCacheEnable = true;
					Instance->Guides.bIsSimulationCacheEnable = true;
				}
				FScopeLock Lock(&Shared->FramesLock);
				Shared->FreeFrames.Add(MoveTemp(Frame));
			});
		R.bAttached = true;
	}
	else if (R.bAttached)
	{
		// solve only: the groom goes back to its own guides
		EnqueueDetach(R.Instances, R.Feed);
		R.bAttached = false;
	}

	// ---- numbers (the solve's are those of the frame before: this frame's is running)
	Stats.bFeeding = bFeed;
	++Stats.Frames;
	Stats.GameThreadMs = float((FPlatformTime::Seconds() - TickStart) * 1000.0);
	Stats.SolveMs = R.LastSolveMs.load(std::memory_order_relaxed);
	Stats.RenderWaitMs = R.LastRenderWaitMs.load(std::memory_order_relaxed);
	Stats.SimulatedMs = R.LastSimulatedMs.load(std::memory_order_relaxed);
	Stats.MotionSpeed = R.LastMotionSpeed.load(std::memory_order_relaxed);
	Stats.MotionAcceleration = R.LastMotionAcceleration.load(std::memory_order_relaxed);
	Stats.PoseJumps = R.PoseJumps.load(std::memory_order_relaxed);
	Stats.Home = R.LastHome.load(std::memory_order_relaxed);
	Stats.Collisions = R.LastCollisions.load(std::memory_order_relaxed);
	Stats.Bodies = R.Simulation.NumBodies();
	Stats.Capsules = R.Simulation.NumCapsules();
	static_assert(UE_ARRAY_COUNT(Stats.PhaseMs) == FMwhHairSimFrame::NumPhases && UE_ARRAY_COUNT(Stats.ProfileMs) == FMwhHairSimulation::ProfileSections, "the stats follow the solver's phases and parts");
	for (int32 Phase = 0; Phase < FMwhHairSimFrame::NumPhases; ++Phase)
	{
		Stats.PhaseMs[Phase] = R.LastPhaseMs[Phase].load(std::memory_order_relaxed);
	}
	for (int32 Section = 0; Section < FMwhHairSimulation::ProfileSections; ++Section)
	{
		Stats.ProfileMs[Section] = Settings.bProfile ? R.LastProfileMs[Section].load(std::memory_order_relaxed) : 0.f;
	}
	const int32 DebugEvery = CVarDebug.GetValueOnGameThread();
	if (DebugEvery > 0 && (Stats.Frames % DebugEvery) == 0)
	{
		// (waits for this frame's solve: a debug read)
		R.Task.Wait();
		Stats.SubSteps = R.Simulation.LastSubSteps();
		Stats.Iterations = R.Simulation.LastIterations();
		if (const int32 Dump = CVarDump.GetValueOnGameThread(); Dump > 0 && Dump != Dumped)
		{
			Dumped = Dump;
			for (int32 Group = 0; Group < SimAsset->Groups.Num(); ++Group)
			{
				const TArray<FVector3f>* Solved = R.Simulation.GetPoints(Group);
				TArray<FVector3f> Kinematic;
				if (!Solved || !R.Simulation.GetKinematicPoints(Group, Kinematic))
				{
					continue;
				}
				TArray<FVector3f> Both = *Solved;
				Both.Append(Kinematic);
				const TArray<int32>& Offsets = SimAsset->Groups[Group].CurveOffsets;
				const FString File = FPaths::ProjectSavedDir() / TEXT("MwhP2") / FString::Printf(TEXT("hairpts_%s_%d_%d.bin"), *SimAsset->GetName(), Dump, Group);
				FFileHelper::SaveArrayToFile(TArrayView<const uint8>(reinterpret_cast<const uint8*>(Both.GetData()), Both.Num() * int32(sizeof(FVector3f))), *File);
				FFileHelper::SaveArrayToFile(TArrayView<const uint8>(reinterpret_cast<const uint8*>(Offsets.GetData()), Offsets.Num() * int32(sizeof(int32))), *(File + TEXT(".offsets")));
			}
			UE_LOGF(LogMwhHairSim, Display, "MWHHAIR dump %d", Dump);
		}
		// (with mwh.HairSim.Profile: where the solve before this one spent its CPU time, summed over its tasks)
		const float* P = Stats.ProfileMs;
		const FString Profile = Settings.bProfile ? FString::Printf(TEXT(" profile_ms targets=%.3f grid_read=%.3f nearest=%.3f constraints=%.3f collision_points=%.3f grid_write=%.3f points=%.3f"),
			P[0], P[1], P[2], P[3], P[4], P[5], P[6]) : FString();
		UE_LOGF(LogMwhHairSim, Display, "MWHHAIR %ls frame=%lld dt=%.6f steps=%d iterations=%d solve_ms=%.3f game_ms=%.3f collisions=%d mode=%d quality=%d speed=%.2f accel=%.1f jumps=%d render_wait_ms=%.3f caught=%d laid=%d%ls",
			*SimAsset->GetName(), Stats.Frames, DeltaTime, Stats.SubSteps, Stats.Iterations, R.LastSolveMs.load(), Stats.GameThreadMs, R.LastCollisions.load(), Settings.Mode,
			Stats.Quality, R.LastMotionSpeed.load(), R.LastMotionAcceleration.load(), R.PoseJumps.load(), Stats.RenderWaitMs, R.LastCaught.load(), R.Laid.load(), *Profile);
	}
}
