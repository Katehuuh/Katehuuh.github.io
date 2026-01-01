#pragma once

#include "Commandlets/Commandlet.h"
#include "MwhAnimDataCommandlet.generated.h"

/**
 * Prepares the Creator's animation preview for the game, headless (UnrealEditor-Cmd <project> -run=MwhAnimData -Mode=<mode>):
 *
 *  Inspect  reports what the preview is made of (no asset is written): the Creator's preview and post-process animation
 *           blueprints node by node, its template animation table, every template clip (skeleton, length, bone tracks,
 *           curves), the archetype DNAs (rig layers, coordinate systems, how the loose files compare with the meshes'
 *           DNAs), the face meshes' vertex colours and the actors of the given levels (-Levels=<path>;...)
 *  Copy     writes the Creator's body mesh DNA to Content/MwhRig/body_archetype.dna (the base of the body's StateToDna,
 *           staged loose), and the animation preview into /Game/MetaWebHuman/Animation: every row of the Creator's
 *           template table (and the walk loop) as a face clip (its CTRL_expressions curves sampled at its keys:
 *           UMwhFaceClip) and a body clip on the game's body skeleton, listed in DA_MwhAnimLibrary. Needs MwhBodyData's copy.
 *  Chunks   the preview's clips in chunk 7, the lighting environments (/Game/MetaWebHuman/Environments) in chunk 8
 *
 * Every mode writes a JSON report (-Report=<json>, default Saved/P6/anim_<mode>.json).
 */
UCLASS()
class UMwhAnimDataCommandlet : public UCommandlet
{
	GENERATED_BODY()

public:
	UMwhAnimDataCommandlet();
	virtual int32 Main(const FString& Params) override;
};
