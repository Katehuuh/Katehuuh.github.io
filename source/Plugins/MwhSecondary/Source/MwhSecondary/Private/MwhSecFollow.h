#pragma once

#include "CoreMinimal.h"

class UMwhSecFleshAsset;

namespace MwhSec
{
	class FMeshRead;

	/**
	 * How the points of something worn on a body (a garment's vertices, a cloth's particles) follow the body's soft
	 * tissue: each takes the handle weights of the body's moved vertex nearest to it, faded out with its distance from
	 * the body. Tight cloth goes with the tissue under it; cloth that stands off does not.
	 */
	struct FFollowBinding
	{
		/** Per point the first of its influences (points + 1 entries), then per influence a handle and a weight */
		TArray<int32> Offsets;
		TArray<int32> Handles;
		TArray<float> Weights;
		/** Per influence the normal share of the body vertex it was taken from, and per point that vertex's rest normal (FMwhSecFleshField: the split field) */
		TArray<float> NormalShares;
		TArray<FVector3f> Normals;
		/** How many points follow anything */
		int32 NumFollowing = 0;

		/**
		 * Points in the body mesh's rest space (a garment made for the body shares its reference pose). A point nearer to
		 * the body than FullGap follows in full, one beyond NoGap not at all (centimetres).
		 */
		void Build(TConstArrayView<FVector3f> Points, const UMwhSecFleshAsset& Asset, const FMeshRead& Body, float FullGap = 2.f, float NoGap = 5.f);

		/** Per point, its handles' displacements summed by its weights, each as the body vertex takes it (FMwhSecFleshField). The displacements are in bind space: the normals are the rest shape's */
		void Evaluate(TConstArrayView<FVector3f> HandleDisplacements, TArray<FVector3f>& OutOffsets) const;

		int32 NumPoints() const { return FMath::Max(Offsets.Num() - 1, 0); }
	};
}
