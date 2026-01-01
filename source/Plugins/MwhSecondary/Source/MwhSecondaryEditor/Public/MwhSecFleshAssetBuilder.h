#pragma once

#include "CoreMinimal.h"

class UMwhSecFleshAsset;
class USkeletalMesh;

/**
 * Builds a flesh asset from a body mesh (its LOD 0) and a region description.
 *
 * The description is a JSON file (Plugins/MwhSecondary/Config/MetaHumanBody.json is the one for the MetaHuman body):
 *
 *   "regions": [ {
 *       "name": "belly",
 *       "bones": ["pelvis", "spine_0?"],          bones whose skin weights, summed, are the region's weight (wildcards * and ?)
 *       "min_weight": 0.05, "full_weight": 0.3,   where the region begins, and from where it moves in full
 *       "facing": [0, 1, 0], "facing_from": -0.35, "facing_to": 0.25,   optional: only where the surface faces this way (mesh space)
 *       "spacing": 4.0,                           centimetres between handles
 *       "shear_modulus": 2500, "damping": 0.4, "strain_limit": 0.6, "volume": 3,    the tissue (FMwhSecFleshRegion)
 *       "base_depth": 1.2, "lean_bulge": 0.33, "depth_gain": 2.2,                   depth from shape
 *       "slide": [12, 4, 7, 6], "normal_height": 0.25, "smooth_passes": 30, "slide_yield": 0,
 *                                                 optional (cycle 8, the breasts): the split field. The skin slides with the region over a band this wide
 *                                                 round its full part (cm: up, down, outward, inward) and rises with it only where the region stands out
 *                                                 (whole from normal_height of its largest height over the film across its rim); both shares are smoothed
 *                                                 smooth_passes times and stay off the mesh's open border; slide_yield 0: the band is added to what another
 *                                                 region already holds of a point, 1: it takes what that region leaves. Without "slide": the field of
 *                                                 cycle 7a (follow_cm), which the asset keeps beside the split one (mwh.Sec.Field 0 draws with it)
 *       "neck": 1,                                optional (cycle 8): the region is drawn with its volume kept, its flank in or out (FMwhSecFleshRegion::Neck)
 *       "pose_volume": 0.25,                      optional (cycle 8, the belly): it stands out by this share of the height a folding trunk takes of it
 *                                                 (FMwhSecFleshRegion::PoseVolume)
 *       "ignore_colliders": ["thigh_l"] } ],
 *   "colliders": [ {
 *       "name": "forearm_l", "bone": "lowerarm_l", "end_bone": "hand_l",
 *       "skin_bones": ["lowerarm_*_l"],           the vertices these bones hold are what the capsule is fitted to
 *       "radius_scale": 0.9, "start": 0.0, "end": 1.0 } ]
 */
class MWHSECONDARYEDITOR_API FMwhSecFleshAssetBuilder
{
public:
	/** Fills Asset from the mesh and the description; false with a reason. Report gets one line per region and collider. */
	static bool Build(USkeletalMesh* Mesh, const FString& DescriptionFile, UMwhSecFleshAsset* Asset, TArray<FString>& Report, FString& OutError);

	/** Builds and saves the asset at a long package path (replacing one that is there) */
	static UMwhSecFleshAsset* BuildAndSave(USkeletalMesh* Mesh, const FString& DescriptionFile, const FString& PackagePath, TArray<FString>& Report, FString& OutError);

	/** The description that ships with the plugin for the MetaHuman body */
	static FString DefaultDescriptionFile();
};
