#pragma once

#include "Components/SkinnedMeshComponent.h"
#include "CoreMinimal.h"
#include "MwhFaceModel.h"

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
	};

	/**
	 * Keeps a garment off the skin (the content round's legacy garments, which were cut for one body type and are resized to another by the
	 * RBF alone, with no hidden-face map to cull the skin under them): a vertex whose closest point on the body lies less than Clearance
	 * behind or in front of the body's surface (along that triangle's normal) and is not deeper than MaxDepth inside it is moved out to
	 * Clearance. Per vertex, in place, deterministic.
	 * MobileBones: body bones whose skin moves most out of its neutral shape in a pose, the shoulder's and the arm's: where the skin under the
	 * closest point is skinned to them, in the share of their weights, the clearance is MobileExtra larger: the armpit and the chest side of a
	 * top, with the arms raised, showed skin through the cloth where the clearance had held it off in the neutral pose.
	 */
	METAWEBHUMAN_API void PushOutOfBody(const FBodySurface& Body, float Clearance, float MaxDepth, TArray<FVector3f>& Positions,
		const TSet<int32>* MobileBones = nullptr, float MobileExtra = 0.f, const FLayerRule* Layers = nullptr, const FMixedClearance* Mixed = nullptr);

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

			/** A vertex's neighbours; the boundary vertices of group G (of NumGroups) */
			TConstArrayView<int32> NeighborsOf(int32 V) const { return MakeArrayView(Neighbors.GetData() + NeighborStart[V], NeighborStart[V + 1] - NeighborStart[V]); }
			TConstArrayView<int32> Group(int32 G) const { return MakeArrayView(GroupVertices.GetData() + GroupStart[G], GroupStart[G + 1] - GroupStart[G]); }
			int32 NumGroups() const { return FMath::Max(GroupStart.Num() - 1, 0); }
		};
		TArray<FLod> Lods;
	};

	/** The topology of every LOD whose index buffer has a CPU copy (Rest: the same mesh's cooked positions) */
	METAWEBHUMAN_API void BuildTopology(const FSkeletalMeshRenderData& RenderData, const TArray<FMwhFaceLodLayout>& Rest, FTopology& Out);

	/**
	 * Two layers of cloth a few mm apart must keep their order and their gap under every step of the fit: the vertex of the inner layer skins with the weights of the outer vertex over
	 * it (FTopology::FLod::LayerOuter), the outermost first (a stack of three layers takes the top one's). The last step of the weights. Returns the number of vertices that took theirs.
	 */
	METAWEBHUMAN_API int32 LockLayerWeights(const FTopology::FLod& Lod, TArray<FWeights>& Weights);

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
	 * How far the weights of a garment may differ between neighbouring vertices, by what the difference does in a pose. Two vertices a centimetre apart that skin to the arm and to the
	 * torso are a centimetre apart in the neutral pose and 40 centimetres apart with the arm overhead (linear blend skinning puts a vertex at the weighted sum of the bones' places),
	 * which is the cloth torn into slivers at the armpit; the same difference between two bones of the spine moves nothing. Every bone belongs to a group (0: the torso, the head,
	 * the neck: they move little against each other), each group has the Reach (cm) its bones' skin moves relative to the torso's in the poses that matter: the arm's, the leg's, the
	 * clavicle's. An edge of Length cm may grow to MaxGrowth times its length, so it may carry at most (MaxGrowth - 1) x Length of relative motion, the sum over the groups of the
	 * Reach times the change in the group's share of the weight between its ends.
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
	 */
	METAWEBHUMAN_API FStretchBoundStats BoundWeightGradient(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Positions, const FStretchBound& Bound, TArray<FWeights>& Weights);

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
	/**
	 * Positions / Weights: per LOD the fitted shape and the weights the GPU skins it with (body bones, as Quantize makes them). Body: the body the garment was fitted
	 * to, in the same rest pose, with its skin weights. Poses.Limbs are the limbs; left from right by the line between the first two limbs' root joints.
	 */
	METAWEBHUMAN_API void MakePoseCorrectives(const FTopology& Topology, TConstArrayView<TArray<FVector3f>> Positions, TConstArrayView<TArray<FSkelMeshSkinWeightInfo>> Weights,
		const FPoseSet& Poses, const FBodySurface& Body, const FPoseCorrectiveSettings& Settings, FPoseCorrectives& Out);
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

/**
 * A size's cloth fitted with it (Docs/SM_INTEGRATION.md): per clothing asset of the size's mesh (the engine's Chaos cloth
 * simulates it), its simulation mesh moved by the same RBF as the render mesh and skinned with the body's weights at each
 * particle, as the render vertices are. The render vertices of a cloth section are placed on the simulated triangles by
 * barycentric data that both meshes moving together keeps.
 */
struct FMwhOutfitClothFit
{
	struct FAsset
	{
		TWeakObjectPtr<class UClothingAssetCommon> Asset;
		/** The simulation mesh's cooked positions (the size's source body) and its fitted ones (this body), mesh space */
		TSharedPtr<const TArray<FVector3f>> Rest;
		TArray<FVector3f> Positions;
		/** Per particle, the body's skin weights (body mesh bones; empty: not transferred) */
		TArray<MwhOutfitFit::FWeights> Weights;
		/** The particles' own authored skin weights (body mesh bones), as cooked: blended into Weights where the cloth hangs away from the body */
		TSharedPtr<const TArray<MwhOutfitFit::FWeights>> Own;
		/** The asset's section skins with the garment's own weights alone (UMwhOutfit::OwnWeightSlots): its particles keep the cooked ones */
		bool bOwnWeightsOnly = false;
	};
	TArray<FAsset> Assets;
	TWeakObjectPtr<USkeletalMesh> Mesh;
};
