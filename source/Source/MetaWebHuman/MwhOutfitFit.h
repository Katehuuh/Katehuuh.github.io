#pragma once

#include "Components/SkinnedMeshComponent.h"
#include "CoreMinimal.h"
#include "MwhFaceModel.h"
#include "SkeletalMeshTypes.h"
#include <atomic>

class FSkeletalMeshRenderData;
class UMwhOutfitSizeData;

/**
 * Fitting an outfit size to the live MetaHuman at runtime, the way the Creator's outfit resize graph
 * (ChaosOutfitAsset/ResizeOutfitTemplate, read as data by MwhWardrobeData -Mode=ResizeGraph) does it in the editor for a cloth
 * without a simulation mesh (the Core Data garment):
 *  1. the outfit asset's RBF (MeshResizing's FRBFInterpolation: sqrt(|p - s|^2 + 1) kernels on the source body's samples plus
 *     an affine part) moves every vertex of the size's mesh from its source body onto the target body, and each normal and
 *     tangent with it (a point one unit along it, moved the same way);
 *  2. the skin weights of the target body (its merged head and body mesh) are transferred onto every render vertex from the
 *     closest point on the body's surface (TransferSkinWeights, closest point on surface: the triangle's three vertices'
 *     weights blended by the point's barycentric coordinates, the 8 strongest kept);
 *  3. they are relaxed where the cloth's relax selection map is above 0 (CorrectSkinWeights, Relax).
 * Everything here runs in a fixed order, so the result does not depend on the thread count or the platform.
 */
namespace MwhOutfitFit
{
	/** The RBF solved for one target: the samples' rest positions and the N + 4 deformation rows */
	struct METAWEBHUMAN_API FRbf
	{
		TArray<FVector3f> RestSamples;
		TArray<FVector3f> Rows;

		bool IsValid() const { return !RestSamples.IsEmpty() && Rows.Num() == RestSamples.Num() + 4; }
		FVector3f Deform(const FVector3f& P) const;
	};

	/** Rows = Weights x (Targets - Rest) (FRBFInterpolation's mesh samples); false when the sizes do not agree */
	METAWEBHUMAN_API bool Solve(const UMwhOutfitSizeData& Size, TConstArrayView<FVector3f> Targets, FRbf& Out);

	/** Where each sample is on the live MetaHuman now: its face (LOD in bits 26..29) or body LOD0 render vertex (mesh space) */
	METAWEBHUMAN_API bool Targets(const UMwhOutfitSizeData& Size, TConstArrayView<TArray<FVector3f>> FaceLods, TConstArrayView<FVector3f> BodyLod0,
		TArray<FVector3f>& Out);

	/** Every LOD of the size's mesh moved by the RBF: positions and tangent frames in the render buffers' own layout */
	METAWEBHUMAN_API void DeformMesh(const FRbf& Rbf, const TArray<FMwhFaceLodLayout>& Rest, TArray<TArray<FVector3f>>& OutPositions,
		TArray<TArray<uint8>>& OutTangents);

	/** Skin weights of one vertex while they are computed: (bone, weight) pairs */
	using FWeights = TArray<TPair<int32, float>, TInlineAllocator<MAX_TOTAL_INFLUENCES>>;

	/**
	 * The surface the skin weights come from: the body's LOD0 and the face's LOD the Creator merges with it (its merged
	 * head-and-body mesh), as triangles with each vertex's skin weights in the body mesh's bones, and a uniform grid of the
	 * triangles for closest-point queries
	 */
	struct METAWEBHUMAN_API FBodySurface
	{
		/** Adds a mesh part: render positions, its triangles (indices into Positions) and per vertex its weights */
		void AddPart(TConstArrayView<FVector3f> Positions, TConstArrayView<uint32> Indices, TConstArrayView<FWeights> Weights);
		void Build(float CellSize = 2.f);
		bool IsValid() const { return !Triangles.IsEmpty() && !CellStart.IsEmpty(); }
		int32 NumTriangles() const { return Triangles.Num() / 3; }
		/** The closest point on the surface to P: its triangle and barycentric coordinates (ties: the lower triangle) */
		bool ClosestPoint(const FVector3f& P, int32& OutTriangle, FVector3f& OutBary) const;
		/** A point of a triangle, and the triangle's normal (its winding's) */
		FVector3f PointAt(int32 Triangle, const FVector3f& Bary) const;
		FVector3f TriangleNormal(int32 Triangle) const;
		/** The surface's smooth normal at a point of a triangle (the vertices' area-weighted normals blended by Bary; Build() makes them) */
		FVector3f NormalAt(int32 Triangle, const FVector3f& Bary) const;
		/** The skin weights at a point of a triangle: its vertices' weights blended by Bary, the MaxInfluences strongest kept,
		 *  normalized */
		void WeightsAt(int32 Triangle, const FVector3f& Bary, int32 MaxInfluences, FWeights& Out) const;
		/** The height of the lowest vertex with more than Share of its weight on these bones (none: the largest float) */
		float LowestOn(const TSet<int32>& Bones, float Share) const;
		/** The surface in a pose (Skin: each body bone's skinning matrix, the weights' bones): its triangles that have a corner in Box there, built for ClosestPoint.
		 *  Out has no weights */
		void MakePosed(TConstArrayView<FMatrix44f> Skin, const FBox3f& Box, FBodySurface& Out) const;
		/** The part of the surface whose triangles have a corner in Box, with its weights (not built: for MakePosed) */
		void MakePart(const FBox3f& Box, FBodySurface& Out) const;

	private:
		/** Out takes the triangles that have a corner in Box with the vertices at At, and their vertices (at At; with their weights if bWeights), numbered again
		 *  in the order they are met */
		void CopyTrianglesIn(const FBox3f& Box, TConstArrayView<FVector3f> At, bool bWeights, FBodySurface& Out) const;

		TArray<FVector3f> Positions;
		TArray<int32> Triangles;
		TArray<FWeights> Weights;
		TArray<FVector3f> VertexNormals;
		float Cell = 2.f;
		FVector3f Origin = FVector3f::ZeroVector;
		FIntVector Dims = FIntVector::ZeroValue;
		TArray<int32> CellStart;
		TArray<int32> CellItems;
	};

	struct FTopology;
	/**
	 * Layers of cloth (a placket, a collar, a hem folded over) that lie a few millimetres apart: pushed to the clearance one by one they would end
	 * at the same distance and the inner one would show through the outer. With this the push of a vertex is at least the push of the vertices
	 * under it: a vertex that has others below it in its column (within Column cm sideways of it, between MinGap and Reach cm nearer the body, and
	 * across the cloth: the vector to it makes up at least Perpendicular of its length along the cloth's normal) moves out by the largest push among
	 * them, so a stack moves out as one and keeps the gaps between its layers.
	 */
	struct FLayerRule
	{
		float ColumnCm = 0.7f;
		float ReachCm = 2.f;
		float MinGapCm = 0.12f;
		float Perpendicular = 0.85f;
		/** The garment's surface this LOD of Positions is (its triangles: the cloth's normals) */
		const FTopology* Topology = nullptr;
		int32 Lod = 0;
		/** The rule above (found on the fitted shape, by the cloth's normals), switched off by false */
		bool bFound = true;
		/** The layers of the garment's cooked shape (FTopology::FLod::LayerPartner): each pair goes out together, by the larger of their pushes, along the outer vertex's direction */
		bool bPairs = true;
		/** Smoothing the push: Passes passes in which each vertex's displacement moves Factor of the way to the average of its neighbours' (never less than the push it needs along its
		 *  own direction), so the neighbours of a pushed vertex go a little out with it and the cloth does not crumple where the body's closest points jump between its parts (the
		 *  neck and the shoulder, a toe): 0 off */
		int32 SmoothPasses = 0;
		float SmoothFactor = 0.5f;
	};

	/**
	 * More clearance (cm) still where the skin under a vertex's closest point is shared by an arm bone and a torso bone: ExtraCm times gate(a) gate(t) at the shares a and t of
	 * their weights (a smooth step over 0.1 to 0.3 of each, so none on the upper arm's own skin, on the elbow's blend with the forearm, on the torso's, and little at the collar and the chest front: the armpit and the chest's side, where with the arms
	 * raised the skin bulges out through a garment that was cut and weighted for another body)
	 */
	struct FMixedClearance
	{
		float ExtraCm = 0.f;
		TSet<int32> ArmBones;
		TSet<int32> TorsoBones;
		/** The mobile bones' extra (PushOutOfBody's MobileExtra) fades out where the body's normal points up, from this Z of the normal to UpTo (the top of the
		 *  shoulder: a raised arm moves the skin of the armpit and the chest's side, not the shoulder's top, and the extra there stood the garment's shoulder a
		 *  centimetre off the skin: Docs/CYCLE6.md, Wardrobe and cloth). From above 1: no fading */
		float MobileUpFrom = 2.f;
		float MobileUpTo = 3.f;
	};

	/** The share of own skin weights (UMwhOutfitSizeData::OwnShare, next to none) that marks a piece sewn in under a garment, on the skin itself: it keeps no clearance (mwh.Outfit.UnderPiece) */
	constexpr uint8 UnderPieceMark = 1;

	/**
	 * Keeps a garment off the skin (the content round's legacy garments, which were cut for one body type and are resized to another by the
	 * RBF alone, with no hidden-face map to cull the skin under them): a vertex whose closest point on the body lies less than Clearance
	 * behind or in front of the body's surface (along that triangle's normal) and is not deeper than MaxDepth inside it is moved out to
	 * Clearance. Per vertex, in place, deterministic.
	 * MobileBones: body bones whose skin moves most out of its neutral shape in a pose, the shoulder's and the arm's: where the skin under the
	 * closest point is skinned to them, in the share of their weights, the clearance is MobileExtra larger: the armpit and the chest side of a
	 * top, with the arms raised, showed skin through the cloth where the clearance had held it off in the neutral pose.
	 * Share: per vertex how much of the clearance it keeps (empty: all of it)
	 */
	METAWEBHUMAN_API void PushOutOfBody(const FBodySurface& Body, float Clearance, float MaxDepth, TArray<FVector3f>& Positions,
		const TMap<int32, float>* MobileBones = nullptr, float MobileExtra = 0.f, const FLayerRule* Layers = nullptr, const FMixedClearance* Mixed = nullptr,
		TConstArrayView<float> Share = {});

	/**
	 * The moves of PushOutOfBody as one smooth field. It moves each vertex by its own need, along the normal of its own closest triangle: a vertex that needed none between
	 * ones that did stayed behind as a dent with slits round it (the T-shirt's sleeves on slim bodies). Here every vertex moves as far as its largest neighbour's move less
	 * SlopePerCm per centimetre between them, along the moves round it (a Gaussian of WidthCm), whatever the mesh's seams and shells; moves that point another way (the trunk
	 * across the armpit) do not count. Before: the positions before the push
	 */
	METAWEBHUMAN_API void SmoothPush(TConstArrayView<FVector3f> Before, TArray<FVector3f>& Positions, float SlopePerCm = 0.45f, float WidthCm = 2.2f);

	/** How PushSmooth lays out the lift of a garment off the skin */
	struct FSmoothLift
	{
		/** The lift falls to about a third over this far from where it is needed (cm) */
		float FallCm = 3.f;
		/** Vertices this near each other go out together whatever sheet they are of (cm; a stack of cloth layers is one), and a vertex with its mesh neighbours however far */
		float LinkCm = 1.2f;
		/** The solve: sweeps over the vertices (there and back in turn) and how far over each vertex's own answer a sweep goes (1 to 1.9) */
		int32 Sweeps = 12;
		float Relax = 1.6f;
		/** Passes that blend each vertex's way out with its linked vertices' */
		int32 WayPasses = 8;
		/** Measured and lifted this many times (the second time for what the blended ways left under the clearance) */
		int32 Rounds = 2;
		/** A round after the first lifts no vertex further than this (cm). It is there for what the blended ways cost, a few millimetres; a vertex in the armpit that the
		 *  first round moved off the arm is nearer the trunk afterwards, and without the limit it went there and back (6.7 cm on a T-shirt's sleeve) */
		float SecondCapCm = 0.3f;
		/** The lift is laid out as far as it is larger than this, and a sweep that changes no lift by more ends the solve (cm) */
		float DoneCm = 0.002f;
		/** A vertex inside the skin whose sheet crosses the skin, the cloth's normal against the skin's normal under this, needs no lift: the sheets that close a garment's
		 *  neck, hem and cuffs lie in the body as their maker put them (pushed out, they took the hem along: waves of 1.8 mm over 6 cm on a Hoodie where the RBF left 0.9).
		 *  Under -1: every vertex is lifted, as before */
		float CrossNormal = 0.3f;
		/** ... and between CrossNormal and this it needs a part of its lift, from this on all of it (mwh.Outfit.CapWhole; not over CrossNormal: a step there) */
		float CrossWhole = 0.7f;
		/** Not PushSmooth's but LiftOver's, carried here to the fit's task: its SpreadCm (mwh.Outfit.LiftSpreadMm) and its MeanCm (mwh.Outfit.LiftMeanMm; 0 for a coat, a cape and garments that hang) */
		float OverSpreadCm = 4.f;
		float OverMeanCm = 0.f;
		/** Nor this: both sheets of the garment's cloth are drawn from the outer one (OuterSheet; mwh.Outfit.OneSheet) */
		bool bOneSheet = false;
	};

