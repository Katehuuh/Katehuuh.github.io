# Third-party notices

What the MetaWebHuman demo ships, and under which terms. The same text is the page's `NOTICES.txt`.

## Epic Games

- **Unreal Engine 5.9 (Preview 2)**, compiled to WebAssembly (the game module, the engine's page scripts, its shaders, the cooked engine content,
  Oodle Data and Oodle Texture, Bink Audio, RAD Audio): Epic Games, under the Unreal Engine End User License Agreement.
- **MetaHuman Creator content and core technology**: the Creator's presets, skin and texture-synthesis data, grooms, outfits, animation clips, body
  and face models, lighting environments and picture tiles, and the face and body rig logic (`MwhCore` is compiled from it; its source is not
  published): Epic Games, under the MetaHuman terms and the Unreal Engine EULA. All rights remain with Epic Games. Part of this data is not cooked: Epic's MetaHuman core-technology data files (the
  face and body identity templates, the rig calibration and skin models, the fixed bodies' and the archetype's DNA files) are shipped as Epic ships them, only compressed into the page's blocks.
- **MetaHuman Animator realtime face solver** (the three ONNX networks the webcam uses): Epic Games. They were trained from
  **NVIDIA TAO Pretrained Classification Model Weights, licensed CC BY 4.0** (https://creativecommons.org/licenses/by/4.0/).

## Libraries compiled into the web module (as listed in the engine's own `Engine/Platforms/Wasm/Docs/THIRD-PARTY.md`)

| Component | Licence |
|---|---|
| FreeType 2.14.1 (portions copyright The FreeType Project, http://www.freetype.org; all rights reserved) | FreeType License |
| libPNG 1.6.44, zlib | libpng licence, zlib licence |
| ICU 78.1 | Unicode licence |
| libOpus 1.1 | BSD-3-Clause |
| BLAKE3 1.3.1 | CC0 / Apache-2.0 |
| Dawn and emdawnwebgpu (WebGPU bindings), Tint | BSD-3-Clause |
| Emscripten 6.0.10 runtime and system libraries (musl libc, libc++ and libc++abi, compiler-rt, WasmFS) | MIT, UIUC, Apache-2.0 with LLVM exception |
| Eigen (inside MwhCore) | MPL-2.0 |
| simde (inside MwhCore) | MIT |

## Page and webcam

| Component | Licence |
|---|---|
| **ONNX Runtime Web 1.31.1** (Copyright (c) Microsoft Corporation), the webcam networks' runtime, files `ort*.mjs` and `ort-wasm-*` | MIT |
| **fzstd 0.1.1** (Copyright (c) 2020 Arjun Barrett, https://github.com/101arrowz/fzstd), the zstd decoder inside `sw.js` | MIT |
| **MediaPipe Tasks Vision 1.3.0** (Copyright Google LLC, https://github.com/google-ai-edge/mediapipe), the webcam's body and hand trackers: in `MetaWebHuman/Content/MwhWebcam/mp/` the library `vision_bundle.mjs` and `vision_wasm_module_internal.*`, and the models `pose_landmarker_full.task` (Pose Landmarker, full) and `hand_landmarker.task` (Hand Landmarker). Its licence and notice files ship beside them (`mp/LICENSE`, `mp/NOTICE`; the data folder keeps each file compressed as `<name>.odz`, the page serves it as is) | Apache-2.0 |
| Chrome's WebGPU, WebAssembly and service worker APIs | (the browser) |

The Apache License 2.0 (MediaPipe): the full text is `MetaWebHuman/Content/MwhWebcam/mp/LICENSE` in the data folder and https://www.apache.org/licenses/LICENSE-2.0.
The MediaPipe files are used as Google publishes them (not modified); they run in the visitor's browser and send nothing anywhere.

### The MIT License (ONNX Runtime Web, fzstd and the other MIT parts above)

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files
(the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge,
publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so,
subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE
FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

## Our own code

The files in `source/` (the game and editor modules, `MwhHairVoxels`, `MwhHairSim`, `MwhSecondary`, `MwhGroomBinding`, the tools, the page worker and
cover script) are published for reading and reuse; they carry no engine source. The engine files a rebuild needs are named in `REPRODUCE.md`
and come from your own install.