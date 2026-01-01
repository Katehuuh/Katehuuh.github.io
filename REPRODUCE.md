# Rebuilding MetaWebHuman from a fresh UE 5.9 install

MetaWebHuman is the MetaHuman Creator running locally in the browser (UE 5.9 Preview 2, Wasm + WebGPU, desktop tier). This guide
rebuilds it. To change only the program (the interface, a tool, a solver) and keep the published assets, read sections 1 to 4, then 10: no login, no bake, no cook.
Every engine file is named as "take `<path>` from your install", and the two steps that
copy engine code (`MwhCore`, and one hair shader) are scripts that run on your machine and whose output you never publish.

Everything we wrote is in `source/` of this branch; section 3 names the files in it that follow Epic's code. Copy its contents into
an empty folder (the project folder, `<P>` below). The code in `source/` is under the MIT licence (`LICENSE`); that grant does not cover Epic's content, data or marks.

**What is tested and what is a record.** Sections 1 to 4 were followed literally on a clean folder (section 9). Sections 5 to 7 are the commands in the order we ran them,
with what each needs spelled out, but they were not rerun from scratch as they stand here: they need your Epic login, many hours, and in places a manual step (marked **manual**).

| Not reproducible by this guide | Why |
|---|---|
| Epic's cloud results (153 skin texture sets, 29 preset rigs, 875 training rigs) | They come from Epic's MetaHuman cloud, behind your Epic login, at a throttled pace (about 4 h for the rig harvest). The rig model is fitted to model version `xB32EJPg`; another cloud version gives other joints. |
| The legacy presets and their clothes | You download them yourself from Epic's Fab (Quixel Bridge, which used to deliver them, is part of Fab now; use what Epic offers for the MetaHuman legacy presets, Cinematic quality) into a project of your own. |
| Other engine builds | `make_mwhcore.py` patches by exact text and stops with `patch '<name>' not found` on any engine but 5.9 Preview 2 (changelist 60738873). |

## 1. Install

1. **Engine.** Epic Games Launcher, Unreal Engine, Library: install 5.9 Preview 2, with the Windows editor and the Web (Wasm) platform.
   The Launcher's option names change between previews, so check the result instead: these must exist under the engine root `<E>`:
   `Engine\Platforms\Wasm`, `Engine\Binaries\Wasm`, `Engine\Source`, `Engine\Plugins\MetaHuman\MetaHumanCoreTechLib\Source`.
   Also install the C++ toolchain the engine's own `Engine\Platforms\Wasm\Docs\GettingStarted.md` asks for.
2. **emscripten 6.0.10, exactly.** Install it as `GettingStarted.md` section 2 says (`emsdk install 6.0.10`, `emsdk activate 6.0.10`).
3. **Node 22.15 or later** (the publish stores data as zstd blocks), **Chrome with WebGPU**, and a Python with `numpy` (rig fit)
   and one with Playwright (`Engine\Platforms\Wasm\Build\Tools\web\requirements.txt`, the start-up recording).
4. **Accounts.** An Epic account that accepted the MetaHuman terms (the cloud bakes), and access to the MetaHuman legacy presets on Fab.
5. **Cache folders**, as user environment variables with these exact names (some shells drop names with a `-`; the tools copy them):
   ```powershell
   [Environment]::SetEnvironmentVariable('UE-LocalDataCachePath', '<cache>\DDC', 'User')
   [Environment]::SetEnvironmentVariable('UE-ZenDataPath', '<cache>\Zen', 'User')
   ```
6. **Room.** About 60 GB for the project (32 GB of content, 10 GB staged, 7 GB of build files) plus the caches; the publish is 9 GB.

## 2. Put our code in place

Copy `source/*` into `<P>` (`Source`, `Plugins`, `Config`, `Platforms`, `Web`, `Tools`, `Siblings`, `MetaWebHuman.uproject`).
Tell the tools where your machine keeps things, in `<P>\Tools\local_paths.json` (kept out of git; an environment variable of the same name wins):

```json
{ "MWH_ENGINE": "<E>", "MWH_EMSDK": "<emsdk folder>", "MWH_WEB_PYTHON": "<python with Playwright>\\python.exe",
  "MWH_RIG_PYTHON": "<python with numpy>\\python.exe", "MWH_TMP": "<a scratch folder>", "PROBE_CHROME": "<chrome.exe>" }
```

Optional: `MWH_LOCK_DIR`, one folder shared by every script that takes the machine's heavy-job lock (`Tools\heavy_lock.ps1`).

## 3. Generate MwhCore (the one engine-derived module)

The Creator's core tech ships as an editor-typed plugin. `Tools\make_mwhcore.py` copies it, renames its reflected types so they
do not collide with the engine's, and patches it so it runs in a game and in the browser (fixed work split, deterministic math
for the rig and the body fit, lower memory, lazy fixed bodies, the LOD0-only evaluation we need while dragging).

```powershell
& "<E>\Engine\Binaries\ThirdParty\Python3\Win64\python.exe" -I Tools\make_mwhcore.py
```

- **Takes from your install:** every file of `<E>\Engine\Plugins\MetaHuman\MetaHumanCoreTechLib\Source\MetaHumanCoreTechLib`
  (except `MetaHumanCoreTechLib.Build.cs` and the texture-synthesis serialiser commandlet, which it skips).
- **Writes:** `Plugins\MwhCore` (a `.uplugin`, a `Build.cs` that stages the model files below as loose runtime files, and the patched copy).
  The folder is wiped and made again on every run.