	/** What PushSmooth found and did (cm) */
	struct FSmoothLiftStats
	{
		int32 Needing = 0;
		float MostNeedCm = 0.f;
		/** The most a vertex was lifted in all rounds together */
		float MostLiftCm = 0.f;
		/** Vertices still more than half a millimetre under the clearance after the first round, and the most one lacked (before the second round's limit) */
		int32 LeftAfterFirst = 0;
		float LeftMostCm = 0.f;
		/** The first round's solve: the sweeps it made and the vertices its lift reached; the vertices the second round measured, and the ones its lift reached */
		int32 Sweeps = 0;
		int32 Awake = 0;
		int32 SecondMeasured = 0;
		int32 SecondAwake = 0;
		/** Vertices inside the skin that were left where they are: the ones of sheets that cross the skin (FSmoothLift::CrossNormal) */
		int32 Crossing = 0;
		/** Milliseconds of the parts: the closest skin and the layers of cloth, the links, the solves, the ways with the moves */
		float MeasureMs = 0.f;
		float LinkMs = 0.f;
		float SolveMs = 0.f;
		float WayMs = 0.f;
	};

	/**
	 * PushOutOfBody and SmoothPush as one step whose result is as smooth as the needs allow (cycle 8: a T-shirt's shoulders stood like pads and its sides in waves where
	 * SmoothPush's cone ended in a kink). Each vertex's need is the clearance it keeps less its true distance to the skin (the skin's interpolated normals: no facets), the layers
	 * of cloth counted in as in PushOutOfBody. The lift is the smallest field that is nowhere less than the need and falls off over FallCm: a membrane held up by the needs, which
	 * leaves them without a kink (each vertex the larger of its need and a share of its linked vertices' mean; projected over-relaxation, only over the vertices the lift
	 * reaches). Every vertex goes out along the blend of the skin's normals round it. A second round measures the vertices that needed a lift or were carried far and gives
	 * them what they still lack, up to SecondCapCm. In place, deterministic.
	 */
	METAWEBHUMAN_API FSmoothLiftStats PushSmooth(const FBodySurface& Body, float Clearance, float MaxDepth, TArray<FVector3f>& Positions, const FSmoothLift& Settings,
		const TMap<int32, float>* MobileBones = nullptr, float MobileExtra = 0.f, const FLayerRule* Layers = nullptr, const FMixedClearance* Mixed = nullptr,
		TConstArrayView<float> Share = {});

	/**
	 * Garments worn together (Docs/CYCLE6.md, Wardrobe and cloth): a garment under another (a bottom under a top, shoes under a bottom) is kept inside it
	 * where the other covers it. Outer: the outer garments' fitted LOD0 in the same rest pose. A vertex with an outer garment's vertex in its column (along
	 * the body's normal at its closest point) is moved in to MarginCm inside the innermost of them, not nearer the skin than FloorCm: the waistband of
	 * trousers that stood out through a T-shirt's hem goes under it. The cloth round what moved goes in with it, SlopePerCm less per centimetre away (over 2 cm at least; 0: over 2 cm
	 * whatever the move, a ledge in a skirt that goes in by 5 cm at a top's hem). Cloth further than ReachCm off the skin only goes along (a skirt hangs further off a man's thighs under
	 * his belly). Returns how many vertices moved (OutMostCm: the most one moved)
	 */
	METAWEBHUMAN_API int32 TuckUnder(const FBodySurface& Body, TConstArrayView<FVector3f> Outer, float MarginCm, float FloorCm, float SlopePerCm, TArray<FVector3f>& Positions,
		float* OutMostCm = nullptr, float ReachCm = 6.f);

	/** PressUnder: how far in at most, from how far in from what Outer leaves open (whole OverCm further in), how deep under the skin at most, and by the garment's own lowest edge (its hems over the knee) */
	struct FPressUnder
	{
		float PressCm = 0.f;
		float FromCm = 3.f;
		float OverCm = 7.f;
		float FloorCm = -1.6f;
		float HemFloorCm = -1.f;
	};

	/**
	 * Trousers under a garment that hangs (a dress, a blouse): the hanging cloth is held off the body by rounds, and in a stride or a deep bend it lies up to 2 cm in what is worn on the hips. Where Outer
	 * covers it, more than FromCm in from what Outer leaves open, the garment is pressed in along the skin's normal, as the skin under such a garment is drawn in (UMwhOutfit::Drape, SkinIn). Nobody sees
	 * it there. Returns how many vertices moved (OutMostCm: the most one moved)
	 */
	METAWEBHUMAN_API int32 PressUnder(const FBodySurface& Body, TConstArrayView<FVector3f> Outer, const FPressUnder& Settings, TArray<FVector3f>& Positions, float* OutMostCm = nullptr);

	/**
	 * The other way: a garment over another is lifted over it. Inner: the garments under it as they are fitted on their own, before TuckUnder. A vertex whose column has an
	 * inner garment's vertex less than GapCm under it (or over it, by 2.5 cm at most) moves out to GapCm over the outermost of them, MostCm at most, and the
	 * vertices within SpreadCm go a little out with it: a shirt's hem rounds the waistband it hangs over. Returns how many vertices moved
	 * MeanCm over 0: the lift as one smooth field instead of SpreadCm's cone, which stood as a ledge 4 cm over a waistband (a T-shirt's waist in waves of 1.6 mm over
	 * 6 cm where the push had left 0.1): each lift is held for half of MeanCm round it, falls over twice MeanCm, and the lifts and the ways out are averaged over MeanCm.
	 * What is held is what the average looks at, so the need is kept to a millimetre or two
	 * TogetherCm over 0: the garment's own layers that lie within this of each other (its cloth, a lining, a facing, a binding) go together, as far and the same way as the one
	 * of them that goes furthest; 0: every vertex by its own need, along the normal of the skin nearest to it (a lining came up through its cloth at a neckline)
	 */
	METAWEBHUMAN_API int32 LiftOver(const FBodySurface& Body, TConstArrayView<FVector3f> Inner, float GapCm, float MostCm, TArray<FVector3f>& Positions, float* OutMostCm = nullptr,
		float SpreadCm = 4.f, float MeanCm = 0.f, float TogetherCm = 0.f, TConstArrayView<int32> StackTop = TConstArrayView<int32>(),
		TConstArrayView<FVector3f> InnerNormals = TConstArrayView<FVector3f>(), int32 Rounds = 1, TConstArrayView<int32> Outermost = TConstArrayView<int32>(), float RoundsMostCm = 0.f);
	// (InnerNormals, Inner's own surface, outwards, or empty: a vertex goes out to GapCm over that surface too, the way it faces, 3.5 cm at most. Under a belly the skin faces down, and the
	// trousers that span from the belly to the thighs stood in front of the hem without lying in any column of it. A zero normal: that vertex of Inner is no outside.
	// Rounds: this many lifts over that surface, each from where the last one left the cloth. RoundsMostCm: how far all of them take a vertex at most (0: no limit); OutMostCm is how far they
	// took one. Outermost, from StackTops, or empty: only a vertex that is its own asks for its room over
	// that surface, the others go along: the sheet under a fold, and the facing that closes a band towards the body. Asked for by these too, a hoodie's band stood 5 to 7 cm in front of
	// the trousers where 13 mm were wanted)
	// (StackTop, from StackTops, or empty: the layers of the cloth go as one stack, each stack by the move of the one of its vertices that goes furthest. Without it the sheet under
	// goes further than the sheet over it, by the gap between them: each to GapCm over the garment below, the two onto each other)

	/**
	 * The way each vertex went from the cooked shape to Positions, evened out over ReachCm of the cloth round it: a step that moves each vertex by its own need and along the skin's
	 * normal under it (LiftOver) leaves dents and lumps where that need or that normal changes from one vertex to the next, beside an armhole above all. What lies on each other goes together
	 */
	METAWEBHUMAN_API void EvenMove(TConstArrayView<FVector3f> Cooked, float ReachCm, TArray<FVector3f>& Positions);

	/**
	 * Cloth the steps above turned over. Each moves a vertex along the body's normal under it, and where two parts of the body meet (the armpit, the cleft behind) the normals of neighbours
	 * point apart: they pass each other, and the triangles between them show their inside, a few dark specks. Round each triangle that faces away from where it does in the cooked shape
	 * the way from there to here is smoothed until none is left or Rounds are over. Returns how many there were; OutLeft: how many are still
	 */
	METAWEBHUMAN_API int32 Untwist(TConstArrayView<uint32> Triangles, TConstArrayView<FVector3f> Cooked, TArray<FVector3f>& Positions, int32* OutLeft = nullptr, int32 Rounds = 10);

	/**
	 * A collar goes with the neck: cloth within NearCm of the neck's skin (none past FarCm) takes Most of that skin's weights, as far as the skin is on the neck's bones (all of it from
	 * half, nothing under a tenth). A band with the trunk's weights stays behind when the head goes forward, and the throat comes through it. Returns how many vertices took some
	 */
	METAWEBHUMAN_API int32 RideOnNeck(const FBodySurface& Body, const TSet<int32>& NeckBones, TConstArrayView<FVector3f> Positions, float Most, float NearCm, float FarCm, int32 MaxInfluences,
		TArray<FWeights>& Weights);

	/** Skin with no cloth over it: per index of Of (vertices of Skin, whose Triangles wind as the body's) 1 where no vertex of the cloth lies in the column over it (2.2 cm wide,
	 *  up to OutCm out). An armpit's fold is open too: the cloth goes past it */
	METAWEBHUMAN_API void OpenSkin(TConstArrayView<FVector3f> Skin, TConstArrayView<uint32> Triangles, TConstArrayView<int32> Of, TConstArrayView<FVector3f> Cloth, TArray<uint8>& OutOpen,
		float OutCm = 8.f);

	/**
	 * What of a garment is not seen because another lies over it: per vertex 1 where the outer garments cover it and every vertex of it within MarginCm (so a band MarginCm
	 * wide inside the outer garment's edge stays). Its triangles are not drawn: what is not there cannot come through the garment over it.
	 * With its Triangles the band is measured from the outer garment's edge itself; without them from the garment's own next vertex outside, which lies further out than the
	 * edge by the reach of the test (2.2 cm) and by the garment's own long edges: nothing was left of a waistband 4 cm wide under a hem 4 cm over its lower seam
	 */
	METAWEBHUMAN_API void CoveredDeep(const FBodySurface& Body, TConstArrayView<FVector3f> Outer, TConstArrayView<FVector3f> Positions, float MarginCm, TArray<uint8>& OutDeep,
		TConstArrayView<int32> Triangles = TConstArrayView<int32>());

	/**
	 * What of a garment is never seen under one that hangs open: per vertex 1 where the outer garment's vertex next to it (within NearCm, on either side of it: a hood lies
	 * outside the back it must not come through) lies more than MarginMm deep in from its open edges (DepthMm: UMwhOutfitSizeData::CoverDepth)
	 */
	METAWEBHUMAN_API void UnderShell(TConstArrayView<FVector3f> Shell, TConstArrayView<uint8> DepthMm, TConstArrayView<FVector3f> Positions, float NearCm, float MarginMm,
		TArray<uint8>& OutDeep);

	/**
	 * A garment that hangs under another that hangs (a skirt under a coat): kept MarginCm inside the outer one's simulation mesh (Points, their outward Normals), whose
	 * vertices TuckUnder does not take: they stand further off the skin than it looks. Returns how many vertices moved
	 */
	METAWEBHUMAN_API int32 TuckUnderHanging(TConstArrayView<FVector3f> Points, TConstArrayView<FVector3f> Normals, float MarginCm, TArray<FVector3f>& Positions, float* OutMostCm = nullptr);

