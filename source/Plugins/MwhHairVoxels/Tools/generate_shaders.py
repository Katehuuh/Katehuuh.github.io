"""Generates MwhHairVoxels' voxel scatter shader from the engine's own hair voxel shader.

The engine rasterizes hair strands into its voxel page texture with atomics on that 3D texture
(Engine/Shaders/Private/HairStrands/HairStrandsVoxelRasterCompute.usf). Shading languages without texture atomics
(WGSL) cannot express that, so the plugin runs the same raster with the atomics aimed at a storage buffer and copies the
buffer into the page texture afterwards. The raster itself stays Epic's code: this script reads it from the engine
install it is given and writes a patched copy next to the plugin's own shaders. The copy is never committed.

What changes in the copy, and nothing else:
  - includes become absolute virtual paths (the copy does not live in /Engine/Private/HairStrands);
  - in the strand raster (SHADER_RASTERCOMPUTE) and in the opaque depth injection (SHADER_INJECTOPAQUE_VIRTUALVOXEL):
    the output `RWTexture3D<uint> OutPageTexture` becomes `RWStructuredBuffer<uint> OutVoxelBuffer`, and each
    `Interlocked*(OutPageTexture[VoxelPageCoord], x)` becomes `Interlocked*(OutVoxelBuffer[<linear index>], x)`,
    the linear index being that of the same texel in the page texture.
Every edit must match exactly the number of times stated below, or the script stops: a changed engine shader is
reported, never patched by guess.

The plugin's pre-build step runs it on every build of a target that has the plugin (MwhHairVoxels.uplugin).

Usage: python generate_shaders.py --engine <engine root> [--out <folder>] [--check]
  --check   writes nothing; exit code 1 if the generated file is missing or out of date
"""
import argparse
import hashlib
import re
import sys
from pathlib import Path

SOURCE = "Engine/Shaders/Private/HairStrands/HairStrandsVoxelRasterCompute.usf"
SOURCE_VIRTUAL_DIR = "/Engine/Private/HairStrands"
RENDERER_SOURCE = "Engine/Source/Runtime/Renderer/Private/HairStrands/HairStrandsVoxelization.cpp"
OUTPUT_NAME = "HairVoxelScatter.usf"

# The thread group size the engine builds its per-page indirect dispatch arguments for (voxels of a page in X, allocated
# pages in Z). The plugin's injection and resolve passes are dispatched with those arguments, so its C++
# (MwhHairVoxelsPasses.cpp, PageGroupSize) must use the same numbers.
ENGINE_PAGE_GROUP_SIZE = r"GHairVoxel_GroupSize_NumVoxelPerPage_1_NumAllocatedPage\(\s*64u\s*,\s*0u\s*,\s*16u\s*\)"

# The strands' minimum radius follows the hair's visibility sample count through this table, and the web is held at 4
# samples in this function: the plugin's strand width correction (MwhHairVoxelsPasses.cpp, SubPixelSize and
# UpdateStrandWidth; r.MwhHairVoxels.StrandSamples) repeats both.
UTILS_SOURCE = "Engine/Source/Runtime/Renderer/Private/HairStrands/HairStrandsUtils.cpp"
ENGINE_SUB_PIXEL_SIZE = (r"case 1:\s*Scale = 1\.f;\s*break;\s*case 2:\s*Scale = 8\.f / 16\.f;\s*break;\s*"
	r"case 4:\s*Scale = 8\.f / 16\.f;\s*break;\s*case 8:\s*Scale = 4\.f / 16\.f;\s*break;")
VISIBILITY_SOURCE = "Engine/Source/Runtime/Renderer/Private/HairStrands/HairStrandsVisibility.cpp"
ENGINE_WEB_SAMPLES = r"if \(IsWebGPUShaderPlatform\(InPlatform\)\)\s*\{\s*return GHairVisibilityMSAA_MaxSamplePerPixel <= 1 \? 1 : 4;\s*\}"

# Index of a page texture texel in the buffer: the texel's linear index in the texture (x, then y, then z). Both patched
# sections declare the two parameters it reads.
PRELUDE = """
// MwhHairVoxels: the buffer holds one uint per texel of the voxel page texture's first mip, in the texture's own order
#define MWH_VOXEL_INDEX(VoxelPageCoord) CoordToIndex(uint3(VoxelPageCoord), VirtualVoxelParams_PageCountResolution * VirtualVoxelParams_PageResolution, 0)

"""
PRELUDE_ANCHOR = "#define GLOBAL_PAGE_COUNTER_INDEX 0"

DECLARATION = (r"^RWTexture3D<uint>[ \t]+OutPageTexture;[ \t]*$", "RWStructuredBuffer<uint> OutVoxelBuffer;")
# (section start, section end, [(pattern, replacement, expected count)])
SECTIONS = [
	("#if SHADER_RASTERCOMPUTE", "#endif // SHADER_RASTERCOMPUTE", [
		(DECLARATION[0], DECLARATION[1], 1),
		(r"InterlockedAdd\(OutPageTexture\[VoxelPageCoord\], RawData\);", "InterlockedAdd(OutVoxelBuffer[MWH_VOXEL_INDEX(VoxelPageCoord)], RawData);", 1),
		(r"InterlockedOr\(OutPageTexture\[VoxelPageCoord\], VOXEL_CAST_NO_SHADOW_MASK\);", "InterlockedOr(OutVoxelBuffer[MWH_VOXEL_INDEX(VoxelPageCoord)], VOXEL_CAST_NO_SHADOW_MASK);", 1),
	]),
	("#if SHADER_INJECTOPAQUE_VIRTUALVOXEL", "#endif // SHADER_INJECTOPAQUE_VIRTUALVOXEL", [
		(DECLARATION[0], DECLARATION[1], 1),
		(r"InterlockedOr\(OutPageTexture\[VoxelPageCoord\], VOXEL_OPAQUE_ADD\);", "InterlockedOr(OutVoxelBuffer[MWH_VOXEL_INDEX(VoxelPageCoord)], VOXEL_OPAQUE_ADD);", 1),
	]),
]


