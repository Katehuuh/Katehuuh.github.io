#pragma once

#include "CoreMinimal.h"

class UGroomAsset;
class UGroomBindingAsset;
class UMwhHairSimAsset;

/**
 * Builds a UMwhHairSimAsset from a groom binding (editor only): the groom's physics settings and guides, the binding's
 * guide roots and RBF samples for the target skeletal mesh's LOD 0, and the skin weights of the target vertices they use.
 * The binding must be built (its root data in memory or loadable) and its groom must still have its hair description.
 */
struct MWHHAIRSIMEDITOR_API FMwhHairSimAssetBuilder
{
	/** Fills Out from Binding. False with OutError when something the solver needs is missing. */
	static bool Build(UGroomBindingAsset* Binding, UMwhHairSimAsset* Out, FString& OutError);

	/** Creates (or replaces) the asset at a long package path such as /Game/Hair/Sim_Hair and saves it. Null with OutError on failure. */
	static UMwhHairSimAsset* BuildAndSave(UGroomBindingAsset* Binding, const FString& PackagePath, FString& OutError);

	/** Whether any group of the groom simulates at any LOD by the asset's own settings (no console variable) */
	static bool GroomSimulates(const UGroomAsset* Groom);

	/** One line per group: the settings and counts of a built asset (for logs and reports) */
	static FString Describe(const UMwhHairSimAsset* Asset);
};