	/**
	 * Where a garment lies on one under it, it skins as that one does: Weights goes to the weights of the inner garment's vertices in the column, wholly where the two lie
	 * within NearCm of each other, not at all from FarCm, and over FadeCm round the inner garment's edge (a shirt's hem and the trousers it hangs over, each with its
	 * maker's weights, slid through each other at the hips in a run). Most: per vertex the most of it that follows (empty: 1). Returns how many vertices changed
	 */
	METAWEBHUMAN_API int32 FollowInner(const FBodySurface& Body, TConstArrayView<FVector3f> Inner, TConstArrayView<FWeights> InnerWeights, TConstArrayView<FVector3f> Positions,
		float NearCm, float FarCm, float FadeCm, int32 MaxInfluences, TArray<FWeights>& Weights, TConstArrayView<float> Most = TConstArrayView<float>());

	/** How far in each vertex may go: along the body's normal to the skin, or to the outermost of the garment under it (Inner, may be empty) within SideCm of that line, in cm (0:
	 *  it lies on it). A cloth particle's SideCm is about half the distance to its neighbours: the render mesh drawn between particles goes no deeper than they, and a
	 *  pocket's edge between them came through a top's hem */
	// (InnerNormals as for LiftOver: no further than to Inner's own surface either)
	METAWEBHUMAN_API void RoomUnder(const FBodySurface& Body, TConstArrayView<FVector3f> Inner, TConstArrayView<FVector3f> Positions, TArray<float>& OutRoom, float SideCm = 1.5f,
		TConstArrayView<FVector3f> InnerNormals = TConstArrayView<FVector3f>());

	/** Step 2: every vertex's skin weights from its closest point on the body (body mesh bones) */
	METAWEBHUMAN_API void TransferWeights(const FBodySurface& Body, TConstArrayView<FVector3f> Positions, int32 MaxInfluences, TArray<FWeights>& Out);

	/** The weight inpainting of Epic's Transfer Skin Weights node (its default method, InpaintWeights; Abdrashitov et al., "Robust Skin Weights Transfer via Weight Inpainting",
	 *  SIGGRAPH Asia 2023; the engine's FTransferBoneWeights): the garment vertices that lie on the body (the closest point within RadiusFraction of the garment's bounding box
	 *  diagonal, and the garment's normal there within NormalDeg of the body's: either way round when bLayered) take the closest point's weights; every other vertex takes weights
	 *  that interpolate smoothly across the garment's surface between them */
	struct FInpaintSettings
	{
		float RadiusFraction = 0.05f;
		float NormalDeg = 30.f;
		bool bLayered = true;
		int32 MaxIterations = 400;
		float Tolerance = 1e-3f;
	};
	struct FInpaintStats
	{
		int32 Vertices = 0;
		int32 Matched = 0;
		/** The vertices that were inpainted, and the connected pieces of them that no matched vertex touches (they keep the closest points' weights) */
		int32 Free = 0;
		int32 Unanchored = 0;
		int32 Iterations = 0;
	};
	/**
	 * Step 2 as Epic's pipeline does it for a garment that was not cut for this body: the transfer above, then (per connected piece of the vertices that did not match) the
	 * harmonic interpolation of the matched vertices' weights over the garment's surface: the cotangent Laplacian of the garment in its fitted shape, solved per bone by conjugate
	 * gradients from the weights of the nearest matched vertex. A convex mix of the matched weights: never negative, always summing to 1. Deterministic. The garment's
	 * seams (boundary vertices that share a position) are one node.
	 */
	METAWEBHUMAN_API FInpaintStats TransferWeightsInpaint(const FBodySurface& Body, const FTopology& Topology, int32 Lod, TConstArrayView<FVector3f> Positions, int32 MaxInfluences,
		const FInpaintSettings& Settings, TArray<FWeights>& Out);

	/**
	 * Step 2b, for a garment cut for another body (the content round's legacy garments): the transferred weights where the cloth lies on
	 * the body (they follow the skin under it, its corrective joints included), the garment's own authored weights (the same bones, as
	 * the body's) where it hangs away from it (a sleeve over a slim arm, a hem: the closest body point there is the ribs or the other leg,
	 * and the transferred weights tear the cloth). Per vertex a smooth step on its distance to the body's surface, from Near (all
	 * transferred) to Far (all its own); both in cm. Own: per vertex, empty for a vertex without own weights (it keeps the transferred).
	 */
	METAWEBHUMAN_API void BlendWeights(const FBodySurface& Body, TConstArrayView<FVector3f> Positions, float Near, float Far, TConstArrayView<FWeights> Own,
		TArray<FWeights>& InOutTransferred);

	/**
	 * A garment LOD's surface as the Creator's weight relaxation walks it: per material (one cloth render pattern each), its
	 * render vertices unwelded with their triangle neighbours, and the boundary vertices that share a position (a UV seam's
	 * two sides) as groups that are relaxed and merged as one
	 */
	struct METAWEBHUMAN_API FTopology
	{
		struct FLod
		{
			int32 NumVertices = 0;
			/** Per render vertex: its neighbours, Neighbors[NeighborStart[V] .. NeighborStart[V + 1]), ascending */
			TArray<int32> NeighborStart;
			TArray<int32> Neighbors;
			TArray<bool> bBoundary;
			/** Per material: its boundary vertices that share a position, each group's vertices in GroupVertices[GroupStart[G]
			 *  .. GroupStart[G + 1]); groups in the order of their positions (x, then y, then z) */
			TArray<int32> GroupStart;
			TArray<int32> GroupVertices;
			/** The materials' vertices in index order (a vertex belongs to one material) */
			TArray<int32> MaterialStart;
			TArray<int32> MaterialVertices;
			/** Per material, its groups GroupStart index range [MaterialGroupStart[M] .. MaterialGroupStart[M + 1]) */
			TArray<int32> MaterialGroupStart;
			/** The render triangles (three vertex indices each) and each vertex's first UV channel (empty: no CPU copy of them) */
			TArray<int32> Triangles;
			TArray<FVector2f> UV0;
			/** Layers of cloth a few mm apart in the cooked shape (a placket, a collar, a folded hem): per render vertex the nearest vertex of the layer under it
			 *  (LayerPartner), and for a vertex that has one over it, the nearest vertex of the layer over it (LayerOuter); INDEX_NONE for neither */
			TArray<int32> LayerPartner;
			TArray<int32> LayerOuter;
			/** Per vertex with a LayerPartner: the two face opposite ways (the two sheets of a fold, a hem's band: each has the other behind it, and the cooked shape alone
			 *  does not say which is the outer one, see StackTops) */
			TArray<bool> LayerFolded;
			/** LayerOuter for the lock of the weights: only of layers that lie across from each other, each along its OWN normal, and never one that leads back into the vertex' own
			 *  sheet by way of another (LockLayerWeights, mwh.Outfit.LockAcross) */
			TArray<int32> LockOuter;
			/** The vertices that share a place in the cooked shape, over all materials (the two sides of a UV or a normal seam): place P's in PlaceVertices[PlaceStart[P] ..
			 *  PlaceStart[P + 1]), two or more (WeldPlaces) */
			TArray<int32> PlaceStart;
			TArray<int32> PlaceVertices;

			/** A vertex's neighbours; the boundary vertices of group G (of NumGroups) */
			TConstArrayView<int32> NeighborsOf(int32 V) const { return MakeArrayView(Neighbors.GetData() + NeighborStart[V], NeighborStart[V + 1] - NeighborStart[V]); }
			TConstArrayView<int32> Group(int32 G) const { return MakeArrayView(GroupVertices.GetData() + GroupStart[G], GroupStart[G + 1] - GroupStart[G]); }
			int32 NumGroups() const { return FMath::Max(GroupStart.Num() - 1, 0); }
			TConstArrayView<int32> Place(int32 P) const { return MakeArrayView(PlaceVertices.GetData() + PlaceStart[P], PlaceStart[P + 1] - PlaceStart[P]); }
			int32 NumPlaces() const { return FMath::Max(PlaceStart.Num() - 1, 0); }
		};
		TArray<FLod> Lods;
	};

	/**
	 * How the fitted part of a garment that hangs lies on a body it was not cut for (LieOnBody). The push off the skin moves it by what each place of the skin needs, so
	 * the cloth followed each breast by itself, with a valley between them, and stood off the skin at its edges as far as anywhere. Cloth is taut from one support to the
	 * next, and an edge that is sewn to lie on the skin does
	 */
	struct FLieSettings
	{
		/** The cloth at its open edge keeps this far off the skin at most (cm), and further in EdgeSlope more a centimetre and EdgeCurve more a square centimetre; 0: no rule */
		float EdgeGapCm = 0.f;
		float EdgeSlope = 0.28f;
		float EdgeCurve = 0.06f;
		/** Turns of the smoothing that draws the cloth out of its hollows (never in); 0: none */
		int32 TautTurns = 0;
		/** How much more the cloth holds along a ring round the body than down it (0.5: the same) */
		float Across = 0.9f;
		bool IsOn() const { return EdgeGapCm > 0.f || TautTurns > 0; }
	};

	/** What lies on a garment's sheet (a binding, a waistband, a button: every part that is not joined to it, within 1 cm) goes where the cloth right under it went, with its own
	 *  distance off it. Before: all vertices before the garment was pushed off the skin and laid on it; Positions: after. Pushed and carried on their own (by the mean of the cloth
	 *  within 2 cm: MoveWith) a binding's inner side came out through a strap, and the cloth over the binding's outer side */
	METAWEBHUMAN_API void RideOnSheet(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Before, float LiftCm, TArray<FVector3f>& Positions);

	/** ... and skins as the cloth right under it does (the weights of its place on the sheet). By the skin nearest to each vertex the bottom of an armhole's binding took the arm's
	 *  weights and the cloth's edge under it the trunk's: with the arms up the binding stood 3 to 4.6 cm off the cloth like a cord. Returns the vertices whose weights were set */
	METAWEBHUMAN_API int32 RideWeights(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Positions, int32 MaxInfluences, TArray<FWeights>& Weights);

	/** A small stiff part of a garment (a button, a stud, an eyelet's ring) and the vertex of the cloth it sits on */
	struct FStiffPart
	{
		TArray<int32> Vertices;
		int32 Carrier = INDEX_NONE;
	};
	/** A garment's parts no longer than LongestCm: pieces of its mesh joined by the places their vertices share, those that touch (a button and its thread) as one; the carrier is the cloth's
	 *  vertex nearest to the part's middle, 1.5 cm off at most. Vertex by vertex such a part came apart: a shirt's button stood in two halves where the cloth under it is held on one side
	 *  and free on the other */
	METAWEBHUMAN_API void StiffPartsOf(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Positions, float LongestCm, TArray<FStiffPart>& Out);
	/** Each such part skins as its carrier does. Returns the vertices */
	METAWEBHUMAN_API int32 StiffWeights(TConstArrayView<FStiffPart> Parts, TArray<FWeights>& Weights);
	/** One such part drawn from the cloth as its carrier is: all of it from the carrier's triangle, as far as the carrier is. Positions, Normals, Tangents: of the part's vertices, in their
	 *  order. False (Out is empty): a vertex has no place on that triangle */
	METAWEBHUMAN_API bool StiffMapping(const struct FMeshToMeshVertData& Carrier, TConstArrayView<FVector3f> Particles, TConstArrayView<FVector3f> ParticleNormals,
		TConstArrayView<FVector3f> Positions, TConstArrayView<FVector3f> Normals, TConstArrayView<FVector3f> Tangents, TArray<struct FMeshToMeshVertData>& Out);

	/** What LieOnBody did: the places of the garment's sheet before it and how each moved (MoveWith carries it to other points) */
	struct FLieMove
	{
		TArray<FVector3f> At;
		TArray<FVector3f> Move;
	};

	/** Per vertex how far (cm, straight, ReachCm at most) the garment's open edge is: the border of its largest sheet of cloth where the garment is fitted (OwnShare small: the
	 *  hem that hangs does not count). Tape, facings and buttons that lie on the sheet are measured to the same edge */
	METAWEBHUMAN_API void EdgeDistance(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Positions, TConstArrayView<uint8> OwnShare, float ReachCm, TArray<float>& Out);

	/** Lays the fitted part of a hanging garment (OwnShare small) on the body, in place: in at its edges, out of its hollows. EdgeCm: EdgeDistance's. What is not part of the
	 *  sheet (tape, facings, buttons) moves with the sheet under it */
	METAWEBHUMAN_API void LieOnBody(const FBodySurface& Body, const FTopology::FLod& Lod, TConstArrayView<uint8> OwnShare, TConstArrayView<float> EdgeCm, const FLieSettings& Settings,
		TArray<FVector3f>& Positions, FLieMove* OutMove = nullptr);

	/** Moves points (a cloth's particles) as the sheet near them moved */
	METAWEBHUMAN_API void MoveWith(const FLieMove& Sheet, TArray<FVector3f>& Positions);
	/** The topology of every LOD whose index buffer has a CPU copy (Rest: the same mesh's cooked positions) */
	METAWEBHUMAN_API void BuildTopology(const FSkeletalMeshRenderData& RenderData, const TArray<FMwhFaceLodLayout>& Rest, FTopology& Out);

