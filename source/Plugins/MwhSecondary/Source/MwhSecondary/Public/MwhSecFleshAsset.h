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

	/**
	 * How a column's own frequency falls with its depth: as depth to the minus this (1: a layer in shear, sqrt(G / rho) / depth, at every depth). Under 1, tissue
	 * deeper than ReferenceDepth is stiffer than a sheared layer of its depth and thinner tissue softer: a breast hangs in its skin and swings about as its
	 * mass to the minus a quarter (Docs/CYCLE6.md, Tissue and hair), where a layer's law gives the minus a half
	 */
	UPROPERTY(EditAnywhere, Category = "Tissue")
	float DepthExponent = 1.f;

	/** The depth at which the shear modulus is the column's (cm; DepthExponent under 1) */
	UPROPERTY(EditAnywhere, Category = "Tissue")
	float ReferenceDepth = 4.f;

	/**
	 * A region that hardly stands out over its rim is a layer on what lies under it (a man's chest), not a mass that hangs in its skin: at a bulge of FlatBulge
	 * and under it is FlatStiffening times as stiff, from FullBulge on as its tissue numbers say, smoothly between (1: no such rule)
	 */
	UPROPERTY(EditAnywhere, Category = "Tissue")
	float FlatBulge = 0.f;

	UPROPERTY(EditAnywhere, Category = "Tissue")
	float FullBulge = 0.f;

	UPROPERTY(EditAnywhere, Category = "Tissue")
	float FlatStiffening = 1.f;


	/**
	 * How many times as far the region goes for gravity's change against the rest pose (a trunk that leans) as its swing's frequency says: tissue is softer to a
	 * pull that stays than to a shake. 1: as stiff either way. A breast that swings at 4.5 Hz would sag 1.2 cm from standing to lying; measured breasts move
	 * 2 to 6 cm between lying prone and supine
	 */
	UPROPERTY(EditAnywhere, Category = "Tissue")
	float GravityGain = 1.f;

	/**
	 * A mass that hangs in its skin sways more easily than it bounces: across gravity (sideways, and front to back) what brings it back is mostly its own
	 * weight, a pendulum's pull, where along gravity it stretches its skin. Across gravity the region's own frequency is this share of what it is along
	 * it (1: as stiff every way): the tethers to the skin and the neighbours' hold alike, so the part that hangs sways as one. A large breast sways at
	 * 1.2 to 1.6 Hz under a bounce of 3 to 4 Hz. A trunk that turns, bends or leans pulls across gravity by a tenth to a third of g (the Body ROM), a walk
	 * and a run along it by one g and more: as stiff every way and tuned by the bounce, the tissue answered the first by millimetres (Docs/CYCLE7.md,
	 * Tissue and clipping). Thin tissue round the rim does not hang, and a region hangs by how far it stands out on the body at hand (SwayBulge)
	 */
	UPROPERTY(EditAnywhere, Category = "Tissue")
	float Sway = 1.f;

	/**
	 * The bulge (the region's largest protrusion over its rim's size, FMwhSecFleshSim) from which the whole of Sway holds; from the bulge of a region
	 * that only just hangs (FullBulge, or LeanBulge where the region has no flat rule) it comes in evenly. 0: at once
	 */
	UPROPERTY(EditAnywhere, Category = "Tissue")
	float SwayBulge = 0.f;

	/**
	 * The sway's own damping ratio (of its own, lower frequency; 0: DampingRatio). A walk's and a run's strides come at 1 to 1.6 a second, where a large
	 * breast sways: with the bounce's light damping the sway rang with every stride; the tissue's slide over the chest is more damped than its stretch
	 */
	UPROPERTY(EditAnywhere, Category = "Tissue")
	float SwayDamping = 0.f;

	/**
	 * How many times as far a handle that hangs (Sway) sways across gravity as it stretches along it before its skin turns stiff (Knee) and holds (the
	 * limits): the skin over a mass that turns about its top slides with it, where a stretch along gravity pulls on it. 1: the same room every way
	 */
	UPROPERTY(EditAnywhere, Category = "Tissue")
	float SwayRoom = 1.f;

	/**
	 * The lift of slow motion: the slow part of what the body's motion does to the region (under about 1 Hz) is felt up to this many times, the more the
	 * quieter the motion is, and as it is from a walk's level on (1: never lifted). A slow clip pushes the tissue a twelfth as hard as a walk; lifted, its
	 * tissue moves by centimetres where it moved by millimetres, late and settling. A choice for the eye, not physics (FMwhSecFleshSim, DefaultLiftCutoff;
	 * Docs/CYCLE7A.md, Tissue)
	 */
	UPROPERTY(EditAnywhere, Category = "Tissue")
	float Lift = 1.f;

	/**
	 * What quiet motion is lifted towards: the push at which the region sways this share of the farthest its deepest handle goes (its limit), on the body at
	 * hand. A soft, heavy region reaches it by itself and is hardly lifted; a firm one is lifted most (0: never lifted)
	 */
	UPROPERTY(EditAnywhere, Category = "Tissue")
	float LiftRoom = 0.f;

	/**
	 * The region keeps its volume as it is drawn (cycle 8, the volume step: FMwhSecFleshSim, DrawVolume): after the solve its flank goes in or out along the
	 * skin's normal by what takes this share of the drawn volume's first-order change back (1: all of it; 0: the region is drawn as solved). A breast that
	 * swings forward gets slimmer, one pressed back wider, as a body of water in a skin does. Only what is drawn: the solver never reads it back
	 */
	UPROPERTY(EditAnywhere, Category = "Tissue")
	float Neck = 0.f;

	/**
	 * A trunk that folds takes the region's height over the film across its rim: the skinned mesh loses a third and more of the belly's volume in a crouch,
	 * where real tissue is pushed outward. The region is asked to stand out by this share of the height the pose took, as a mean over its skin (cycle 8;
	 * FMwhSecFleshSim, FeelPoseVolume): the tissue goes there with its own spring and damping and within its limits. 0: no such push (every region but the belly)
	 */
	UPROPERTY(EditAnywhere, Category = "Tissue")
	float PoseVolume = 0.f;


	/** Against gravity the region's handles go this share of the way they go any other way (1: the same every way) */
	UPROPERTY(EditAnywhere, Category = "Tissue")
	float UpLimit = 1.f;

	/**
	 * Every handle may go at least this share of the farthest any handle of the region goes (0: each by its own depth). A breast moves as one mass: its thin
	 * tissue near the rim held by its own depth to millimetres while the apex went centimetres drew the breast out into a tube (Docs/CYCLE6.md, fix round 2)
	 */
	UPROPERTY(EditAnywhere, Category = "Tissue")
	float LimitFloor = 0.f;

	/**
	 * The region moves more as one mass: in the solve each handle's displacement and speed are drawn towards the region's mean (mass-weighted), at a rate:
	 * after 1/60 s this share of a handle's difference from the mean is gone, at every frame rate (0: each handle its own). A breast's apex that swung
	 * centimetres further than its upper part drew it out into a tube (Docs/CYCLE6.md, fix round 2). It brakes the region's own bending, front to back most.
	 * (Until cycle 7a the share was taken once a frame, so the tissue was stiffer the faster the screen: Docs/CYCLE7A.md, Tissue)
	 */
	UPROPERTY(EditAnywhere, Category = "Tissue")
	float Coherence = 0.f;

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
 * A field the handles' displacements are drawn with: which render vertices (LOD 0) they move and by how much. A vertex moves by the sum over its influences of
 * weight * (d - (1 - share) * n * (n . d)), d its handle's displacement in bind space, n its own rest normal: the weight of what lies along the skin, and the
 * normal share of that weight of what lies along the normal. The skin round a breast slides with it over a hand's width, but rises and falls with it only
 * where the breast stands out over its rim (Docs/CYCLE8.md, Tissue)
 */
