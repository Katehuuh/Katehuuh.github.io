#pragma once

#include "CoreMinimal.h"

class APlayerController;
class UWorld;

/**
 * Look-parity diagnostics (the script verb mwh.scenedump): what the frame is made of, written as JSON in the shape of the
 * Creator scene export the parity captures carry, so the two can be diffed field by field:
 *  - every light component (its actor, world transform, every property as text),
 *  - every visible primitive's materials (parent chain, every scalar, vector and texture parameter as resolved through the
 *    chain, the texture's size, format and resident mips, the subsurface profile and its settings),
 *  - the view (location, rotation, field of view, size) and its final post-process settings,
 *  - every console variable with what set it.
 */
namespace MwhSceneDump
{
	/** Writes the dump to File; false when there is no world, player or viewport */
	bool Write(UWorld* World, APlayerController* Player, const FString& File);
}
