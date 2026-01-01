#pragma once

#include "Commandlets/Commandlet.h"
#include "MwhBodyDataCommandlet.generated.h"

/**
 * Prepares the MetaHuman Creator's body for the game, headless (UnrealEditor-Cmd <project> -run=MwhBodyData -Mode=<mode>):
 *
 *  Copy    copies the Creator's body mesh and its skeleton into /Game/MetaWebHuman/Body (plugin-only user data, physics and
 *          post-process removed; CPU access on every LOD, no LOD streaming); its preview material as an instance of the
 *          copied head skin material with the Creator's own albedo path (MWH Synthesized Albedo off); the body textures
 *          the Creator picks by tone and body texture index (non-virtual, whole on load) into /Game/MetaWebHuman/BodyTextures;
 *          the template animations (-Animations=<name>=<Creator path>;...) on the copied skeleton; bakes the body DNA
 *          vertex -> render vertex map and DNA joint -> bone map of exactly that mesh; writes the kit asset the game loads
 *          (/Game/MetaWebHuman/Body/DA_MwhBodyKit) and checks that nothing references plugin content. Both folders are made
 *          afresh (their chunk labels too: run Chunks after Copy)
 *  Chunks  the body's on-demand containers: the kit (mesh, maps, material, the first animation) 3, the others 4, the tone
 *          albedos 5, the surface maps 6 (one folder per body texture index, contiguous in the container)
 *
 * Every mode writes a JSON report (-Report=<json>, default Saved/P4/body_<mode>.json).
 */
UCLASS()
class UMwhBodyDataCommandlet : public UCommandlet
{
	GENERATED_BODY()

public:
	UMwhBodyDataCommandlet();
	virtual int32 Main(const FString& Params) override;
};
