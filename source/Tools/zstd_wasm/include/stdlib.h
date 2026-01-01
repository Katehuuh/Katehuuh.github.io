#pragma once
#include <stddef.h>
// (never called: the decoder's state is static, ZSTD_initStaticDCtx)
static inline void* malloc(size_t n) { (void)n; return 0; }
static inline void* calloc(size_t n, size_t m) { (void)n; (void)m; return 0; }
static inline void free(void* p) { (void)p; }
