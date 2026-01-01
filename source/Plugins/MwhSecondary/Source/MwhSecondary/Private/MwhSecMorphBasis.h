#pragma once

#include "CoreMinimal.h"
#include "RHIShaderPlatform.h"

class UMwhSecFleshAsset;
struct FExternalMorphSet;

namespace MwhSec
{
	class FMeshRead;

	/**
	 * The flesh layer's way to the picture: an external morph set on the body mesh, three morph targets per handle (one
	 * per axis of bind space). Morph 3 h + a moves every vertex the handle holds by the vertex's weight along axis a,
	 * and turns its normal by the weight's slope on the surface (first order). The solver's result, a displacement per
	 * handle in bind space, is then the morph weights as they are.
	 *
	 * The position deltas depend on the asset alone; the normal deltas on the body's rest shape (rebuilt when a shape is
	 * committed).
	 */
	/** Which vertices of a mesh the handles move, and by how much of each handle's displacement */
	struct FMorphSource
	{
		int32 NumHandles = 0;
		/** The moved vertices (LOD 0 render vertices) */
		TConstArrayView<int32> Vertices;
		/** Per moved vertex the first of its influences (vertices + 1 entries); per influence a handle and a weight. Copies of
		 *  one point have the point's influences in the same order. */
		TConstArrayView<int32> InfluenceOffsets;
		TConstArrayView<int32> InfluenceHandles;
		TConstArrayView<float> InfluenceWeights;
		/** Per influence its normal share (FMwhSecFleshField; empty: 1, the vertex takes its weight of the whole displacement) */
		TConstArrayView<float> InfluenceNormalShares;
		/** For the normals (may be empty: none): per moved vertex the first moved vertex at its place, and the triangles among
		 *  the moved vertices (indices into Vertices) */
		TConstArrayView<int32> VertexWeld;
		TConstArrayView<int32> Triangles;
	};

	struct FMorphBasis
	{
		/** The asset's field as a source (game thread: the field drawn with is mwh.Sec.Field's); the arrays are the asset's own */
		static FMorphSource SourceOf(const UMwhSecFleshAsset& Asset);

		/** Builds the set's buffers from the asset and the mesh's rest shape; null when the platform has no GPU morph targets */
		static TSharedPtr<FExternalMorphSet> Build(const UMwhSecFleshAsset& Asset, const FMeshRead& Mesh, EShaderPlatform ShaderPlatform, int32& OutNumDeltas);

		/** The same for any mesh whose vertices follow the handles (a garment worn over the body) */
		static TSharedPtr<FExternalMorphSet> Build(const FMorphSource& Source, const FMeshRead& Mesh, EShaderPlatform ShaderPlatform, int32& OutNumDeltas);

		/** The same on any thread, without the start of its buffers' life on the GPU: Start, on the game thread, before the set is given to a component */
		static TSharedPtr<FExternalMorphSet> Make(const FMorphSource& Source, const FMeshRead& Mesh, EShaderPlatform ShaderPlatform, int32& OutNumDeltas);
		static void Start(FExternalMorphSet& Set);
	};
}
