# Third-party notices

What the MetaWebHuman demo ships, and under which terms. The page has the same text as `NOTICES.txt`.

## Epic Games

- **Unreal Engine 5.9 (Preview 2)**, compiled to WebAssembly (the game module, the engine's page scripts, its shaders, the cooked engine content,
  Oodle Data and Oodle Texture, Bink Audio, RAD Audio): Epic Games, under the Unreal Engine End User License Agreement.
- **MetaHuman Creator content and core technology**: the Creator's presets, skin and texture-synthesis data, grooms, outfits, the legacy presets
  and their clothes with their fabrics, animation clips, body and face models, lighting environments and picture tiles, and the face and body rig logic (`MwhCore` is compiled from it; its source is not
  published): Epic Games, under the MetaHuman terms and the Unreal Engine EULA. All rights remain with Epic Games. Part of this data is not cooked: Epic's MetaHuman core-technology data files (the
  face and body identity templates, the rig calibration and skin models, the fixed bodies' and the archetype's DNA files) and the ten region masks of the DCC export are shipped as Epic ships them, only compressed into the page's blocks.
- **MetaHuman Animator realtime face solver** (the three ONNX networks the webcam uses): Epic Games. They were trained from
  **NVIDIA TAO Pretrained Classification Model Weights, licensed CC BY 4.0** (https://creativecommons.org/licenses/by/4.0/).

## Libraries compiled into the web module (most of them listed in the engine's own `Engine/Platforms/Wasm/Docs/THIRD-PARTY.md`)

| Component | Licence |
|---|---|
| FreeType 2.14.1 (portions copyright The FreeType Project, http://www.freetype.org; all rights reserved) | FreeType License |
| libPNG 1.6.44, zlib | libpng licence, zlib licence |
| jpgd (Rich Geldreich, https://github.com/richgel999/jpeg-compressor), the JPEG reader for a visitor's own skin maps | public domain or Apache-2.0 |
| libOpus 1.1 | BSD-3-Clause |
| BLAKE3 1.3.1 | CC0 / Apache-2.0 |
| emdawnwebgpu (WebGPU bindings, from Dawn; copyright The Dawn & Tint Authors) | BSD-3-Clause |
| Emscripten 6.0.10 runtime and system libraries (musl libc, libc++ and libc++abi, compiler-rt, WasmFS) | MIT, UIUC, Apache-2.0 with LLVM exception |
| Eigen (inside MwhCore) | MPL-2.0 |
| simde (inside MwhCore) | MIT |
| A distance function of Geometric Tools (inside MwhCore) | Boost Software License 1.0 |
| 1 Euro Filter (Casiez, Roussel, Vogel; https://github.com/casiez/OneEuroFilter), as Epic wrote it in the MetaHuman core technology (copyright 2023 Inria) | BSD-3-Clause |
| NanoSVG (copyright (c) 2013-14 Mikko Mononen, https://github.com/memononen/nanosvg) | zlib licence |
| LZ4 (copyright (C) 2011-2020 Yann Collet), xxHash (copyright (c) 2012-2020 Yann Collet), in the engine's core | BSD-2-Clause (the BSD text below without its third condition) |
| CityHash (copyright (c) 2011 Google, Inc.), atomic_queue (copyright (c) 2019 Maxim Egorushkin), in the engine's core | MIT |
| RapidJSON (copyright (C) 2015 THL A29 Limited, a Tencent company, and Milo Yip), in the engine | MIT |
| A cubic interpolation after OpenCV 4.5.5 (https://opencv.org), as Epic wrote it (inside MwhCore) | Apache-2.0 |

## Fonts (in the engine's content)

| Font | Licence |
|---|---|
| Roboto, Droid Sans Fallback, Droid Sans Mono (Google) | Apache-2.0 |
| Noto Naskh Arabic UI, Noto Sans Thai (Google) | SIL Open Font License 1.1 (https://openfontlicense.org) |

## Page and webcam

| Component | Licence |
|---|---|
| **ONNX Runtime Web 1.31.1** (Copyright (c) Microsoft Corporation), the webcam networks' runtime, files `ort*.mjs` and `ort-wasm-*` | MIT |
| **Zstandard 1.5.7** (Copyright (c) Meta Platforms, Inc. and affiliates, https://github.com/facebook/zstd), the zstd decoder inside `sw.js`, built as WebAssembly | BSD (below) |
| **fzstd 0.1.1** (Copyright (c) 2020 Arjun Barrett, https://github.com/101arrowz/fzstd), the zstd decoder in script inside `sw.js`, for a browser that does not start the one above | MIT |
| **TinyCLIP ViT-39M/16** (Copyright (c) Microsoft Corporation, https://github.com/microsoft/Cream/tree/main/TinyCLIP), the image network the webcam's tongue detector was trained from: `MetaWebHuman/Content/MwhWebcam/TongueNet.onnx` and `TongueNet.q8`, trained further on photos of Open Images V7 (labels CC BY 4.0, Google LLC; photos CC BY 2.0, the ones labelled by hand listed by their Open Images numbers in `source/Tools/webcam/tongue_photos.json`) and on generated pictures of people who do not exist, with a teacher made from OpenAI's CLIP ViT-B/16 (MIT, https://github.com/openai/CLIP) | MIT |
| **MediaPipe Tasks Vision 1.3.0** (Copyright Google LLC, https://github.com/google-ai-edge/mediapipe), the webcam's body and hand trackers: in `MetaWebHuman/Content/MwhWebcam/mp/` the library `vision_bundle.mjs` and `vision_wasm_module_internal.*`, and the models `pose_landmarker_full.task` (Pose Landmarker, full) and `hand_landmarker.task` (Hand Landmarker). Its licence and notice files ship beside them (`mp/LICENSE`, `mp/NOTICE`; the data folder keeps each file compressed as `<name>.odz`, the page serves it as is) | Apache-2.0 |
| Chrome's WebGPU, WebAssembly and service worker APIs | (the browser) |

The Apache License 2.0 (MediaPipe): the full text is `MetaWebHuman/Content/MwhWebcam/mp/LICENSE` in the data folder and https://www.apache.org/licenses/LICENSE-2.0.
The MediaPipe files are used as Google publishes them (not modified). They run in the visitor's browser. The library is made to report figures on its own performance and use to Google (the "MediaPipe Tasks Privacy
Notice" at the top of `mp/NOTICE`); this page runs it in a worker without network access, so it sends nothing.

### The BSD License (Zstandard)

Copyright (c) Meta Platforms, Inc. and affiliates. All rights reserved.

Redistribution and use in source and binary forms, with or without modification,
are permitted provided that the following conditions are met:

 * Redistributions of source code must retain the above copyright notice, this
   list of conditions and the following disclaimer.

 * Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.

 * Neither the name Facebook, nor Meta, nor the names of its contributors may
   be used to endorse or promote products derived from this software without
   specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR
ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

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

The files in `source/` (the game and editor modules, the plugins `MwhHairVoxels`, `MwhHairSim`, `MwhSecondary` and `MwhGroomBinding`, the tools, the page worker and the page's
scripts) are published for reading and reuse; `Tools/make_mwhcore.py` carries short fragments of Epic's source to find the places it patches, and the steps around the face networks in `Web/mwh-webcam.mjs` follow Epic's realtime solver. These parts are adapted from Unreal Engine code or Epic's materials (Epic Games, Inc.; the Unreal Engine EULA applies, not the MIT licence): the hair solver (`MwhHairGroupSim.cpp/.h`, `MwhHairWide.h`), its asset builder (`MwhHairSimAssetBuilder.cpp`), the hair voxel passes (`MwhHairVoxelsPasses.cpp`, `HairVoxelResolve.usf`), the exported base colours (`MwhExportBake.cpp`), the fabric of the clothes (`MwhLegacyFabric.hlsl`, `MwhLegacyJeans.hlsl`), and the functions marked "follows Epic's own" in `MwhMeshBuffers.cpp` and `MwhGarmentComponent.cpp`. The Flared Skirt, the Swing Dress, the
Pleated Skirt, the Palazzo Trousers and the Bell Blouse, their cuts and their textures are made by scripts in `source/Tools/garments`. The engine files a rebuild needs are named in `REPRODUCE.md`
and come from your own install.
