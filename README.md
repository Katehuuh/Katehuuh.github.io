# MetaWebHuman: data branch

The MetaHuman Creator, running locally in a browser tab. Unreal Engine 5.9 (Preview 2) compiled to WebAssembly and drawn with WebGPU:
sculpt a face and a body, mix presets, dress the character, set hair, skin and eyes, play animations, drive the face, the body and the hands from a webcam,
share a character as a link (its edits packed into the address) and export the result. The page sends nothing about you or your character anywhere: it only downloads data files, and the character stays in your browser.

This is an unofficial port. It is not made, endorsed or supported by Epic Games, and "MetaHuman" and "Unreal Engine" belong to Epic Games.

**Open the demo from the gallery page of this repository (`demos/[SHOW]-metahuman/` on `main`).** This branch only holds the files that page downloads.

## What is on this branch

| Path | What |
|---|---|
| `data-1/` | The demo's data: files of at most 95 MiB (GitHub refuses 100 MiB), about 7.6 GiB. Cooked engine and MetaHuman content, the game module, shaders, skin sets, presets, hair, outfits, animations, the face-rig model, and 50 uncooked data files of Epic's MetaHuman core technology (identity templates, rig calibration and skin models, body and face DNA files), copied as Epic ships them. |
| `source/` | Everything we wrote, as files to copy: the game and editor modules, our plugins, the build and bake tools, the page worker, the cloud-bake projects. Not engine source, with two exceptions that do not count as ours: `Tools/make_mwhcore.py` carries one-line and two-line fragments of the engine's source to find the places it patches, and six files that follow engine-internal code (the hair solver, its asset builder, the hair voxel passes) are left out, with stubs of the same interface in their place: the published build has them compiled in. (Comments in it mention internal notes under `Docs/`, which are not published.) |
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

A first visit downloads about 285 MiB before the first view (about 55 s on a 50 Mbit/s link); each hair style, outfit, skin set or animation
you pick then fetches its own bytes (from under 1 MiB to about 120 MiB). **The page keeps nothing on your browser unless you say so.** Before anything loads, the cover asks whether to keep the downloaded data on this browser (a tick box, about 0.6 GB, unticked): left unticked,
the data lives in the tab's memory and is gone when you leave the page (no cache, no database, no file, no stored setting, and the worker is removed with the tab). Ticked, a later visit starts in about 11 s and downloads about
1 MiB; on that visit the cover offers a Delete button that removes the stored data again.

## What you need

Desktop Chrome or Edge with WebGPU, 4 or more CPU threads, 8 GB of memory or more, and a GPU whose WebGPU adapter offers
`float32-blendable` and `texture-compression-bc`. The page checks all of that and says so if something is missing.
A phone or tablet is not supported. The webcam is optional and asks for permission when you turn it on; the video never leaves the page. Turning it on downloads about 33 MB of body and hand trackers the first time.

## Known limits

- **Clothes with the arms raised.** The legacy clothes (T-shirt, Sweater, Hoodie, Shirt) are skinned meshes, and skinning cannot give a sleeve and a bodice the slack the body's skin tucks in. While an upper arm is 105 degrees or more from straight down, the page does not draw
  what the arm would tear: the T-shirt's short sleeves (a sleeveless top with bare shoulders), the Hoodie's drawstring ends. The Sweater's and the Hoodie's armholes still show small dark or white wedges then. The Creator's own clothes are not affected.
- **The first view** is the Creator's blank topology head, as in the Creator; the page then puts the preset Ada on it by itself (her skin and hair download then). A character without clothes of its own wears underwear, the Sports Set; None in Hair & Clothing > Outfits shows the bare skin.
- **The webcam** was tested with recorded videos through Chrome's fake camera only, never with a real face and camera. It tracks the face, the body and the hands from one camera: an arm reaching backward comes out reaching forward, the fingers are often lost in fast moves, and the character stays in place (it does not walk across the room). A tongue stuck out shows only while the face is near the camera. Further from the camera the face's expressions are smoothed more and then ease to a neutral face, and the panel says the face is too far; with several people in the picture, the face follows the person whose body is tracked.
- **Hair.** The published build simulates the grooms with a solver whose source is not published; the stand-ins in `source/` simulate nothing (see `REPRODUCE.md`, section 3).

## Licences and credits

The code in `source/` is ours (MIT, see `LICENSE`). Most of the data is cooked from Epic Games' MetaHuman content and Unreal Engine; the rest are Epic's MetaHuman
core-technology data files, uncooked, as Epic ships them (described in `THIRD_PARTY_NOTICES.md`). All of it stays under Epic's terms (the
Unreal Engine EULA and the MetaHuman terms); nothing here grants more. Credits for every third-party part, including the NVIDIA TAO
weights (CC BY 4.0) behind the webcam solver, onnxruntime-web (MIT) and Google's MediaPipe trackers and models behind the body and hand tracking (Apache-2.0), are in `THIRD_PARTY_NOTICES.md` and are shown on the page.

Rebuilding is possible but long: see `REPRODUCE.md` for what needs your Epic login and what takes hours.