USTRUCT()
struct MWHSECONDARY_API FMwhSecFleshField
{
	GENERATED_BODY()

	/** The moved render vertices, sorted */
	UPROPERTY()
	TArray<int32> Vertices;

	/** Per moved vertex the first of its influences (Vertices.Num() + 1 entries); per influence a handle, a weight and a normal share (0 to 1) */
	UPROPERTY()
	TArray<int32> InfluenceOffsets;

	UPROPERTY()
	TArray<int32> InfluenceHandles;

	UPROPERTY()
	TArray<float> InfluenceWeights;

	UPROPERTY()
	TArray<float> InfluenceNormalShares;

	/** As UMwhSecFleshAsset::VertexWeld and Triangles, for these vertices */
	UPROPERTY()
	TArray<int32> VertexWeld;

	UPROPERTY()
	TArray<int32> Triangles;
};

/** A field as its readers take it (UMwhSecFleshAsset::GetField): views into the asset's arrays, valid while the asset is */
struct FMwhSecFleshFieldView
{
	TConstArrayView<int32> Vertices;
	TConstArrayView<int32> InfluenceOffsets;
	TConstArrayView<int32> InfluenceHandles;
	TConstArrayView<float> InfluenceWeights;
	/** Empty: 1 everywhere */
	TConstArrayView<float> InfluenceNormalShares;
	TConstArrayView<int32> VertexWeld;
	TConstArrayView<int32> Triangles;
	/** The share of an influence that may not be in the list */
	float NormalShare(int32 Influence) const { return InfluenceNormalShares.IsValidIndex(Influence) ? InfluenceNormalShares[Influence] : 1.f; }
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

	/**
	 * The split field (cycle 8; empty: the asset has none): what the handles are drawn with instead of the arrays above (mwh.Sec.Field 1, the default; GetField).
	 * The solver is the same under both: handles, areas, rims and edges are one set
	 */
	UPROPERTY()
	FMwhSecFleshField SplitField;

	/** The field the handles are drawn with now (mwh.Sec.Field: 1 the split field where the asset has one, 0 the arrays above, 2 the split field's weights with every normal share 1) */
	FMwhSecFleshFieldView GetField() const;
	/** mwh.Sec.Field as it is now (a host that keeps something made from GetField makes it anew when this changes) */
	static int32 GetFieldSetting();
	/**
	 * The asset's arrays for a test outside the game, added to Out: named arrays one after the other, each the name's length (int32), the name (UTF-8), a kind
	 * (int32: 0 int32, 1 float, 2 bytes), a count (int32) and that many numbers (mwh.Sec.Dump; the build commandlet's -Variants)
	 */
	void AppendArrays(TArray<uint8>& Out) const;
	static void AppendArray(TArray<uint8>& Out, const ANSICHAR* Name, int32 Kind, const void* Data, int32 Count);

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
