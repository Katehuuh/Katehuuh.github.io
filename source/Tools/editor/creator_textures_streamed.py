# The eight Creator texture copies whose NeverStream the published content and its recipe disagree on (Docs/CYCLE5.md, open item 8):
# MwhCreatorData -Mode=Chunks sets NeverStream on them, but the cook every publish since cycle 2 was made from had them copied after
# the last Chunks run (CopyCreator -Only=M_GrayTexture), so streamed. This puts them back as that cook had them (NeverStream
# off, saved), after the last Chunks run of a rebuild (Docs/REPRODUCE.md section 6, step 13). Which of the two is meant is still
# open; without this step the rebuilt content cooks those eight textures differently from the publishes. Editor Python, headless:
#   Tools\run_editor_cmd.ps1 -Script Tools\editor\creator_textures_streamed.py
# (the same as cycle 5's undo_never_stream.py)
import unreal

NAMES = ["T_BodyHideMask", "T_Default_BaseColor_White", "T_Gray_Body_D", "T_Gray_Body_R", "T_Gray_Eyes_D", "T_Gray_Head_D", "T_Gray_N",
         "T_Gray_Teeth_D"]
for name in NAMES:
    path = "/Game/MetaWebHuman/Creator/Textures/" + name
    tex = unreal.EditorAssetLibrary.load_asset(path)
    if tex is None:
        unreal.log_error("MWH streamed: cannot load " + path)
        continue
    before = tex.get_editor_property("never_stream")
    tex.set_editor_property("never_stream", False)
    saved = unreal.EditorAssetLibrary.save_loaded_asset(tex, only_if_is_dirty=False)
    unreal.log("MWH streamed %s never_stream %s -> %s saved=%s" % (path, before, tex.get_editor_property("never_stream"), saved))
