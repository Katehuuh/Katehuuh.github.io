#pragma once

#include "Commandlets/Commandlet.h"
#include "MwhWardrobeDataCommandlet.generated.h"

/**
 * Prepares the MetaHuman Creator's wardrobe (hair and clothing) for the game, headless
 * (UnrealEditor-Cmd <project> -run=MwhWardrobeData -Mode=<mode>):
 *
 *  Grooms   every groom wardrobe item of the Creator's Core Data (Optional/Grooms/Bindings/WI_*): its groom, materials, cards
 *           and textures copied into /Game/MetaWebHuman/Creator (P3's mapping; nothing already there is replaced), the
 *           groom head meshes its bindings transfer from copied with one LOD and nothing else, a binding per groom built
 *           against the live face mesh exactly as the Creator's preview builds one (its source mesh, interpolation points
 *           and matching section, with the preview's section fallback), the groom library (items, the pipelines' runtime
 *           material parameters, the eyelash types' grooms, the colour pickers' images). -Items=<name>,<name> limits it.
 *  Outfits  the Core Data outfit (WI_DefaultGarment): each body size exported as a skeletal mesh on the body's skeleton
 *           (CPU access on every LOD), its RBF interpolation data with every sample mapped onto the live face's or body's
 *           render vertex (through the Creator's merged head-and-body mesh), the cloth's skin weight relax selection per LOD
 *           mapped onto the mesh's vertices, the resize graph's relax settings (-ResizeGraph=<dataflow>, default
 *           /ChaosOutfitAsset/ResizeOutfitTemplate), the hidden-face maps and the pipeline's parameters; the outfit library
 *           (the Creator's outfits only).
 *  Presets  what each Core Data preset wears (its collection's selections and instance values) into P3's preset assets.
 *  PresetOutfits
 *           the legacy presets' clothes as Wardrobe tiles (-Jobs=<jobs.json> [-Tiles=<folder>]): per distinct set and colours, its legacy garments
 *           with the preset's colours, into the outfit library's PresetOutfits (cycle 7).
 *  OwnGarments
 *           the game's own garments, a skirt and a dress made by Tools/garments/own_garments.py (-Garments=<own_garments.json> -Files= -Textures= [-Tiles=]): their
 *           meshes, cloth, RBF, hidden-face maps, material and colours per body type, and their entries in the outfit library (cycle 7a).
 *  LegacyWhole
 *           LOD 0 of the legacy garments built with every triangle (they were built at half of them until cycle 7a).
 *  Chunks   the on-demand containers: the wardrobe's shared materials 20, head hair 21, brows, lashes and peach fuzz 22,
 *           beards and mustaches 23, outfits 24 (each item in a folder of its own, contiguous in its container).
 *  Verify   bindings built against a reshaped face mesh and with the full groom head meshes give the same binding data;
 *           the runtime RBF (MwhOutfitFit) against MeshResizing's FRBFInterpolation on the same points.
 *  ResizeGraph
 *           the Creator's outfit resize graph as data (its nodes, their settings and inputs, its variables) and the outfit's
 *           cloth collections (groups, attributes, counts): what the runtime fit follows.
 *  HairSim  each groom's MwhHairSim asset (built beside its binding by the plugin: -run=MwhHairSimBuild -Beside, see
 *           Tools/hair_sim_data.ps1) linked into the groom library; a groom that simulates in the Creator and has none is an
 *           error.
 *  Secondary
 *           what the secondary motion needs (Docs/SM_INTEGRATION.md): the body's skin material compiled for morph targets;
 *           each outfit size's clothing assets for the engine's Chaos cloth (MwhSecondary's builder, from the Creator's own
 *           simulation meshes, limits from the gap to the size's body) and its materials compiled for clothing. After Outfits.
 *
 * Every mode writes a JSON report (-Report=<json>, default Saved/P5/wardrobe_<mode>.json).
 */
UCLASS()
class UMwhWardrobeDataCommandlet : public UCommandlet
{
	GENERATED_BODY()

public:
	UMwhWardrobeDataCommandlet();
	virtual int32 Main(const FString& Params) override;
};
