// The page's data worker decodes its blocks with this (Web/sw_ondemand.js): zstd's own decoder, the byte planes put back, and the CRC, in one small
// WebAssembly module without a runtime. build.ps1 makes it and writes it into the worker. No allocator: the caller lays the buffers out from heap_base().
#include <stddef.h>
#include <stdint.h>
#include <wasm_simd128.h>
#define ZSTD_STATIC_LINKING_ONLY
#include "zstd.h"

extern unsigned char __heap_base;
static ZSTD_DCtx* Ctx;
_Alignas(16) static unsigned char Workspace[200 * 1024];
static uint32_t Crc[8][256];

__attribute__((export_name("heap_base"))) unsigned char* heap_base(void) { return (unsigned char*)(((uintptr_t)&__heap_base + 63) & ~(uintptr_t)63); }

// 0: ready; else the workspace is too small for this build of the library
__attribute__((export_name("init"))) int init(void)
{
	for (uint32_t i = 0; i < 256; ++i) { uint32_t c = i; for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; Crc[0][i] = c; }
	for (uint32_t i = 0; i < 256; ++i) for (int t = 1; t < 8; ++t) Crc[t][i] = (Crc[t - 1][i] >> 8) ^ Crc[0][Crc[t - 1][i] & 255];
	Ctx = ZSTD_initStaticDCtx(Workspace, sizeof(Workspace));
	return Ctx ? 0 : 1;
}

// the size written, or a number above 0x80000000 (an error, or a frame of another size than the block's)
__attribute__((export_name("decode"))) uint32_t decode(const unsigned char* src, uint32_t num, unsigned char* dst, uint32_t own)
{
	const size_t r = ZSTD_decompressDCtx(Ctx, dst, own, src, num);
	return ZSTD_isError(r) || r != own ? 0xFFFFFFFFu : (uint32_t)r;
}

// planes: all first bytes of the n-byte units, then all second ones and so on, then the rest that does not fill a unit
__attribute__((export_name("unshuffle"))) void unshuffle(const unsigned char* planes, unsigned char* out, uint32_t num, uint32_t n)
{
	const uint32_t units = num / n;
	uint32_t i = 0;
	if (n == 4)
	{
		const unsigned char *a = planes, *b = a + units, *c = b + units, *d = c + units;
		for (; i + 16 <= units; i += 16)
		{
			const v128_t A = wasm_v128_load(a + i), B = wasm_v128_load(b + i), C = wasm_v128_load(c + i), D = wasm_v128_load(d + i);
			const v128_t lo = wasm_i8x16_shuffle(A, B, 0, 16, 1, 17, 2, 18, 3, 19, 4, 20, 5, 21, 6, 22, 7, 23), hi = wasm_i8x16_shuffle(A, B, 8, 24, 9, 25, 10, 26, 11, 27, 12, 28, 13, 29, 14, 30, 15, 31);
			const v128_t lo2 = wasm_i8x16_shuffle(C, D, 0, 16, 1, 17, 2, 18, 3, 19, 4, 20, 5, 21, 6, 22, 7, 23), hi2 = wasm_i8x16_shuffle(C, D, 8, 24, 9, 25, 10, 26, 11, 27, 12, 28, 13, 29, 14, 30, 15, 31);
			unsigned char* o = out + i * 4;
			wasm_v128_store(o, wasm_i16x8_shuffle(lo, lo2, 0, 8, 1, 9, 2, 10, 3, 11)); wasm_v128_store(o + 16, wasm_i16x8_shuffle(lo, lo2, 4, 12, 5, 13, 6, 14, 7, 15));
			wasm_v128_store(o + 32, wasm_i16x8_shuffle(hi, hi2, 0, 8, 1, 9, 2, 10, 3, 11)); wasm_v128_store(o + 48, wasm_i16x8_shuffle(hi, hi2, 4, 12, 5, 13, 6, 14, 7, 15));
		}
	}
	for (; i < units; ++i) for (uint32_t k = 0; k < n; ++k) out[i * n + k] = planes[k * units + i];
	for (uint32_t r = units * n; r < num; ++r) out[r] = planes[r];
}

__attribute__((export_name("crc32"))) uint32_t crc32(const unsigned char* p, uint32_t num)
{
	uint32_t c = 0xFFFFFFFFu;
	for (; num >= 8; num -= 8, p += 8)
	{
		uint32_t lo, hi;
		__builtin_memcpy(&lo, p, 4); __builtin_memcpy(&hi, p + 4, 4);
		lo ^= c;
		c = Crc[7][lo & 255] ^ Crc[6][(lo >> 8) & 255] ^ Crc[5][(lo >> 16) & 255] ^ Crc[4][lo >> 24] ^ Crc[3][hi & 255] ^ Crc[2][(hi >> 8) & 255] ^ Crc[1][(hi >> 16) & 255] ^ Crc[0][hi >> 24];
	}
	while (num--) c = Crc[0][(c ^ *p++) & 255] ^ (c >> 8);
	return ~c;
}

// the library's calls of the C library (the bulk-memory instructions)
void* memcpy(void* d, const void* s, size_t n) { return __builtin_wasm_memory_copy(0, 0, d, s, n), d; }
void* memmove(void* d, const void* s, size_t n) { return __builtin_wasm_memory_copy(0, 0, d, s, n), d; }
void* memset(void* d, int v, size_t n) { return __builtin_wasm_memory_fill(0, d, v, n), d; }
