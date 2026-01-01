// Skin that shows through a garment, counted in the frame's own pixels (Tools/garments/patch_gate.py says what counts, in the same steps and with the same
// numbers; that one reads files). The skin is drawn in flat green (mwh.Debug.SkinKey 1). No picture is written: mwh.Debug.PatchCount 1 makes mwh.record
// count each of its frames and print a line for it, natively and in the browser. Docs/CYCLE7A.md, Wardrobe.
#pragma once

#include "CoreMinimal.h"

namespace MwhPatchCount
{
	struct FPatch
	{
		int32 Pixels = 0;
		FIntPoint Centre = FIntPoint::ZeroValue;
		/** the median colour of what lies round it: the cloth's, or near black for skin cut off by its own shade */
		FColor Round = FColor::Black;
		/** no wider than two pixels: a placket's or a vent's opening, told apart */
		bool bSliver = false;
	};

	struct FResult
	{
		TArray<FPatch> Patches;
		/** the green pixels, and those of the stage: a frame without either shows nothing the count could be about */
		int32 SkinPixels = 0;
		int32 StagePixels = 0;

		int32 Num(bool bSlivers) const;
		/** "patches=1 slivers=2 skin_px=.. stage_px=.. at=x:y:px[s]:rrggbb,..." */
		FString ToString() const;
	};

	/** mwh.Debug.PatchCount */
	bool IsOn();

	FResult Count(int32 Width, int32 Height, TConstArrayView<FColor> Pixels);
}
