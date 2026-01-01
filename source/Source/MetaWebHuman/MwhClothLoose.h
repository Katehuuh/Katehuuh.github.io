#pragma once

#include "MwhGarmentComponent.h"
#include "CoreMinimal.h"
#include "MwhOutfitFit.h"

class UClothingAssetCommon;
class UClothingSimulationInteractor;
class UMwhGarmentComponent;
class UMwhOutfit;
class USkeletalMesh;
struct FClothPhysicalMeshData;
struct FMeshToMeshVertData;
struct FReferenceSkeleton;

/**
 * A fitted garment's cloth that hangs from the shoulders or the waistband (cycle 8, mwh.Cloth.Loose; Docs/CYCLE8_CLOTH.md): its limits come from
 * MwhOutfitFit::LooseLimits instead of the ones the garment was built with, it is drawn from the cloth as far as those limits free it, and it is held to its skinned place
 * by a spring and a damper set as a frequency and a damping ratio. What the fit and AMwhLiveFace::ApplyOutfitCloth call, in this order. With mwh.Cloth.Loose 0 each of
 * them leaves the garment as it was made before, also one that was fitted with the limits on earlier in the run.
 */
namespace MwhClothLoose
{
	/** Game thread, before a fit starts: whether this garment's cloth takes the new limits (a legacy top or bottom that does not drape), and the numbers they are made with.
	 *  Over: the drawn vertices of the coat or the cape worn over it, as fitted (none: nothing is) */
	void FillSettings(const UMwhOutfit* Outfit, const FReferenceSkeleton* BodyBones, TConstArrayView<FVector3f> Over, FMwhOutfitClothFit& Cloth);

	/** The fit's thread, once the particles have their weights: each asset's limits (FMwhOutfitClothFit::FAsset::LooseLimits; none where the cloth keeps its own) */
	void MakeLimits(FMwhOutfitClothFit& Cloth);

	/**
	 * The fit's thread, per LOD, after the fit's cloth mapping is made (InOutMappedVertices, InOutMapping: the vertices it draws from the cloth and their places on it).
	 * How far a vertex is drawn from the cloth is a number in its entry (0: wholly, 0xFFFF: skinned, between: mixed), which the build sets from the limits the garment was
	 * built with: a vertex whose three particles are held is drawn skinned (9136 of the Shirt's 11691 vertices, 1711 of the Hoodie's 13126). With the new limits the number
	 * is made again for every vertex of the cloth, by the engine's own rule (ClothingMeshUtils::ComputeVertexContributions): the share of the vertex that lies on held
	 * particles; and a vertex the build drew skinned that is free now gets its place on the fitted simulation mesh. With the limits off, the vertices the build drew
	 * skinned go into InOutSkinned, so a garment fitted both ways in one run is drawn as before again.
	 */
	void DrawFreedVertices(FMwhOutfitClothFit& Cloth, int32 Lod, const TArray<TArray<TArray<int32>>>& HungByPiece, TConstArrayView<FVector3f> Positions, TConstArrayView<uint8> PackedTangents,
		bool bHighPrecisionTangents, bool bRefit, TArray<int32>& InOutMappedVertices, TArray<FMeshToMeshVertData>& InOutMapping, TArray<int32>& InOutSkinned);

	/** Any thread, AMwhLiveFace::MakeOutfitCloth, after ShapeClothLimits: the cloth's own limits */
	void TakeLimits(const FMwhOutfitClothFit& Cloth, const FMwhOutfitClothFit::FAsset& Item, FClothPhysicalMeshData& Physical);

	/** Game thread, ApplyOutfitCloth, after AMwhLiveFace::SetClothConfigs: the asset's strings and its config's spring, damper, gravity and inertia; or, with the limits off,
	 *  the config's values as they were cooked */
	void Shape(const FMwhOutfitClothFit& Cloth, const FMwhOutfitClothFit::FAsset& Item, const UMwhOutfit* Outfit, UClothingAssetCommon& Asset, FClothPhysicalMeshData& Physical);

	/** Any thread, AMwhLiveFace::MakeOutfitCloth, after the backstop and the tethers are made: the backstop's wider gap and, where the asset has no tethers, geodesic ones */
	struct FFinished
	{
		bool bLoose = false;
		bool bMade = false;
		int32 Had = 0;
		double TetherMs = 0.0;
	};
	FFinished Finish(const FMwhOutfitClothFit& Cloth, const FMwhOutfitClothFit::FAsset& Item, const UMwhOutfit* Outfit, FClothPhysicalMeshData& Physical);
	/** ... and on the game thread, with the asset's simulation mesh as it is now: which assets are loose, and the garment's line (UE_RUN MWH_CLOTH_LOOSE) */
	void Note(const FFinished& Finished, const FMwhOutfitClothFit& Cloth, const FMwhOutfitClothFit::FAsset& Item, const UMwhOutfit* Outfit, const UClothingAssetCommon& Asset, FClothPhysicalMeshData& Physical);

