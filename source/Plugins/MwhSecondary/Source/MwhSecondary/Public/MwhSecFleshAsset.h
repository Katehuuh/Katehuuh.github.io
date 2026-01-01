#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "MwhSecFleshAsset.generated.h"

/**
 * A soft region of a body: where it is on the mesh, what its tissue is, and how its depth is read from a body's shape.
 * Built in the editor (FMwhSecFleshAssetBuilder); the tissue and depth numbers can be edited afterwards.
 */
USTRUCT()
struct MWHSECONDARY_API FMwhSecFleshRegion
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, Category = "Region")
	FName Name;

	/** Shear modulus of the tissue, in pascals (fat is of the order of 1 kPa; a glute, fat over relaxed muscle, a few) */
	UPROPERTY(EditAnywhere, Category = "Tissue")
	float ShearModulus = 2500.f;

	/** Damping ratio of the region's swing (1: no overshoot) */
	UPROPERTY(EditAnywhere, Category = "Tissue")
	float DampingRatio = 0.4f;

	/** The farthest a handle leaves the skin, as a fraction of the tissue's depth under it */
	UPROPERTY(EditAnywhere, Category = "Tissue")
	float StrainLimit = 0.6f;

	/** ... and as a fraction of the region's size (the rim's RMS radius): what the skin over the region stretches */
	UPROPERTY(EditAnywhere, Category = "Tissue")
	float SkinLimit = 0.33f;

	/** The share of that limit at which skin and ligaments go from slack to stiff, and how many times as stiff as the
	 *  tissue they then are */
	UPROPERTY(EditAnywhere, Category = "Tissue")
	float Knee = 0.45f;

	UPROPERTY(EditAnywhere, Category = "Tissue")
	float KneeGain = 12.f;

	/** How much stiffer the region is against a change of its volume than against shear (0: no volume constraint) */
	UPROPERTY(EditAnywhere, Category = "Tissue")
	float VolumeStiffness = 3.f;

	/** Depth of the tissue where the region does not stand out at all, in centimetres */
	UPROPERTY(EditAnywhere, Category = "Depth")
	float BaseDepth = 1.f;

	/** The region's bulge (its largest protrusion over the size of its rim) under which it has no more than the base depth */
	UPROPERTY(EditAnywhere, Category = "Depth")
	float LeanBulge = 0.3f;

	/** Depth added per unit of bulge over the lean one, times the rim's size */
	UPROPERTY(EditAnywhere, Category = "Depth")
	float DepthGain = 1.f;

	/** Colliders (by name) the region's handles never meet: the body part the region is on */
	UPROPERTY(EditAnywhere, Category = "Region")
	TArray<FName> IgnoredColliders;

	UPROPERTY(VisibleAnywhere, Category = "Region")
	int32 FirstHandle = 0;

	UPROPERTY(VisibleAnywhere, Category = "Region")
	int32 NumHandles = 0;

	/** The vertices around the region (LOD 0 render vertices): the film is stretched across them */
	UPROPERTY()
	TArray<int32> RimVertices;

	/** Per handle, the weight of each rim vertex in the film's point under the handle (NumHandles x RimVertices.Num(), rows sum to 1) */
	UPROPERTY()
	TArray<float> FilmWeights;
};

/** How a collider's capsule is fitted to the vertices it was given */
UENUM()
enum class EMwhSecColliderFit : uint8
{
	/** A limb segment: the axis runs from the bone to the end bone, through the middle of the vertices */
	Along,
	/** A slice of the trunk between the bone and the end bone, wider than deep: the axis lies across, in the slice's widest direction, and the radius is half the slice's depth */
	Across,
	/** A rounded part (a breast): a sphere under the vertices' foremost point, as curved as they are */
	Ball,
	/**
	 * A ridge that follows a bone (the top of a shoulder, on its clavicle): the surface beside the line from the bone to
	 * the end bone that faces a direction, as a capsule under it, as curved across the line as the surface is
	 */
	Ridge,
	/**
	 * A joint (the shoulder): a sphere on the bone's place, as large as the skin nearest about it allows, so that it lies
	 * under the skin in every pose the joint turns through
	 */
	Joint
};

/**
 * A capsule that follows a bone; its axis and radii are fitted to the body's own mesh when a rest shape is set. Together
 * the colliders are the body as other things meet it: the soft tissue (the limbs and hands that press on it), and what a
 * host passes them on to (UMwhSecondaryComponent::GetBodyCapsules: hair, cloth).
 */
