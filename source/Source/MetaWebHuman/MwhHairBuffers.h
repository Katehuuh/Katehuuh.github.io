// The size of the hair strands' sample buffers where they are made for the whole view (the browser, mwh.Web.StableHairBuffers).
// The renderer makes room for 3 samples a pixel over the view, 1.75 GB of the card at 4K, whatever part of it the hair takes, and makes the whole set
// again at each step of the dynamic resolution while the old one waits 30 frames in its pool: 7.3 GB went to 8.9 GB.
#pragma once

#include "CoreMinimal.h"

class UGroomComponent;
class USkeletalMeshComponent;
class UWorld;

namespace MwhHairBuffers
{
	/** Every frame: as many samples a pixel as the hair's part of the view can need (mwh.Web.HairSamples), and a replaced set of view-sized buffers
	 *  leaves the renderer's pool after a few frames (mwh.Web.PoolRelease). Nothing where the buffers follow the hair's rectangle (natively) */
	void Tick(const UWorld* World, TConstArrayView<UGroomComponent*> Grooms, const USkeletalMeshComponent* Face);
}
