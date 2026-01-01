#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "MwhHairSimAsset.generated.h"

class UGroomAsset;
class UGroomBindingAsset;

/** The groom solvers a group can ask for (the values of EGroomNiagaraSolvers) */
UENUM()
enum class EMwhHairSolver : uint8
{
	None = 0,
	CosseratRods = 2,
	AngularSprings = 4,
	Custom = 8
};

/**
 * One hair group of a groom, as the solver needs it: the group's physics settings (FHairGroupsPhysics, its curves sampled
 * at the strand's nodes), its guides at rest, and how the guides sit on the target mesh (the binding's root triangles and
 * its RBF samples, for the target mesh's LOD 0).
 */
USTRUCT()
struct MWHHAIRSIM_API FMwhHairSimGroup
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, Category = "Group")
	int32 GroupIndex = 0;

	// ---- solver settings (FHairSolverSettings)
	/** The asset's Enable Simulation */
	UPROPERTY(VisibleAnywhere, Category = "Solver")
	bool bEnableSimulation = false;

	UPROPERTY(VisibleAnywhere, Category = "Solver")
	EMwhHairSolver Solver = EMwhHairSolver::None;

	/** Per groom LOD: whether the asset simulates there (the LOD's override, or Auto with Enable Simulation) */
	UPROPERTY(VisibleAnywhere, Category = "Solver")
	TArray<bool> LODSimulation;

	UPROPERTY(VisibleAnywhere, Category = "Solver")
	int32 SubSteps = 5;

	UPROPERTY(VisibleAnywhere, Category = "Solver")
	int32 IterationCount = 5;

	UPROPERTY(VisibleAnywhere, Category = "Solver")
	float GravityPreloading = 0.f;

	// ---- external forces (FHairExternalForces)
	UPROPERTY(VisibleAnywhere, Category = "Forces")
	FVector3f GravityVector = FVector3f(0.f, 0.f, -981.f);

	UPROPERTY(VisibleAnywhere, Category = "Forces")
	float AirDrag = 0.1f;

	UPROPERTY(VisibleAnywhere, Category = "Forces")
	FVector3f AirVelocity = FVector3f::ZeroVector;

	// ---- material constraints (FHairMaterialConstraints); stiffnesses in GPa as in the asset
	UPROPERTY(VisibleAnywhere, Category = "Bend")
	bool bSolveBend = true;

	UPROPERTY(VisibleAnywhere, Category = "Bend")
	bool bProjectBend = false;

	UPROPERTY(VisibleAnywhere, Category = "Bend")
	float BendDamping = 0.001f;

	UPROPERTY(VisibleAnywhere, Category = "Bend")
	float BendStiffness = 0.01f;

	UPROPERTY(VisibleAnywhere, Category = "Stretch")
	bool bSolveStretch = true;

	UPROPERTY(VisibleAnywhere, Category = "Stretch")
	bool bProjectStretch = false;

	UPROPERTY(VisibleAnywhere, Category = "Stretch")
	float StretchDamping = 0.001f;

	UPROPERTY(VisibleAnywhere, Category = "Stretch")
	float StretchStiffness = 1.f;

	UPROPERTY(VisibleAnywhere, Category = "Collision")
	bool bSolveCollision = true;

	UPROPERTY(VisibleAnywhere, Category = "Collision")
	bool bProjectCollision = true;

	UPROPERTY(VisibleAnywhere, Category = "Collision")
	float StaticFriction = 0.1f;

	UPROPERTY(VisibleAnywhere, Category = "Collision")
	float KineticFriction = 0.1f;

	UPROPERTY(VisibleAnywhere, Category = "Collision")
	float StrandsViscosity = 1.f;

	UPROPERTY(VisibleAnywhere, Category = "Collision")
	FIntVector GridDimension = FIntVector(30, 30, 30);

	UPROPERTY(VisibleAnywhere, Category = "Collision")
	float CollisionRadius = 0.1f;

	// ---- strands parameters (FHairStrandsParameters)
	/** Nodes per guide (2, 4, 8, 16 or 32) */
	UPROPERTY(VisibleAnywhere, Category = "Strands")
	int32 StrandsSize = 8;

	UPROPERTY(VisibleAnywhere, Category = "Strands")
	float StrandsDensity = 1.f;

	UPROPERTY(VisibleAnywhere, Category = "Strands")
	float StrandsSmoothing = 0.1f;

	UPROPERTY(VisibleAnywhere, Category = "Strands")
	float StrandsThickness = 0.01f;

	// ---- the scale curves, sampled at node i's coordinate i / (StrandsSize - 1) (StrandsSize values each)
	UPROPERTY()
	TArray<float> BendScale;

	UPROPERTY()
	TArray<float> StretchScale;

	UPROPERTY()
	TArray<float> RadiusScale;

	UPROPERTY()
	TArray<float> ThicknessScale;

	// ---- guides at rest, in the groom's space, as the render resource holds them (positions quantised to 16-bit floats
	// around RestPositionOffset)
	UPROPERTY(VisibleAnywhere, Category = "Guides")
	int32 NumCurves = 0;

	UPROPERTY(VisibleAnywhere, Category = "Guides")
	int32 NumPoints = 0;

	/** Per curve: its first point, and one more entry (NumPoints) at the end */
	UPROPERTY()
	TArray<int32> CurveOffsets;

	UPROPERTY()
	TArray<FVector3f> RestPositions;

	UPROPERTY()
	FVector3f RestPositionOffset = FVector3f::ZeroVector;

	/**
	 * Guides made from the render strands of a project that draws strands as triangle strips carry one more point at the end
	 * of each curve. The groom's guide-cache input takes such guides without that point (it extends the last segment itself).
	 */
	UPROPERTY(VisibleAnywhere, Category = "Guides")
	bool bExtraEndingPoint = false;

	// ---- binding to the target mesh (LOD 0)
	/** Per curve: its unique root triangle */
	UPROPERTY()
	TArray<int32> RootTriangle;

	/** Per curve: the root's barycentric coordinates on that triangle (x for vertex 0, y for vertex 1) */
	UPROPERTY()
	TArray<FVector2f> RootBarycentric;

	/** Per unique triangle: its three vertices, as indices into the asset's tracked vertices */
	UPROPERTY()
	TArray<FIntVector> TriangleVertices;

	/** Per unique triangle: its three rest positions as the binding holds them */
	UPROPERTY()
	TArray<FVector3f> RestTrianglePositions;

	/** RBF samples (global interpolation): 0 when the binding has none */
	UPROPERTY(VisibleAnywhere, Category = "Binding")
	int32 SampleCount = 0;

	/** Per sample: its vertex, as an index into the asset's tracked vertices */
	UPROPERTY()
	TArray<int32> SampleVertices;

	UPROPERTY()
	TArray<FVector3f> RestSamplePositions;

	/** (SampleCount + 4) squared: the binding's inverse RBF matrix, one row per weight entry */
	UPROPERTY()
	TArray<float> InterpolationWeights;

	/** Whether the binding's source mesh differs from its target mesh (the solver then takes its rest shape from the fitted guides) */
	UPROPERTY(VisibleAnywhere, Category = "Binding")
	bool bSkinningTransfer = false;

	bool HasGuides() const { return NumCurves > 0 && NumPoints > 0 && CurveOffsets.Num() == NumCurves + 1 && RestPositions.Num() == NumPoints; }
	bool HasBinding() const { return RootTriangle.Num() == NumCurves && RootBarycentric.Num() == NumCurves && TriangleVertices.Num() > 0; }
	bool HasRbf() const { return SampleCount > 0 && SampleVertices.Num() == SampleCount && InterpolationWeights.Num() == (SampleCount + 4) * (SampleCount + 4); }
};