	/**
	 * Two layers of cloth a few mm apart must keep their order and their gap under every step of the fit: the vertex of the inner layer skins with the weights of the outer vertex over
	 * it (FTopology::FLod::LayerOuter), the outermost first (a stack of three layers takes the top one's). The last step of the weights. Returns the number of vertices that took theirs.
	 * bAcross: by FTopology::FLod::LockOuter. A pair is found along the normal of its outer vertex alone; near a fold the inner sheet's normal leans along the cloth, and the pair with it.
	 * At the seam of a hoodie's band the outer sheet took its weights from the inner one 1.6 cm further down, which had them from the outer sheet there: the 0.8 cm of cloth above the
	 * seam held the change of 2.4 cm between belly and thigh, and turned over in the squat (a dark slit along the band).
	 */
	METAWEBHUMAN_API int32 LockLayerWeights(const FTopology::FLod& Lod, TArray<FWeights>& Weights, bool bAcross);

	/**
	 * The layers of cloth as stacks (mwh.Outfit.Stack): per vertex the vertex of the outermost layer over it, itself where none lies over it. Whatever moves one vertex of a stack
	 * (weights, a lift, a pose's correction) is taken from its top, so the layers keep their order and their gap. A layer that faces as the one under it lies over it (LayerOuter).
	 * The two sheets of a fold face opposite ways and each has the other behind it: the sheet farther from the skin is the outer one, decided for each connected piece of a
	 * sheet as a whole (by index, as LockLayerWeights goes, the leading sheet changed from stack to stack). Positions: the fitted shape; returns the vertices that have a top.
	 */
	METAWEBHUMAN_API int32 StackTops(const FTopology::FLod& Lod, const FBodySurface& Body, TConstArrayView<FVector3f> Positions, TArray<int32>& OutTop);
	/**
	 * Which way a garment's cloth faces, a unit vector for each vertex (its triangles' normals by their area). Zero where it does not face away from the garment's middle
	 * (level, the cosine over LeastAway): a lining, the sheet under a fold, the facing that closes a band towards the body. Positions: this LOD's
	 */
	METAWEBHUMAN_API void OutwardNormals(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Positions, float LeastAway, TArray<FVector3f>& Out);
	/** LockLayerWeights by StackTops: every vertex skins with its stack's top. Returns the number of vertices that took theirs */
	METAWEBHUMAN_API int32 LockStackWeights(TConstArrayView<int32> Top, TArray<FWeights>& Weights);
	/**
	 * A lift's moves evened over the cloth (mwh.Outfit.LiftEven; cycle 8, round 2). LiftOver moves each vertex along the normal of the skin under it: in a hollow of the body (a heavy
	 * waist's crease, under the bust, an armpit) those ways run into each other, and the cloth between them folds and shows its inside as black slits (edges flat in the cooked shape and
	 * folded sharply after the lift: Hoodie over a skirt 14 before the lift and 113 after it, T-shirt 169 and 427). Each vertex's move from Before to Positions goes half way to the
	 * mean of its neighbours' moves (a seam's two sides as one), Passes times, and after each pass it is as long again as the lift made it: every vertex goes as far as before, its way
	 * is that of the cloth round it. Top (StackTops, or empty): a vertex under another takes its top's move. Returns the vertices whose place changed by over 0.1 mm
	 */
	METAWEBHUMAN_API int32 EvenLift(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Before, int32 Passes, TArray<FVector3f>& Positions, TConstArrayView<int32> Top = TConstArrayView<int32>());

	/**
	 * The vertices that share a place in the cooked shape stay in one place: their positions, or their weights, become one, the mean, in which a vertex counts the more the better it goes
	 * with the cloth round the place (two rings on each side: where the fit had thrown one side of an armpit's seam 8 cm out, the mean took both 4). The steps of the fit work vertex by vertex (a layer
	 * locked to the one over it, a garment that follows the one under it): the two sides of a seam came out with weights up to a third apart, and the seam stood open by 3 to 8 mm in a
	 * pose, a slit with the skin or the cloth's inside in it (a sweater's ribbed hem, a waistband). The weights' returns how many places had different ones.
	 */
	METAWEBHUMAN_API void WeldPlaces(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Cooked, TArray<FVector3f>& Positions);
	METAWEBHUMAN_API int32 WeldPlaces(const FTopology::FLod& Lod, int32 MaxInfluences, TArray<FWeights>& Weights);

	/**
	 * The resize graph's RecalculateNormals step (the render normals of the resized cloth, on by its RecalculateRenderNormals
	 * variable): each vertex's normal is the sum of its triangles' unnormalized normals (area weighted), its tangent the sum of
	 * its triangles' first-UV-channel tangents, made orthogonal to the normal; the bitangent keeps the vertex's handedness
	 * (BinormalSign). Written into the LOD's packed tangent buffer; a vertex no triangle uses keeps its frame.
	 */
	METAWEBHUMAN_API void RecalculateNormals(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Positions, TConstArrayView<float> BinormalSign,
		bool bHighPrecisionTangents, TArray<uint8>& InOutTangents);

	/**
	 * Step 3, the Creator's CorrectSkinWeights Relax: the vertices whose Selection is above 0 (a group of boundary vertices
	 * at one position counts as one, selected if any of them is), each pass in turn and in place: the mean of each bone's
	 * weight over the vertex, its neighbours (and the group's), averaged over the vertices that have the bone and normalized,
	 * then the vertex moves Factor * 0.95 of the way to it; Iterations passes; then the strongest MAX_TOTAL_INFLUENCES kept and a
	 * group's vertices given their merged weights. Deterministic.
	 */
	METAWEBHUMAN_API void RelaxWeights(const FTopology::FLod& Lod, TConstArrayView<uint8> Selection, int32 Iterations, float Factor, TArray<FWeights>& Weights,
		bool bSelectionAsFactor = false);

	/**
	 * A garment cut for another body skinned by the weights of the closest point on this one (the content round's legacy garments): where the
	 * cloth bridges a crease (the armpit, the waist, the crotch) neighbouring vertices find closest points on either side of it and take weights
	 * with no bone in common, so with the arms raised or a leg lifted the cloth between them is torn open to a sliver 40 cm long. The vertices whose weights
	 * differ from a neighbour's (half the L1 distance above JumpThreshold, across the cloth's seams too) mark a jump; the vertices within Rings of one
	 * are relaxed Iterations passes towards the average of themselves and their neighbours (each pass from the one before), the ones beyond keep theirs, so
	 * the jump becomes a ramp the cloth stretches along. Returns the number of vertices that mark a jump. Deterministic.
	 */
	METAWEBHUMAN_API int32 SmoothWeightJumps(const FTopology::FLod& Lod, float JumpThreshold, int32 Rings, int32 Iterations, float Factor, TArray<FWeights>& Weights,
		const TSet<int32>* JumpBones = nullptr);
	// (JumpBones: only weight that moves between these bones and the rest counts as a jump: a jump between two bones of the spine moves little in any pose, and smoothing it
	//  tore the layers of a placket apart)

	/**
	 * Weights without steps: a vertex whose weights change by more than Limit a centimetre of cloth towards a neighbour (the L1 distance; all of the step from twice the Limit) goes half
	 * way to its neighbours' mean, Rounds times. The skin's helper bones (a thigh's thigh_fwd and thigh_fwd_lwr) take and lose a quarter of the weight within 2 cm: on the skin, which has
	 * its correctives, nothing, on cloth a sharp pucker in a pose. Returns how many vertices moved
	 */
	METAWEBHUMAN_API int32 EvenWeights(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Positions, float Limit, int32 Rounds, TArray<FWeights>& Weights,
		TConstArrayView<float> Given = TConstArrayView<float>());
	// (Given: how far each vertex goes, 0 to 1, in place of what its steps say)

	/**
	 * How much each vertex is of the lower end of a long sleeve or trouser leg: 1 to FullCm from the end along the limb, 0 from FadeCm further. LimbOf: per bone the limb whose lower half
	 * (forearm or calf and all below it) it belongs to, from 1, 0: none. A limb whose cloth ends less than 12 cm past the elbow or knee has none. Returns whether there is any
	 */
	METAWEBHUMAN_API bool ShareOfLimbEnds(TConstArrayView<FVector3f> Positions, TConstArrayView<FWeights> Weights, TConstArrayView<uint8> LimbOf, float FullCm, float FadeCm, TArray<float>& Out);

	/** How far a vertex lies from the seam where a garment's own weights begin (OwnShare 0 on one side of it), along the cloth: 1 to half of ReachCm, 0 from ReachCm on */
	METAWEBHUMAN_API void ShareBesideSeam(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Positions, TConstArrayView<uint8> OwnShare, float ReachCm, TArray<float>& Out);

	/**
	 * Cloth bridges the hollow between two parts that move apart from each other (the breasts, each on its bone): skinned as the skin under it, it goes from the one to the
	 * other within a centimetre at the middle, and there it creased into a ragged fold when a large bust swung in a run. The two bones' weights are blurred over the
	 * cloth, about WidthCm wide, and taken where both reach: in the middle both carry it, over each part its own does. Returns how many vertices changed. Deterministic.
	 */
	METAWEBHUMAN_API int32 BridgeWeights(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Positions, int32 Left, int32 Right, float WidthCm, TArray<FWeights>& Weights);
	/** A simulation mesh's particles and their triangle neighbours as a LOD's surface (no seams, no UVs) */
	METAWEBHUMAN_API void SimulationTopology(TConstArrayView<uint32> Triangles, int32 Particles, FTopology::FLod& Out);

	/**
	 * How far the weights of a garment may differ between neighbouring vertices, by what the difference does in a pose. Two vertices a centimetre apart that skin to the arm and to the
	 * torso are a centimetre apart in the neutral pose and 40 centimetres apart with the arm overhead (linear blend skinning puts a vertex at the weighted sum of the bones' places),
	 * which is the cloth torn into slivers at the armpit; the same difference between two bones of the spine moves nothing. Every bone belongs to a group (0: the torso, the head,
	 * the neck: they move little against each other), each group has the Reach (cm) its bones' skin moves relative to the torso's in the poses that matter: the arm's, the leg's, the
	 * clavicle's. An edge of Length cm may grow to MaxGrowth times its length, so it may carry at most (MaxGrowth - 1) x Length of relative motion, the sum over the groups of the
	 * Reach times the change in the group's share of the weight between its ends. A group's left and right bones move against each other too: share that goes from the one side to
	 * the other along an edge (the crotch seam, the left thigh's vertices beside the right's) leaves the group's share as it is and counts with the group's SideReach.
	 */
	struct FStretchBound
	{
		/** The longest an edge may become relative to its neutral length (3: three times) */
		float MaxGrowth = 3.f;
		/** The shortest an edge counts for (cm): a seam's two sides, one point, lie at 0 and are held to the same weights */
		float MinEdgeCm = 0.3f;
		int32 MaxPasses = 400;
		/** How far a vertex on a violating edge moves to the average of the violating neighbours' weights per pass */
		float Step = 0.5f;
		/** Per body bone (the weights' bone indices): its group, 0 for none; group 1.. have a Reach in GroupReachCm[group] */
		TArray<uint8> BoneGroup;
		TArray<float> GroupReachCm;
		/** Per body bone: 1 for the right limb's (0: the left's, and every bone of group 0); per group: how far its left and its right bones' skin part in the poses that matter, where the two
		 *  meet (cm; empty or 0: not counted) */
		TArray<uint8> BoneSide;
		TArray<float> SideReachCm;
	};
	struct FStretchBoundStats
	{
		int32 ViolatingEdges = 0;
		int32 Relaxed = 0;
		int32 Passes = 0;
		int32 LeftViolating = 0;
	};
	/**
	 * Smooths a garment's weights only as much as the bound needs: every pass, a vertex on an edge that carries more relative motion than its length allows moves to the average of
	 * itself and its violating neighbours (across the cloth's seams too), in place and in index order, until no edge violates or MaxPasses; then a seam's two sides take their summed
	 * weights. Where the weights already vary slowly (the cloth's torso, the sleeve's arm) nothing moves, and the ramp between the arm's and the torso's weights is as wide as the bound
	 * asks, not a fixed number of rings. Positions: the garment in its neutral pose (the fitted shape). Deterministic.
	 * Tied (mwh.Outfit.BoundLocked; empty: none): per vertex the vertex whose weights it takes when the layers are locked (LockLayerWeights, LockStackWeights), itself where none.
	 * A stack is then one point of the bound with the edges of all its members, and its members leave with its weights: locked after the bound, a sleeve's rim gave its weights
	 * (all on the arm) to the trunk's seam allowance under it, whose neighbours in the trunk 0.5 cm away kept 0.4 to 0.5 of theirs on the arm: the one row of triangles between
	 * them was 12 cm long with the arm overhead (a strip of the trunk's cloth through the T-shirt's sleeve).
	 */
	METAWEBHUMAN_API FStretchBoundStats BoundWeightGradient(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Positions, const FStretchBound& Bound, TArray<FWeights>& Weights,
		TConstArrayView<int32> Tied = TConstArrayView<int32>());

