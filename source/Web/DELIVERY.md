# D0: on-demand delivery

How MetaWebHuman's web build reaches a visitor: a small page on one host, the data (about 8.4 GiB) as files of
at most 95 MiB on another, and a visitor downloading the start-up set plus only what they pick. Nothing here edits the engine;
everything is project-owned:

| File | What it is |
|---|---|
| `Tools/web_publish.py` | post-stage tool: a packaged Wasm stage in, a publishable folder out (`build`, `split`, `pin`, `report`) |
| `Web/sw_ondemand.js` | the page's data worker; `build` installs it as the stage's `sw.js` |
| `Web/test_sw_ondemand.mjs` | Node unit test of the worker (no packages), plus a mode that reads a real build through it |
| `Web/test_webcam.mjs` | Node test of the webcam's module and of the page code that starts and stops it (no packages, no browser) |
| `Web/DELIVERY.md` | this note |

## 1. Why the stock worker cannot do this

The stage's `sw.js` (`Engine/Platforms/Wasm/Build/Template/sw.js`) is built to download every game file whole and keep it:

- **Start-up prefetch.** On the page's `prefetch` message, `prefetch()` (about line 521) loads the game's script and module and
  every non-late file under `Content/Paks/` whole. `prefetchTier()` / `loadTierStart()` (212-242) loads the picked tier's
  container and loose start files whole.
- **Late containers.** On `prefetch-late` (the game is ready), or by itself 20 s after the boot containers (607-615),
  `prefetchLate()` loads every `late` container whole. With 153 face sets, 95 grooms and the outfits, that is the whole build.
- **Any other read.** The fetch handler (2266-2312) answers a read of a file not cached yet by starting that file's one
  whole-file load (`fill`). A range read goes to the network only while that load is running behind it, so the file is still
  fetched whole. Measured on the spike: `hf_variants.binary` (31.8 MB) cost 49.7 MB on the wire, as its whole Brotli copy plus
  the ranges the engine read ahead of it. `SKM_Face.dna` (11.2 MB) cost 19.0 MB.
- **Parts.** A file listed with `parts` is joined only as one whole body (`fetchWhole`, 914-945). A range read of it is never
  answered from its parts: `RANGE_NET` is skipped for parts (2297) and `toNetwork` asks for the file's own URL, which a host of
  parts does not have. That is why the page refuses a split `late` file (`wasm-loader.js` 452-460). No shipped tool writes parts.
- **`-WasmContainerPieces`** (`WasmPlatform.Automation.cs`, `WriteContainerPieces`, about 4096-4165) solves another problem.
  It also stages each start-up container as `<file>.body` + `<file>.tail`, so the mount's read of the end need not wait for the
  whole download. It keeps the whole file staged, leaves out later chunks, and has no size limit, so it neither splits for a
  host's file limit nor makes anything range-addressable.

The engine side these constraints come from (`Engine/Platforms/Wasm/Source/Runtime/Core/Private/WasmIoWorker.cpp`):

- IoStore container reads are batches of exact byte ranges (`FetchRanges`, 16 in flight). A batch not settled 20 s after its
  post fails, with state 2, and the dispatcher then turns range reads off for the rest of the visit (`RangeDeadlineMs`, 148-176).
  Every range answer must come well inside 20 s.
- The engine reads loose files (WasmFS fetch backend) in 1 MiB chunks (`WasmStartup.cpp`, `CreateFetchDirectory`). A file's
  first read is `bytes=0-2097151`, and a `.ucas` is sized with `bytes=0-0` (`FirstFetch`, 263-353). A 206 must have exactly the
  asked length, and a readable `Content-Range` must match.
- The stall clock (`IoStallMs`, 20 s) counts a fetch only once its headers came when the page's controller is `sw.js` beside the
  page (`Ours()`, about line 690). The replacement worker must therefore keep the name `sw.js`.

## 2. Producing the containers (cook and package)

The worker reads any file by byte range, so a container's size no longer matters to the visitor. What matters is that each
selectable item's bytes are contiguous. Reading one face set then fetches its own span, plus at most one block at each end.

- **Content groups as chunks.** Put each category in its own chunk with a Primary Asset Label (`ChunkId`, *Label Assets In My
  Directory*, *Cook Rule: Always Cook*) and turn on `bGenerateChunks=True` (`[/Script/UnrealEd.ProjectPackagingSettings]`,
  `Config/DefaultGame.ini`). Suggested categories: face texture sets, grooms, outfits, presets. Prefer several items per
  container over one container per item. Each container costs a `.utoc` read, a `.pak` index read and a `.ucas` size probe at
  boot, and UAT tags every later chunk `late` in the engine's manifest, which gives it its own fetch backend (`WasmStartup.cpp`,
  "keep the late files few"). About 4-12 containers is a sensible range, not 300.
- **Contiguity inside a container.** IoStore writes chunks in cook order (or in a file open order, if given). Each item lives in
  its own folder, so its packages normally land together. Check it after every cook rather than assume it:
  `UnrealEditor-Cmd <project> -run=IoStore -list=<container>.utoc -csv=<out>.csv` lists every chunk's offset and size. Per item,
  (last end - first offset) should be close to the sum of its chunks. If not, give the cook an order file that lists each item's
  packages together.
