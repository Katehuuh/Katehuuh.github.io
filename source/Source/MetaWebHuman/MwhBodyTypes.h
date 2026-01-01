#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "MwhFaceVertexMap.h"
#include "MwhBodyTypes.generated.h"

class UAnimSequence;
class UMaterialInterface;
class USkeletalMesh;

/**
 * The Creator's 18 fixed (compatibility) body types, in the order of its own enum (EMetaHumanBodyType, whose last entry
 * is the blendable body). The names are the legacy body DNA file names (Optional/Body/FixedCompatibility/<name>.dna).
 */
namespace MwhBodyTypes
{
	constexpr int32 NumFixed = 18;
	/** f|m, srt|med|tal, unw|nrw|ovw: under, normal, over weight */
	METAWEBHUMAN_API const TCHAR* FixedName(int32 Index);
	/** INDEX_NONE for the blendable (parametric) body */
	constexpr int32 Blendable = INDEX_NONE;
}

/**
 * DNA -> render data maps of one cooked body skeletal mesh (baked in the editor from exactly the mesh that is cooked):
 * per LOD, the body DNA vertex of each render vertex; per DNA joint, the bone of the mesh's skeleton.
 */
UCLASS()
class METAWEBHUMAN_API UMwhBodyMap : public UDataAsset
{
	GENERATED_BODY()

public:
	UPROPERTY(VisibleAnywhere, Category = "Map")
	FString SourceMesh;

	/** The body DNA the map refers to (its mesh index of each LOD is the body model's LOD) */
	UPROPERTY(VisibleAnywhere, Category = "Map")
	FString SourceDna;

	UPROPERTY(VisibleAnywhere, Category = "Map")
	TArray<FString> DnaMeshNames;

	/** Per mesh LOD: DnaMesh is the DNA mesh (the body model's LOD), DnaVertex the vertex in it */
	UPROPERTY(VisibleAnywhere, Category = "Map")
	TArray<FMwhFaceLodVertexMap> Lods;

	/** The DNA's joints in DNA order: name, parent DNA joint (itself for the root), bone index in the mesh (-1: none) */
	UPROPERTY(VisibleAnywhere, Category = "Map")
	TArray<FName> JointNames;

	UPROPERTY()
	TArray<int32> JointParents;

	UPROPERTY()
	TArray<int32> JointToBone;
};

/** One animation the body can play (a Creator template animation retargeted to the copied skeleton) */
USTRUCT()
struct FMwhBodyAnimation
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, Category = "Body")
	FString Name;

	UPROPERTY(VisibleAnywhere, Category = "Body")
	TSoftObjectPtr<UAnimSequence> Sequence;
};

/** What the live body loads on first use: the cooked body mesh, its maps, its material and the animations it can play */
UCLASS()
class METAWEBHUMAN_API UMwhBodyKit : public UDataAsset
{
	GENERATED_BODY()

public:
	UPROPERTY(VisibleAnywhere, Category = "Body")
	TObjectPtr<USkeletalMesh> Mesh;

	UPROPERTY(VisibleAnywhere, Category = "Body")
	TObjectPtr<UMwhBodyMap> Map;

	/** The Creator's body preview material (an instance of the copied head skin material, its own albedo path) */
	UPROPERTY(VisibleAnywhere, Category = "Body")
	TObjectPtr<UMaterialInterface> Material;

	/** The first one plays once the body is ready */
	UPROPERTY(VisibleAnywhere, Category = "Body")
	TArray<FMwhBodyAnimation> Animations;
};
