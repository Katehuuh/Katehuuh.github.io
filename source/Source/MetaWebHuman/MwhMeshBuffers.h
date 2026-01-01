#pragma once

#include "Components/SkinnedMeshComponent.h"
#include "CoreMinimal.h"
#include "MwhFaceModel.h"
#include "Rendering/StaticMeshVertexBuffer.h"

class FRHICommandListImmediate;
class FSkeletalMeshLODRenderData;
class FSkeletalMeshRenderData;
class USkeletalMesh;
struct FReferenceSkeleton;

/**
 * Writing evaluated vertices into a cooked skeletal mesh's render buffers (the live face and the live body): the mesh's
 * LODs keep a CPU copy of their vertex buffers (bAllowCPUAccess), the models write positions and tangent frames in the
 * buffers' own layout on their task, and the render thread copies them into the CPU copy and the GPU buffer.
 */
namespace MwhMesh
{
	/** Every LOD's cooked positions and tangents (an LOD without a CPU copy gets NumVertices 0); false if LOD0 has none */
	bool ReadLayouts(USkeletalMesh* Mesh, TArray<FMwhFaceLodLayout>& Out, FString& OutError);

	/** Bytes of one vertex's tangent datum */
	int32 TangentStride(bool bHighPrecisionTangents);

	/**
	 * Per-vertex skin weights (mesh bone indices, strongest first) made fit for one LOD's buffer: each section's bones only (a bone it
	 * leaves out gives its weight to the bone it has that is nearest in the skeleton), at most the LOD's influence count (MaxInfluences > 0:
	 * that many instead, for SetWideSkinWeightOverride), summing to 255
	 */
	void FitWeightsToLod(TArray<FSkelMeshSkinWeightInfo>& Weights, const FSkeletalMeshLODRenderData& LodData, const FReferenceSkeleton& RefSkeleton, int32 MaxInfluences = 0);

	/** Per-vertex skin weights (strongest first, 8 bit, summing to 255) cut to their Max strongest (1 to MAX_TOTAL_INFLUENCES), the kept ones scaled back to 255 */
	void KeepStrongest(TArray<FSkelMeshSkinWeightInfo>& Weights, int32 Max);

	/**
	 * USkinnedMeshComponent::SetSkinWeightOverride with a buffer that holds MaxInfluences per vertex instead of the LOD's own count. The engine's override takes the count of the
	 * cooked LOD's buffer, and a legacy garment's LODs hold 4 (its own weights have at most 4): every vertex of the fit's weights lost all but its 4 strongest influences, which
	 * at the armpit and the shoulder, where a dozen bones of the body's skin meet, made neighbouring vertices keep different sets (a jump the fit had just smoothed away). With
	 * more than 8 the buffer is the unlimited-influence kind, as the Creator's own garments' LODs have (r.GPUSkin.UnlimitedBoneInfluences, on in this project).
	 * The engine's override also takes the cooked buffer's bone index width, 8 bits when the cooked vertices name none past the 256th bone of a section's map: this
	 * one holds 16-bit indices whenever a map is longer than 256 bones, so weights on any of the map's bones are skinned by that bone (Docs/CYCLE1.md, "Armholes and gates").
	 * Weights are mesh bone indices as for SetSkinWeightOverride (strongest first, 8 bit, summing to 255). False when the LOD or the weights do not fit.
	 */
	bool SetWideSkinWeightOverride(USkinnedMeshComponent* Component, int32 LodIndex, const TArray<FSkelMeshSkinWeightInfo>& Weights, int32 MaxInfluences);

	/** The same in two parts (cycle 8, mwh.Outfit.Quick): the buffer made on any thread from the mesh's LOD, none when the weights are not that LOD's; and given to the component on the
	 *  game thread (bAsCooked: bone indices as wide as the LOD's own buffer has them, as USkinnedMeshComponent::SetSkinWeightOverride). What the component had is let go a few frames later (RetireSkinWeights), without a wait for the render thread: that held a frame for up to 48 ms */
	TUniquePtr<FSkinWeightVertexBuffer> MakeWideSkinWeights(const FSkeletalMeshLODRenderData& LodData, const TArray<FSkelMeshSkinWeightInfo>& Weights, int32 MaxInfluences, bool bAsCooked = false);
	bool GiveSkinWeights(USkinnedMeshComponent* Component, int32 LodIndex, TUniquePtr<FSkinWeightVertexBuffer>&& Buffer);
	/** Takes a component's override off (as USkinnedMeshComponent::ClearSkinWeightOverride, without its wait), and lets those taken off go once nothing draws with them: every
	 *  frame; bAll: all of them, now */
	void RetireSkinWeights(USkinnedMeshComponent* Component, int32 LodIndex);
	void TickRetiredSkinWeights(bool bAll = false);

	/** The cooked tangent made perpendicular to the new normal (Gram-Schmidt), the binormal's handedness kept */
	void WriteTangentFrame(uint8* PackedTangents, bool bHighPrecisionTangents, int32 Vertex, const FVector3f& CookedTangentX,
		float BinormalSign, const FVector3f& Normal);

	/** The cooked normal of a vertex */
	FVector3f CookedNormal(const uint8* PackedTangents, bool bHighPrecisionTangents, int32 Vertex);

