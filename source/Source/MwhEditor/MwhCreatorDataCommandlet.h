#pragma once

#include "Commandlets/Commandlet.h"
#include "MwhCreatorDataCommandlet.generated.h"

/**
 * Prepares the MetaHuman Creator's face data for the game, headless (UnrealEditor-Cmd <project> -run=MwhCreatorData -Mode=<mode>):
 *
 *  Inspect      dumps materials and their functions (every expression, its parameter, its inputs) as JSON
 *               -Materials=<path>;<path>  -Out=<json>
 *  CopyCreator  copies the Creator's preview materials (face skin LODs, eyes, teeth, eyelashes, eye shell, lacrimal fluid)
 *               and every texture its appliers pick by name (makeup, freckles, iris, eyelash masks, chest) with all their
 *               plugin dependencies into /Game/MetaWebHuman/Creator (references re-pointed), so the game needs no plugin content
 *  SkinModel    the skin tone model (texture synthesis, low-frequency part) from the Creator's TS model folder into
 *               /Game/MetaWebHuman/Skin/DA_MwhSkinModel, and per face texture index a UMwhFaceTextureSet with the 2k
 *               high-frequency albedo (linear), normal and cavity from the baked folder (-Faces=<dir>\hf_NNN\*_2k.png) and
 *               that index's low-frequency complement; -Indices=0-152 limits the sets written
 *  AnimatedMaps per face texture index a UMwhFaceAnimatedMaps (/Game/MetaWebHuman/FaceAnimatedMaps/HF_NNN): the Creator's
 *               wrinkle maps from the cloud's 2k maps (CM1-3: the animated albedo maps' high frequency; WM1-3: the wrinkle
 *               normal deltas) at -MaxSize (1024), the archive's low frequency of the animated albedo maps and their ranges;
 *               then checks the runtime formula against the Creator's synthesizer (-Verify=<index>:<u>,...; empty: none)
 *  AnimatedMaterial  the animated albedo maps' synthesis inside the copied skin material (after SkinMaterial)
 *  Presets      every Core Data preset as a UMwhFacePreset (serialized face state + look) and a UMwhPresetLibrary
 *  Verify       checks the runtime synthesis formula against the Creator's own synthesizer for a few tones and indices
 *               and writes both images (-Out=<folder>)
 *
 * Every mode writes a JSON report (-Report=<json>, default Saved/P3/creator_<mode>.json).
 */
UCLASS()
class UMwhCreatorDataCommandlet : public UCommandlet
{
	GENERATED_BODY()

public:
	UMwhCreatorDataCommandlet();
	virtual int32 Main(const FString& Params) override;
};
