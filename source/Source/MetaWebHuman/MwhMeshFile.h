#pragma once

#include "CoreMinimal.h"

/** One mesh of a file (an object; where its faces are split by material, each of the pieces) */
struct FMwhMeshPart
{
	FString Name;
	/** The object it belongs to: pieces of one object have the same */
	int32 Object = 0;
	/** The points in the file's own order, in the engine's mesh space (x to the character's left, y to its front, z up), in centimeters as
	 *  far as the file says so. In a .glb, whose vertices are split along texture seams, points at the same place are one */
	TArray<FVector3f> Points;
	/** The corners: a point with its texture coordinate (v down, as the engine's meshes have it). A .glb's corners are its vertices */
	TArray<int32> CornerPoint;
	TArray<FVector2f> CornerUv;
	/** Three corners each */
	TArray<int32> Triangles;
	bool bHasUvs = false;
};

/**
 * A mesh file a visitor brings for the Creator's From Template (Docs/IMPORT_EXPORT.md): a binary glTF (.glb) or a Wavefront OBJ (.obj), read
 * into its parts. The files come from anywhere: every count and offset is checked against the bytes there are, and what cannot be read is
 * refused with one sentence.
 */
struct FMwhMeshFile
{
	/** The file's name without its folders */
	FString Name;
	TArray<FMwhMeshPart> Parts;
	/** The format names neither its unit nor its up axis (.obj): taken as Y up, front along +Z; who matches it to a character finds the rest */
	bool bLoose = false;

	/** Whether the name is one of a mesh file this reads (.glb, .obj) */
	METAWEBHUMAN_API static bool IsMeshName(const FString& FileName);

	/** False with OutWhy ("head.glb is ..."), Out empty, when the file cannot be read */
	METAWEBHUMAN_API static bool Read(const TArray<uint8>& Bytes, const FString& FileName, FMwhMeshFile& Out, FString& OutWhy);

	/** Some parts as one (an object split by material; everything a file holds) */
	METAWEBHUMAN_API FMwhMeshPart Join(TConstArrayView<int32> Which) const;
};
