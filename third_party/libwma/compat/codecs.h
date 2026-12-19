#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <inttypes.h>

#ifndef ROCKBOX_LITTLE_ENDIAN
#define ROCKBOX_LITTLE_ENDIAN 1
#endif

#ifndef IBSS_ATTR
#define IBSS_ATTR
#endif
#ifndef ICODE_ATTR
#define ICODE_ATTR
#endif
#ifndef ICONST_ATTR
#define ICONST_ATTR
#endif
#ifndef IDATA_ATTR
#define IDATA_ATTR
#endif
#ifndef MEM_ALIGN_ATTR
#define MEM_ALIGN_ATTR __attribute__((aligned(16)))
#endif
#ifndef LIKELY
#define LIKELY(x) __builtin_expect(!!(x), 1)
#endif
#ifndef UNLIKELY
#define UNLIKELY(x) __builtin_expect(!!(x), 0)
#endif
#ifndef DEBUGF
#define DEBUGF(...) ((void)0)
#endif
#ifndef LOGF
#define LOGF(...) ((void)0)
#endif
#ifndef MIN
#define MIN(a, b) (((a) < (b)) ? (a) : (b))
#endif
#ifndef MAX
#define MAX(a, b) (((a) > (b)) ? (a) : (b))
#endif
#ifndef UNUSED
#define UNUSED(x) ((void)(x))
#endif

typedef int32_t fixed32;
typedef int64_t fixed64;

static inline uint32_t swap32(uint32_t x) { return __builtin_bswap32(x); }
static inline int av_log2(unsigned int v) { return v ? (31 - __builtin_clz(v)) : 0; }
#define BO1_HAS_FIXMUL32B 1
static inline fixed32 fixmul32b(fixed32 x, fixed32 y) {
    return (fixed32)(((int64_t)x * (int64_t)y) >> 31);
}

static inline void* codec_malloc(size_t sz) { return malloc(sz ? sz : 16); }
static inline void* codec_calloc(size_t n, size_t sz) { return calloc(n ? n : 1, sz ? sz : 16); }
static inline void  codec_free(void* p) { free(p); }
