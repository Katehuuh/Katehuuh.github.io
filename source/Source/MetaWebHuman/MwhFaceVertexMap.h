#pragma once

#include "Engine/DataAsset.h"
#include "MwhFaceVertexMap.generated.h"

/** One LOD of the cooked face mesh: where each of its render vertices comes from in the DNA the face model evaluates. */
USTRUCT()
struct FMwhFaceLodVertexMap
{
	GENERATED_BODY()

	/** Render vertices of this LOD in the mesh the map was baked from (the runtime refuses an LOD whose count differs) */
	UPROPERTY(VisibleAnywhere, Category = "Map")
	int32 NumRenderVertices = 0;

	/** Per render vertex: the DNA mesh index, or -1 for a vertex without a DNA source (it keeps its cooked data) */
	UPROPERTY()
	TArray<int16> DnaMesh;

	/** Per render vertex: the vertex index inside that DNA mesh */
	UPROPERTY()
	TArray<int32> DnaVertex;
};

/**
 * DNA vertex -> render vertex map of one cooked face skeletal mesh. Baked in the editor (MwhEditor's MwhBakeFace
 * commandlet) from exactly the mesh that is cooked, because the render vertex order (sections, UV-seam copies) is only
 * known from the editor's imported model.
 */
UCLASS()
class METAWEBHUMAN_API UMwhFaceVertexMap : public UDataAsset
{
	GENERATED_BODY()

public:
	/** The skeletal mesh the map was baked from */
	UPROPERTY(VisibleAnywhere, Category = "Map")
	FString SourceMesh;

	/** The DNA file the map refers to (the face DNA the face model is initialised with) */
	UPROPERTY(VisibleAnywhere, Category = "Map")
	FString SourceDna;

	/** The DNA's mesh names by index (checked against the DNA the runtime reads) */
	UPROPERTY(VisibleAnywhere, Category = "Map")
	TArray<FString> DnaMeshNames;

	/** Per mesh LOD */
	UPROPERTY(VisibleAnywhere, Category = "Map")
	TArray<FMwhFaceLodVertexMap> Lods;
};