- **Size limits.** No container needs to be cut to 95 MiB: `web_publish.py` splits any file into parts of at most 95 MiB
  (`--part-size`), and the worker reads ranges across parts. If whole containers under the limit are wanted anyway, cap them with
  `MaxChunkSize` (sub-chunks `pakchunkN_sM`, which UAT's Wasm staging recognises). IoStore's own `-maxPartitionSize=` /
  `MaxIoStorePartitionSizeOverrideMB` (`IoStoreUtilities.cpp`, about 9971-9991) writes `<container>_s<N>.ucas` partitions,
  untested on Wasm.
- **Update churn.** Re-cooking moves a container's byte layout, so most of its parts change and must be uploaded again.
  Categories that change separately belong in separate chunks.
- **Loose data.** Files staged loose (the identity model files, `NonUFS`) are each their own range-addressable file, which is
  ideal for on-demand reads. `--pack-below` packs the small ones into a few large data files (`ondemand-packs/pack-NNN.bin`)
  without losing that.
- **Compression.** Containers stay Oodle-compressed (the default `bCompressContainers=True`). They do not shrink further (0.99
  for the game's `.ucas`), so the tool stores them raw without a trial (`--store-raw`), and a container's range costs its own
  bytes. `global.ucas`, which is not Oodle-compressed, deflates to 0.39. The textures inside the containers are block-compressed
  by Oodle Texture; the project turns its rate-distortion optimisation on for the cook (`Config/DefaultEngine.ini`,
  `[/Script/Engine.TextureEncodingProjectSettings]`, size round: `Docs/SIZE_ROUND.md`). Every other file (the module, the loose
  model files, the shader archives) is stored as zstd blocks (chapter 4).
- **The body (P4), an example.** Chunks 3-6 are the body kit, its clips, its tone albedos and its surface sets
  (`MwhBodyData -Mode=Chunks`). With the body's loose model files (`body_model.dna`, `skin_model.binary`, ...) and the 18
  fixed bodies' DNAs, nothing of the body is fetched at start. Its first use costs 96.8 MB and a fixed type 3.7-3.8 MB.
  Details in `Docs/P4_BODY.md`.
- **The rig and the preview (P6), an example.** The rig model is loose data (`Content/MwhRig/Model`, `NonUFS`): its
  coefficient file and its high-frequency offsets are split by `Tools/rig_data.py` at their own block and variant boundaries
  (each file at most 95 MiB, so `web_publish.py` stores them whole), and the game reads only the coefficient parts, the small
  arrays and one variant's 1.9 MiB slice. The first rig of a visit costs 122.9 MiB; the preview's clips are chunk 7 (8.4 MB,
  4.1 MiB read for a few clips), the eight lighting environments chunk 8 (220 KB). At start the page reads chunk 8 whole
  (Studio, the first environment, is in it; the container is too small to read in parts) and 61 KB of chunk 7 (its
  directory); the rig model and the clips only when first used. Details in `Docs/P6_RIG_ANIMATION.md`.
- **The wardrobe (P5), an example.** Chunks 20-24 hold the groom heads and tiles, the 95 grooms by kind (hair; brows, lashes
  and peach fuzz; beards and mustaches) and the outfits (2.1 GB in all). Each groom and each outfit size is two contiguous
  ranges (IoStore writes all export data first, all bulk data after it), so a pick fetches its own bytes: 0.4-89 MB a groom.
  The labels manage their folders only: a recursive label also took in everything the items reference (a groom's binding
  references the face mesh). The start reads 2.3 MB of them: their directories and one 0.2 MB range. Details in
  `Docs/P5_HAIR_WARDROBE.md`.

## 3. The start-up set

The start-up set is everything the page and the engine read before the game is ready: the module and script; `global.*`; the
first chunk's container (engine content, UI, the default character); the picked tier's shaders; the model files the Creator core
reads at start; and the default selection's face set, groom and outfit. It is defined by what is read, not by a list. The worker
fetches what is read, so a visitor downloads exactly the start-up set and then each pick.

Measured on the spike (Development build, chapter 8): 178.5 MB of data, of which the module is 56.5 MB (211.4 MB raw) and the
loose model files 95.4 MB. Shipping shrinks the module. With the default selection's items (about 20-30 MB) added, the expected
start-up set is about 200-230 MB, under the 300 MB target.

Optionally the set can also be made explicit (S0, `Docs/S0_RELEASE.md`). The worker records every block read from the page load
on, per file and in the order of first read, and logs it as one `SW OD STARTUP {...}` line at the page's ready release and again,
with everything read until then, when the game says its first view is complete (`mwh-startup-mark`, which ends the record). That last line
also says how many of its spans were read for the first picture (`__picture`; `picture` in the `SW OD READS` line), when the start's
character stood before her models (`mwh-picture-mark`, chapter 5b): the packs and the cover's bar (`startup_ready`) are cut there.
`web_publish.py build --startup <console.log>` (or `web_publish.py startup --published <folder> --console <console.log>` on a
published folder, in place) writes the fullest line's blocks into the list as `[[path, first, last], ...]` in that order. The
worker loads them as soon as the module is in (its whole read ended, or the page's `prefetch-tier`, whichever comes first), in
that order, four blocks a request, through the prefetch queue at the lowest priority: the link carries the start's data while the
module compiles and the engine starts, and a game prefetch (a pick) still goes first. The set holds only blocks a start was
measured to read. Default builds have none: pure on demand.

**A set belongs to one build** (review round 1, `Docs/REVIEW1_FIXES.md`). The set names blocks by file and sha1; a record made on
an earlier build's files is partly useless, and the first view slips by what it misses: the look round published with the S0 record (34 % of its blocks, 113 of 333, belonged to files the look build had changed), so its list had
220 blocks (161 MiB) where a cold visit reads 388 (268 MiB), and its first view took 68 s instead of 52. So now:
`web_publish.py startup` refuses a record when over 5 % of its blocks are of files whose sha1 changed, and
`Tools/record_startup.ps1 -Published <folder>` makes the record from a cold visit of that folder itself (a visitor's page, up to
`MWH_VIEW_READY`), writes it, then runs a second cold visit and checks the list against it (`startup --verify`: fails when the
set misses more than 10 % of the blocks that visit read). `Tools/publish_web.ps1` needs one of `-Startup <log>`,
`-RecordStartup` (the two visits above, after the build) or `-NoStartup` (a build for tests that do not measure the start).

## 4. `web_publish.py`

Python 3.10+, standard library only, safe under `python -I`. All paths are arguments, and the worker defaults to
`../Web/sw_ondemand.js` beside the tool.

```text
python -I Tools/web_publish.py build  --stage <stage>/Wasm --out <folder> [--part-size 95MiB] [--block-size 1MiB]
        [--compress auto|none] [--pack-below 0] [--readahead 16MiB] [--startup <console.log>] [--data-base-url URL]
        [--inject-isolation] [--force]
python -I Tools/web_publish.py split  --from <folder> --page <page folder> --data <data folder> [--data-base-url URL]
python -I Tools/web_publish.py pin    --page <page folder> --data-base-url https://raw.githubusercontent.com/<user>/<repo>/<sha>/
python -I Tools/web_publish.py report --log <serve.py --log-json> --root <served folder> [--console <console.log>] [--until "<text>"]
```

`build` never touches the stage. It:

1. copies the page's own files (everything `wasm-cache.json` does not list), without any `.br` sibling (the worker reads ranges,
   and a stale `sw.js.br` would bring the stock worker back on a host that serves `.br`) and without the stock `sw.js`;
2. installs the worker as `sw.js`;
3. reads every listed game file in blocks (`--block-size`, default 1 MiB), checks its size and sha1 against `wasm-cache.json`,
   and stores each block's CRC-32. With `--compress auto` it stores a file's blocks compressed, one independent frame per
   block, when that saves enough. The codec (`--codec`): **zstd** where `node` 22.15 or later is on the PATH (level 19, a window as
   long as the block; `Tools/zstd_blocks.mjs` compresses on node's thread pool; every file is tried as it is and with its
   blocks split into 2 and into 4 byte planes, which puts the sign, exponent and high mantissa bytes of float arrays (the
   high bytes of 16-bit arrays) together, and the smallest wins; it must save 5%), or **raw deflate** (level 6, threaded; it must save 10%). A block that does not shrink is
   stored raw. Files that `--store-raw` matches (the game's Oodle-compressed `.ucas` containers) are stored raw without a trial.
   The worker decodes zstd with zstd's own decoder as a 32 KB WebAssembly module (`Tools/zstd_wasm`, embedded in `sw_ondemand.js`, BSD; 2 ms a MiB with its CRC; `TUNE.ZSTD_WASM` 0, or a browser that does not start it: fzstd in script, MIT, 22 ms) and raw deflate with the browser's own
   `DecompressionStream`;
4. lays the stored bytes out as data files. A file is kept whole when it fits `--part-size`; a raw, uncompressed one keeps its
   own name and path. A larger file is split into `<name>.pNNN` parts at block boundaries. Files below `--pack-below` go into
   pack files, in path order;
5. writes `ondemand.json` (chapter 5) and rewrites `wasm-cache.json`: same files and sha1s, `br` set to each file's stored size
   (the page's byte count), and `"late": true` on every file the worker does not read whole at the start (all but the game's
   script and module). That makes the page's download bar count the module, not 2.5 GB. The engine's own list
   (`wasm-manifest.json`) is not touched;
6. with `--inject-isolation`, sets `index.html`'s `ue-sw-isolation` meta to 1, for a page host that cannot send COOP/COEP;
7. reads every game file back through the layout and checks its sha1 (`--no-verify` skips this).

`build --page-meta NAME=VALUE` sets a page setting that packaging has no key for (MetaWebHuman: `ue-desktop-tiers=0.42=Cinematic`,
the desktop tier's start preset), and `build --tier-feature TIER=FEATURE` adds a WebGPU feature the page must find on the adapter
before it picks that renderer tier (`wasm-tiers.json` `requirements`, which `wasm-compat.js` reads; MetaWebHuman:
`SM5=float32-blendable`, which the hair strands need). `Tools/publish_web.ps1` passes both.

`split` divides a build into the page and the data (hard links on one volume). `pin` points a page at its data host. `report`
sums a `serve.py --log-json` run: bytes per data file and per game file, whole GETs and ranges, requests that crossed from one part
to the next, and the worker's own counts from the console.

**Block size per file** (review round 1). `--block-size-for REGEX=SIZE` gives matching files their own block size; the manifest keeps one per file (`files[].bs`) and the worker has always read it that way. The presets container (`pakchunk1`) holds the tiles' thumbnails between the presets' own packages, so a first view read 18 one-MiB blocks (17.3 MiB) for 0.3 MiB of thumbnails; in 64 KiB blocks it reads 74 (4.6 MiB), and a cold visit at 50 Mbit/s gets to its first view 2.6 s sooner. `publish_web.ps1` passes it by default.

## 5. `ondemand.json` (format `ue-ondemand/1`)

```json
{"format": "ue-ondemand/1", "tool": "web_publish.py/1", "id": "<sha1 of the file list>", "block": 1048576,
 "base": "",
 "data": [{"url": "MetaWebHuman/Binaries/Wasm/MetaWebHuman.wasm.odz", "size": 56452458, "sha1": "..."}, ...],
 "files": {
   "MetaWebHuman/Binaries/Wasm/MetaWebHuman.wasm": {"size": 211424669, "sha1": "...", "bs": 1048576,
       "crc": "<8 hex digits per block>", "z": "deflate-raw", "c": [<stored size of each block>],
       "segs": [[<data index>, <offset>, <length>], ...]},
   "Engine/Plugins/.../geo_and_bindpose.pca": {"size": 40811857, "sha1": "...", "bs": 1048576, "crc": "...", "ra": 16,
       "segs": [[12, 0, 40811857]]}},
 "startup": {"<file>": [[<first block>, <last block>], ...]}}
```

- `base` is where the data files are: empty for beside the page, otherwise an absolute URL, for example
  `https://raw.githubusercontent.com/<user>/<repo>/<commit sha>/`. `data[].url` is relative to it.
- A file is `ceil(size / bs)` blocks. With `z` (`"deflate-raw"` or `"zstd"`), block *i* is `c[i]` stored bytes (one raw deflate
  stream or one zstd frame, or raw when `c[i]` equals the block's own size); without `z`, its stored bytes are the block itself.
  `sh` (zstd only, 2 to 16, absent: none) is the number of byte planes each block was split into before compression: the stored
  block holds all the first bytes of its `sh`-byte units, then all the second bytes, and so on, then the rest that fills no unit. `segs` lists the file's stored bytes in order, as spans
  of data files: one span for a whole file, one per part for a split file, one span inside a pack for a packed file. A block
  may lie in two spans (the worker joins it).
- `crc` is the CRC-32 (IEEE, as `zlib.crc32`) of each block's own bytes, checked before a block is used or stored.
- `ra` (loose files only, never `.ucas`, `.utoc` or `.pak`) is the most blocks read ahead of a reader that goes through the file
  in order.
- The keys are `files` by the URL the page and engine use (as in `wasm-cache.json`); `startup` is optional (chapter 3).
- `packed` (optional, `Tools/start_pack.py`): the start packs. `{"<file>": [[<offset>, <length>, "<pack>", <offset in the pack>], ...]}` names byte
  spans of a file that also lie, one after another in the order a cold start reads them, in a pack: a file of its own, listed under `files` like any
  other (`MetaWebHuman/Start/start-raw.pack` for spans of containers, `start-zstd.pack` for the rest). A read whose every byte the packs hold is
  answered from them, and a pick's prefetch asks them too; any other read uses the file's own blocks, which are all still there. Why: a start reads
  small parts of many large files (of the last 1 MiB block of each of 50 containers it needs 20 to 60 KB), and a block is fetched whole.
  What the first picture reads (up to `UE_RUN MWH_EARLY_READY`) and what comes after it are spans of their own, so nothing of the second part goes
  before the picture; a container keeps its own blocks only where the start reads 95 % of it.
  With `--shaders-on-demand` it also writes the shader archives again (`Tools/shader_archive.py`): the shaders the build's `PipelinePrewarm` list names
  come first, stored uncompressed (zstd shrinks a block of like shaders far better than the cook's Oodle does each one alone: 0.7 MiB for 306), the
  others behind them as the cook packed them. That is for a build that reads a shader when it is made (`r.ShaderCodeLibrary.PreloadShaderMaps=0` in
  `Config/Wasm/WasmEngine.ini`; `record_startup.ps1` looks there): the engine reads an archive in pieces of 1 MiB, and in the cook's order the start's
  300 shaders touched every piece of the global one, 27.5 MiB. Once the tools are ready the game reads the rest of the archives into memory itself
  (`UE_RUN MWH_WARM_READ shaders`), so that no first use of a tool waits for a piece.
  The page's own lists (`wasm-manifest.json`, `wasm-cache.json`) get the archives' new sizes and hashes.
  It runs in `Tools/record_startup.ps1`, on the exact ranges the recorded visit read (the worker's `SW OD READS` line); `-NoPacks` leaves it out.

## 5b. The start's order: the character first, her models behind her (`mwh.Start.Early`, cycle 8)

A visitor's page puts the finished start character on the screen first. Her skin, hair, clothes and meshes need no face or body model; her vertices, which the
models would evaluate, come from `Content/MwhRig/early_ada.bin` (`Docs/REPRODUCE.md`, step 12b). The cover lifts then (`UE_RUN MWH_EARLY_READY`, `GAME_READY`): she can be
looked at from all sides while a sign says that the editing tools load. The models load behind her; when they hold her too they take over
(`UE_RUN MWH_EARLY end face_cm= body_cm=`: how far a vertex moved, 0.00000 for a file that belongs to the build, `none` when nothing was compared) between
`MWH_VIEW_READY` and `MWH_PRESET_READY`. A preset clicked before that is queued and put on right after it. What to watch:

- a build whose file is missing or stale starts as before (`UE_RUN MWH_EARLY dropped (<why>)`): `Tools/record_startup.ps1` says so after its first visit;
- a page opened with a script (`mwhrun`), a character link or in the simplified view does not use it; `mwh.Start.Early 0` turns it off;
- nothing in it is timed by the clock of a fast link: her preset, file and meshes are waited for as long as they keep coming (`EarlyIdleSeconds`, 60 s without anything new);
- the start-up list and the packs come from a recorded visit, so her files are in front of the models' by themselves;
- the models' ten big files are read ahead of their libraries in pieces of 16 MiB (`mwh.Start.WarmReads`, `UE_RUN MWH_WARM_READ`): the libraries read 1 MiB at a time
  across the file layer's own pieces, and each such read was a trip to the worker that brought two pieces.

## 6. The worker (`Web/sw_ondemand.js`)

**Read path.** A listed file's GET becomes block indices: a range read covers `floor(first/bs)..floor(last/bs)`, a whole read
covers every block. Each block is taken from memory (the last 48 blocks as Blobs), else Cache Storage, else the network. Missing
consecutive blocks form a run (up to 16 blocks). A run's stored bytes map through `segs` onto one request per data file they lie
in, so a run across a part boundary is two requests: the end of part *k* and the start of part *k+1*. Bytes are cut into blocks
as they arrive, inflated (`DecompressionStream('deflate-raw')`), CRC-checked, handed to the read and stored. Reads that meet in a
block share its one download. The answer is a 206 with `Content-Range` and the exact length (416 `bytes */size` past the end;
`bytes=N-`, `bytes=-N` and a last byte past the end clamped), or a 200 for a whole read. Large spans and the page's module read
are streams, so the module compiles while it arrives. `HEAD` is answered from the list, and `<dir>//<name>` is folded as the
fetch backend asks it.

**No prefetch.** The stock page's `prefetch`, `prefetch-tier`, `prefetch-late` and `prefetch-file` messages start nothing
(`SW OD NO_PREFETCH` lines). Nothing is fetched before a read asks for it, with two bounded and counted exceptions:

- **Read-ahead** for a reader going through a loose file in order (the fetch backend reads 1 MiB at a time, each waiting for
  the one before). The window doubles from 2 blocks up to the file's `ra`, is topped up at half, resets on any jump, and never
  passes the file's end. It is off for containers and paks, so switching a face set cannot pull in the next set.
- **The list's `startup` blocks**, if a build has them (chapter 3).

The `SW OD STATS` line counts read-ahead blocks fetched and how many were then read. In every run in chapter 8 all of them were.

**Small reads.** A read of at most 16 KiB (and at most 1/16 of a block) of an uncompressed file whose blocks are nowhere yet
fetches exactly its bytes (`SW OD NET ... a small read`). Every `.ucas` size probe (`bytes=0-0`) therefore costs one byte, not a
block. These bytes are cached by exact range but carry no CRC of their own.

**Caching.** Cache Storage `ue-od-v1:<scope>`, one entry per block (`__od/b/<sha1>/<size>/<bs>/<i>`), so a block is reused by any
later build that has the same file. A second visit reads only the page's own files (measured: 0.5 MiB). On a new list (each
navigation), blocks of files that neither it, the previous list nor a bound page names are pruned. On activation the stock
worker's caches for the scope are deleted. A store that fails (quota) stops storing and posts `storage-low`; the blocks are held in
memory from then on, as in a memory-only visit. A stored block that cannot be read is deleted and fetched again.

**How long the worker lives (cycle 8).** Chrome stops a worker 30 s after its last event, and it ends a worker whose single event takes
5 minutes; a memory-only visit's blocks go with it. So no event waits for a whole download: each holds the worker for at most
`EVENT_HOLD_MS` (60 s), and the open page's telling every 20 s (`mwh-page-lock`, `Web/mwh-gpu.js`) holds it from then on, each time in an
event of its own (90 s). `<scope>/__sw` has `up`, the seconds this worker has run. A worker that was stopped all the same asks the pages
it controls (`mwh-who?`) which list they read and what their visit keeps; `Web/mwh-storage.js` answers (`mwh-visit`), and the first
reads wait for that, at most 1.5 s. A page whose build has no layout here any more gets 410 for its reads and `mwh-stale-build`: it
says that it must be loaded again. When the last page of a visit that keeps nothing is gone, the worker removes its registration.

**Several pages.** A prefetch is known by its page and its number (every page counts from the same start); the downloads of a page
that is gone stop. While a page of a memory-only visit is open, nothing is written to the data cache.

**Integrity and failures (S0).** Every block's CRC-32 is checked before use. A bad block is fetched once more; then the read fails
with 502 and the page gets `file-problem`. A transient failure (a dropped connection, HTTP 408, 429 or 5xx, a stall) is tried
again after a pause that doubles from 0.5 s up to 8 s with +-25 % jitter (a 429's or 503's `Retry-After` when it asks for longer,
up to 30 s), for as long as the read's budget lasts: an engine read 14 s (it must end inside the engine's own 20 s deadline for a
container batch, `RangeDeadlineMs`), a prefetch 30 s; then the read reaches the engine as a network error (the IO worker retries
those and turns them into the lost-connection card), and a prefetch job fails (the game shows the failure with a Retry where its
loading sign is). A 404 or another 4xx is final at once (a missing file to the engine). The list itself (`ondemand.json`) is asked for by
the same rule when none is kept here; while there is none, a read of a game file fails as a network error, not as the host's 404 for a
name it does not have. A stall: a request with no byte for 8 s
while no other request of the worker had one for 4 s (so a request queued behind the browser's other connections is never taken
for a stalled one), or no byte for 30 s whatever the others do, is stopped and retried. The timings are `TUNE` at the top of the
worker; `Web/test_sw_ondemand.mjs` runs them on a millisecond scale. `Web/test_page_scripts.mjs` tests the page's own scripts
(the cover, the storage choice, a lost GPU) and the page code inside `MwhPage.cpp`; `Tools/test_web_publish.py` tests the publish tool.

**The line is gone (cycle 8).** When a try got no answer at all, one small request asks the host itself (its list; data on another host:
one byte of the file). It answers: the rule above goes on, and a loose file that is refused is given up after some 10 s. It does not: nothing
that is wanted fails any more. One small request at a time asks again, with the pauses above, at once when the browser says it is online
(`mwh-online`, from the page), and everything goes on together when it is answered. An engine read still ends after 14 s; the same read, asked
for again from the file, is held up to 270 s, and again after that (Chrome ends a worker whose event lasts five minutes). A loose file is held from its first read. A read over 8 MiB is a
stream, which the engine gives up after 20 s without a byte: it begins with its first block, and a byte kept back goes out every 8 s. Before
this, a line cut for 42 s ended the visit. The pages hear `mwh-line` {down}: the cover says so, and the game in its notice row
(`MwhWebPrefetch::IsLineDown`; natively `mwh.Test.LineDown 1`). `mwh-let-go-reads` {path} ends the held reads of files with that text in their
path (a fixed body the visitor took back), but not one whose earlier try failed: the engine takes the end of that for a lost connection. Its limit: the engine reads its containers on one thread, which waits with a held read, so
another pick waits for the line as well, also one whose data the browser has.

**Game prefetches and the engine's reads (S0).** A game's prefetch (`mwh-prefetch`: a groom, an outfit, the body, with a
priority, lower first) queues its missing blocks as runs of up to 16 blocks; at most four runs are on the network at once, the
most urgent queued run next. Four, not six: over HTTP/1.1 the browser opens six connections to a host, and the engine's own reads
(a package's header, its imports in other containers, a texture mip) need free ones. They must also end inside the engine's 20 s
deadline for a container batch (chapter 1). A queued run moves up when something more urgent needs one of its blocks: a job of a
better priority that finds the block queued by another job takes it at its own priority (the body's fetch for a preset finds its
blocks queued by the body's fetch ahead, at the lowest priority), and an engine read of a queued block starts that run at once,
beside the four. Requests carry the Fetch priority hint (`high` for the engine's reads, `low` for prefetches), which the browser
uses to order requests waiting for a connection.

**Page contract kept** (`PageContract.md`, "The data cache"): served as `sw.js`; `install` skips waiting and `activate`
claims; `claim` (hard reload, skipped while a `?sw=0` page is open); `bind` (each page reads the build it booted with: a read
whose bound sha1 differs from the current list uses that build's layout, kept from the previous list); the isolation fallback
(`sw.js?isolate=1`: COOP/COEP on the game page's navigation and same-origin Worker scripts, COEP/CORP on every answer);
`log`, `progress` (for the page's whole reads of the module and script), `file-problem`, `storage-low` and `sw-off` messages;
the kill switch (`ondemand.json` served as `{"sw": "off"}`; `wasm-cache.json` `{"sw": "off"}` still works through the page);
`<scope>/__sw` (the worker's counts as JSON).

**Documented differences from the stock worker:** no whole-file loads; the prefetch messages start nothing; no HTTP cache copy
of the module (`__ue/http-copy` is never written, so the page never asks `only-if-cached`); per-block CRC-32 instead of
whole-file sha1 (the page still checks the game script itself); `mismatch` messages are not sent; the `wasm-cache.json` `late`
and `br` tags are rewritten by the tool (chapter 4); a file listed only in `wasm-manifest.json` would pass through to the page
host (none is: UAT lists every manifest file in `wasm-cache.json` too); `?swranges=` has no effect. Like the stock worker with
parts, a build whose data is compressed, split or on another origin needs the worker: `?sw=0` cannot load it.

## 7. Hosting: a page on `main`, data pinned by commit sha

- **Page:** `split --page` gives about 20 files and 0.5 MB (`index.html`, the page scripts, `sw.js`, the manifests,
  `ondemand.json`). They go on the site's branch (GitHub Pages). GitHub Pages cannot send COOP/COEP, so build with
  `--inject-isolation`, or set *Inject isolation headers* (`bInjectIsolationHeaders`) before packaging: the page reloads once
  under the worker and is then cross-origin isolated.
- **Data:** `split --data` gives the data files (largest at most `--part-size`, 95 MiB: under GitHub's 100 MB file limit). Commit
  them to a separate data branch, in a folder per build. Then `pin --data-base-url
  https://raw.githubusercontent.com/<user>/<repo>/<commit sha>/<folder>/` and commit the page. A sha-pinned URL never changes
  under a tab. Keep the previous data commit reachable (do not force-push the data branch away) so tabs still open on the
  previous build keep reading.
- **What GitHub's raw host does** (measured with a public file): single ranges answered `206` with `Content-Range`;
  `Access-Control-Allow-Origin: *`; `Cross-Origin-Resource-Policy: cross-origin`; every file `text/plain` with `nosniff`;
  `Cache-Control: max-age=300`; no `Access-Control-Expose-Headers`; a CORS preflight refused with 403. The worker fits that:
  - its requests are CORS GETs whose only header is a single `Range`, which Chrome treats as safelisted (0 preflights in the
    run below);
  - it needs neither the content type (it labels its own answers: `application/wasm`, `text/javascript`, ...) nor a readable
    `Content-Range` (it checks byte counts).

  Loading these files from raw URLs without the worker would fail on the content type.
- **Local test of the same layout:** `serve.py` (or any static server) for the page; for the data, any server that sends
  `Access-Control-Allow-Origin: *` and answers ranges. `serve.py` serves every path a root `.json` names, so a combined `build`
  folder is served as it is.

**The release publish as one path** (review round 1, `Docs/REVIEW1_FIXES.md`). `Tools/release_publish.ps1 -Stage <Shipping stage>
-Out <folder> [-DataBaseUrl <url>] [-Rehearse]`: `publish_web.ps1 -InjectIsolation -RecordStartup` (the page settings of a release, the
isolation fallback on, a start-up list recorded from a cold visit of that very build and checked against a second one), then
`web_publish.py split` into `<Out>\page` and `<Out>\data`, then `pin` to the data host's URL once the data branch has its commit
(the sha exists after the push). Nothing is pushed or published by it. `-Rehearse` runs the two folders on two local origins behind one
shaped link, with `Tools/host_sim.mjs`: a plain static page host (no COOP/COEP, so the page reloads once under its worker) and a data
host that behaves like raw.githubusercontent.com (CORS for any origin, `Cross-Origin-Resource-Policy: cross-origin`, `text/plain`
with `nosniff`, `max-age=300`, a preflight refused with 403), optional faults on either host (`--fault data:429:60:20`: a rate
limit from the 60th second for 20 s), then a visitor's cold visit through them (`run_web.ps1 -BaseUrl`). It speaks HTTP/1.1, as the
local server does; a stand-in that speaks HTTP/2, as a real host does, gave the same marks. What it cannot measure is the real host's own
speed, rate limits and cache: that needs the pushed data. Measured with it (Shipping, 50 Mbit/s, 40 ms): the page reloads once under its
worker (1.1 s), the first view at 53.5 s and Ada complete at 94.3 s, 391 data responses from the second origin and no retry; with the data host
answering 429 for 15 s the worker backs off and the preset completes 14 s later (`Docs/REVIEW1_FIXES.md`, V6).

## 8. D0 proof (spike stage, Chrome 157, muted and off-screen, `run_page.py --stop-on "MWH_SPIKE DONE"`)

(The spike, `MwhSpikeSubsystem`, was removed in cycle 5: the runs below are of the D0 stage's own build; a commit of that time remakes it.)

The spike loads about 124 MB of loose model files and evaluates the face. Every run below printed the same result, which is the
correctness check: `MWH_SPIKE evaluate ... checksum=21749847.460401`, with the same four vertices. No run logged a failed range
read (`range read ... failed`, `read from the file`) or an abort. Bytes are the serve.py log's sums up to the console's
`MWH_SPIKE DONE`. Nothing was fetched after it in the 10 s each run stayed open.

| Run | MiB to DONE | Responses | DONE, s after navigation |
|---|---:|---:|---:|
| stock `sw.js`, serve.py with `.br` (Brotli) | 231.3 / 217.3 (two runs) | 67 / 62 | 18.7 / 21.3 |
| stock `sw.js`, no `.br` (a host without Content-Encoding, like GitHub) | 392.4 | 54 | 24.8 |
| on demand, 95 MiB parts, deflate blocks, cold | 170.7 | 103 | 32.5 on a busy moment (earlier runs: 18.6, 22.0) |
| same, second visit (warm) | **0.5** (page files only) | 18 | 14.1 |
| on demand, forced 8 MiB parts + packs below 1 MiB | 170.7 | 113 | 19.4 |
| on demand, 95 MiB parts, no compression (module in 3 parts) | 350.3 | 105 | 15.9 |
| on demand + recorded start-up set | 170.7 | 80 | 19.5 |
| on demand, page and data on two origins (raw-host stand-in, preflights refused) | 170.7 (0.5 page + 170.2 data) | 103 | 19.0 |
| same, page host without COOP/COEP (isolation fallback, `--inject-isolation`) | 170.8 (0.6 page + 170.2 data) | 106 | 24.8 |

- **Only what is read is fetched.**
  - The 40.4 MB `MetaWebHuman-Wasm.ucas` cost 12.0 MB and the 9.3 MB `.pak` 6.1 MB, by range. The stock worker downloads both
    whole at start.
  - The unread 65 MB `body_model.dna`, the 28 MB `skin_model.binary` and 15 other files cost nothing.
  - The worker's own count: 367 blocks fetched; 77 read ahead, all 77 read since.
- **Parts.** In the 8 MiB build, 7 files are split, among them the module, the `.ucas` and the `.pak`; 27 small files are packed.
  The worker logged 10 runs that each joined two parts (the module, the raw `.pca`, the deflated `hf_variants.binary`), for
  example:
  `NET .../geo_and_bindpose.pca blocks 13-21 (9437184 stored bytes) <- geo_and_bindpose.pca.p001 5242880-8388607 + geo_and_bindpose.pca.p002 0-6291455`.
  The server log has the matching requests: 12 pairs where one request ends a part and the next starts the following part
  within 2 s (`report`; the two extra pairs are reads of the `.ucas` on both sides of a part boundary). Same checksum.
- **Timing** varies a lot between identical runs (stock: 18.7 and 21.3 s; the same cold on-demand
  build: 18.6, 22.0 and 32.5 s), so the table shows no time win or loss locally.
  - On a real link the bytes decide: at 50 Mbit/s, 392 MB is about 63 s, 171 MB about 27 s.
  - One local cost is real: engine init's first container reads wait for their own requests, where stock had them prefetched.
    The start-up set removes much of that wait: engine init took 1.8-2.4 s with it, 3.0-4.6 s without it, 1.6-2.0 s for
    stock and 1.2-1.5 s on the warm visit.
  - READY itself moves with the spike. Its CPU-heavy Init starts at map load, and when its reads are fast (warm visit,
    start-up set) it delays the first frame.

To reproduce, from a packaged stage `<stage>`:

```text
python -I Tools/web_publish.py build --stage <stage> --out <pub>
python -I <engine>/Engine/Platforms/Wasm/Build/Tools/web/serve.py --root <pub> --port <port> --log-json <run>/serve.jsonl
PROBE_CHROME=<chrome.exe> <venv python> -I <engine>/Engine/Platforms/Wasm/Build/Tools/web/run_page.py \
    --url http://127.0.0.1:<port>/index.html?harness=1 --out <run> --stop-on "MWH_SPIKE DONE" --chrome-arg=--mute-audio
python -I Tools/web_publish.py report --log <run>/serve.jsonl --root <pub> --console <run>/console.log --until "MWH_SPIKE DONE"
node Web/test_sw_ondemand.mjs [--published <pub> --stage <stage>]
```

The unit test runs the worker against a mock service worker global, Cache Storage and data host: 63 checks of the range to
block to part mapping, covering aligned parts, parts cut inside a block, packs, compressed blocks and 150 random ranges. Other
checks cover that nothing loads at any prefetch message, caching in memory and in Cache Storage across worker restarts,
read-ahead and its bounds, the start-up record and set, 416 and suffix ranges, a corrupt block (retried, never stored, 502), a
host that ignores ranges, network and 404 failures, data on another origin, and a deploy with a bound page. With `--published`
it reads every file of a real build through the worker, whole and at random ranges, against the stage's own bytes (1,567 checks
each on the 8 MiB build and on the start-up-set build).

## 9. Limits, and what needs engine changes

- **The 20 s batch deadline is the engine's.** The worker answers a range with only its own blocks, typically 1-16 MiB, so a
  batch settles in seconds on any normal link. On a link of a few hundred kbit/s, a batch of 16 large reads could still pass
  20 s and switch the engine to whole-file reads for the visit. Only an engine change (a longer or adaptive `RangeDeadlineMs`,
  or no session-wide fallback) removes that.
- **No compiled-code cache of the module.** The stock worker routes the module through the HTTP cache so Chrome keeps its
  compiled code. A module assembled from blocks has no such entry, so every visit compiles it again (0.4 s on the warm visit
  here). Keeping
  that needs the module served whole and uncompressed from the page's own origin, plus the stock page's `__ue/http-copy` record,
  or an engine page change that compiles from a cacheable URL of the worker's choice.
- **Reserved keys.** `late` and `br` in `wasm-cache.json` are "reserved" for UAT (`PageContract.md`). The tool rewrites them in
  the published copy only, so the stock page's download bar counts the start-up module instead of the whole build. A
  first-class "on demand" tag in UAT and the page would make that unnecessary.
- **Per-container boot cost.** Each container is mounted at boot (its `.utoc` read, its `.pak` index, its size probe), and each
  `late` one gets its own fetch backend. Keep containers few (chapter 2). Mounting on demand would be an engine change.
- **Whole-file readers.** A read that asks for a whole file (`LoadFileToArray`) fetches all of it. Partial reads of large loose
  files would be app-side work, not delivery.
- Small reads (16 KiB at most) are not CRC-checked. Only the previous build's layout is kept for open tabs across a deploy. The
  raw host's rate limits for many range requests are not measured (85 data requests per cold visit here).
- Browsers: `DecompressionStream('deflate-raw')` needs Chrome 103, Firefox 113 or Safari 16.4 and later; on others, build with
  `--compress none`. A build with zstd files needs neither: the decoder is JavaScript in the worker. It costs the worker's thread
  about 13 ms a 1 MiB block (79 MiB/s as the worker itself counted it in a cold visit, Docs/SIZE_ROUND.md 5.4): the worker does nothing else while a block decodes, and with no link limit the decoding is 3 s of the first view.
  Since cycle 8 the WebAssembly decoder does it in about a tenth of that.
