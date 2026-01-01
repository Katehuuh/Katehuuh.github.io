// The texture streamer's view of what is drawn, where the RHI does not give it one.
//
// The streamer keeps a texture at full resolution when a component it knows draws it close enough, and also when the texture
// was drawn in the last seconds although no component it knows references it (its "unknown reference" rule: textures set on
// material instances at run time, a groom's card atlases, the baked groom textures on the face), and r.Streaming.
// FullyLoadUsedTextures loads every texture drawn in the last 300 s. "Drawn" is the texture's last render time, which the RHIs
// set when they bind a uniform buffer's textures (RHIUniformBufferUtilities.h). The WebGPU RHI of the 5.9 preview binds them its
// own way and never sets it: in the browser every texture looks undrawn, so those textures stay at the mips their package
// carries (64 px of a 4096 garment map, 64 of a 1024 micro-detail map) and FullyLoadUsedTextures leaves them there.
#pragma once

#include "CoreMinimal.h"

class UGroomAsset;
class UTexture;
class UWorld;

namespace MwhStreaming
{
	/** The atlases a groom's cards draw with (bound by the groom, not by its materials: the texture streamer does not see them on screen), added once each */
	void CardAtlases(const UGroomAsset* Groom, TArray<UTexture*>& Out);
	/** Marks the textures of every material that a component in the world drew in the last second as drawn now (and a groom's
	 *  card atlases when it draws cards). On by default in the browser only (mwh.Streaming.MarkDrawnTextures); at most twice a
	 *  second. Returns how many textures were marked */
	int32 MarkDrawnTextures(UWorld* World, bool bForce = false);
	/** Every texture of every material a visible component of the world uses, at full resolution for Seconds (the engine's
	 *  PrestreamTextures on each component): the parity captures' "every used texture fully streamed", the same natively and in
	 *  the browser. Returns how many components */
	int32 PrestreamAll(UWorld* World, float Seconds);
}
