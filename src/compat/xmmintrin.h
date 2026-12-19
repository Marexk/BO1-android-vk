#pragma once
#include <cmath>

// Shim minimo para intrinsecos x86 SSE en headers de BO1 (ARMv7a, alineacion 16B como x86)
struct alignas(16) __m128  { float f[4]; };
struct alignas(16) __m128i { int   i[4]; };
struct alignas(8)  __m64   { int   i[2]; };

static inline __m128 _mm_set_ss(float x) {
    __m128 r{};
    r.f[0] = x;
    return r;
}

static inline int _mm_cvtss_si32(__m128 v) {
    return static_cast<int>(std::lrintf(v.f[0]));
}

static inline int _mm_cvttss_si32(__m128 v) {
    return static_cast<int>(v.f[0]);
}
