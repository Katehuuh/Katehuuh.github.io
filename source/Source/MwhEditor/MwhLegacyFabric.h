// Epic's garment materials as one shader each for the browser: see MwhLegacyFabric.cpp.
#pragma once

#include "CoreMinimal.h"

class UMaterial;
class UMaterialInstanceConstant;
class UMaterialInterface;
class UTexture2D;

namespace MwhLegacyFabric
{
	/** M_MwhLegacyFabric (Epic's M_fabric_simpler) or M_MwhLegacyJeans (M_jeans_nrm_custom_master), built from Source/MwhEditor/Materials/<name>.hlsl */
	UMaterial* MakeMaster(const FString& PackagePath, bool bJeans, TArray<FString>& Errors);

	/** Everything an instance needs from Epic's own material of the garment, read from the asset: switches, scalars, textures (the master's defaults too) */
	struct FContext
	{
		FString SharedFolder;
		int32 TileSize = 1024;
		int32 StitchSize = 4096;
		/** The size of the few garment maps that need more than 2048 (SetMapSize) */
		int32 LargeMapSize = 4096;
		TSet<FString> UsedShared;
		/** A variation texture's colour channel times this is the colour against its own average */
		TMap<FString, float> ColorScale;
		TArray<FString> Lines;
		TArray<FString> Errors;
	};
	void SetFabric(UMaterialInstanceConstant* MI, UMaterialInterface* Epic, const FString& GarmentFolder, FContext& Context);
	void SetJeans(UMaterialInstanceConstant* MI, UMaterialInterface* Epic, const FString& GarmentFolder, FContext& Context);

	/** A texture as the build stores it: its bytes on the GPU, and those packed with Oodle (about what a visitor downloads) */
	int64 PackedSize(UTexture2D* T, int64& OutRaw);
}
