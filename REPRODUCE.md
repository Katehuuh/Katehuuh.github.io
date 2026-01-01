# Rebuilding MetaWebHuman from a fresh UE 5.9 install

MetaWebHuman is the MetaHuman Creator running locally in the browser (UE 5.9 Preview 2, Wasm + WebGPU, desktop tier). This guide
rebuilds it. It contains no engine source: every engine file is named as "take `<path>` from your install", and the two steps that
copy engine code (`MwhCore`, and one hair shader) are scripts that run on your machine and whose output you never publish.

Everything we wrote is in `source/` of this branch, except six files that follow engine-internal code step by step (the hair solver, its asset builder and
the hair voxel passes): those are in the published build only, and `source/` holds small stand-ins that build and do nothing (section 3). Copy its contents into
an empty folder (the project folder, `<P>` below). The code in `source/` is under the MIT licence (`LICENSE`); that grant does not cover Epic's content, data or marks.

**What is tested and what is a record.** Sections 1 to 4 were followed literally on a clean folder (section 9). Sections 5 to 7 are the commands in the order we ran them,
with what each needs spelled out, but they were not rerun from scratch: they need your Epic login, many hours, and in places a manual step (marked **manual**).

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
6. **Room.** About 60 GB for the project (30 GB of content, 9 GB cooked, 7 GB of build files) plus the caches; the publish is 8 GB.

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

