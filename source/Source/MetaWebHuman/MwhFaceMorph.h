#pragma once

#include "Animation/MorphTarget.h"
#include "CoreMinimal.h"

class IDNAReader;
class USkeletalMesh;
class USkeletalMeshComponent;

/**
 * The face's blend shapes as GPU morph targets (Docs/RIG_ROUND.md). A rig DNA with blend shapes (a cloud rig, a Bridge download's) holds, per
 * LOD 0 mesh, targets of vertex deltas that RigLogic weights from the controls; the Creator makes them morph targets of the face mesh
 * (`<mesh>__<channel>`, the names RigLogic's mapping looks for) and the engine's morph pass draws them. The cooked face mesh has none, and a
 * cooked build cannot make them from a DNA the way the editor does; here they are made from the DNA's deltas on the face's render vertices,
 * and the engine's own morph encoder (FMorphTargetVertexInfoBuffers) turns them into the GPU buffers of LOD 0.
 */
struct METAWEBHUMAN_API FMwhFaceMorphBuild
{
	struct FTarget
	{
		FName Name;
		int32 NumDeltas = 0;
		TArray<int32> Sections;
	};
	/** In the order the face mesh's morph targets will have */
	TArray<FTarget> Targets;
	/** LOD 0 deltas of each target, on the render vertices (positions in the mesh's space, no tangent deltas: the DNA has none) */
	TArray<FMorphTargetLODModel> Models;
	/** LOD 0's GPU buffers as the engine serialises them (a rig pack holds these); with them Models is empty and nothing is encoded on load */
	TArray<uint8> Encoded;
	int32 NumRenderVertices = 0;
	int64 NumDeltas = 0;
	double BuildMs = 0.0;
	TArray<FString> Report;
};

/** A baked rig (Docs/RIG_ROUND.md): a face's rig DNA without the blend shape deltas (every other layer as stored) and its blend shapes as the
 *  engine's morph buffers, in one file the game reads when it rigs an unedited preset */
struct METAWEBHUMAN_API FMwhRigPack
{
	FString Name;
	/** Which rig family the DNA is of: "cloud" (the Creator's auto-rig, engine coordinates) or "legacy" (a Bridge download's, source coordinates) */
	FString Family;
	TArray<uint8> Dna;
	TSharedPtr<FMwhFaceMorphBuild> Morph;
};

namespace MwhFaceMorph
{
	/** Task thread: the DNA's LOD 0 blend shape targets as deltas of the render vertices of LOD 0 (DnaMesh and DnaVertex: where each render
	 *  vertex comes from; Sections: the first vertex and the vertex count of LOD 0's render sections). Null and OutError when the DNA has none */
	METAWEBHUMAN_API TSharedPtr<FMwhFaceMorphBuild> Build(const IDNAReader& Dna, TConstArrayView<int16> DnaMesh, TConstArrayView<int32> DnaVertex,
		const TArray<FIntPoint>& Sections, FString& OutError);

	/** Game thread: the face mesh gets the morph targets (replacing its own) and LOD 0 their GPU data; the component's render state is made
	 *  again. Call it before the DNA is set on the mesh: RigLogic maps the morph targets' names when it first reads the DNA. */
	METAWEBHUMAN_API bool Apply(USkeletalMesh* Mesh, USkeletalMeshComponent* Component, FMwhFaceMorphBuild& Build, FString& OutError);

	/** Game thread: takes the face mesh's morph targets away (the joints-only rigs and the neutral face) */
	METAWEBHUMAN_API void Clear(USkeletalMesh* Mesh, USkeletalMeshComponent* Component);

	/** Offline: the deltas encoded as LOD 0's GPU buffers (what a rig pack keeps), into Build.Encoded; the deltas are dropped */
	METAWEBHUMAN_API bool Encode(USkeletalMesh* Mesh, FMwhFaceMorphBuild& Build, FString& OutError);

	/** The rig pack file (version 1): magic, name, family, the targets (name, deltas, sections), the encoded buffers, the DNA deflated */
	METAWEBHUMAN_API bool WritePack(const FString& Path, const FMwhRigPack& Pack, FString& OutError);
	METAWEBHUMAN_API bool ReadPack(const FString& Path, FMwhRigPack& OutPack, FString& OutError);
}
