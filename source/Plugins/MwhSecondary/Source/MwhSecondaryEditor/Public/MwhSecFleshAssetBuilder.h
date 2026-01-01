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