/**
 * What MwhHairSim needs to simulate one groom on one target mesh: built in the editor from a groom binding
 * (FMwhHairSimAssetBuilder, or the MwhHairSimBuild commandlet) and cooked like any asset. It holds copies of data the
 * groom and binding only keep as streamed render data at run time (guides, root triangles, RBF samples), the skin weights
 * of the few target-mesh vertices those use, and the groom's physics settings.
 */
UCLASS(BlueprintType)
class MWHHAIRSIM_API UMwhHairSimAsset : public UDataAsset
{
	GENERATED_BODY()

public:
	static constexpr int32 CurrentBuildVersion = 2;

	UPROPERTY(VisibleAnywhere, Category = "Source")
	int32 BuildVersion = 0;

	UPROPERTY(VisibleAnywhere, Category = "Source")
	TObjectPtr<UGroomAsset> Groom;

	UPROPERTY(VisibleAnywhere, Category = "Source")
	TObjectPtr<UGroomBindingAsset> Binding;

	/** Whether the binding's RBF works relative to its first sample (r.HairStrands.RBFLocalSpace when the binding was built) */
	UPROPERTY(VisibleAnywhere, Category = "Source")
	bool bRbfLocalSpace = true;

	UPROPERTY(VisibleAnywhere, Category = "Groups")
	TArray<FMwhHairSimGroup> Groups;

	// ---- the target mesh's vertices the groups use (root triangle corners and RBF samples), LOD 0
	/** Index of each tracked vertex in the target mesh's LOD 0 vertex buffer */
	UPROPERTY()
	TArray<int32> TrackedVertices;

	UPROPERTY()
	TArray<FVector3f> TrackedRestPositions;

	/** Per tracked vertex: its first influence, and one more entry at the end */
	UPROPERTY()
	TArray<int32> InfluenceOffsets;

	/** Per influence: a bone, as an index into BoneNames */
	UPROPERTY()
	TArray<uint16> InfluenceBones;

	UPROPERTY()
	TArray<float> InfluenceWeights;

	/** The target mesh's bones that the tracked vertices are skinned to */
	UPROPERTY(VisibleAnywhere, Category = "Target")
	TArray<FName> BoneNames;

	bool IsUsable() const { return BuildVersion == CurrentBuildVersion && Groups.Num() > 0; }

	/** Whether any group simulates at the groom LOD */
	bool SimulatesAtLOD(int32 LODIndex) const;
};
