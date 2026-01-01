# MetaWebHuman: data branch

The MetaHuman Creator, running locally in a browser tab. Unreal Engine 5.9 (Preview 2) compiled to WebAssembly and drawn with WebGPU:
sculpt a face and a body, mix presets, dress the character (the Creator's clothes, and skirts, a dress, wide trousers and a blouse of our own that hang and swing), set hair, skin and eyes,
put your own skin maps on, play animations, drive the face, the body and the hands from a webcam. Characters can be kept in My Characters and My Presets, saved as a file, shared as a link (the edits packed into the address),
exported (the Creator's DCC package, DNA, `.glb` with skeleton and skin weights, PNG textures) and imported (character files, DNA, a MetaHuman's own mesh as `.glb` or `.obj`).
The page only downloads data files; the character and the camera's pictures stay in your browser.

This is an unofficial port. It is not made, endorsed or supported by Epic Games, and "MetaHuman" and "Unreal Engine" belong to Epic Games.

**Open the demo from the gallery page of this repository (`demos/[SHOW]-metahuman/` on `main`).** This branch only holds the files that page downloads.

## What is on this branch

| Path | What |
|---|---|
| `data-1/` | The demo's data: files of at most 95 MiB (GitHub refuses 100 MiB), about 8.4 GiB. Cooked engine and MetaHuman content, the game module, shaders, skin sets, presets, hair, outfits, animations, the face-rig model, the webcam's networks, and 61 uncooked data files of Epic's: 51 of the MetaHuman core technology (identity templates, rig calibration and skin models, body and face DNA files) and ten region masks of the DCC export, copied as Epic ships them. |
| `source/` | Everything we wrote, as files to copy: the game and editor modules, our plugins, the build and bake tools, the page worker, the cloud-bake projects. Not engine source, with three exceptions that do not count as ours: `Tools/make_mwhcore.py` carries one-line and two-line fragments of the engine's source to find the places it patches; the steps around the face networks in `Web/mwh-webcam.mjs` (crops, calibration, smoothing) follow Epic's realtime solver; and the files that follow engine-internal code or Epic's material graphs say so in their first line: the hair solver (`MwhHairGroupSim.cpp/.h`, `MwhHairWide.h`), its asset builder (`MwhHairSimAssetBuilder.cpp`), the hair voxel passes (`MwhHairVoxelsPasses.cpp`, `HairVoxelResolve.usf`), the exported base colours (`MwhExportBake.cpp`), the fabric of the clothes (`MwhLegacyFabric.hlsl`, `MwhLegacyJeans.hlsl`), and the functions marked "follows Epic's own" in `MwhMeshBuffers.cpp` and `MwhGarmentComponent.cpp`. They are adapted from Epic's code, stay under Epic's terms and are not under the MIT licence. (Comments in it mention internal notes under `Docs/`, which are not published.) |
| `LICENSE` | MIT licence for the code in `source/`. It does not cover `data-1/` or anything generated from Epic's files. |
| `REPRODUCE.md` | How to rebuild all of it from a fresh UE 5.9 install. |
| `THIRD_PARTY_NOTICES.md` | Credits and licences of everything the demo ships. |
| `.gitattributes` | `* -text`: git never changes a byte of these files (the page checks every block's CRC). |

## How the page reads it

The page on `main` is one HTML file plus about twenty small files beside it, and a service worker (`sw.js`). `ondemand.json` there
lists every data file in 1 MiB blocks (zstd-compressed where that helps), each with a CRC-32, and names this branch at one fixed
commit: `https://raw.githubusercontent.com/<user>/<repo>/<commit sha>/data-1/`. The worker fetches only the blocks the engine or the
character you pick asks for, by byte range. A commit sha never changes, so a tab that is open on one build keeps working while a
newer build is published. Do not rewrite or delete the commit a published page points to.

A first visit downloads about 145 MiB before the first character stands on the screen (about 30 s on a 50 Mbit/s link). She can be turned and lit while the editing tools load behind her; they are ready after about
55 s and 290 MiB. Each hair style, outfit, skin set or animation you pick then fetches its own bytes (from under 1 MiB to about 120 MiB).
**The page keeps nothing on your browser unless you say so.** Before anything loads, the cover asks whether to keep the downloaded data on this browser (a tick box, about 0.6 GB, unticked). Left unticked, the data and your
characters live in the tab's memory and are gone when you leave the page; only the page's service worker stays registered, because GitHub Pages cannot send the headers the page needs. Ticked, the data and the characters you save stay:
a later visit starts from them and downloads only the page's own files (under 2 MB), and the cover then offers a Delete button that removes all of it.

## What you need

Desktop Chrome or Edge with WebGPU, 4 or more CPU threads, 8 GB of memory or more, and a GPU whose WebGPU adapter offers
`float32-blendable` and `texture-compression-bc`. The page checks all of that and says so if something is missing.
A phone or tablet is not supported. The webcam is optional and asks for permission when you turn it on; the video never leaves the page. Turning it on downloads about 160 MB the first time (145 MB for the face, 17 MB for the body and the hands).
The body and hand trackers are Google's MediaPipe library, unchanged. It is made to report figures on its own use to Google; the page runs it in a worker without network access, so it sends nothing.

## Known limits

- **Clothes** still show small faults in some poses, most of them on heavy bodies and in the Run. Arms raised: a dark ring inside a T-shirt's sleeve, a slit at the Sweater's collar. A thigh raised: a skirt or wide trousers can stand in front of a top's hem or come through a blouse's.
  Also folds at a bent elbow, boots a few millimetres through wide trousers, a curl in the button strip of the women's Shirt, and the Swing Dress' back hem standing off in a deep bend.
- **Underwear.** A character without clothes of its own wears the Sports Set; None in Hair & Clothing > Outfits shows the bare skin.
- **Import and export.** `.fbx`, `.gltf` and `.uasset` files cannot be read, and a head mesh that is not a MetaHuman's cannot be fitted. A link carries neither your own skin maps nor an imported rig; the character file does. Materials of your own need the Unreal Editor.
- **The webcam** was tested with recorded videos through Chrome's fake camera only, never with a real face and camera. It tracks the face, the body and the hands from one camera: an arm reaching backward comes out reaching forward, the fingers are often lost in fast moves, and the character stays in place (it does not walk across the room). A tongue stuck out shows only while the face is near the camera, and always straight. Further from the camera the face's expressions are smoothed more and then ease to a neutral face, and the panel says the face is too far; with several people in the picture, the face follows the person whose body is tracked.
- **Speed.** One or two frames take longer (about 20 to 40 ms) just after a body slider is let go and when a garment or a hairstyle comes on.
- **Hair.** Long hair swings past its place a few times after a quick turn. They are simulated on the CPU by `source/Plugins/MwhHairSim`.

## Licences and credits

The code in `source/` is ours (MIT, see `LICENSE`), but for the parts named above that follow Epic's code. Most of the data is cooked from Epic Games' MetaHuman content and Unreal Engine; most of the rest are Epic's MetaHuman
data files, uncooked, as Epic ships them (described in `THIRD_PARTY_NOTICES.md`). What is Epic's stays under Epic's terms (the
Unreal Engine EULA and the MetaHuman terms); nothing here grants more. Credits for every third-party part, including the NVIDIA TAO
weights (CC BY 4.0) behind the webcam solver, onnxruntime-web (MIT), Google's MediaPipe trackers and models behind the body and hand tracking (Apache-2.0) and Microsoft's TinyCLIP (MIT) behind the tongue, are in `THIRD_PARTY_NOTICES.md`; the page's cover links to the same text.

A change of the program alone (the interface, a tool, a solver) needs none of the assets: `REPRODUCE.md`, section 10. Rebuilding everything is possible but long: the same guide says what needs your Epic login and what takes hours.
