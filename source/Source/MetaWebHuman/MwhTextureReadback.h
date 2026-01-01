#pragma once

#include "CoreMinimal.h"

class UTexture2D;

namespace MwhReadback
{
	/**
	 * A texture's top mip as BGRA bytes, exactly as stored (no sRGB conversion): the GPU draws it 1:1 into a render target of the same
	 * size, and the target is read back. The skin's maps are block-compressed (BC7 albedo, BC5 normal, BC1 cavity) in the cooked game,
	 * so their pixels exist only on the GPU. Blocks the game thread (a flush of the rendering commands); false when the texture has no
	 * GPU resource yet or the read fails. A BC5 normal comes back with its blue at 0 (MwhExport::RebuildNormal fills it).
	 *  bKeepSrgb: an sRGB texture's colours come back sRGB coded, as it stores them (else in linear light, where 8 bits are too few for dark ones).
	 */
	bool ReadTexture(UTexture2D* Texture, TArray<FColor>& OutPixels, int32& OutWidth, int32& OutHeight, bool bKeepSrgb = false);
}
