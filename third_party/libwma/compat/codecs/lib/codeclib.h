#pragma once

#include <codecs.h>

/* Rockbox codeclib minimal shim for standalone Android NDK compilation */
#ifndef TRUE
#define TRUE 1
#endif
#ifndef FALSE
#define FALSE 0
#endif

#ifndef CI_API_STUB
#define CI_API_STUB
typedef struct {
    void (*yield)(void);
    void* (*memset)(void*, int, size_t);
    void* (*memcpy)(void*, const void*, size_t);
} rb_codec_api_stub_t;
static inline void rb_yield_noop(void) {}
static const rb_codec_api_stub_t g_rb_ci_stub = { rb_yield_noop, memset, memcpy };
#define ci (&g_rb_ci_stub)
#endif

#ifndef swap16
static inline uint16_t swap16(uint16_t v) { return __builtin_bswap16(v); }
#endif
#ifndef betoh32
#define betoh32(x) __builtin_bswap32(x)
#endif
#ifndef letoh32
#define letoh32(x) (x)
#endif
#ifndef betoh16
#define betoh16(x) __builtin_bswap16(x)
#endif
#ifndef letoh16
#define letoh16(x) (x)
#endif
