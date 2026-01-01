# The page's data worker's zstd decoder: zstd 1.5.7's own decompressor, the byte planes and the CRC as one small WebAssembly module (decoder.c), written into
# Web\sw_ondemand.js between the quotes of its line ZSTD_WASM. Only needed again for another zstd release or another decoder.c: the module lies in the worker as base64.
# Usage: Tools\zstd_wasm\build.ps1 -Zstd <unpacked zstd-1.5.7 release, https://github.com/facebook/zstd/releases> -Llvm <emsdk>\upstream\bin [-Check]
#   -Check: builds and says whether the worker holds the same module, writes nothing
param([Parameter(Mandatory = $true)][string]$Zstd, [Parameter(Mandatory = $true)][string]$Llvm, [switch]$Check)
$ErrorActionPreference = 'Stop'
$lib = Join-Path (Resolve-Path $Zstd).Path 'lib'
$worker = Join-Path (Split-Path (Split-Path $PSScriptRoot)) 'Web\sw_ondemand.js'
$out = Join-Path ([IO.Path]::GetTempPath()) "mwh_zstd_$PID.wasm"
$sources = 'decompress\zstd_decompress.c', 'decompress\zstd_decompress_block.c', 'decompress\huf_decompress.c', 'decompress\zstd_ddict.c', 'common\entropy_common.c',
	'common\fse_decompress.c', 'common\error_private.c', 'common\zstd_common.c', 'common\xxhash.c' | ForEach-Object { Join-Path $lib $_ }
# (-Oz with one Huffman and one sequence decoder: 32 KB; -O3 with all of them is 69 KB and no faster on 1 MiB blocks)
& (Join-Path $Llvm 'clang.exe') --target=wasm32 -Oz -flto -msimd128 -mbulk-memory -mbulk-memory-opt -ffreestanding -nostdlib "-I$PSScriptRoot\include" "-I$lib" `
	-DHUF_FORCE_DECOMPRESS_X1=1 -DZSTD_FORCE_DECOMPRESS_SEQUENCES_SHORT=1 -DZSTD_DISABLE_ASM=1 -DXXH_NAMESPACE=ZSTD_ -DZSTD_LEGACY_SUPPORT=0 -DZSTD_STRIP_ERROR_STRINGS=1 -DDEBUGLEVEL=0 `
	'-Wl,--no-entry,--strip-all,--lto-O2,--initial-memory=1048576,-z,stack-size=65536' -o $out (Join-Path $PSScriptRoot 'decoder.c') $sources
if ($LASTEXITCODE -ne 0) { throw "clang failed ($LASTEXITCODE)" }
$bytes = [IO.File]::ReadAllBytes($out)
Remove-Item $out -Force
$text = [IO.File]::ReadAllText($worker)
$mark = "const ZSTD_WASM = '"
$from = $text.IndexOf($mark)
if ($from -lt 0) { throw "$worker has no line that starts with $mark" }
$from += $mark.Length
$to = $text.IndexOf("'", $from)
$new = [Convert]::ToBase64String($bytes)
if ($text.Substring($from, $to - $from) -eq $new) { "zstd_wasm: the worker holds this module ($($bytes.Length) bytes)"; exit 0 }
if ($Check) { "zstd_wasm: the worker holds ANOTHER module than this build makes ($($bytes.Length) bytes)"; exit 1 }
[IO.File]::WriteAllText($worker, $text.Substring(0, $from) + $new + $text.Substring($to))
"zstd_wasm: $($bytes.Length) bytes written into $worker"