	/**
	 * The poses a garment's weights are fitted to (FitWeightsToPoses): the body's bones in a handful of poses of its own clips (the arms raised, overhead, to the sides, forward,
	 * a run), with the rig's correctives in. Linear blend skinning puts a vertex that is weighted half to the trunk and half to the arm at the middle of the two places
	 * they take it to; with the arm overhead that middle lies inside the shoulder, and the cloth round the armhole folds over itself and through the body. The body's own skin
	 * survives the pose through joints that turn only part of the way with the arm; these poses say how far each joint turns, and which joints are fit for cloth.
	 */
	struct FPoseSet
	{
		/** Per body bone: its parent, INDEX_NONE for the root */
		TArray<int32> Parents;
		/** Per body bone: false for a bone the rig moves or scales against its parent in a pose (a muscle helper: its motion is the body's corrective for the skin weighted to it,
		 *  not a place for cloth that lies centimetres off that skin) */
		TArray<bool> bRigid;
		/** Skin[Pose][Bone]: the bone's skinning matrix in the pose (the bound reference pose to the pose, component space) */
		TArray<TArray<FMatrix44f>> Skin;
		/** Per body bone: its joint's place in the bound reference pose (component space), for the poses' joint places (Skin applied to it) */
		TArray<FVector3f> RefPosition;
		/** A limb whose turn against the trunk folds the cloth round its root */
		struct FLimb
		{
			/** The bone the trunk ends with on the limb's side (the clavicle): its parent is the trunk the limb's turn is measured against, its children are the limb's bones */
			int32 Girdle = INDEX_NONE;
			/** The limb's first bone (the upper arm) and its next (the forearm: it and its children go with the limb, whatever the elbow does) */
			int32 Bone = INDEX_NONE;
			int32 Next = INDEX_NONE;
		};
		TArray<FLimb> Limbs;

		bool IsValid() const { return !Skin.IsEmpty() && !Limbs.IsEmpty() && Parents.Num() == bRigid.Num() && Skin[0].Num() == Parents.Num(); }
	};
	/**
	 * The poses as they are baked once from the game's own clips (mwh.outfitposes, Content/MwhRig/OutfitPoses.bin): every body bone's local transform in each pose and in the
	 * reference pose of the body they were baked on. On another body a pose is what the clip gives it (ForBody): every bone's rotation as baked, its place the body's own
	 * and what the pose adds to it, its scale as the pose scales it. The clips are the same for every body and the rig's helper joints are scaled alike on each, so the
	 * body skinned with a baked pose is the live rig's.
	 */
	struct METAWEBHUMAN_API FBakedPoses
	{
		TArray<FString> Bones;
		TArray<FTransform3f> Reference;
		TArray<FString> Names;
		/** Poses[Pose][Bone] */
		TArray<TArray<FTransform3f>> Poses;

		bool Save(const FString& File) const;
		bool Load(const FString& File);
		/** The poses on a body: its bones' names and parents and its bound reference pose (local); the limbs are left to the caller */
		void ForBody(TConstArrayView<FName> BoneNames, TConstArrayView<int32> Parents, TConstArrayView<FTransform> ReferenceLocal, FPoseSet& Out) const;
	};
	struct FPoseFitSettings
	{
		/** How much the limb's motion may shorten an edge of the cloth in a pose: to 1 - 1 / RampSlack of its length (1.5: to a third). Past that the cloth has folded over itself */
		float RampSlack = 1.5f;
		/** How much it may lengthen one: by 1 / RampStretch of its length (0.5: to three times). Past that the cloth is torn into slivers */
		float RampStretch = 0.5f;
		/** The most passes of the relaxation that widens the ramp, and how many edges round the ramp as it is the relaxation may reach */
		int32 RampPasses = 200;
		int32 RampRings = 16;
		/** How strongly a vertex's weights stay near the ones it has (the least squares' second term) */
		float Stay = 0.02f;
		/** A vertex whose place in every pose is within this (cm) of where it should be keeps its weights */
		float KeepWithinCm = 0.2f;
		/** The most bones a refitted vertex keeps */
		int32 MaxBones = 8;
	};
	struct FPoseFitStats
	{
		/** Vertices whose share of a limb's motion the relaxation changed, and vertices given new weights */
		int32 Widened = 0;
		int32 Refit = 0;
		/** The refitted vertices' mean distance (cm) from where they should be, over the poses: with the weights they had and with the new ones */
		float OffBeforeCm = 0.f;
		float OffAfterCm = 0.f;
	};
	/**
	 * A garment's weights round a limb's root, made for the poses and not only for the neutral one. Per limb:
	 *  1. each bone's limb share: how much of the limb's turn against the trunk it makes over the poses (the clavicle 0.2, the half-way helper joints 0.5, the twist joints 0.8 to 1);
	 *     a vertex's share is its weights' sum of these: 0 on the bodice, 1 on the sleeve, a ramp between them where the garment's maker, or the body's skin under it, put it;
	 *  2. the ramp is widened where the poses need it and nowhere else. Along an edge whose ends differ in share by D, the limb's motion against the trunk (M cm along the edge
	 *     in a pose) changes the edge's length by D x M. Where that shortens the edge too far the cloth folds over itself (over the shoulder of a raised arm); where it lengthens
	 *     it too far it is torn into slivers (under the arm). The shares are relaxed, edge by edge, until no edge does either in any pose (FPoseFitSettings);
	 *  3. where a vertex should be in each pose: the dual quaternion blend (Kavan et al. 2008) of the bones it is weighted to, with its share changed as 2 says (towards its limb
	 *     bones or its trunk bones), so a vertex part of the way turns part of the way round the joint and keeps its distance from it, where linear blending pulls it into the
	 *     shoulder. A bone that is not rigid counts as the joint it hangs from, and what it adds to that joint's motion is carried along unchanged (the cloth on the chest
	 *     still follows the chest's muscle); not carried is a helper that turns part of the way with the limb where the weights are the garment's own (OwnWeights) and not the
	 *     skin's: made on another body's rig, on this one that helper is not where their maker saw it;
	 *  4. the weights: per vertex, non-negative least squares over the rigid bones its section skins with (its own, and the limb root's joints: the helpers that turn part of
	 *     the way are the stages a vertex goes through), nearest the places of 3 in every pose (the weight step of Le and Deng's skinning decomposition, 2012; Kavan et al. 2009
	 *     show linear blending through a few in-between bones approximates the non-linear blend). A bone that is not rigid is never solved for (its motion on this body is not
	 *     the baked one's); the carried ones keep the weight they are carried with. A vertex already where it should be in every pose keeps its weights, and so does the cloth
	 *     past the limb's next joint (the elbow, the forearm).
	 * SectionOfVertex / SectionBones: the bones a vertex may name (its render section's bone map, as body bones); an empty SectionBones allows every bone.
	 * OwnWeights: per vertex, not 0 where the weights are the garment's own; empty: none are.
	 * Deterministic. Positions: the fitted shape (the bound reference pose).
	 */
	METAWEBHUMAN_API FPoseFitStats FitWeightsToPoses(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Positions, const FPoseSet& Poses, const FPoseFitSettings& Settings,
		TConstArrayView<int32> SectionOfVertex, TConstArrayView<TBitArray<>> SectionBones, TConstArrayView<uint8> OwnWeights, TArray<FWeights>& Weights);
	/**
	 * A garment's shape corrected per pose (pose space deformation: Lewis, Cordner and Fong 2000; what a rigger sculpts as corrective shapes for a raised arm, made here
	 * for any garment on any body). Skin weights place every vertex by its bones alone: with an arm raised, the cloth between a sleeve and a bodice is crumpled into
	 * slivers where the weights gather it and drawn through the skin where the arm's muscles bulge, and no weights avoid both (Docs/CONTENT_ROUND.md, sections 10 to 13).
	 * So in each baked pose with a limb raised the skinned garment is given the shape it should have there, and the difference is kept as a move of the vertex in the
	 * rest pose, one set per pose and limb; at runtime the sets are blended by where the limb points (PoseCorrectiveWeights) and added to the fitted shape the GPU skins.
	 * The shape in a pose:
	 *  1. smoothed where the pose strains the limb's cloth: the vertices on an edge that the pose makes longer than StretchMax or shorter than ShrinkMin times its fitted
	 *     length, with an end weighted to the limb and both ends within Reach limb lengths of the limb's root, and Rings rings round them (the last ring half as
	 *     much), move to the average of their neighbours (across the cloth's seams too), SmoothPasses passes. A crumple becomes a fold, a sliver a strip. The cloth's
	 *     own rims and the ring next to one move half as much, a rim's vertex along its rim only (the whole average would shrink the opening), and a rim that is
	 *     not the limb's own cloth (a collar next to the shoulder) stays;
	 *  2. out of the posed body: a vertex weighted to the limb that lies less than ClearanceCm outside the posed skin, down to MaxDepthCm under it, moves out along
	 *     the skin's normal (only as far as that brings it further from the skin nearest to it: all the way in the open, not at all in an armpit's hollow);
	 *     cloth with only a little of its weight on the limb moves only where it lies under the skin, to SkinClearanceCm outside it (a bodice lifted off the
	 *     skin wherever it is near comes through the collar that lies on it); cloth with none of its weight on the limb (a bodice's chest, the hem under a
	 *     collar's rib, what was smoothed) is not pushed for where it lies (brought out from under the skin it stands in front of the collar's rib, whose rim
	 *     stays), it is only not left nearer the skin than the pose had it before the smoothing (the flesh a raise moves stands further out than the baked
	 *     pose's skin); a short sleeve
	 *     (ShortLimb) is kept ShortClearanceCm off the skin; on a long one an edge of the limb's own cloth longer than SampleEdgeCm is tested at its middle too,
	 *     and its triangle at its own, and where a middle lies under the skin their corners go out by what brings it out; the push is smoothed over the
	 *     neighbours and never under what a vertex needs, and a layer of cloth over another goes out at least as far as the one under it.
	 * The move in the rest pose is the pose's move through the inverse of the vertex's blended bone matrix (at most MaxRestGain times as long: where the blend
	 * nearly collapses the inverse grows). Deterministic.
	 */
	struct FPoseCorrectiveSettings
	{
		/** A limb counts as raised in a pose from this angle of its first bone from straight down in the trunk's frame (LimbElevation, degrees): poses under it are keys with
		 *  no move. In the trunk's frame a bow with the arms along the head is raised arms, and a run's arm swing (28 to 34 degrees) is not */
		float ElevationFrom = 60.f;
		float StretchMax = 1.6f;
		float ShrinkMin = 0.6f;
		float MinEdgeCm = 0.3f;
		int32 Rings = 2;
		int32 SmoothPasses = 10;
		float Reach = 1.15f;
		/** The share of a vertex's weight on the limb's bones from which it is the limb's cloth */
		float LimbShare = 0.05f;
		float ClearanceCm = 1.4f;
		/** ... and how far outside the skin cloth that is not weighted to the limb is put where it lies under it (the limb's rule from a tenth more than LimbShare
		 *  of the weight, the two blended between) */
		float SkinClearanceCm = 0.3f;
		/** Cloth with more than PastFrom of its weight on the bones from the limb's next joint on (a sleeve's forearm) takes less of a move, and from PastTo none:
		 *  the keys are the limb's directions and say nothing of the next joint's bend or the forearm's twist, and a move made for one twist, blended in at
		 *  another, turns a push off the skin into a slide round the arm (the forearms of a thin body's sleeves crumpled: its cloth lies near the skin there) */
		float PastFrom = 0.25f;
		float PastTo = 0.75f;
		/** A sleeve whose cloth ends before this share of the way from the limb's root to its next joint is a short one: it hangs free round the limb and is kept
		 *  ShortClearanceCm off the skin (the whole clearance folds a T-shirt's sleeve between the arm and the trunk) */
		float ShortLimb = 0.85f;
		float ShortClearanceCm = 0.4f;
		/** On a long sleeve, an edge of the limb's own cloth longer than this in the pose is also tested at its middle, and its triangle at its own (cm; 0: only
		 *  the vertices are tested): a triangle a few centimetres long cuts under a round arm's skin between corners that are clear of it */
		float SampleEdgeCm = 2.f;
		/** How far under the skin a vertex may lie and still be brought out; and a vertex with no skin within this of it is left alone */
		float MaxDepthCm = 6.f;
		int32 PushPasses = 6;
		/** A vertex whose push direction disagrees with a pushed neighbour's (an armpit's hollow, between a thin arm's skin and the trunk's: pushed off each in turn, the cloth
		 *  there tore into shards) is pushed less: the lowest dot product of its push direction with a pushed neighbour's goes from PushCoherenceFrom (none of the push) to
		 *  PushCoherenceTo (all of it). PushCoherenceTo not above PushCoherenceFrom: off */
		float PushCoherenceFrom = 0.f;
		float PushCoherenceTo = 0.f;
		/** Moves under this (cm, in the pose) are not kept */
		float MinMoveCm = 0.02f;
		float MaxRestGain = 4.f;
		bool bSmooth = true;
		bool bPush = true;
		/** The layers of cloth move as their stack's top does (StackTops): in every pass of the smoothing and in the move that is kept. false: each layer for itself */
		bool bStack = false;
		/** The line along which a sheet is folded back under itself (a hem's edge in a garment made of two sheets) is one of the cloth's own rims: it moves along itself
		 *  only. false: it is smoothed as cloth in the middle of a sheet, and the hem draws back up the sleeve */
		bool bFoldRims = false;
	};
	struct FPoseCorrectives
	{
		/** One limb's moves in one pose: vertices and their moves in the rest pose (cm); empty where the limb is not raised or nothing moves */
		struct FKey
		{
			TArray<int32> Vertices;
			TArray<FVector3f> Moves;
		};
		struct FLod
		{
			/** Keys[Limb][Pose] */
			TArray<TArray<FKey>> Keys;
		};
		/** Directions[Limb][Pose]: where the limb points in the pose (from its root joint to its next joint), in the frame of the trunk it hangs from (unit) */
		TArray<TArray<FVector3f>> Directions;
		TArray<FLod> Lods;
		/** LOD 0: vertices moved in any pose, the longest move in a pose and in the rest pose (cm), vertices smoothed and pushed (summed over the poses) */
		int32 Moved = 0;
		float MaxMoveCm = 0.f;
		float MaxRestMoveCm = 0.f;
		int32 Smoothed = 0;
		int32 Pushed = 0;
		/** LOD 0: the limb's vertices with no skin within MaxDepthCm of them in a pose, which are left alone (summed over the poses) */
		int32 Far = 0;
		int32 Poses = 0;

