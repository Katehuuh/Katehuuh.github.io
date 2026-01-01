#pragma once

#include "ClothVertBoneData.h"
#include "CoreMinimal.h"

class UClothingAssetCommon;
class USkeletalMesh;
class UStaticMesh;

/** A cloth to make on a garment mesh: a simulation mesh in the mesh's reference pose, its skin weights and its limits */
struct MWHSECONDARYEDITOR_API FMwhSecClothSource
{
	FString Name;
	TArray<FVector3f> Positions;
	TArray<uint32> Indices;
	/** Per particle: up to twelve bones, as indices into BoneNames, and their weights */
	TArray<FClothVertBoneData> BoneData;
	TArray<FName> BoneNames;
	/** Per particle, centimetres: how far it may leave its skinned place (0: held), and how far behind it the body is */
	TArray<float> MaxDistance;
	TArray<float> BackstopDistance;
};

/** How a garment's limits are read from the gap between it and the body it was made for */
struct MWHSECONDARYEDITOR_API FMwhSecClothLimitRule
{
	/** Cloth nearer to the body than this is held on the skin (cm): a waistband, shoulders, a collar */
	float TightGap = 0.6f;
	/** What held cloth still gets (cm). The engine draws a render vertex from the simulation's particles only where their
	 *  max distance is at least 0.1 cm, and held cloth is to follow them too (they move with the tissue under the cloth);
	 *  the solver holds what has less than its FixedDistance. */
	float HeldDistance = 0.12f;
	/** Max distance per centimetre of gap beyond that, and the most it gets (cm) */
	float Gain = 1.5f;
	float MostDistance = 6.f;
	/** Rounds of smoothing of the max distance over the mesh (no hard line between held and free cloth) */
	int32 Smoothing = 4;
};

/** What Bind does besides binding */
struct MWHSECONDARYEDITOR_API FMwhSecClothBindOptions
{
	/** Bind every piece to this section of LOD 0 (INDEX_NONE: each piece goes to the section it lies on) */
	int32 ForcedSection = INDEX_NONE;
	/** A piece with a smaller share of particles that may move more than FreeCm is left out, skinned as it was: tight cloth gains nothing from a
	 *  simulation (0: every piece is kept) */
	float MinFreeShare = 0.f;
	float FreeCm = 0.5f;
};

/**
 * Makes the engine's clothing data for garments that have none: a clothing asset per simulation mesh, bound to the
 * section of the garment's LOD 0 that lies on it. What the engine then does with a bound clothing asset (skin the
 * simulation mesh, run the clothing simulation that answers for it, place the render vertices on the simulated
 * triangles) is the same for MwhSecondary's cloth layer as for the engine's own.
 *
 * A garment that comes with painted limits (max distance, backstop) keeps them; one without gets them from the gap
 * between the simulation mesh and the body the garment was made for (Gaps, LimitsFromGap): tight cloth is held, loose
 * cloth is free by how loose it is, and no cloth goes behind the body under it.
 */
class MWHSECONDARYEDITOR_API FMwhSecClothAssetBuilder
{
public:
	/**
	 * A simulation mesh from a static mesh (a garment's simulation mesh modelled beside it): its points and triangles,
	 * points at one place being one particle. False when the mesh has no description to read.
	 */
	static bool SourceFromStaticMesh(const UStaticMesh* SimulationMesh, FMwhSecClothSource& OutSource);

	/**
	 * A simulation mesh from a garment's own render geometry, for a garment without one modelled beside it: the triangles of one section of one of
	 * the mesh's LODs (a lower one than LOD 0 has fewer particles), points at one place being one particle. False when the LOD has no such section
	 * or no triangles. Section is the LOD's section index.
	 */
	static bool SourceFromSkeletalSection(const USkeletalMesh* Mesh, int32 Lod, int32 Section, FMwhSecClothSource& OutSource);

	/** Skins the source's particles as the garment's LOD 0 is skinned where they lie (each takes its nearest vertex's weights) */
	static bool TransferSkin(FMwhSecClothSource& Source, const USkeletalMesh* Garment);

	/** Per point, its distance from a triangle mesh (the body), in the same space */
	static void Gaps(TConstArrayView<FVector3f> Points, TConstArrayView<FVector3f> BodyPositions, TConstArrayView<uint32> BodyIndices, TArray<float>& OutGaps);

	/** Fills the source's max distance and backstop from the gaps of its particles */
	static void LimitsFromGap(FMwhSecClothSource& Source, TConstArrayView<float> Gaps, const FMwhSecClothLimitRule& Rule);

	/**
	 * Makes the source's clothing assets on the mesh. A clothing asset drives one section, so the simulation mesh is taken
	 * apart into its connected pieces, each piece goes with the section of LOD 0 it lies on (among those without cloth),
	 * and every section that got pieces gets one clothing asset of them, bound to it. Returns how many assets were bound;
	 * OutReport gets a line for each and for every piece left out.
	 */
	static int32 Bind(USkeletalMesh* Mesh, const FMwhSecClothSource& Source, TArray<FString>& OutReport, FString& OutError, const FMwhSecClothBindOptions& Options = FMwhSecClothBindOptions());

private:
	static UClothingAssetCommon* BindToSection(USkeletalMesh* Mesh, const FMwhSecClothSource& Source, int32 Section, FString& OutError);
};