- **Also stages, from your install:** `Engine\Plugins\MetaHuman\MetaHumanCharacter\Content\Face\IdentityTemplate`, `...\Body\IdentityTemplate`,
  `...\Optional\Body\FixedCompatibility` and `Engine\Plugins\MetaHuman\MetaHumanCoreTechLib\Content\ArchetypeDNA` (the `Build.cs` lists them).
- **Never publish `Plugins\MwhCore`.** It is Epic's source with our patches. Keep it out of any repository you push (the `.gitignore` of `source/` lists it).
- **How it patches.** `patch_once(file, old, new)` replaces one stated fragment of the copied source (a line or two) and stops with `patch '<name>' not found` when it does not occur exactly once.

**The files that follow Epic's code.** the hair solver (`MwhHairGroupSim.cpp/.h`, `MwhHairWide.h`), its asset builder (`MwhHairSimAssetBuilder.cpp`), the hair voxel passes (`MwhHairVoxelsPasses.cpp`, `HairVoxelResolve.usf`), the exported base colours (`MwhExportBake.cpp`), the fabric of the clothes (`MwhLegacyFabric.hlsl`, `MwhLegacyJeans.hlsl`), and the functions marked "follows Epic's own" in `MwhMeshBuffers.cpp` and `MwhGarmentComponent.cpp`. They are complete, as the published build has them; they are adapted from Epic's code, so Epic's terms apply to them and not the MIT licence.

The hair voxel plugin makes one more file from an engine shader: its pre-build step runs `Plugins\MwhHairVoxels\Tools\generate_shaders.py`
on `<E>\Engine\Shaders\Private\HairStrands\HairStrandsVoxelRasterCompute.usf` (each edit must match a stated number of times, else the
build stops) and writes the copy beside the plugin's shaders. That copy is generated and never committed either.

## 4. Build

```powershell
Tools\build_editor.ps1                       # Win64 editor target: the commandlets of sections 5 and 6
Tools\build_web_module.ps1 -Config Shipping  # the Wasm game module alone (compile + link): the quick check before the long cook
```

- **The exception fix.** `MwhCore` throws and catches internally. UBT takes its base clang flags from `em++ --cflags`, which carry
  `-fignore-exceptions` (no catch handlers). Setting `EMCC_CFLAGS=-sDISABLE_EXCEPTION_CATCHING=0` for the whole build makes `em++` report
  `-femscripten-exceptions` and the link take the exception-catching libc++. No engine edit is needed. `Source\MetaWebHuman.Target.cs`
  throws if the variable is missing, and the build scripts set it:
  ```powershell
  $env:WASM_EMSDK_ROOT = '<emsdk folder>'
  $env:EMCC_CFLAGS = '-sDISABLE_EXCEPTION_CATCHING=0'
  ```
- Link the module with the editor closed, one UBT at a time.

## 5. The cloud bakes (your Epic login, hours)

Two small UE projects in `Siblings` hold the cloud scripts. Copy `Siblings\MwhBake` and `Siblings\MwhRigLab` side by side into one folder `<S>` outside `<P>` (the rig lab finds the bake scripts by that layout). Set `MWH_ENGINE` to `<E>`
and `MWH_CLOUD` to a folder with room for about 70 GB (default `<project>\Saved\Cloud`) as user variables.

```powershell
<S>\MwhBake\Scripts\build_mwhbake.ps1          # and <S>\MwhRigLab\Scripts\build_riglab.ps1
# sign in once: open <S>\MwhBake\MwhBake.uproject in the editor (built above), File > Execute Python Script > `<P>\Tools\signin_metahuman_cloud.py`;
# Epic's login window appears, then the login is remembered
<S>\MwhBake\Scripts\run_until_done.ps1 -Script bake_face_textures.py -Name face -ScriptArgs "--hf 0-152 --res 2048 --out <MWH_CLOUD>\face"     # 2k sets: <MWH_CLOUD>\face (step 3 of section 6 reads it)
<S>\MwhBake\Scripts\run_until_done.ps1 -Script bake_face_textures.py -Name face4k -ScriptArgs "--hf 0-152 --res 4096 --out <MWH_CLOUD>\face4k"   # then the 4k sets: <MWH_CLOUD>\face4k (step 4)
<S>\MwhBake\Scripts\run_until_done.ps1 -Script bake_preset_rigs.py  -Name rigs -ScriptArgs "--presets all"
# the rig model: harvest in MwhRigLab (about 4 h), fit with numpy, then the model's files
<S>\MwhRigLab\Scripts\run_riglab_until_done.ps1 -Script <S>\MwhBake\Scripts\bake_rig_harvest.py -Name rig_harvest -ScriptArgs "--phases P,R,H,V1,V2,V3 --random 600"
python <S>\MwhRigLab\Scripts\fit_rig_model.py ; python <S>\MwhRigLab\Scripts\quant_experiments.py     # numpy; see the scripts' headers
python -I Tools\rig_data.py --model <MWH_CLOUD>\riglab\model                                                       # Content\MwhRig\Model
```

Each script resumes from what is on disk; a crash is restarted by the `run_*_until_done` watchdog; a login that expired stops the run (`STOP_LOGIN_REQUIRED`).

## 6. Content, in this order