		bool IsEmpty() const { return Poses == 0 || Lods.IsEmpty(); }
	};

	/** The same for the poses' moves: the vertices of one place move together, as those of them that move do */
	METAWEBHUMAN_API void WeldPlaces(const FTopology& Topology, FPoseCorrectives& Correctives);
	/**
	 * Positions / Weights: per LOD the fitted shape and the weights the GPU skins it with (body bones, as Quantize makes them). Body: the body the garment was fitted
	 * to, in the same rest pose, with its skin weights. Poses.Limbs are the limbs; left from right by the line between the first two limbs' root joints.
	 */
	METAWEBHUMAN_API void MakePoseCorrectives(const FTopology& Topology, TConstArrayView<TArray<FVector3f>> Positions, TConstArrayView<TArray<FSkelMeshSkinWeightInfo>> Weights,
		const FPoseSet& Poses, const FBodySurface& Body, const FPoseCorrectiveSettings& Settings, FPoseCorrectives& Out, const std::atomic<bool>* Cancel = nullptr);
	/** What lies on the garment's sheet (RideOnSheet) is moved in every pose as the cloth right under it is: moved on its own, a binding came off its edge by a centimetre at the armpit */
	METAWEBHUMAN_API void RideCorrectives(const FTopology& Topology, TConstArrayView<TArray<FVector3f>> Positions, FPoseCorrectives& Correctives);
	/** ... and a small stiff part as its carrier is (StiffPartsOf, per LOD) */
	METAWEBHUMAN_API void StiffCorrectives(TConstArrayView<TArray<FStiffPart>> Parts, FPoseCorrectives& Correctives);
	/**
	 * How much of each key pose a limb takes where it points now: Shepard's interpolation over the keys' directions (each key by the inverse fourth power of the
	 * angle between its direction and Direction, a small angle counting as SoftDeg), summing to 1, then each key's share faded out from FarFromDeg to FarToDeg of
	 * that angle (a correction is only right near the pose it was made in); weights under 0.01 are dropped. Exact at a key, smooth between keys, and the keys with
	 * no move (the arm down, a walk, a run) bring the correction to nothing as the limb comes down.
	 */
	METAWEBHUMAN_API void PoseCorrectiveWeights(TConstArrayView<FVector3f> KeyDirections, const FVector3f& Direction, TArray<float>& OutWeights, float SoftDeg = 2.f,
		float FarFromDeg = 30.f, float FarToDeg = 60.f);
	/** Where a limb points in a pose given by its joints' places and the trunk's skinning matrix: the direction PoseCorrectiveWeights compares */
	METAWEBHUMAN_API FVector3f LimbDirection(const FMatrix44f& TrunkSkin, const FVector3f& Root, const FVector3f& Next);
	/** The angle (degrees) of that direction from straight down along the trunk: 0 hanging, 90 level, 180 along the head */
	METAWEBHUMAN_API float LimbElevation(const FVector3f& Direction);

	/**
	 * The triangles of a garment LOD in the pieces of its UV layout that Rects name (u0, v0, u1, v1 of the first UV channel, and the bits a piece takes): a piece
	 * is an island of the layout (triangles that share vertices), and a triangle takes the bits of the first rectangle that holds the centre of its island's
	 * UV box (Sides[Triangle] |= bits; Sides: one per triangle). Returns the number of triangles marked; none without a first UV channel. Deterministic.
	 */
	METAWEBHUMAN_API int32 MarkUvIslands(const FTopology::FLod& Lod, TConstArrayView<TPair<FVector4f, uint8>> Rects, TArray<uint8>& Sides);
	/**
	 * Where a piece of the garment is not drawn (MarkUvIslands), the cloth that was sewn along it ends at the seam, and one sees through beside what lay over the piece: the
	 * women's Shirt, whose facing beside the button band is such a piece, stood open by a slit of a millimetre down its whole front. The vertices of that seam go Cm on along
	 * the hidden piece, which leads under the band. Only the neighbour with the longest seam, and less near where a third piece is sewn to the same place (a collar). Returns
	 * the vertices moved
	 */
	METAWEBHUMAN_API int32 TuckSewnEdge(const FTopology::FLod& Lod, TConstArrayView<FVector4f> Rects, float Cm, TArray<FVector3f>& InOutPositions);
	/**
	 * A crease of the cooked shape made round: the edges folded by more than FromDegrees inside the UV rectangles are looked up, and the cloth of their pieces within ReachCm of them goes
	 * Rounds half steps towards its neighbours' mean. The other pieces there (a button band, its buttons) move with the cloth beside them. Returns the vertices moved
	 */
	METAWEBHUMAN_API int32 EaseCreases(const FTopology::FLod& Lod, TConstArrayView<FVector4f> Rects, float FromDegrees, float ReachCm, int32 Rounds, TArray<FVector3f>& InOutPositions);

	/**
	 * A piece of a garment that hangs: one of the legacy Hoodie's drawstrings. It is cut as a tube that starts behind the collar's eyelet and stands straight out
	 * of it (the old garment's Blueprint hung it with a physics asset of its own, which the browser's garment has not). Hung, it comes out of the eyelet and lies
	 * down the cloth: one smooth map for the whole piece (its vertices, every LOD's, and its simulation particles), so the tube keeps its round section and its length.
	 *  - It hangs straight from the eyelet to its tip (Stations: 0 and its length): down, or leaning out just as far as the cloth under it needs.
	 *  - The end behind the eyelet is brought to the eyelet's surface and lies flat on it: the open end faces the cloth, and the string leaves the eyelet.
	 */
	struct FHungPiece
	{
		/** As cut: the end behind the eyelet, the way the piece stands, across it, and up from it; how far along it the garment's surface is (the eyelet) */
		FVector3f Root = FVector3f::ZeroVector, Axis = FVector3f::YAxisVector, Side = FVector3f::XAxisVector, Up = FVector3f::ZAxisVector;
		float Start = 0.f;
		/** Its half thickness, and its length from the eyelet to the tip (cm) */
		float Radius = 0.f, Length = 0.f;
		/** Hung: at each station its distance from the eyelet along the piece, its place, and the way its front faces there */
		TArray<float> Stations;
		TArray<FVector3f> Places, Fronts;
		/** The cloth it lies on, every half centimetre down it from the eyelet: LOD 0's triangle there and where in it. The string skins as that cloth does */
		struct FUnder
		{
			int32 Corners[3] = { INDEX_NONE, INDEX_NONE, INDEX_NONE };
			FVector3f Bary = FVector3f::ZeroVector;
		};
		static constexpr float UnderStep = 0.5f;
		TArray<FUnder> Under;

		/** How far a point of the piece as cut is from the eyelet, along the piece (negative: behind it) */
		float Along(const FVector3f& P) const { return FVector3f::DotProduct(P - Root, Axis) - Start; }
		/** A place of the hung piece: Along it from the eyelet (none behind it), across it and in front of its middle line */
		METAWEBHUMAN_API FVector3f Place(float Distance, float Across, float Front) const;
		/** How far a point is from the hung piece's middle line (cm) */
		METAWEBHUMAN_API float DistanceTo(const FVector3f& P) const;
		/** A point of the piece as cut, hung */
		FVector3f Place(const FVector3f& P) const { return Place(Along(P), FVector3f::DotProduct(P - Root, Side), FVector3f::DotProduct(P - Root, Up)); }
	};

	/**
	 * The hanging pieces of a garment LOD: each island of the layout whose UV box has its centre in one of Rects (as MarkUvIslands finds them) is hung in Positions.
	 * Pieces: made from LOD 0 (the first call, empty), then the same for the other LODs. ClearanceCm: how far in front of the cloth the string's back lies. A piece
	 * that already points down by more than 60 degrees is left alone. OutVertices: per piece, this LOD's vertices. Returns the vertices moved. Deterministic.
	 */
	METAWEBHUMAN_API int32 HangUvIslands(const FTopology::FLod& Lod, TConstArrayView<FVector4f> Rects, float ClearanceCm, TArray<FHungPiece>& Pieces,
		TArray<FVector3f>& Positions, TArray<TArray<int32>>& OutVertices);

	/**
	 * The simulation particles of a hanging piece as a ribbon: two side by side at each level down the string (an odd one: between the two at the eyelet). The ribbon is
	 * wider than the string (it is not drawn): a narrow one turned about its own line as it swung, and the string with it. The cooked simulation mesh has 13 to 15 particles a string, thinned to an uneven crumple of triangles round the tube: drawn from those the string
	 * was torn (cycle 7). The same particles laid out evenly bend and swing as a string does, and the render mesh follows them exactly (MapToRibbon).
	 */
	struct FRibbon
	{
		int32 Piece = INDEX_NONE;
		/** Per level: its distance from the eyelet, its particles; the odd one (INDEX_NONE: none); half the ribbon's width (cm) */
		TArray<float> Levels;
		TArray<int32> Left, Right;
		int32 Odd = INDEX_NONE;
		float Half = 0.f;
	};

	/**
	 * A garment's simulation particles of the hung pieces: a piece of the simulation mesh (its triangles' connected particles) that lies mostly within 1 cm of a hung
	 * piece's LOD 0 vertices (before the hang) is laid out as its ribbon. OutTriangles: the simulation mesh's triangles with the ribbons' in place of those pieces'
	 * (facing the front). OutMoved, OutReach: the particles moved, and how far down the string each is (0 at the eyelet). Deterministic.
	 */
	METAWEBHUMAN_API void HangParticles(TConstArrayView<FVector3f> Lod0Before, TConstArrayView<FHungPiece> Pieces, TConstArrayView<TArray<int32>> PieceVertices,
		TConstArrayView<uint32> Triangles, TArray<FVector3f>& Particles, TArray<FRibbon>& OutRibbons, TArray<uint32>& OutTriangles, TArray<int32>& OutMoved, TArray<float>& OutReach);