	/**
	 * Any thread, AMwhLiveFace::MakeOutfitCloth, last of all (mwh.Cloth.Loose.Sewn): what is sewn or buttoned together in the garment is so for the solver too. A free particle that lies
	 * within mwh.Cloth.Loose.SewnReachMm of a triangle of another part of the same cloth (over three edges away along it) gets triangles to that triangle's corners, added
	 * after the cloth's own: the solver makes springs of their edges, and the garment component leaves them out of the normals it draws with (SetClothNormalTriangles), as
	 * the fit placed the vertices without them. The pairs are found on the fitted mesh, once a fit. Nothing is added to a cloth that keeps the limits it was built with
	 * (OutNormalsFrom then stays as it is; else it gets those triangles). OutLine: the garment's line, for the game thread to print
	 */
	void Sew(const FMwhOutfitClothFit& Cloth, const FMwhOutfitClothFit::FAsset& Item, const UMwhOutfit* Outfit, FClothPhysicalMeshData& Physical, TArray<uint32>& OutNormalsFrom, FString& OutLine);

	/**
	 * Any thread, AMwhLiveFace::MakeOutfitCloth, before Sew (the triangles are the cloth's own) (mwh.Cloth.Loose.Follow): which particles are drawn with another part of the same cloth,
	 * for the garment component (UMwhGarmentComponent::SetClothFollowers), found on the fitted mesh, once a fit. The garment is drawn from every layer of a stack (a hem's
	 * fold, a rib band, the two fronts under the buttons), so the layers must not part by a millimetre, which no spring keeps. A particle follows the triangle it lies under
	 * (the triangle's normal runs into the body, MwhOutfitFit::ParticleNormals): one of the inner sheet (FAsset::OuterSheet) the outer sheet's over it; one of the outer
	 * sheet near an open edge another part's that faces the same way and is near an open edge too (the lap of two fronts; never a sleeve on the side, a hood on the back).
	 * What leads is what one sees. A cloth that keeps the limits it was built with has no followers
	 */
	TSharedPtr<const UMwhGarmentComponent::FClothFollowers, ESPMode::ThreadSafe> Follow(const FMwhOutfitClothFit& Cloth, const FMwhOutfitClothFit::FAsset& Item, const UMwhOutfit* Outfit,
		const FClothPhysicalMeshData& Physical, FString& OutLine);

	/**
	 * Any thread, AMwhLiveFace::MakeOutfitCloth, after Follow (mwh.Cloth.Loose.HoodCm): the hood of a garment that has one (FLooseStats::HoodCore) for the garment component
	 * (UMwhGarmentComponent::SetClothHood). A hood is a stack of three layers with a rim as fine as a finger, drawn from particles two centimetres apart: each layer swings
	 * by itself, the rim's narrow triangles turn over, and the garment is drawn from all of them. Drawn it is its own skinned shape, moved by the mean swing of the cloth
	 * round each place, whatever layer it is of: it swings as the solver has it and keeps its folds. Found on the fitted mesh, once a fit. None: the garment has no hood, or is not to be
	 * drawn so. OutLine: its line, for the game thread to print
	 */
	TSharedPtr<const UMwhGarmentComponent::FMeanSwing, ESPMode::ThreadSafe> Hood(const FMwhOutfitClothFit& Cloth, const FMwhOutfitClothFit::FAsset& Item, const UMwhOutfit* Outfit,
		const UClothingAssetCommon& Asset, const FClothPhysicalMeshData& Physical, FString& OutLine);

	/**
	 * Any thread, beside Hood (mwh.Cloth.Loose.BandCm): the lower end of a loose top, drawn by the mean swing of its cloth as a hood is. Over a rib band the
	 * knit sagged a centimetre and more by its weight where the band did not, and folded over it: a flap in the middle of the back while standing, a row of teeth along the seam
	 * over a raised thigh in the Run. What is under it (trousers, thighs) pushes it out after that
	 */
	TSharedPtr<const UMwhGarmentComponent::FMeanSwing, ESPMode::ThreadSafe> Band(const FMwhOutfitClothFit& Cloth, const FMwhOutfitClothFit::FAsset& Item, const UMwhOutfit* Outfit,
		const UClothingAssetCommon& Asset, const FClothPhysicalMeshData& Physical, FString& OutLine);

	/**
	 * Game thread, once a frame for a garment whose cloth is simulated (AMwhLiveFace::UpdateClothClock): the spring and the damper of a loose cloth for the length of the
	 * steps it is solved in (s). They are made for the clock's step; above 60 frames a second a step is a frame and shorter, and the engine turns a drive over to a shorter
	 * step as a share of the way per second, not as a spring: 2.5 Hz became 3.6 at 120 frames a second. mwh.Cloth.Loose.DriveByStep
	 */
	void DriveForStep(UClothingSimulationInteractor& Interactor, const USkeletalMesh& Garment, float StepSeconds);

	/**
	 * Game thread, AMwhLiveFace::UpdateClothBlend: the cloth's share in what is drawn of a garment (1 the cloth, 0 the skinned garment). Wanted: what the arms ask for in
	 * this frame; Shown: what the garment has; bStartsAgain: its cloth started again in the last frames. A garment whose cloth does not hang loose gets Wanted. One that
	 * does swings centimetres, and the whole of it going to its skinned shape while an upper arm rises is a jump: mwh.Cloth.Loose.ArmsUp says what it gets instead
	 */
	float ArmsUpWeight(const USkeletalMesh* Garment, float Wanted, float Shown, float DeltaSeconds, bool bStartsAgain);
}