One order, from an empty `Content` folder to a cook: the rows from top to bottom, 1 to 13 (12b to 12f too). Rows 1 to 9 and 12d are commandlets (`UnrealEditor-Cmd -nullrhi`, muted; one line of 8b is not), rows 10 to 12b and 12e run the game natively and need a GPU; all are started by a
script in `Tools`, whose header lists its modes and arguments. What a script makes again replaces what was there, so any row can be repeated; the last column says what must follow it then.
Core Data (the Creator's own content) comes with the editor: in the editor, MetaHuman Creator asks to download it on first use.

| # | Command (from `<P>`) | Makes |
|---|---|---|
| 1 | **manual**, then `Tools\run_editor_cmd.ps1 -Project <A>\<A>.uproject -Script Tools\editor\migrate_from_project.py -ScriptArgs "<P>/Content\|<report>\|<package>..."` | the skin, eye and teeth materials and the lighting level, migrated from an assembled MetaHuman project (below) |
| 2 | `Tools\bake_face.ps1`; then `Tools\run_editor_cmd.ps1 -Script Tools\editor\face_physics.py -ScriptArgs "<report json>"` | the live face mesh, its skeleton and the vertex map; the Creator's face physics asset on it (`PHYS_MwhFace`: the hair collides with it) |
| 3 | `Tools\creator_data.ps1 -Mode CopyCreator`, `SkinMaterial`, `SkinModel -Args "-Faces=<MWH_CLOUD>\face"`, `Presets`, `AnimatedMaps -Args "-Faces=<MWH_CLOUD>\face"`, `AnimatedMaterial`, `Chunks`; then `Tools\run_editor_cmd.ps1 -Script Tools\editor\s0_face_slot_materials.py -ScriptArgs "<report json>"` | the Creator's materials and textures, the skin tone model, the 29 presets, the wrinkle maps, the face chunks; step 1's face material instances re-parented to the Creator's (so the sample's 110 MB of textures stay out of the cook) |
| 4 | `Tools\creator_data.ps1 -Mode SkinSets4k -Args "-Faces=<MWH_CLOUD>\face4k -Indices=all"` | the 4k skin sets |
| 5 | `Tools\body_data.ps1 -Mode Copy`, then `-Mode Chunks`; `Tools\creator_data.ps1 -Mode Presets` again | the body, the presets' body state |
| 6 | `Tools\p6_content.ps1` | the preview clips, the lighting environments and their chunks |
| 7 | `Tools\wardrobe_data.ps1 -Mode Grooms -AllGrooms`, `GroomTextures`, `Outfits`, `Presets`; `Tools\hair_sim_data.ps1`; `Tools\secondary_data.ps1`; the underwear and the tiles (below the table); `Tools\creator_data.ps1 -Mode EyePresets`; (the containers' labels come last: 12f) | the grooms, the outfits, the hair and secondary motion data, the 2k underwear maps and the underwear styles, the tiles of the outfits without a picture, the eye presets' list (`Content\MwhUi\EyePresets\presets.json`). `secondary_data.ps1` makes the soft tissue (`FA_MwhBody`) from `Plugins\MwhSecondary\Config\MetaHumanBody.json`; after a change there `-Steps Flesh` alone |
| 8 | the legacy presets, their clothes and the fabric of all of them (the commands below the table, 8a to 8g) | the 66 legacy presets and their clothes, from your own downloads (`MWH_EXCLUDE_CHARACTERS` is a regex for characters of your own that must stay out of every list) |
| 9 | `python -I Tools\ui_assets.py` and `Tools\ui_icons.py`; `python -I Tools\webcam\stage_assets.py --engine <E> --ort <onnxruntime-web dist> --out Content\MwhWebcam --mediapipe <@mediapipe/tasks-vision package> --mp-models <folder with pose_landmarker_full.task, hand_landmarker.task>` | the Creator's picture tiles and icons (the rail's, the tools' and the Import tools', the menus'); the webcam's three face networks (from `<E>`) and onnxruntime-web; the body and hand trackers (Google's MediaPipe Tasks Vision 1.3.0 from npm, its Pose Landmarker full and Hand Landmarker models from `storage.googleapis.com/mediapipe-models`; Apache-2.0). Then the webcam's tongue: `python -I Tools\webcam\tongue_net.py install <folder with TongueNet.onnx and TongueNet.q8> Content\MwhWebcam` (38.8 MB, listed in `webcam_assets.json`, credited in `CREDITS.txt`), and last, before a cook, `python -I Tools\webcam\tongue_net.py check Content\MwhWebcam`. The two files come from `tongue_net.py export`, the network from the scripts in `Tools\webcam\tongue` (TinyCLIP ViT-39M/16, MIT licence, trained further on photos you download and label); without them the webcam shows no tongue |
| 10 | the rig packs: `python -I Tools\rig\make_pack_script.py --out cmds.txt --cloud <MWH_CLOUD>\rigs\presets --extra Walter=<Walter's face.dna>`, then `Tools\run_native.ps1 -Cmds "mwh.scriptfile cmds.txt" -TimeoutS 5400` | `Content\MwhRig\Packs\*.mwhrig` (29: the cloud gives no `face.dna` for Walter, so his comes from the Creator's export of his asset) |
| 11 | the outfit poses: `python -I Tools\garments\bake_poses.py poses.txt`, then `Tools\run_native.ps1 -Cmds "mwh.scriptfile poses.txt"` (the editor target of section 4, a GPU) | `Content\MwhRig\OutfitPoses.bin` (390 KB: the body in 27 poses of its own clips; without it a legacy top's shape is not corrected with the arms raised) |
| 12 | the face's start body: `Tools\run_native.ps1 -Cmds "mwh.hud 0,mwh.body,mwh.wait 10,mwh.facebodydump,mwh.wait 3,mwh.quit"` | `Content\MwhRig\face_default_body.bin` (what the face model reads of the default body at start) |
| 12b | the start's character: `Tools\run_native.ps1 -Cmds "mwh.preset Ada,mwh.wait 4,mwh.earlydump,mwh.wait 3,mwh.quit"`, after 3, 5 and 12 | `Content\MwhRig\early_ada.bin` (1.4 MB: her vertices as the models evaluate them, so that she stands before the models are loaded: `Web/DELIVERY.md` 5b, in `source/`). Again after any change of the preset Ada, of `SKM_MwhFace`, `SKM_MwhBody` or of the models' data; without the file, or with one made of another Ada, the page shows her only once the models are loaded |
| 12c | the export's masks: `Copy-Item <E>\Engine\Plugins\MetaHuman\MetaHumanCharacter\Content\Optional\DCC\Masks\*.tga Content\MwhRig\Dcc\Masks\` (make the folder first) | ten region masks of Epic's (0.4 MB) that the DCC export hands on; without them the export works and its message names them |
| 12d | the game's own garments (the commands below the table) | `/Game/MetaWebHuman/Wardrobe/Own`: Flared Skirt, Swing Dress, Pleated Skirt, Palazzo Trousers, Bell Blouse, 18 sizes each; the thin fabric's master `M_MwhLegacyFabricThin` beside the fabric's. After 8f, whose master they use |
| 12e | every tile that shows a garment (the commands below the table) | the pictures of the legacy garments (16), the preset outfits (60), the legacy presets' portraits (67) and our own garments. After 7, 8, 10, 11 and 12d: the game draws them; again when a garment's look or fit changes |
| 12f | the labels: `Tools\wardrobe_data.ps1 -Mode Chunks` ; `Tools\creator_data.ps1 -Mode Chunks` ; `Tools\wardrobe_data.ps1 -Mode Verify` | which container each asset travels in. Again after anything above made or replaced an asset, and always the last thing before row 13 |
| 13 | `Tools\run_editor_cmd.ps1 -Script Tools\editor\creator_textures_streamed.py`, after the last `Chunks` | eight Creator textures streamed, as in the published build (`Chunks` marks them NeverStream) |

Step 1's placeholders. `<A>` is an assembled MetaHuman project: a UE 5.9 project of your own into which you added the MetaHuman preset "Ada" from the MetaHuman content on
Fab (Cinematic quality) and let the editor assemble it, so that `/Game/MetaHumans/Ada/Face/Materials/MI_Face_Skin_Baked_LOD1` and the other assets named in `Tools\editor\face_materials.json`
exist. `<P>/Content` is where the packages land (keeping their paths), `<report>` is any path for the script's JSON report, and the `<package>` arguments are the `/Game/...` package
paths of that file's `slots` (each material instance named there, one argument each), and the lighting level `/Game/Maps/MHC_LightingPresets_nonRT/MHC_LightingPreset_Portrait`:
twelve in all (`MI_Face_Skin_Baked_LOD1`, `_LOD3`, `_LOD5to7`, `MI_EyeL_Baked`, `MI_EyeR_Baked`, `MI_Teeth_Baked`, `MI_Face_EyeShell`, `MI_Face_LacrimalFluid`, `MI_Face_Eyelashes`,
`MI_Face_EyelashesHiLODs` under `/Game/MetaHumans/Ada/Face/Materials`, `/Game/MetaHumans/Common/Materials/M_Hide`, the level). The report must list 156 packages, none missing and nothing
outside `/Game`. Only the eleven materials reach the cook (step 3's re-parenting leaves them referencing the Creator's content only); the rest stays in the editor.

Step 7's underwear and tiles (after `secondary_data.ps1`; each folder holds what the named tool made):

```powershell
Tools\run_editor_cmd.ps1 -Script Tools\editor\stale_body_underwear_n.py        # an unused copy of the body's underwear normal the published start-up container carries
Tools\run_editor_cmd.ps1 -Script Tools\editor\underwear_2k.py -ScriptArgs "<a character's 2k body textures exported from the Creator>|<report json>"
Tools\run_editor_cmd.ps1 -Script Tools\editor\underwear_styles.py -ScriptArgs "<the masks of Tools\ux\underwear_masks.py>|<report json>"
Tools\run_editor_cmd.ps1 -Script Tools\editor\wardrobe_tiles.py -ScriptArgs "<folder of tile_<item>.png: Tools\ux\outfit_tile.py>|<report json>"   # DefaultGarment, Underwear_SportsSet
```

Step 8 in full. **Manual first:** download the legacy presets and their clothes from Fab into a retrieval project of your own (a UE 5.9 project; no part of it is published), and write
`legacy_garment_catalogue.json`: `{"garments": [ {"key", "garment" (e.g. `Hoodie`), "type" (`top`, `bottom` or `shoes`), "has_mesh", "body_type", "gender", "main_mesh" (the garment's mesh
asset), "worn_by": [the presets that wear it]} ... ]}`, one entry per garment mesh of each legacy body type you downloaded. Then `legacy_garment_inspect.py` reads what the garments
are made of (`-Project <retrieval>.uproject`, `-ScriptArgs "<out garment_inspect.json>|<legacy_garment_catalogue.json>"`), and the commands below make the presets (the report of
the first one is the presets manifest) and the clothes. The flags are what we ran (several values are joined with `+`): `-OwnWeights=1` lets the tops skin with their makers' own weights where the cloth hangs away from the body, `-NoOwn=<garments>` keeps the
transferred weights alone for the tops it names (their own weights tore them), `-Clearance=0.25` keeps a garment 0.25 cm off the skin, `-Cull/-Shrink/-Margin` set the hidden-face maps that cull the skin
under a garment, `-NoCloth=<garments>` leaves the garments it names skinned, without a simulation mesh:

```powershell
# 8a  the presets, the garments' meshes and their masters
Copy-Item <retrieval>\Content\LegacyPresets\*.uasset <P>\Content\LegacyPresets\              # the 66 migrated presets (each asset is self-contained)
python -I Tools\legacy_garment_roots.py <legacy_garment_catalogue.json> <garment_inspect.json> --out roots.txt   # the garment meshes and their masters' textures
Tools\run_editor_cmd.ps1 -Project <retrieval>.uproject -Script Tools\editor\migrate_from_project.py -ScriptArgs "<P>/Content|<report json>|<the roots.txt line>"   # 558 packages under /Game/MetaHumans/Common
Tools\creator_data.ps1 -Mode Presets -Args "-Source=/Game/LegacyPresets -Report=<presets manifest.json>"   # the legacy presets (-Source: where your retrieval project's presets were migrated to)
Tools\wardrobe_data.ps1 -Mode Presets -Args "-Source=/Game/LegacyPresets"                                  # what each legacy preset wears
python -I Tools\legacy_garment_jobs.py <legacy_garment_catalogue.json> <garment_inspect.json> <presets manifest.json> <jobs.json>

# 8b  the 18 fixed bodies as files (natively, a GPU): the garments, their hidden-face maps and 12d are made against them (Saved\MwhP2\bt_<type>_{body,face}_*.bin), and the body's skin weights,
#     without which 8d leaves out its underarm rule and says nothing
$types = foreach ($sex in 'f', 'm') { foreach ($tall in 'srt', 'med', 'tal') { foreach ($wide in 'unw', 'nrw', 'ovw') { "${sex}_${tall}_$wide" } } }
Tools\run_native.ps1 -Cmds ("mwh.body,mwh.wait 8," + (($types | ForEach-Object { "mwh.bodytype $_,mwh.wait 4,mwh.meshdump bt_$_" }) -join ',') + ",mwh.bodytype f_med_nrw,mwh.wait 4,mwh.outfit DefaultGarment,mwh.wait 4,mwh.outfitdump body,mwh.quit")
Copy-Item Saved\MwhDumps\body_bodyweights.bin Saved\MwhP2\body_weights.bin ; Copy-Item Saved\MwhDumps\body_bodybones.txt Saved\MwhP2\body_bones.txt      # and 12d's --weights: Saved\MwhDumps\body

#     the garments, every triangle of them (ends with exit 1: 229 "no vertex can hold 12 influences" and 17 "no material data" notes are expected)
Tools\wardrobe_data.ps1 -Mode LegacyGarments -Args "-Jobs=<jobs.json> -OwnWeights=1 -NoOwn=Shirt -Clearance=0.25 -Report=<json>"

# 8c  their cloth: all of them, then the garments with numbers of their own
Tools\wardrobe_data.ps1 -Mode LegacyCloth -Args "-NoCloth=Hoodie"
Tools\wardrobe_data.ps1 -Mode LegacyCloth -Args "-Only=Shirt,Cargopants,Slacks,Yogapants -Kind=garments -TightGap=0.8 -Gain=1.5 -Most=3"                       # soft cloth for the closely fitted ones
Tools\wardrobe_data.ps1 -Mode LegacyCloth -Args "-Only=Crewneckt -Kind=garments -TightGap=0.8 -Gain=1.5 -Most=3 -MinFree=0.005 -LayerFreeBelow=0.3"            # its two heavy sizes too, its hem band free
Tools\wardrobe_data.ps1 -Mode LegacyCloth -Args "-Only=Hoodie -Kind=garments -TightGap=0.8 -Gain=1.5 -Most=3 -LayerHoldArmShare=0.3"                            # the layered hold on its sleeves only

# 8d  the hidden-face maps, after the cloth: the skin under a garment is not drawn; what stays under the arm is drawn in (-KeptValue), 8 mm (-Shrink)
Tools\wardrobe_data.ps1 -Mode LegacyHidden -Args "-Cull=1 -Shrink=0.8 -Margin=0 -NoOwn=Hoodie+Shirt -KeptValue=0.25"
Tools\wardrobe_data.ps1 -Mode LegacyHidden -Args "-Cull=1 -Shrink=0.8 -Margin=0 -NoOwn=Hoodie+Shirt -KeptValue=0.25 -Only=Flipflops,m_med_nrw_Crewneckt_Shorts_Flipflops -FootFill=12"   # the Flip-Flops' two maps keep the foot between the straps, and the toes whole (add -BodyDumps=<folder with body_weights.bin and body_bones.txt> where Saved\MwhP2 has none)

# 8e  the legacy presets' outfits as Wardrobe items (60); their tiles: 12e. The second line makes a character file (.mwh) one more legacy preset, as the published build has one ("Vivian (blue hair)"); leave it out without one
Tools\wardrobe_data.ps1 -Mode PresetOutfits -Args "-Jobs=<jobs.json>"
Tools\creator_data.ps1 -Mode MwhPresets -Args "-Source=<folder of .mwh> -Display=<file name>=<label, ~ for a space>"

# 8f  Epic's fabric on every legacy garment (-Mode LegacyLook inside), always after 8b: a garment baked again loses its fabric and the names of the shared textures the browser fetches with it
Tools\garments\fabric_assets.ps1 -Textures <own>\tex -Jobs <jobs.json> -Python <python> -SkipOwn

# 8g  the women's Shirt without the crease that Epic's normal map and occlusion map have right across it: out into a folder, drawn anew into another one (both exist), back into the same assets
$s = '/Game/MetaWebHuman/Wardrobe/Legacy/Shirt/Materials/T_f_top_shirt'
Tools\run_editor_cmd.ps1 -Project <uproject> -Script Tools\editor\export_textures.py -ScriptArgs "<out>|${s}_N|${s}_AO"
python -I Tools\garments\shirt_fold.py <out> <new>
Tools\run_editor_cmd.ps1 -Project <uproject> -Script Tools\editor\import_textures.py -ScriptArgs "<new>\T_f_top_shirt_N.png=${s}_N|<new>\T_f_top_shirt_AO.png=${s}_AO"
```

8f makes the masters `M_MwhLegacyFabric` and `M_MwhLegacyJeans` from `Source/MwhEditor/Materials/*.hlsl`; each garment's numbers, switches and textures are read from Epic's own instance, the tiled textures go to `Legacy/Shared`.

**Not run in one go.** Every line of 8a and 8c to 8f was run as it stands or as part of a longer list, but the list as a whole was not run from an empty folder. The dump of 8b is put together from two commands; the
published build used an older `body_weights.bin`, and a dump of another body gives other weights at a fifth of the vertices.

**12d. The game's own garments.** They need nothing from anybody else: a Python with numpy, scipy, pillow and numba, the 18 fixed bodies' dumps of 8b (`Saved/MwhP2/bt_<type>_{body,face}_*.bin`) and the body's skin weights from any
`mwh.outfitdump <name>` (its `_bodyweights.bin` and `_bodybones.txt`; 8b makes one). Every script writes into the same folder `<own>`; one design file (`own_garments.json`: slots, materials, colours, each garment's cloth settings) and one run of the commandlet serve them all.

```powershell
$w = 'Saved\MwhDumps\<name>'
python Tools\garments\own_garments.py --weights $w --out <own> --npz --jobs 8                                          # the Flared Skirt and the Swing Dress (36 meshes); its cuts: Tools\garments\patterns\refine.py
python Tools\garments\own_garments_textures.py <own> <own>\tex                                                         # their textures and the weave all own garments share (--weave <own>\tex: the weave alone)
python Tools\garments\patterns\pleats.py --weights $w --saved Saved --out <own> --npz --jobs 8 --textures <own>\tex    # the Pleated Skirt (about 2 min)
python Tools\garments\patterns\palazzo.py --weights $w --out <own> --npz --jobs 8                                      # the Palazzo Trousers
python Tools\garments\patterns\palazzo_textures.py <own> <own>\tex
python Tools\garments\patterns\blouse.py --weights $w --bodies Saved --out <own> --npz --jobs 3                        # the Bell Blouse (about 14 min)
python Tools\garments\patterns\blouse_textures.py <own> <own>\tex
Tools\wardrobe_data.ps1 -Mode OwnGarments -Args "-Garments=<P>/Tools/garments/own_garments.json -Files=<own> -Textures=<own>/tex"   # the assets; -Only=BellBlouse for some, -Types=f_med_nrw for some sizes, -LookOnly=1 for materials, colours and tiles alone
```

`coat.py` with `coat_textures.py` and `cape.py` with `cape_textures.py` (`--weights $w --out <own> --npz --jobs 3`) make two more garments the same way; `"left_out": true` in the design file keeps them out of the library.
The cook takes the folder `Wardrobe/Own` whole: move away what an earlier bake left there. Without the engine, `patterns\refine_view.py`, `pleats_view.py` and `palazzo_view.py` draw pictures; `patterns\refine_check.py` and
`palazzo_check.py` count turned triangles and skin through the cloth.

**12e. The tiles.** `fabric_tiles.ps1` draws each step's pictures in the game, cuts them and imports them; our own garments' pictures are drawn first, by the two lines before it. Look at the pictures before the cook.

```powershell
$g = 'FlaredSkirt', 'SwingDress', 'PleatedSkirt', 'PalazzoTrousers', 'BellBlouse'
Tools\run_native.ps1 -Cmds (python -I Tools\legacy_garment_sheets.py tiles $g)
python -I Tools\legacy_garment_sheets.py croptiles Saved\MwhP2\shots <tiles>\own $g
Tools\garments\fabric_tiles.ps1 -Jobs <jobs.json> -Out <tiles> -Python <python> -Textures <own>\tex -Steps 'garments,outfits,portraits,own'      # 7 and 18 minutes for the first two; -ImportOnly takes pictures that are there
```

**Keep your own characters out.** A retrieval project often holds characters of your own next to the legacy presets, and the catalogue lists the garments they
wear. `legacy_garment_jobs.py` leaves out a character whose catalogue entry is marked `(owner` or `(project`, and every name `MWH_EXCLUDE_CHARACTERS` matches
(a regex: an environment variable, or a key of `Tools\local_paths.json`). Set it to name each of your own characters before the jobs are made: without it their
garment colours become looks of the legacy garments in the build. The check: the jobs file names none of them.

**Takes from your install** (the scripts read them, nothing is copied into this repository): the Creator's plugin content under
`<E>\Engine\Plugins\MetaHuman\MetaHumanCharacter\Content` (`UI`, `Optional\Presets`, `Optional\TextureSynthesis`, the body and the outfits),
the three face networks under the MetaHuman core-tech content, and the engine's web harness (`Engine\Platforms\Wasm\Build\Tools\web`:
`run_page.py`, `update_stage_binaries.py`).

**Check each step.** The scripts print the commandlet's lines but their own exit code is not reliable: read each report's `exit` (0; `LegacyGarments` 1, as above)
and look for `LogSavePackage: Error` in the step's log (`Saved\Logs\*.stdout.txt`). A package the editor could not write ("Could not open for writing file
Saved\<name>.tmp", the file held for a moment by another process such as a virus scanner) is missing or stale afterwards: run that step again. `MwhEditor`'s
commandlets try such a save again by themselves (`MWH save retry ok <package>` in the log); the editor Python scripts do not.
The engine's `AndroidFileServer` plugin is switched off in the `.uproject`: at every start of the editor it writes a section with a token into `Config\DefaultEngine.ini`, which the stage would carry.

**The clothes after a rebuild:** no patch of skin through a garment, counted by the game itself, no picture written. One plan a body, 6 to 20 minutes each; every line of the
result must say 0 patches (slivers are slits no wider than two pixels, told apart):

```powershell
python -I Tools\garments\mk_patch_gate.py gl <plans> --count --bodies ada,heavy,big --sets "Crewneckt;Shirt;Hoodie;Sweater;Cargopants;Jeans;Slacks;Shorts;Yogapants"      # the legacy garments alone (720 frames a body); its header lists the other sets
Tools\run_native.ps1 -Cmds "mwh.scriptfile <plans>\gl_heavy.txt" -ResX 2560 -ResY 1440 -TimeoutS 5400 -ExtraArgs "-UseFixedTimeStep -FPS=60"
python -I Tools\garments\patch_lines.py <game log> --frames 720
```

**Loose files on a stage that exists.** The files under `Content\MwhRig` and `Content\MwhWebcam` (rows 9 to 12c) are not cooked: `python -I Tools\stage_add_files.py --project <P>\MetaWebHuman.uproject --stage <staged Wasm folder> <file> ...` puts a new one into a finished stage and its lists.

**Cook to a stage of its own** (`Tools\build_web.ps1 -Out <another folder>`), so an earlier stage stays for a comparison and for code-only builds.
`Content` is not in git: copy it to another drive after a rebuild. `python -I Tools\content_manifest.py <copy>` writes the path, size and SHA-256 of every file into the copy, and `--check` compares a copy with that list.

## 7. Cook, stage, publish

```powershell
Tools\build_web.ps1 -Config Shipping -Out Saved\OutShipping -PackageOptions "-WasmNoBrotli"     # build, cook, stage (the long step)
Tools\publish_web.ps1 -Out <pub> -Stage Saved\OutShipping\Wasm -Containers '^pakchunk(3|1[0-7]|2\d|4[0-3]|5[01])(optional)?-' -RecordStartup
```

`publish_web.ps1` lists the containers, writes the on-demand layout (zstd blocks, `ondemand.json`, the worker as `sw.js`) and records the start-up
set from a cold visit of the result. `-RecordStartup` (`Tools\record_startup.ps1`) then makes the **start packs** from that record (`Tools\start_pack.py`: what a start reads, one after another in files of its own; `-NoPacks`: not) and writes the shader archives again with the start's shaders in
front (`Tools\shader_archive.py`); for that it builds a small DLL round the engine's Oodle library with your Visual Studio (`Tools\oodle_shim\build.ps1`, into `Saved\oodle_shim`; it is Epic's code: never publish it). A second visit checks the record. The worker's own zstd decoder lies in
`Web/sw_ondemand.js` already; `Tools\zstd_wasm\build.ps1 -Zstd <zstd-1.5.7> -Llvm <emsdk>\upstream\bin -Check` says whether it is the one this source makes. Publish a Shipping build only: a Development stage carries source paths. Details: `source/Web/DELIVERY.md`.

**Hosting on GitHub** (a page host that cannot send COOP/COEP, data on a branch of the same repository):

1. `python -I Tools\web_publish.py split --from <pub> --page <page> --data <data>`: the page (about 20 files, under 2 MB) and the data files (each under 95 MiB, GitHub's limit is 100 MiB).
2. Commit `<data>` as `data-1/` on the data branch. Keep each push under about 2 GB: commit in several steps and push them in order. Note the final commit's sha.
3. `python -I Tools\web_publish.py pin --page <page> --data-base-url https://raw.githubusercontent.com/<user>/<repo>/<sha>/data-1/ --inject-isolation`
4. Commit `<page>` on the site's branch. The page reloads once under its worker (which adds COOP/COEP), then streams only what it needs.
5. Rehearse before the push, with two local origins that behave like the two hosts: `Tools\release_publish.ps1 -FromBuild <pub> -Out <folder> -Rehearse` (uses `Tools\host_sim.mjs`).

**What the page keeps on a visitor's browser.** Nothing by default: the worker (`sw.js`, the same file as `Web/sw_ondemand.js`) holds the blocks it fetched in its own memory (512 MiB at most), the engine's Saved folder and the
template's `ue.*` keys stay in memory too (`?saved=memory`), requests are `no-store`, and the worker's registration is removed when the page is left (on a host that cannot send COOP/COEP it stays: it is the isolation worker). The cover's tick box
("Keep downloaded data on this browser", unticked) turns on the data cache (Cache Storage, the engine's Saved folder on OPFS); a later visit then reads from it, and the cover offers "Delete downloaded data". `?keep=1` and `?keep=0` answer the question
for a test run (`Tools\size_cold.ps1 -KeepData`), `?harness=1` skips it. A test that records frames needs `?keep=0&saved=opfs`.

Set `.gitattributes` to `* -text` on the data branch and `core.autocrlf=false` in the clone: the worker checks every block's CRC, so a changed line ending is a failed read.

## 8. Known pitfalls

- **One engine build.** Preview 2 only. When 5.9 ships the Launcher stops offering Preview 2; keep your install. The desktop tier is experimental in this preview; the page offers it only on an adapter with `float32-blendable`.
- **Exceptions.** A build without `EMCC_CFLAGS` fails in `MetaWebHuman.Target.cs`; one with `ExtraCompileArgs` makes UBT demand a unique build environment. Use the variable.
- **Range reads.** The engine gives a range read 20 s; after one miss it switches to a slow reader for the whole visit. Keep containers raw (Oodle-compressed already) and let the worker serve ranges; never serve whole files from a slow host.
- **GitHub raw.** Answers ranges with CORS and no preflight, as `text/plain` with `nosniff`. The worker labels its own answers, so this works, but a page that loads those files directly would fail on the type.
- **Cache names.** `UE-LocalDataCachePath` and `UE-ZenDataPath` must be set in the build's process (the scripts do). Keep one Zen server; never kill it during a cook.
- **Memory.** The browser heap is 4 GB. The body fit peaked at 3.2 GB before the lower-memory patches; do not remove them.
- **Floats.** `FPSemantics = Precise` and `MwhDetMath.h` keep the face and body evaluation bit-identical natively and in the browser. A faster math mode breaks the native-versus-web comparison.
- **Line endings** of the data branch (above), and the 100 MiB file limit.
- **Licences.** Most of the data is cooked from Epic's MetaHuman content and Unreal Engine; most of the rest is Epic's MetaHuman core-technology data files (the identity templates, rig calibration
  and skin models, the fixed bodies' and the archetype's DNA files), copied as Epic ships them and only compressed into the page's blocks. What is Epic's stays under Epic's terms; nothing here grants
  more. The webcam's body and hand trackers are third-party files of another kind: Google's MediaPipe Tasks Vision library and its Pose Landmarker (full) and
  Hand Landmarker models, Apache-2.0, copied as Google ships them with their `LICENSE` and `NOTICE` beside them (step 9 of section 6); the library would report figures on its own use to Google while it runs, but `Web/mwh-webcam.mjs` gives its worker no network (`noNetwork`). Take that away and telling your visitors is your task, says its notice. All credits: `THIRD_PARTY_NOTICES.md`.

## 9. What was checked

**Sections 1 to 4** were followed literally on a clean folder that held only the files of `source/` as they are here: `make_mwhcore.py` made `Plugins\MwhCore` (497 files, byte for byte the project's own), and the Wasm Shipping module built without errors.
**Section 10** was done with that module: it took the place of the published one, and the page ran with the assets that were online.

**Section 6 from an empty `Content`** was followed once, with an earlier and longer list and the cloud bakes that were there: about 2 h of commandlet and native time, then a full cook (5,504 packages, 18 min) and its publish (13 min).
All 4,958 `/Game` packages of the cook before it were there again, and 418 of its 531 published files were byte for byte the same. The others differ in the GUIDs the editor makes at each save, in uninitialised memory that the engine
writes into the lighting levels, in the order of the groom library's parameter tables, and in 28 materials that had still referenced the MetaHuman plugin's own copies. `OutfitPoses.bin` differs from one bake to the next.
Rows 12b to 12f and the shorter row 8 are younger: they were run on content that was there.

**Section 7:** its layout was loaded in Chrome from two local servers that behave like the two hosts (`Tools\staged_cold.ps1`).

## 10. A small fix: only the program, none of the assets

The whole program (the interface, the tools, the solvers, everything in C++) is one file, `MetaWebHuman-Wasm-Shipping.wasm` (155 MB, 33 MB as stored), with a small `.js` beside it. The assets are the other 8.4 GB, in files of their own.
So a change of the code needs neither the assets nor a cook: build the module, put its two files in the place of the old ones, and push about 34 MB. What it takes: this engine build and emscripten (section 1), sections 2 to 4, node.

```powershell
$repo = 'https://github.com/<user>/<repo>.git'
# the branch without the 8.4 GB (git fetches a file only when it is asked for), and the page
git clone --depth 1 --filter=blob:none --no-checkout -b <data branch> $repo data
git -C data config core.autocrlf false ; git -C data sparse-checkout set source ; git -C data checkout
git clone --depth 1 --filter=blob:none --no-checkout $repo site
git -C site config core.autocrlf false ; git -C site sparse-checkout set --skip-checks 'demos/[SHOW]-metahuman' ; git -C site checkout

# copy data\source to <P>, write Tools\local_paths.json (section 2), make MwhCore (section 3), change what you want, then
Tools\build_web_module.ps1 -Config Shipping
python -I Tools\web_publish.py swap-code --page 'site\demos\[SHOW]-metahuman' --binaries Binaries\Wasm --web Web --out-page new\page --out-data new\data

# look at it before the push: the new program from this machine, every asset from the published commit
node Tools\swap_view.mjs --page new\page --data new\data --port 8080          # then open http://localhost:8080/ in Chrome
```

Then push it, the data first, because the page names the data's commit:

```powershell
Copy-Item new\data\* data\data-1\ -Recurse -Force
git -C data add --sparse data-1 source ; git -C data commit -m 'update' ; git -C data push
$sha = git -C data rev-parse HEAD
python -I Tools\web_publish.py pin --page new\page --data-base-url "https://raw.githubusercontent.com/<user>/<repo>/$sha/data-1/"
robocopy new\page 'site\demos\[SHOW]-metahuman' /E          # (its exit code 1 means: files copied)
git -C site add demos ; git -C site commit -m 'update' ; git -C site push
```

Push on top of the branch, never a new history: what is online already is then not sent again (one push of everything is over GitHub's limit).

- **The page's own scripts** (`Web/mwh-*.js`, the worker) need no build at all: `swap-code --web Web` without `--binaries` puts them in place.
- **This works for** the interface, the tools, the webcam, the hair, cloth and tissue solvers, the export, console switches: anything that is code.
- **It does not work for** an asset, a material or a shader, and not for a change of the saved properties (`UPROPERTY`) of a class an asset is made of, or of such a class' name: the published assets are cooked for the classes as they are. Those need section 6 for that asset, and a cook.
- **The engine must be the same build.** Another one cannot read these assets.