class PatchError(Exception):
	pass


def absolute_includes(text: str) -> str:
	"""`#include "../Common.ush"` -> `#include "/Engine/Private/Common.ush"` (relative to the engine file's own folder)."""
	def repl(m: re.Match) -> str:
		path = m.group(2)
		if path.startswith("/"):
			return m.group(0)
		parts = SOURCE_VIRTUAL_DIR.strip("/").split("/")
		for piece in path.split("/"):
			if piece == "..":
				parts.pop()
			elif piece != ".":
				parts.append(piece)
		return f'{m.group(1)}"/{"/".join(parts)}"'
	return re.sub(r'^([ \t]*#include[ \t]+)"([^"]+)"', repl, text, flags=re.MULTILINE)


def patch_section(text: str, start: str, end: str, edits) -> str:
	if text.count(start) != 1 or text.count(end) != 1:
		raise PatchError(f"section markers '{start}' ... '{end}': expected one of each, found {text.count(start)} and {text.count(end)}")
	a = text.index(start)
	b = text.index(end, a)
	body = text[a:b]
	for pattern, replacement, count in edits:
		body, n = re.subn(pattern, lambda _m, r=replacement: r, body, flags=re.MULTILINE)
		if n != count:
			raise PatchError(f"in {start}: '{pattern}' matched {n} time(s), expected {count}")
	if "OutPageTexture" in body:
		raise PatchError(f"in {start}: a use of OutPageTexture is left after patching")
	if re.search(r"Interlocked\w+\(\s*(?!OutVoxelBuffer\[)", body):
		raise PatchError(f"in {start}: an atomic on something other than OutVoxelBuffer is left after patching")
	return text[:a] + body + text[b:]


def generate(engine: Path) -> str:
	# (the engine root, or its Engine folder as the build tool names it)
	if not (engine / SOURCE).exists() and (engine.parent / SOURCE).exists():
		engine = engine.parent
	source = engine / SOURCE
	raw = source.read_bytes()
	text = raw.decode("utf-8-sig").replace("\r\n", "\n")
	renderer = (engine / RENDERER_SOURCE).read_text(encoding="utf-8-sig", errors="replace")
	if not re.search(ENGINE_PAGE_GROUP_SIZE, renderer):
		raise PatchError(f"{RENDERER_SOURCE}: the per-page dispatch group size is no longer (64, 0, 16); update the plugin's PageGroupSize and this check")
	# (the strand width correction's two engine facts; a web platform that is no longer held at 4 samples needs no correction)
	utils = (engine / UTILS_SOURCE).read_text(encoding="utf-8-sig", errors="replace")
	if not re.search(ENGINE_SUB_PIXEL_SIZE, utils):
		raise PatchError(f"{UTILS_SOURCE}: SampleCountToSubPixelSize is no longer 1, 8/16, 8/16, 4/16 for 1, 2, 4, 8 samples; update the plugin's SubPixelSize and this check")
	visibility = (engine / VISIBILITY_SOURCE).read_text(encoding="utf-8-sig", errors="replace")
	if not re.search(ENGINE_WEB_SAMPLES, visibility):
		raise PatchError(f"{VISIBILITY_SOURCE}: GetMaxSamplePerPixel no longer holds the web at 4 samples as the plugin's UpdateStrandWidth expects; update it and this check")
	text = absolute_includes(text)
	if text.count(PRELUDE_ANCHOR) != 1:
		raise PatchError(f"anchor '{PRELUDE_ANCHOR}' found {text.count(PRELUDE_ANCHOR)} times, expected 1")
	text = text.replace(PRELUDE_ANCHOR, PRELUDE.lstrip("\n") + PRELUDE_ANCHOR)
	for start, end, edits in SECTIONS:
		text = patch_section(text, start, end, edits)
	header = (
		"// GENERATED FILE: do not edit, do not commit.\n"
		f"// Made by MwhHairVoxels/Tools/generate_shaders.py from {SOURCE}\n"
		f"// (sha1 {hashlib.sha1(raw).hexdigest()}): Epic's hair voxel raster with its texture atomics aimed at a storage buffer.\n"
		"// The source is Epic Games' and stays under the Unreal Engine EULA.\n\n"
	)
	return header + text


def main() -> int:
	ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
	ap.add_argument("--engine", required=True, help="engine root (the folder that holds Engine/), or that Engine folder")
	ap.add_argument("--out", default=str(Path(__file__).resolve().parent.parent / "Shaders" / "Private" / "Generated"))
	ap.add_argument("--check", action="store_true")
	a = ap.parse_args()
	try:
		text = generate(Path(a.engine))
	except (PatchError, OSError) as e:
		print(f"generate_shaders: {e}", file=sys.stderr)
		return 2
	out = Path(a.out) / OUTPUT_NAME
	current = out.read_text(encoding="utf-8") if out.exists() else None
	if current == text:
		print(f"generate_shaders: {out} is up to date")
		return 0
	if a.check:
		print(f"generate_shaders: {out} is {'missing' if current is None else 'out of date'}", file=sys.stderr)
		return 1
	out.parent.mkdir(parents=True, exist_ok=True)
	out.write_text(text, encoding="utf-8", newline="\n")
	print(f"generate_shaders: wrote {out}")
	return 0


if __name__ == "__main__":
	sys.exit(main())