	/** One vertex's tangent frame written in a tangent buffer's layout (FPackedNormal or FPackedRGBA16N) */
	template<typename TangentT>
	FORCEINLINE void PackTangents(uint8* Data, int32 Index, const FVector3f& X, const FVector3f& Y, const FVector3f& Z)
	{
		reinterpret_cast<TStaticMeshVertexTangentDatum<TangentT>*>(Data)[Index].SetTangents(X, Y, Z);
	}

	/**
	 * LOD0 of a mesh written for outside tools (the underwear styles' masks are painted in the body's UV space): <Base>_pos.bin (float32 x 3 per vertex,
	 * the mesh as it is now), <Base>_uv.bin (float32 x 2, UV channel 0), <Base>_idx.bin (uint32 triangle corners) and <Base>_meta.json (counts, sections)
	 */
	bool DumpLod0(USkeletalMesh* Mesh, const FString& Base, FString& OutReport);

	/**
	 * The views the skin cache reads its tangent mask through. A section that recomputes its tangents (the Creator's face: the lids, the lips) blends them
	 * with the skinned ones by a vertex colour channel, read from the colour buffer's shader view. The engine makes that view only on a platform that fetches
	 * vertices manually (FColorVertexBuffer::InitRHI), which the WebGPU desktop tier does not: there the pass read the engine's null colour buffer and kept the
	 * skinned tangents everywhere, so a closed lid was shaded with the open eye's normals. This gives every LOD that has such a section its view, on the render
	 * thread after the mesh's own resources: call it before a component takes the mesh. Where the engine made the views it changes nothing.
	 * Logs UE_RUN MWH_TANGENT_MASK (the LODs with a masked section, the views made here).
	 */
	void MakeTangentMaskViews(USkeletalMesh* Mesh);

	/**
	 * Normals and tangents made from the posed triangles every frame, for every section of a mesh (the skin cache's recompute pass, the engine's Recompute Tangent
	 * switch of a section set at runtime), or bPosed false: the skinned ones again. The GPU turns a vertex's rest normal by its blended bone matrix. Where the skin weights
	 * change fast across the cloth and their bones stand far apart (the ramp between a sleeve and a bodice with the arm overhead) the posed surface tilts by the weights'
	 * gradient, which that matrix does not hold: the turned normal ends up to 180 degrees from the surface's own, and a lit two-sided cloth is drawn black there
	 * (Docs/CYCLE1.md, "Armholes and gates"). Call it before a component takes the mesh: the pass is set up when the mesh's skin cache entry is made. Without the
	 * skin cache (r.SkinCache.Mode 0, a platform that has none) it changes nothing. A section cooked with a mask of where to recompute is left as it is. Returns
	 * the number of sections set.
	 */
	int32 SetPosedTangents(USkeletalMesh* Mesh, bool bPosed);

	/** Per LOD and section, numbered from the section's first vertex: each render vertex that shares its place with others (a UV seam's two sides), and those others */
	using FSeams = TArray<TArray<TMap<int32, TArray<int32>>>>;

	/**
	 * The seams of a mesh as cooked (Rest), for SetPosedTangents. The recompute pass sums a vertex's triangles, and the other side of a seam only through the section's table
	 * of vertices at one place. The cook leaves that table out of a section that was not marked for the pass, and these are marked at run time: on the page each side of a
	 * side seam, a sleeve seam or a trouser seam was lit by its own triangles, with a step of 5 to 21 degrees between them. Safe on a task
	 */
	void FindSeams(const FSkeletalMeshRenderData& RenderData, const TArray<FMwhFaceLodLayout>& Rest, FSeams& Out);

	/**
	 * Gives every section that came without its table the one made of Seams, on the render thread; once in a mesh's life, before a component takes it. The editor's meshes have
	 * theirs. To compare: r.SkinCache.UseDuplicatedVerticesForRecomputeTangents 0 makes the pass ignore the tables. Logs UE_RUN MWH_SEAM_TABLE
	 */
	void GiveSeams(USkeletalMesh* Mesh, const TSharedPtr<const FSeams>& Seams);
	/** Render thread: copies the non-empty LODs' positions and tangents into the CPU copies and the GPU buffers */
	void Upload(FRHICommandListImmediate& RHICmdList, FSkeletalMeshRenderData* RenderData, const TArray<TArray<FVector3f>>& Positions,
		const TArray<TArray<uint8>>& PackedTangents);
	/**
	 * Render thread: per LOD, the render vertices of a cloth section that are drawn skinned instead of from the simulation (their mesh-to-mesh mapping
	 * flagged 0xFFFF, as the engine's "no simulation, just normal skinning": every cloth LOD bias and influence of them), in the CPU copy and the GPU
	 * buffer. For pieces the fit moved far from where the cooked mapping puts them (the Hoodie's drawstrings, hung down). Returns the entries changed
	 */
	int32 SetClothSkinned(FRHICommandListImmediate& RHICmdList, FSkeletalMeshRenderData* RenderData, const TArray<TArray<int32>>& Vertices);

	/** Render thread: the cloth mapping of those vertices replaced, per LOD (a hanging piece that follows particles laid out anew: MwhOutfitFit::MapToRibbon); returns the
	 *  entries written */
	int32 SetClothMapping(FRHICommandListImmediate& RHICmdList, FSkeletalMeshRenderData* RenderData, const TArray<TArray<int32>>& Vertices,
		const TArray<TArray<FMeshToMeshVertData>>& Entries);

	/** One vertex's tangent (X) from a tangent buffer's layout, as CookedNormal gives its normal */
	FVector3f CookedTangent(const uint8* PackedTangents, bool bHighPrecisionTangents, int32 Vertex);
}