	/**
	 * How the render vertices of a hung piece follow its ribbon (the engine's cloth mapping, per vertex the triangle it rides on and where: FMeshToMeshVertData), from
	 * the places, normals and tangents they are fitted with: at rest each is drawn exactly where it was fitted. bBends (LOD 0, whose tube has a ring every centimetre): they
	 * ride on the ribbon level by level, and the string bends as it does. Else on its two ends, and the string stays straight between: a tube that has lost rings (the lower
	 * LODs) splits open where it bends. The end at the eyelet is not simulated: it stays with the garment's skin.
	 */
	METAWEBHUMAN_API void MapToRibbon(const FHungPiece& Piece, const FRibbon& Ribbon, TConstArrayView<uint32> SimTriangles, TConstArrayView<FVector3f> Particles, TConstArrayView<int32> Vertices,
		TConstArrayView<FVector3f> Before, TConstArrayView<FVector3f> Positions, TConstArrayView<FVector3f> Normals, TConstArrayView<FVector3f> Tangents, bool bBends,
		TArray<struct FMeshToMeshVertData>& Out);

	/**
	 * The simulation mesh brought to the fitted render mesh: rounds in which each particle takes the mean of what the render vertices drawn from it (the cooked mapping:
	 * Vertices, Cooked) lack to their fitted place (Positions), spread smoothly over the mesh, coarsely first. The fit moves both meshes by the same field, but the push off
	 * the skin and the layers' steps move each its own way, up to 3.6 cm apart on a very large bust. Vertices more than 6 cm off, or whose cooked place is far off its
	 * triangle, are left out; a particle moves 4 cm at most, and none when the whole is not nearer after it. Deterministic.
	 */
	METAWEBHUMAN_API void SettleParticles(TConstArrayView<uint32> SimTriangles, TConstArrayView<struct FMeshToMeshVertData> Cooked, TConstArrayView<FVector3f> Positions, TArray<FVector3f>& Particles,
		TConstArrayView<uint32> NormalTriangles = TConstArrayView<uint32>());

	/**
	 * The cloth mapping made again for the fitted shapes: each render vertex's place on the simulation mesh (which triangle, where on it, how far off it) so that at
	 * rest it is drawn exactly where it was fitted. The cooked mapping holds the places from the garment as cut; the fit moves the render mesh and the simulation mesh
	 * each by its own steps (the push off the skin, the layers), and the garment was drawn up to 2 cm from its fitted place wherever the cloth is free: the skin came
	 * through the Shirt's back on the heavy body, and the cloth stepped where it meets the skinned part (Docs/CYCLE7A.md, "Bugs").
	 * Cooked: the vertices' cooked entries (their triangle is the start; a neighbour's is taken when the vertex now lies past that triangle's edge); Vertices: their
	 * indices. An entry that finds no good place stays as cooked. Returns how many were made; OutMostOffCm: how far the farthest vertex is still drawn from its fitted
	 * place. NormalTriangles: the triangles that make the particles' normals (none: all; pleated cloth: the panels one sees). Deterministic.
	 * Sheet (OuterSheet; none: not): a vertex on a triangle that is not of the outer sheet is placed on the outer one over it, as deep under it as it was fitted, where
	 * one lies within 1.5 cm: both sheets of the cloth are drawn from one. OutOnSheet: how many
	 * An entry that is drawn skinned (its fourth index 0xFFFF) stays as cooked, but for the ring: with Free (per particle, how far the simulation lets it leave its skinned
	 * place, cm) a skinned vertex under a triangle of the outer sheet whose three particles may move, in the 15 cm over
	 * the garment's lowest edge, is drawn from there too. The women's T-shirt has a flat sheet 7 cm over
	 * its hem that closes it off against the body, skinned, the wall round it cloth: where the cloth moved in by a cm its edge stood out. OutRing: how many
	 */
	METAWEBHUMAN_API int32 RefitClothMapping(TConstArrayView<uint32> SimTriangles, TConstArrayView<FVector3f> Particles, TConstArrayView<int32> Vertices, TConstArrayView<struct FMeshToMeshVertData> Cooked,
		TConstArrayView<FVector3f> Positions, TConstArrayView<FVector3f> Normals, TConstArrayView<FVector3f> Tangents, TArray<struct FMeshToMeshVertData>& Out, float& OutMostOffCm,
		TConstArrayView<uint32> NormalTriangles = TConstArrayView<uint32>(), TConstArrayView<uint8> Sheet = TConstArrayView<uint8>(), int32* OutOnSheet = nullptr,
		TConstArrayView<float> Free = TConstArrayView<float>(), int32* OutRing = nullptr);

	/**
	 * The outer sheet of a simulation mesh that is closed like the garment it was made from, an outer and an inner sheet: per triangle 1 where it faces away from the skin
	 * under it. The two sheets do not know each other in the simulation: a T-shirt's inner one swung out through the outer one by up to 0.8 cm at the hips and stood there
	 * with a level edge. Empty where the mesh has no inner sheet (under one triangle in twenty faces the skin)
	 */
	METAWEBHUMAN_API void OuterSheet(const FBodySurface& Body, TConstArrayView<uint32> SimTriangles, TConstArrayView<FVector3f> Particles, TArray<uint8>& OutOuter);

	/** The normals a cloth simulation gives its particles, along which the mapping's distances run: each its triangles' unit normals, summed. They are (B - A) x (C - A), into the
	 *  body on our garments: the cooked distances lie along these (measured: slope -1 against the other way round), and what is worked out with
	 *  the other sign is drawn as far inside as it should lie outside */
	METAWEBHUMAN_API void ParticleNormals(TConstArrayView<uint32> Triangles, TConstArrayView<FVector3f> Particles, TArray<FVector3f>& Out);
	/** The same into memory the caller has, as many as Particles (the simulation's own arrays are aligned: another type) */
	METAWEBHUMAN_API void ParticleNormalsInto(TConstArrayView<uint32> Triangles, TConstArrayView<FVector3f> Particles, TArrayView<FVector3f> Out);

	/**
	 * Pleats of which only the knife edges are simulated: a smooth ring that widens and narrows (Ring, triangles over the edges alone). Simulated themselves, the folds
	 * under the pleats passed through to the outside, a third of them in a run: nothing holds a cloth's layers apart. Folds: per row down the skirt and per pleat round
	 * it (PerRow) five particles: the pleat's knife edge and the next one, the start of the face that ends at the next, and the folded-under panel's two ends. The two
	 * panels have particles, and so normals, of their own.
	 */
	struct FPleats
	{
		/** A face's width by its folded-under panel's; how far in a fold lies shut, and at most open (cm); the folded-under panel's width (cm, of the fitted size: MeasurePleats) */
		float FaceOverUnder = 3.f, ShutCm = 0.f, OpenCm = 0.f, UnderCm = 0.f;
		int32 PerRow = 0;
		/** The simulation mesh's particles, the folds' among them */
		int32 NumParticles = 0;
		/** How far in a fold lies at most at the hem (cm; 0: OpenCm, as everywhere), and how much of ShutCm in the first row, where the pleats come out from under the sewn part */
		float OpenHemCm = 0.f, ShutTop = 1.f;
		/** HangPleats: how far the pleats lean out below the sewn part at rest (sine of the angle; 0: not at all), and how much of a swing further in is left */
		float Flare = 0.f, FlareGive = 0.25f;
		/** ... and per pleat how much of it has room (1; less where a coat hangs close over it): MeasurePleatRoom. Empty: all */
		TArray<float> Room;
		TArray<uint16> Folds;
		TArray<uint32> Ring;
	};
	/** The pleats of a size (UMwhOutfitSizeData::ClothFolds, ClothFoldRule, ClothRing); none when they do not name NumParticles particles in whole rows */
	METAWEBHUMAN_API TSharedPtr<FPleats> MakePleats(TConstArrayView<uint16> Folds, const FVector3f& Rule, TConstArrayView<uint16> Ring, int32 NumParticles);
	/** The folded-under panel's width on a fitted simulation mesh: half of what the pleats stand apart in the first row, where they are shut */
	METAWEBHUMAN_API void MeasurePleats(FPleats& Pleats, TConstArrayView<FVector3f> Particles);
	/**
	 * Every fold where its two knife edges put it: the folded-under panel back from its edge, the face forward from there to the next edge, a triangle of their two widths
	 * over the edges' distance. Shut, the fold lies under the pleat before; wide open, the cloth is flat; always on the inside. (Tools/garments/patterns/pleats.py cuts the
	 * garment by the same rule: fold_places.) Writes the folds' own particles only.
	 */
	METAWEBHUMAN_API void FoldPleats(const FPleats& Pleats, TArrayView<FVector3f> Particles);
	/**
	 * A column of knife edges that the solver has rolled up (over a lifted thigh in the Run its lower rows swing up and over, and the pleats beside it are pulled across them: a knot) hangs down
	 * again: a part of it that rises further than the thighs do (ThighDegrees: the steeper one's angle from straight down), or lies along the ring, and what hangs from it, takes the direction of
	 * the parts round about; its length stays. What hangs as it should is not touched; the rows that are held never are. Lean (0..1): a part that leans out further than the thighs by more than
	 * some 12 degrees is let out by less and less (18 more at most): the hem a thigh has thrown up stood out level like a horn. Up: against gravity in the particles' space. Thighs: capsules (two ends
	 * each: place, radius) that what is moved stays off as far as the solver had it, 5 cm at most: on a heavy body the front of the thighs stands out further than their bones say. The number of
	 * parts that lost more than half of their own direction. Before IronPleats
	 */
	METAWEBHUMAN_API int32 UnrollPleats(const FPleats& Pleats, const FVector3f& Up, float ThighDegrees, float Lean, TConstArrayView<FVector4f> Thighs, TArrayView<FVector3f> Particles);
	/**
	 * The knife edges as simulated, ironed: each straighter from row to row (Turns times) and round the ring (Rounds times), without shrinking the skirt; the first row stays. An edge that
	 * stood a centimetre out of line with the rows over and under it bent the face between so far that the folded-under panel came through it as a dark slit. Before FoldPleats
	 */
	METAWEBHUMAN_API void IronPleats(const FPleats& Pleats, int32 Turns, int32 Rounds, TArrayView<FVector3f> Particles);
	/**
	 * The set of the pleats, which the simulated ring has none of: (1) the knife edges stand evenly round it (each slides along the ring to the middle between its neighbours, EvenTurns
	 * times; 0: as simulated); (2) below the sewn part each column hangs a little outward by itself (FPleats::Flare times Share; 0: as simulated): a part of the column that leans further
	 * in is turned out, all but FlareGive of it, one that leans further out stays. The ring is as wide as the hips: the leading thigh used it up and drew the hem in under the seat, and at
	 * rest it hung as a tube. Only outward, so that no skin comes through by it, only while the hips are upright, and not into the arms (pairs of capsule ends: place, radius). Up: against
	 * gravity in the particles' space. After IronPleats, before FoldPleats
	 */
	METAWEBHUMAN_API void HangPleats(const FPleats& Pleats, const FVector3f& Up, int32 EvenTurns, float Share, TConstArrayView<FVector4f> Arms, TArrayView<FVector3f> Particles);
	/** The skin beside a pleated skirt: for each knife edge of the first Rows rows, in the folds' order, the body's vertex nearest to it at the fit with its place and normal
	 *  there, and how far outside it the edge lay (Gap, cm along the normal). Rows may be more than the skirt has: the others stand for places straight below the hem.
	 *  Bones, RefInverse, Shares and Ends (one end into Shares per point) pose them: the caller fills those in */
	struct FPleatSkin
	{
		int32 Rows = 0;
		TArray<int32> Vertices;
		TArray<FVector3f> Points, Normals;
		TArray<float> Gap;
		TArray<int32> Bones;
		TArray<FMatrix44f> RefInverse;
		TArray<TPair<int32, float>> Shares;
		TArray<int32> Ends;
	};
	/** Particles: the fitted simulation mesh; the rows down to DownCm under the first, and with all of them BeyondCm more below the hem (a raised thigh brings that skin under it);
	 *  Body, Triangles: the skin it was fitted to */
	METAWEBHUMAN_API void MakePleatSkin(const FPleats& Pleats, TConstArrayView<FVector3f> Particles, float DownCm, float BeyondCm, TConstArrayView<FVector3f> Body, TConstArrayView<uint32> Triangles,
		FPleatSkin& Out);
	/**
	 * The knife edges put outside the posed skin (Points, Normals: the skin's, in the particles' space) as far as they lay outside it at the fit (FPleatSkin::Gap), each against the nearest
	 * of the points around its own; what one is moved its neighbours go along with, less with the distance. The first row stays, it is sewn to the band. After HangPleats, before
	 * FoldPleats. Returns the edges that were inside, OutMostCm: the furthest move
	 */
	METAWEBHUMAN_API int32 PleatsOverSkin(const FPleats& Pleats, const FPleatSkin& Skin, TConstArrayView<FVector3f> Points, TConstArrayView<FVector3f> Normals, TArrayView<FVector3f> Particles, float& OutMostCm);
	/** FPleats::Room from what lies over the fitted garment (its vertices, those of a coat that swings too) */
	METAWEBHUMAN_API void MeasurePleatRoom(FPleats& Pleats, TConstArrayView<FVector3f> Particles, TConstArrayView<FVector3f> Over);

