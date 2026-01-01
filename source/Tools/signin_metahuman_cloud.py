# Creates one MetaHuman Character, opens it in the Creator and sends one auto-rig request.
# The request makes the MetaHuman cloud ask for the Epic account login (one time; remembered afterwards).
import unreal

PATH, NAME = "/Game/SignIn", "MH_SignIn"
tools = unreal.AssetToolsHelpers.get_asset_tools()
lib = unreal.EditorAssetLibrary
full = f"{PATH}/{NAME}"
character = lib.load_asset(full) if lib.does_asset_exist(full) else tools.create_asset(
    asset_name=NAME, package_path=PATH, asset_class=unreal.MetaHumanCharacter,
    factory=unreal.new_object(type=unreal.MetaHumanCharacterFactoryNew))
unreal.log(f"SIGNIN character: {character}")

unreal.get_editor_subsystem(unreal.AssetEditorSubsystem).open_editor_for_assets([character])
subsystem = unreal.get_editor_subsystem(unreal.MetaHumanCharacterEditorSubsystem)
params = unreal.MetaHumanCharacterAutoRiggingRequestParams()
params.blocking = False
params.report_progress = True
params.rig_type = unreal.MetaHumanRigType.JOINTS_ONLY
subsystem.request_auto_rigging(character=character, params=params)
unreal.log("SIGNIN auto-rig request sent; an Epic login should appear if not signed in")
