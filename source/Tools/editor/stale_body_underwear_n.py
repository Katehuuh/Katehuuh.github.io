# Makes /Game/MetaWebHuman/BodyTextures/Underwear/T_Chr0000_Body_Underwear_N again: a copy of the plugin's
# Textures/Shared/1K/T_Chr0000_Body_Underwear_N that an early run of MwhBodyData -Mode=Copy (before the body's material
# took P3's underwear copies) left in the body's texture folder. Nothing references it now, but /Game/MetaWebHuman is always cooked,
# so the published start-up container (pakchunk0) carries it, and underwear_2k.py imports the 2k normal over it. Run it before
# underwear_2k.py to rebuild content that cooks to the same containers (Docs/REPRODUCE.md section 6). Editor Python, headless:
#   Tools\run_editor_cmd.ps1 -Script Tools\editor\stale_body_underwear_n.py
import unreal

SRC = "/MetaHumanCharacter/Textures/Shared/1K/T_Chr0000_Body_Underwear_N"
DST = "/Game/MetaWebHuman/BodyTextures/Underwear/T_Chr0000_Body_Underwear_N"
EAL = unreal.EditorAssetLibrary
if EAL.does_asset_exist(DST):
    obj = unreal.load_asset(DST)
else:
    unreal.AssetRegistryHelpers.get_asset_registry().scan_paths_synchronous(["/MetaHumanCharacter/Textures/Shared/1K"], True)
    obj = EAL.duplicate_asset(SRC, DST)
if obj is None:
    unreal.log_error("MWH stale underwear N: cannot duplicate " + SRC)
else:
    # the published copy was never streamed (its mips inline in pakchunk0, no bulk data chunk)
    obj.set_editor_property("never_stream", True)
    unreal.log("MWH stale underwear N: never_stream on, saved=%s" % EAL.save_loaded_asset(obj, only_if_is_dirty=False))