	/** Two sets of weights mixed (Share of B), at most MaxInfluences kept */
	METAWEBHUMAN_API FWeights MixWeights(const FWeights& A, const FWeights& B, float Share, int32 MaxInfluences);

	/**
	 * A cloth's particles skinned as the garment's drawn vertices are (cycle 8, mwh.Cloth.DrawnWeights). The particles took the body's weights where they lie; the drawn vertices
	 * go on through the stretch bound, the fit to the poses, the layers' lock and the welds. In a pose the two part: a held particle stood 5 to 9 cm from the cloth drawn
	 * round it (armpits, crotch), the free cloth hung from a place the garment is not at, and a limit was measured from there.
	 * Vertices, Mapping: the LOD 0 vertices of this cloth and where each lies on the simulation mesh (three particles, their shares, its distance off the triangle; an entry
	 * drawn skinned counts as any other). VertexWeights: LOD 0's weights as drawn. Each particle takes the mean of its vertices' weights, each by the square of its share of
	 * the vertex, from the vertices within 2 cm of their triangle; a particle with less than 0.05 of such shares keeps what it has, as do the particles in Skip (a hanging
	 * piece's). Returns the particles that took new weights. Deterministic.
	 */
	METAWEBHUMAN_API int32 WeightsFromDrawn(TConstArrayView<int32> Vertices, TConstArrayView<struct FMeshToMeshVertData> Mapping, TConstArrayView<FWeights> VertexWeights, int32 MaxInfluences,
		TConstArrayView<int32> Skip, TArray<FWeights>& InOutParticleWeights);

	/** What LooseLimits is told of a garment, and the numbers it works with (cycle 8, mwh.Cloth.Loose.*; cm) */
	struct FLooseSettings
	{
		/** Per bone of the body: 1 an upper arm's, 2 a forearm's or a hand's, 0 any other (the particles' weights name the body's bones) */
		TArray<uint8> ArmBones;
		/** A bottom hangs from its waistband, a top from the shoulders */
		bool bBottom = false;
		/** A top with a hood keeps its anchors to the shoulders, so that the hood on the back is free: 1 it has one, 0 it has none, -1 told from the shape */
		int32 Hood = -1;
		/** A limit grows by this per cm of cloth from the nearest anchor, and is at most this much per cm above a neighbour's */
		float Slope = 0.35f;
		/** The most a top's cloth leaves its skinned place; on a sleeve; on an upper arm (the armhole stays closed); in the last 4 cm of a long sleeve */
		float CapCm = 4.5f, SleeveCapCm = 2.5f, UpperArmCm = 0.6f, CuffCm = 0.5f;
		/** A top without a hood: its cloth this near the neck's axis, down to a hand's breadth under the garment's top, holds as the shoulders do (a collar and its band, a
		 *  knitted band: stiff, of several layers). ThroatCm: how far under the garment's top the strip in the middle of the front does, too (a shirt's open front) */
		float NeckCm = 0.f, ThroatCm = 0.f;
		/** A bottom's: at most BottomCapCm, and BottomBaseCm + BottomPerRoom x the room its leg has round the particle */
		float BottomCapCm = 3.f, BottomBaseCm = 0.8f, BottomPerRoom = 1.2f;
		/** The room at which a bottom's cloth gets the whole of BottomBaseCm, less in proportion where the leg has less: cloth that lies on the skin (leggings, the seat of
		 *  jeans) has nowhere to hang. 0: the whole base everywhere */
		float BottomBaseRoomCm = 0.f;
		/** The drawn vertices of the coat or the cape worn over the garment, as fitted (mesh space), and the most the cloth leaves its skinned place where one of them lies
		 *  over it, outward: the coat is kept off the garment as it is fitted, not as it swings. 0: a coat changes nothing */
		TArray<FVector3f> Over;
		float UnderCoatCm = 0.f;
	};
	/** What LooseLimits made of a cloth, for the garment's line (UE_RUN MWH_CLOTH_LOOSE) */
	struct FLooseStats
	{
		int32 Anchors = 0, Kinematic = 0, AtLeast = 0, Free = 0, Unreached = 0, HoodFar = 0, UnderCoat = 0, Neck = 0;
		/** LOD 0's vertices of the cloth, those of them drawn skinned now, and those the build drew skinned that are drawn from the cloth now (MwhClothLoose::DrawFreedVertices) */
		int32 ClothVertices = 0, SkinnedVertices = 0, FreedVertices = 0;
		/** Of the freed ones, those drawn from the outer sheet over them and not from their own triangle (mwh.Cloth.Loose.DrawFreed 2) */
		int32 FreedOnOuter = 0;
		bool bHood = false;
		/** A hood's own particles that say it is one: those far over the skin near the garment's top (HoodFar of them; MwhClothLoose::Hood) */
		TArray<int32> HoodCore;
		float TopZ = 0.f, MeanCm = 0.f, MostCm = 0.f;
	};
	/**
	 * The limits of a fitted garment's cloth that hangs from the shoulders or the waistband (cycle 8, mwh.Cloth.Loose; Docs/CYCLE8_CLOTH.md). The limits a garment is built
	 * with hold most of it (45 to 78 % of the held particles are neither a double layer nor tight on the body), and what is free lies on the wall of its cage. Here the
	 * cloth is held only where it carries the garment (the anchors: a top's cloth that lies on the shoulders, a bottom's waistband, the cloth under a string), and a
	 * particle's limit grows with its way along the cloth from there: Slope cm per cm, up to the caps of FLooseSettings. Particles, Triangles: the simulation mesh as fitted,
	 * mesh space (Z up, the arms along X). Weights: the particles' (the body's bones). Room: how far in each may go (RoomUnder). Hung: the particles of pieces that hang
	 * (strings), which keep the limits their own rule gives. OutLimits: per particle, cm; under 0.1 it is held (0.05), nothing lies between that and 0.5.
	 * False, and no limits, where the cloth has no anchor or the inputs do not fit: it keeps the limits it was built with. Deterministic.
	 */
	METAWEBHUMAN_API bool LooseLimits(const FLooseSettings& Settings, TConstArrayView<uint32> Triangles, TConstArrayView<FVector3f> Particles, TConstArrayView<FWeights> Weights,
		TConstArrayView<float> Room, TConstArrayView<uint8> UnderString, TConstArrayView<int32> Hung, TArray<float>& OutLimits, FLooseStats& OutStats);

	/** Weights as the render buffers take them: strongest first, at most MAX_TOTAL_INFLUENCES, 8 bit summing to 255 */
	METAWEBHUMAN_API void Quantize(TConstArrayView<FWeights> Weights, TArray<FSkelMeshSkinWeightInfo>& Out);

	/**
	 * The size the Creator picks for a body: an independent implementation of ChaosOutfitAsset's FindClosestBodySize
	 * (FCollectionOutfitConstFacade, UE 5.9) on the same measurements: the body's shape class (torso proportions), whether the
	 * chest protrudes, its overall proportion and its hip, scored against each size's source body. Measurements by the
	 * Creator's names (Hip, Chest, Underbust, Waist, Neck to Waist, Rise, Inseam).
	 */
	METAWEBHUMAN_API int32 ClosestSize(TConstArrayView<const TMap<FString, float>*> SizeMeasurements, const TMap<FString, float>& Body);
}

/** The bones a garment LOD's vertices may skin with: each vertex's render section, and per section its bone map as the body's bones */
struct FMwhOutfitSectionBones
{
	TArray<int32> SectionOfVertex;
	TArray<TBitArray<>> Bones;
};

namespace MwhGarmentStrings
{
	struct FDef;
}

/**
 * A size's cloth fitted with it (Docs/SM_INTEGRATION.md): per clothing asset of the size's mesh (the engine's Chaos cloth
 * simulates it), its simulation mesh moved by the same RBF as the render mesh and skinned with the body's weights at each
 * particle, as the render vertices are. The render vertices of a cloth section are placed on the simulated triangles by
 * barycentric data that both meshes moving together keeps.
 */
struct FMwhOutfitClothFit
{
	/** Per LOD, the render vertices the cooked cloth mapping draws from a clothing asset's particles, their entries as cooked, and that asset's index in the mesh. A vertex drawn
	 *  from several triangles, weighted, is there once for each, and the entry's Padding (which no shader reads) says which: its number among the vertex's, from 1; 0: the only one */
	struct FCookedMap
	{
		TArray<int32> Vertices, Assets;
		TArray<struct FMeshToMeshVertData> Entries;
	};
	struct FAsset
	{
		TWeakObjectPtr<class UClothingAssetCommon> Asset;
		/** Its index in the mesh's clothing assets */
		int32 MeshAsset = INDEX_NONE;
		/** How many of its indices, from the first on, make its normals (UMwhOutfitSizeData::ClothNormalTriangles, three each; 0: all) */
		int32 NormalIndices = 0;
		TConstArrayView<uint32> NormalsFrom(TConstArrayView<uint32> All) const { return All.Left(NormalIndices > 0 ? FMath::Min(NormalIndices, All.Num()) : All.Num()); }
		/** Pleats folded between simulated knife edges (none: every particle is simulated) */
		TSharedPtr<const MwhOutfitFit::FPleats> Pleats;
		/** The simulation mesh's cooked positions (the size's source body) and its fitted ones (this body), mesh space */
		TSharedPtr<const TArray<FVector3f>> Rest;
		TArray<FVector3f> Positions;
		/** Per particle, the body's skin weights (body mesh bones; empty: not transferred) */
		TArray<MwhOutfitFit::FWeights> Weights;
		/** Per particle, how far in it may go before it meets the skin or the garment under it (MwhOutfitFit::RoomUnder): the cloth's backstop */
		TArray<float> Room;
		/** The particles' own authored skin weights (body mesh bones), as cooked: blended into Weights where the cloth hangs away from the body */
		TSharedPtr<const TArray<MwhOutfitFit::FWeights>> Own;
		/** The asset's section skins with the garment's own weights alone (UMwhOutfit::OwnWeightSlots): its particles keep the cooked ones */
		bool bOwnWeightsOnly = false;
		/** The simulation mesh's triangles as cooked (its pieces: HangParticles) */
		TSharedPtr<const TArray<uint32>> Indices;
		/** Per particle, how far the simulation lets it leave its skinned place (cm, the asset's max distances as cooked; empty: it has none) */
		TArray<float> Free;
		/** The pieces that hang (MwhOutfitFit::HangParticles): their particles laid out as ribbons, the simulation mesh's triangles with the ribbons' (empty: as
		 *  cooked), per such particle how far down the piece it is (cm, 0 at the eyelet), and how far back it may go before it meets the cloth it lies on */
		TArray<MwhOutfitFit::FRibbon> Ribbons;
		TArray<uint32> HungIndices;
		TArray<int32> Hung;
		TArray<float> HangReach;
		float HangRoom = 0.f;
		/** The strings as ropes of their own (mwh.Cloth.Strings; null: they are the ribbons' cloth) */
		TSharedPtr<const MwhGarmentStrings::FDef, ESPMode::ThreadSafe> Strings;
		/** Per particle, whether it is the cloth under a string (within ClothUnderStringCm of its middle line): held near its fitted place, so the string stays on it */
		TArray<uint8> UnderString;
		/** Per particle, how far it may leave its skinned place as a cloth that hangs from the shoulders or the waistband (MwhOutfitFit::LooseLimits, mwh.Cloth.Loose; cm).
		 *  Empty: the limits the cloth was built with, shaped as before (AMwhLiveFace::ShapeClothLimits) */
		TArray<float> LooseLimits;
		MwhOutfitFit::FLooseStats LooseStats;
		/** Per triangle of the simulation mesh, 1 where it is of the outer sheet, as this fit found it (MwhOutfitFit::OuterSheet; empty: one sheet only, or mwh.Outfit.OneSheet is off).
		 *  Left here by the fit for the vertices that the loose limits free, which are placed after it (MwhClothLoose::DrawFreedVertices) */
		TArray<uint8> OuterSheet;
	};
	TArray<FAsset> Assets;
	TWeakObjectPtr<USkeletalMesh> Mesh;
	TSharedPtr<const TArray<FCookedMap>> CookedMaps;
	/** The garment is of the kind whose cloth can take the limits of mwh.Cloth.Loose (a legacy top or bottom that does not drape); it takes them in this fit; and what they
	 *  are made with. Set on the game thread before the fit starts (MwhClothLoose::FillSettings) */
	bool bLooseKind = false;
	bool bLoose = false;
	MwhOutfitFit::FLooseSettings Loose;
};