USTRUCT()
struct MWHSECONDARY_API FMwhSecCollider
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, Category = "Collider")
	FName Name;

	/** The bone the capsule follows, and the bone its axis points to */
	UPROPERTY(VisibleAnywhere, Category = "Collider")
	FName Bone;

	UPROPERTY(VisibleAnywhere, Category = "Collider")
	FName EndBone;

	/** The fitted radii times this (a capsule is rounder than a limb: a little under 1 keeps it inside the skin) */
	UPROPERTY(EditAnywhere, Category = "Collider")
	float RadiusScale = 0.9f;

	/** Where along the axis the capsule begins and ends (0: the bone, 1: the end bone) */
	UPROPERTY(EditAnywhere, Category = "Collider")
	float Start = 0.f;

	UPROPERTY(EditAnywhere, Category = "Collider")
	float End = 1.f;

	UPROPERTY(VisibleAnywhere, Category = "Collider")
	EMwhSecColliderFit Fit = EMwhSecColliderFit::Along;

	/** Whether the soft tissue meets it (not the trunk's own slices and balls: the tissue is part of them) */
	UPROPERTY(EditAnywhere, Category = "Collider")
	bool bMeetsTissue = true;

	/** A ball's or a ridge's radius at most (cm): a flat chest is no ball */
	UPROPERTY(EditAnywhere, Category = "Collider")
	float MaxRadius = 10.f;

	/** A slice across the trunk with nothing above it (the shoulders): its capsule does not rise over the slice's highest vertex */
	UPROPERTY(EditAnywhere, Category = "Collider")
	bool bLimitTop = false;

	/** A ridge: the way its surface faces, in the mesh's rest pose (component space) */
	UPROPERTY(VisibleAnywhere, Category = "Collider")
	FVector3f Facing = FVector3f::ZeroVector;

	/** A sample of the vertices the segment's bones hold (LOD 0 render vertices): the capsule is fitted to them */
	UPROPERTY()
	TArray<int32> SampleVertices;
};

/**
 * What the flesh layer needs of a body mesh, built once in the editor from the mesh and a region description. It holds
 * topology (which vertices, which weights) and tissue constants, no shape: every body that shares the mesh's vertex
 * order uses the same asset, and the shape-dependent numbers are taken from the body's rest positions at run time.
 */
UCLASS(BlueprintType)
class MWHSECONDARY_API UMwhSecFleshAsset : public UDataAsset
{
	GENERATED_BODY()

public:
	/** The mesh the asset was built from, and its LOD 0 vertex count (checked against the mesh it is used on) */
	UPROPERTY(VisibleAnywhere, Category = "Source")
	FSoftObjectPath SourceMesh;

	UPROPERTY(VisibleAnywhere, Category = "Source")
	int32 NumMeshVertices = 0;

	UPROPERTY(EditAnywhere, Category = "Flesh")
	TArray<FMwhSecFleshRegion> Regions;

	UPROPERTY(EditAnywhere, Category = "Flesh")
	TArray<FMwhSecCollider> Colliders;

	/** The render vertex each handle sits on (LOD 0) */
	UPROPERTY()
	TArray<int32> HandleVertices;

	/** The skin area each handle stands for on the body the asset was built from, in cm2 (scaled with the rim at run time) */
	UPROPERTY()
	TArray<float> HandleAreas;

	/** Each region's rim size (RMS radius) on the body the asset was built from, in centimetres */
	UPROPERTY()
	TArray<float> ReferenceSizes;

	/** Pairs of neighbouring handles: the membrane between them */
	UPROPERTY()
	TArray<FIntPoint> Edges;

	/** The render vertices the handles move (LOD 0), sorted */
	UPROPERTY()
	TArray<int32> Vertices;

	/** Per moved vertex, the first of its influences (Vertices.Num() + 1 entries) */
	UPROPERTY()
	TArray<int32> InfluenceOffsets;

	/** A moved vertex's handles and how much of each handle's displacement it takes (the region's envelope included) */
	UPROPERTY()
	TArray<int32> InfluenceHandles;

	UPROPERTY()
	TArray<float> InfluenceWeights;

	/** Per moved vertex, the first vertex of this list that is the same point (render vertices split by a UV seam) */
	UPROPERTY()
	TArray<int32> VertexWeld;

	/** Triangles between moved vertices (indices into Vertices): the surface the normals' change is taken from */
	UPROPERTY()
	TArray<int32> Triangles;

	// ---- The body as its own limbs meet it (FMwhSecContactRest)

	/** The skin proxy: render vertices (LOD 0) of the trunk and the thighs, ProxySpacing centimetres apart */
	UPROPERTY()
	TArray<int32> ProxyVertices;

	UPROPERTY(VisibleAnywhere, Category = "Contact")
	float ProxySpacing = 3.5f;

	/** Per proxy point: 1 where it lies at the proxy's edge (beside vertices the proxy leaves out, or on bones named as its rim) */
	UPROPERTY()
	TArray<uint8> ProxyRim;

	/** Per proxy point the proxy points about it (points + 1 offsets): the surface's curvature is read from them */
	UPROPERTY()
	TArray<int32> ProxyNeighbourOffsets;

	UPROPERTY()
	TArray<int32> ProxyNeighbours;

	/** The limb points: render vertices (LOD 0) of the arms and hands, one arm after the other, each by part */
	UPROPERTY()
	TArray<int32> LimbVertices;

	/** Per arm its three bones (upper arm, forearm, hand) ... */
	UPROPERTY(VisibleAnywhere, Category = "Contact")
	TArray<FName> LimbBones;

	/** ... and its parts' first limb points, then one past its last (four numbers an arm) */
	UPROPERTY()
	TArray<int32> LimbFirst;

	/** Per limb point the proxy points near it in the rest pose of the mesh the asset was built from (points + 1 offsets):
	 *  skin that lies against a limb at rest (the armpit) is not a contact */
	UPROPERTY()
	TArray<int32> LimbNearOffsets;

	UPROPERTY()
	TArray<int32> LimbNear;

	int32 NumHandles() const { return HandleVertices.Num(); }

	/** The region a handle belongs to */
	int32 RegionOfHandle(int32 Handle) const;

	/** One line per region for a log */
	FString Describe() const;
};