**The six files that are not here.** Two plugins, `MwhHairSim` (a CPU stand-in for the engine's groom solver) and `MwhHairVoxels` (the hair shadow's voxel passes), contain six files that follow
engine-internal code step by step: `MwhHairGroupSim.cpp/.h`, `MwhHairWide.h`, `MwhHairSimAssetBuilder.cpp`, `MwhHairVoxelsPasses.cpp` and `HairVoxelResolve.usf`. They are in the published
build (compiled), not in `source/`. In their place `source/` has `MwhHairGroupSim.h/.cpp`, `MwhHairSimAssetBuilder.cpp` and `MwhHairVoxelsPasses.cpp` as stubs with the same interface: the project
builds, no hair group is simulated (the grooms are drawn in the animated pose) and the plugin fills no hair voxels (the engine's own hair shadow is used). A reader who wants the
published behaviour writes those parts against the engine's own groom solver and voxel code, or does without.

The hair voxel plugin does the same with one engine shader: its pre-build step runs `Plugins\MwhHairVoxels\Tools\generate_shaders.py`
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

Every step is a commandlet (`UnrealEditor-Cmd -nullrhi`, muted) started by a script in `Tools`; the header of each script lists its modes and arguments.
Core Data (the Creator's own content) comes with the editor: in the editor, MetaHuman Creator asks to download it on first use.

| # | Command (from `<P>`) | Makes |
|---|---|---|
| 1 | **manual**, then `Tools\run_editor_cmd.ps1 -Project <A>\<A>.uproject -Script Tools\editor\migrate_from_project.py -ScriptArgs "<P>/Content\|<report>\|<package>..."` | the skin, eye and teeth materials and the lighting level, migrated from an assembled MetaHuman project (below) |
| 2 | `Tools\bake_face.ps1`; then `Tools\run_editor_cmd.ps1 -Script Tools\editor\face_physics.py -ScriptArgs "<report json>"` | the live face mesh, its skeleton and the vertex map; the Creator's face physics asset on it (`PHYS_MwhFace`: the hair collides with it) |
| 3 | `Tools\creator_data.ps1 -Mode CopyCreator`, `SkinMaterial`, `SkinModel -Args "-Faces=<MWH_CLOUD>\face"`, `Presets`, `AnimatedMaps -Args "-Faces=<MWH_CLOUD>\face"`, `AnimatedMaterial`, `Chunks`; then `Tools\run_editor_cmd.ps1 -Script Tools\editor\s0_face_slot_materials.py -ScriptArgs "<report json>"` | the Creator's materials and textures, the skin tone model, the 29 presets, the wrinkle maps, the face chunks; step 1's face material instances re-parented to the Creator's (so the sample's 110 MB of textures stay out of the cook: `Docs/S0_RELEASE.md`) |
| 4 | `Tools\creator_data.ps1 -Mode SkinSets4k -Args "-Faces=<MWH_CLOUD>\face4k -Indices=all"` | the 4k skin sets |
| 5 | `Tools\body_data.ps1 -Mode Copy`, then `-Mode Chunks`; `Tools\creator_data.ps1 -Mode Presets` again | the body, the presets' body state |
| 6 | `Tools\p6_content.ps1` | the preview clips, the lighting environments and their chunks |
| 7 | `Tools\wardrobe_data.ps1 -Mode Grooms -AllGrooms`, `GroomTextures`, `Outfits`, `Presets`; `Tools\hair_sim_data.ps1`; `Tools\secondary_data.ps1`; the underwear and the tiles (below the table); `Tools\creator_data.ps1 -Mode EyePresets`; then `Tools\creator_data.ps1 -Mode Chunks` and `Tools\wardrobe_data.ps1 -Mode Chunks`, `Verify` | the grooms, the outfits, the hair and secondary motion data, the 2k underwear maps and the underwear styles, the tiles of the outfits without a picture, the eye presets' list (`Content\MwhUi\EyePresets\presets.json`), the on-demand containers |
| 8 | the legacy presets and their clothes (the commands below the table) | the 66 legacy presets and their clothes, from your own Bridge downloads (`MWH_EXCLUDE_CHARACTERS` is a regex for characters of your own that must stay out of every list) |
| 9 | `python -I Tools\ui_assets.py` and `Tools\ui_icons.py`; `python -I Tools\webcam\stage_assets.py --engine <E> --ort <onnxruntime-web dist> --out Content\MwhWebcam --mediapipe <@mediapipe/tasks-vision package> --mp-models <folder with pose_landmarker_full.task, hand_landmarker.task>` | the Creator's picture tiles and icons (the rail's, the tools' and the Import tools', the menus'); the webcam's three face networks (from `<E>`) and onnxruntime-web; Full body's trackers (Google's MediaPipe Tasks Vision 1.3.0 from npm, its Pose Landmarker full and Hand Landmarker models from `storage.googleapis.com/mediapipe-models`; Apache-2.0, Docs/MOCAP_ROUND.md) |
| 10 | the rig packs: `python -I Tools\rig\make_pack_script.py --out cmds.txt --cloud <MWH_CLOUD>\rigs\presets --extra Walter=<Walter's face.dna>`, then `Tools\run_native.ps1 -Cmds "mwh.scriptfile cmds.txt" -TimeoutS 5400` | `Content\MwhRig\Packs\*.mwhrig` (29: the cloud gives no `face.dna` for Walter, so his comes from the Creator's export of his asset: `Docs/RIG_ROUND.md` section 10) |
| 11 | the outfit poses: `python -I Tools\garments\bake_poses.py poses.txt`, then `Tools\run_native.ps1 -Cmds "mwh.scriptfile poses.txt"` (the editor target of section 4, a GPU) | `Content\MwhRig\OutfitPoses.bin` (390 KB: the body in 27 poses of its own clips; without it a legacy top's shape is not corrected with the arms raised: `Docs/CYCLE1.md`, "Armholes and gates") |
| 12 | the face's start body: `Tools\run_native.ps1 -Cmds "mwh.hud 0,mwh.body,mwh.wait 10,mwh.facebodydump,mwh.wait 3,mwh.quit"` | `Content\MwhRig\face_default_body.bin` (what the face model reads of the default body at start: `Docs/UX_ROUND.md`, "Making the round's generated files again") |
| 13 | `Tools\run_editor_cmd.ps1 -Script Tools\editor\creator_textures_streamed.py`, after the last `Chunks` | eight Creator textures streamed, as the published cook had them (`Chunks` marks them NeverStream; which is meant is open: `Docs/CYCLE5.md`, open item 8) |

Step 1's placeholders. `<A>` is an assembled MetaHuman project: a UE 5.9 project of your own into which you added the MetaHuman preset "Ada" from the MetaHuman content on
Fab (Cinematic quality) and let the editor assemble it, so that `/Game/MetaHumans/Ada/Face/Materials/MI_Face_Skin_Baked_LOD1` and the other assets named in `Tools\editor\face_materials.json`
exist. `<P>/Content` is where the packages land (keeping their paths), `<report>` is any path for the script's JSON report, and the `<package>` arguments are the `/Game/...` package
paths of that file's `slots` (each material instance named there, one argument each), and the lighting level `/Game/Maps/MHC_LightingPresets_nonRT/MHC_LightingPreset_Portrait`:
twelve in all (`MI_Face_Skin_Baked_LOD1`, `_LOD3`, `_LOD5to7`, `MI_EyeL_Baked`, `MI_EyeR_Baked`, `MI_Teeth_Baked`, `MI_Face_EyeShell`, `MI_Face_LacrimalFluid`, `MI_Face_Eyelashes`,
`MI_Face_EyelashesHiLODs` under `/Game/MetaHumans/Ada/Face/Materials`, `/Game/MetaHumans/Common/Materials/M_Hide`, the level). The report must list 156 packages, none missing and nothing
outside `/Game`. Only the eleven materials reach the cook (step 3's re-parenting leaves them referencing the Creator's content only); the rest stays in the editor.

Step 7's underwear and tiles (after `secondary_data.ps1`; each folder holds what the named tool made, `Docs/UX_ROUND.md`, "Making the round's generated files again"):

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
Copy-Item <retrieval>\Content\LegacyPresets\*.uasset <P>\Content\LegacyPresets\              # the 66 migrated presets (each asset is self-contained)
python -I Tools\legacy_garment_roots.py <legacy_garment_catalogue.json> <garment_inspect.json> --out roots.txt   # the garment meshes and their masters' textures
Tools\run_editor_cmd.ps1 -Project <retrieval>.uproject -Script Tools\editor\migrate_from_project.py -ScriptArgs "<P>/Content|<report json>|<the roots.txt line>"   # 558 packages under /Game/MetaHumans/Common
Tools\creator_data.ps1 -Mode Presets -Args "-Source=/Game/LegacyPresets -Report=<presets manifest.json>"   # the legacy presets (-Source: where your retrieval project's presets were migrated to)
Tools\wardrobe_data.ps1 -Mode Presets -Args "-Source=/Game/LegacyPresets"                                  # what each legacy preset wears
python -I Tools\legacy_garment_jobs.py <legacy_garment_catalogue.json> <garment_inspect.json> <presets manifest.json> <jobs.json>
Tools\wardrobe_data.ps1 -Mode LegacyGarments -Args "-Jobs=<jobs.json> -OwnWeights=1 -NoOwn=Shirt -Clearance=0.25 -Report=<json>"   # ends with exit 1: 229 "no vertex can hold 12 influences" and 17 "no material data" notes are expected
Tools\wardrobe_data.ps1 -Mode LegacyGarmentTiles -Args "-Tiles=<folder of tile_<Garment>.png>"
Tools\wardrobe_data.ps1 -Mode LegacyCloth -Args "-NoCloth=Hoodie"
Tools\wardrobe_data.ps1 -Mode LegacyHidden -Args "-Cull=1 -Shrink=0.3 -Margin=0 -NoOwn=Hoodie+Shirt"
Tools\wardrobe_data.ps1 -Mode LegacyCloth -Args "-Only=Sweater -Kind=garments"                            # the Sweater's cloth again, after the hidden-face maps (the published content's order)
Tools\creator_data.ps1 -Mode LegacyTiles -Args "-Tiles=<folder of <Preset name>.png>"                     # the 66 tiles (Tools\legacy_tiles.py commands|crop)
Tools\creator_data.ps1 -Mode MwhPresets -Args "-Source=<folder of .mwh> -Display=Vivian_BlueHair=Vivian~(blue~hair)"   # the extra legacy preset (Docs/CYCLE2.md)
Tools\creator_data.ps1 -Mode LegacyTiles -Args "-Tiles=<its tile's folder> -Only=Vivian~(blue~hair)"
Tools\wardrobe_data.ps1 -Mode Chunks ; Tools\creator_data.ps1 -Mode Chunks                                # the containers (chunks 25, 40-43, 50, 51)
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
commandlets now try such a save again by themselves (`MWH save retry ok <package>` in the log); the editor Python scripts do not.
The editor adds an `AndroidFileServer` section to `Config\DefaultEngine.ini` when it starts: take it out again (`git checkout Config/DefaultEngine.ini`) before the cook, or the stage carries it.
**The proof of a rebuild** is its cook: every `/Game` package of the published containers exists again in `Content` (the cook's
`Metadata\ChunkManifest\pakchunk*.txt` list them), and a publish of it equals the earlier one's data files byte for byte except where section 9 says why not.
Cook to a stage of its own (`Tools\build_web.ps1 -Out <another folder>`), so the earlier stage stays for the comparison and for code-only builds.

**Backup.** `Content` is not in git. After a rebuild (and after any content round) mirror it to another drive and write a manifest beside it:
`robocopy <P>\Content <backup> /MIR /XJ /XF MANIFEST.sha256.tsv` (`/XJ`: never follow a junction; `/XF`: keep the manifest), then
`python -I Tools\content_manifest.py <backup>` (path, size and SHA-256 of every file, in `<backup>\MANIFEST.sha256.tsv`; `--check` compares a backup with
its manifest).

## 7. Cook, stage, publish

```powershell
Tools\build_web.ps1 -Config Shipping -Out Saved\OutShipping -PackageOptions "-WasmNoBrotli"     # build, cook, stage (the long step)
Tools\publish_web.ps1 -Out <pub> -Stage Saved\OutShipping\Wasm -Containers '^pakchunk(3|2\d|4[0-3]|5[01])(optional)?-' -RecordStartup
```

`publish_web.ps1` lists the containers, writes the on-demand layout (zstd blocks, `ondemand.json`, the worker as `sw.js`) and records the start-up
set from a cold visit of the result. Publish a Shipping build only: a Development stage carries source paths. Details: `source/Web/DELIVERY.md`.

**Hosting on GitHub** (a page host that cannot send COOP/COEP, data on a branch of the same repository):

1. `python -I Tools\web_publish.py split --from <pub> --page <page> --data <data>`: the page (about 20 files, 1 MB) and the data files (each under 95 MiB, GitHub's limit is 100 MiB).
2. Commit `<data>` as `data-1/` on the data branch. Keep each push under about 2 GB: commit in several steps and push them in order. Note the final commit's sha.
3. `python -I Tools\web_publish.py pin --page <page> --data-base-url https://raw.githubusercontent.com/<user>/<repo>/<sha>/data-1/ --inject-isolation`
4. Commit `<page>` on the site's branch. The page reloads once under its worker (which adds COOP/COEP), then streams only what it needs.
5. Rehearse first, with two local origins that behave like the two hosts: `Tools\release_publish.ps1 -FromBuild <pub> -Out <folder> -Rehearse` (uses `Tools\host_sim.mjs`).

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
- **Licences.** Most of the data is cooked from Epic's MetaHuman content and Unreal Engine; the rest is Epic's MetaHuman core-technology data files (the identity templates, rig calibration
  and skin models, the fixed bodies' and the archetype's DNA files), copied as Epic ships them and only compressed into the page's blocks. All of it stays under Epic's terms; nothing here grants
  more. The webcam's body and hand trackers are third-party files of another kind: Google's MediaPipe Tasks Vision library and its Pose Landmarker (full) and
  Hand Landmarker models, Apache-2.0, copied as Google ships them with their `LICENSE` and `NOTICE` beside them (step 9 of section 6). Credits shown by the page: see `THIRD_PARTY_NOTICES.md`.

## 9. What was checked

On a clean folder holding only the files of `source/`, following sections 1 to 4 literally: `make_mwhcore.py` regenerated `Plugins\MwhCore`, and all 497 of its files
match the copy the project was developed with, byte for byte; the Win64 editor target and the Wasm Shipping module (a 144 MB `.wasm`) built without errors.
The same was repeated for the final source set, with the stand-ins for the six engine-derived files (section 3): `make_mwhcore.py` again gave 497 identical files, and the Win64 editor target built without errors; the Wasm module was not built again from that set (the published one was built from the project's own files, which have the real hair solver and voxel passes). Sections 5 to 7 are the order we ran them in; they were not rerun from scratch for this guide (they need an Epic login and many hours). The staged
layout of section 7 was loaded in Chrome from two local servers that behave like the two hosts (`Tools\staged_cold.ps1`).
**Section 6 followed on an empty `Content`.** The project's `Content` was lost, and it was made again with section 6 from the inputs of the first
time (the cloud bakes of section 5 were not run again). Steps 1 to 13 took about 2 h of commandlet and native time (step 1 one minute, the 4k sets ten, the
grooms ten, the legacy garments twelve); the Shipping cook of the result (5,504 packages, a full cook) 18 min and its publish 13 min. What it found and what the
guide says now: step 1's twelve packages and their 156; `-Faces` for `AnimatedMaps` too; the face physics asset, the slot re-parenting, the underwear, tiles
and eye presets, the start body file and the eight textures' streaming (steps 2, 3, 7, 12, 13); the legacy garments' migration roots and the legacy presets'
copy, `wardrobe_data.ps1 -Mode Presets -Source`, the tiles and the extra preset, and the order Cloth, Hidden, the Sweater's cloth (step 8); Walter's rig pack
(step 10); the commandlets' save errors and exit codes ("Check each step").
- **Every package is back.** All 4,958 `/Game` packages of the earlier cook exist in `Content` again, and the new cook has no package the earlier one lacked.
  The loose files (`MwhRig`, `MwhUi`, `MwhWebcam`: 260) are byte for byte the earlier ones but `OutfitPoses.bin`, whose bake is not repeatable (two bakes of
  the same build differ in about 480 bytes of the same region as it differs from the earlier file).
- **The publish against the earlier one:** 418 of its 531 files are byte for byte the same; the containers of the wardrobe's shared pieces, the hair, the hair's
  and the outfits' optional data and chunk 50 are among them, and so are all shader libraries. Read chunk by chunk (`IoStore -list`, then each differing chunk
  decompressed), the other containers differ as follows, and in nothing else: every bulk data chunk (mips, mesh data) is the same; 2,492 packages differ only in
  their GUIDs (16 bytes, the IDs the editor makes at each save: textures' and materials' lighting GUIDs, the outfits' and garments' material instances' and meshes'
  few more); the eight lighting levels in 280 to 320 scattered bytes that are uninitialised memory the engine writes into a level; the groom library in the
  numbering of its parameter tables (the same tables in another order: the first time, four grooms were made before the others); and 28 Creator, body and face
  materials in what they reference: the earlier copies still pointed at 137 of the MetaHuman plugin's own materials, functions, textures and subsurface
  profiles, which the cook then added to the start-up container (pakchunk0: 83.7 MB then, 50.0 MB now), where the copies made now point at the game's copies of
  the same assets. The frames of Ada, blue-hair Vivian and Kelvin (face and body, the Idle clip held) match the earlier publish as closely as two runs of the
  earlier publish match each other (at most 0.15 % of the pixels, the hair's strands).
