#pragma once

// =============================================================================
// Capa de compatibilidad MSVC/Win32 (32-bit) -> Android Clang (armeabi-v7a)
// Mantiene sizeof(void*) == 4 para deserializacion directa de FastFiles (.ff)
// =============================================================================

#include <cstdint>
#include <cstddef>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <ctime>
#include <new>
#include <unistd.h>
#include <sched.h>

#include "Windows.h"
#include "xmmintrin.h"

static_assert(sizeof(void*) == 4,
    "bo1-android-vk prototipo requiere punteros de 32 bits (armeabi-v7a) para FastFiles BO1.");

#if !defined(_WIN32)
    // Evitar colision entre stdlib.h `long random(void)` y BO1 `double random()`
    #define random bo1_random

    // Convenciones de llamada MSVC -> vacias en ARM Clang
    #ifndef __cdecl
        #define __cdecl
    #endif
    #ifndef __stdcall
        #define __stdcall
    #endif
    #ifndef __fastcall
        #define __fastcall
    #endif
    #ifndef __thiscall
        #define __thiscall
    #endif
    #ifndef __forceinline
        #define __forceinline inline __attribute__((always_inline))
    #endif
    #ifndef __inline
        #define __inline inline
    #endif
    // NOTA: NO redefinir __declspec(x); con -fms-extensions Clang soporta __declspec(align(N)) nativamente!

    #if !defined(_MSC_EXTENSIONS)
        #define __int8  char
        #define __int16 short
        #define __int32 int
        #define __int64 long long
    #endif

    // Breakpoint de depuracion MSVC -> ARM trap
    #ifndef __debugbreak
        #define __debugbreak() __builtin_trap()
    #endif

    // Funciones C de MSVC mapeadas a POSIX
    #ifndef _stricmp
        #define _stricmp strcasecmp
    #endif
    #ifndef _strnicmp
        #define _strnicmp strncasecmp
    #endif
    #ifndef _vsnprintf
        #define _vsnprintf vsnprintf
    #endif
    #ifndef _snprintf
        #define _snprintf snprintf
    #endif
    #ifndef _atoi64
        #define _atoi64(s) strtoll((s), nullptr, 10)
    #endif

    static inline long long _time64(long long* out) {
        time_t now = time(nullptr);
        if (out) *out = static_cast<long long>(now);
        return static_cast<long long>(now);
    }
    static inline struct tm* _localtime64(const long long* t) {
        time_t tt = t ? static_cast<time_t>(*t) : time(nullptr);
        return localtime(&tt);
    }
    static inline struct tm* _gmtime64(const long long* t) {
        time_t tt = t ? static_cast<time_t>(*t) : time(nullptr);
        return gmtime(&tt);
    }

    template <typename T, typename U>
    static inline auto min(T a, U b) -> decltype(a < b ? a : b) { return a < b ? a : b; }
    template <typename T, typename U>
    static inline auto max(T a, U b) -> decltype(a > b ? a : b) { return a > b ? a : b; }

    #include <cstdarg>
    static inline void bo1_va_copy_compat(va_list& dst, va_list& src) { __builtin_va_copy(dst, src); }
    static inline void bo1_va_copy_compat(char*& dst, va_list&)       { dst = nullptr; }
    #undef va_copy
    #define va_copy(d, s) bo1_va_copy_compat((d), (s))

    // Macros que q_shared.h define bajo #ifdef WIN32
    #ifndef ID_INLINE
        #define ID_INLINE inline
    #endif
    #ifndef MAC_STATIC
        #define MAC_STATIC
    #endif
    #ifndef PITCH
        #define PITCH 0
        #define YAW   1
        #define ROLL  2
    #endif
    #ifndef PATH_SEP
        #define PATH_SEP '/'
    #endif
    #ifndef LittleShort
        #define LittleShort(x) (x)
        #define LittleLong(x)  (x)
        #define LittleFloat(x) (x)
    #endif
    #ifndef CPUSTRING
        #define CPUSTRING "android-armv7a"
    #endif
    #ifndef ARRAY_COUNT
        #define ARRAY_COUNT(x) (sizeof(x) / sizeof((x)[0]))
    #endif

    // Intrinsecos x86 usados por universal/profile.h
    static inline unsigned long __readfsdword(unsigned long /*offset*/) {
        return static_cast<unsigned long>(gettid());
    }
    static inline unsigned long long __rdtsc() {
        struct timespec ts{};
        clock_gettime(CLOCK_MONOTONIC, &ts);
        return static_cast<unsigned long long>(ts.tv_sec) * 1000000000ULL +
               static_cast<unsigned long long>(ts.tv_nsec);
    }
    static inline unsigned char _BitScanReverse(unsigned int* index, unsigned int mask) {
        if (!mask) return 0;
        *index = 31u - static_cast<unsigned int>(__builtin_clz(mask));
        return 1;
    }
    static inline unsigned char _BitScanForward(unsigned int* index, unsigned int mask) {
        if (!mask) return 0;
        *index = static_cast<unsigned int>(__builtin_ctz(mask));
        return 1;
    }
    static inline void _mm_prefetch(const char* p, int /*hint*/) {
        __builtin_prefetch(p);
    }

    // Sobrecargas adicionales para int / unsigned int (long es builtin con -fms-extensions)
    static inline int _InterlockedExchangeAdd(volatile int* v, int add) {
        return __sync_fetch_and_add(v, add);
    }
    static inline unsigned int _InterlockedExchangeAdd(volatile unsigned int* v, unsigned int add) {
        return __sync_fetch_and_add(v, add);
    }
    static inline unsigned int _InterlockedCompareExchange(volatile unsigned int* dest, unsigned int exch, unsigned int comp) {
        return __sync_val_compare_and_swap(dest, comp, exch);
    }
    static inline int _InterlockedCompareExchange(volatile int* dest, int exch, int comp) {
        return __sync_val_compare_and_swap(dest, comp, exch);
    }
    static inline unsigned int _InterlockedIncrement(volatile unsigned int* v) {
        return __sync_add_and_fetch(v, 1);
    }
    static inline unsigned int _InterlockedDecrement(volatile unsigned int* v) {
        return __sync_sub_and_fetch(v, 1);
    }
    static inline int _InterlockedIncrement(volatile int* v) {
        return __sync_add_and_fetch(v, 1);
    }
    static inline int _InterlockedDecrement(volatile int* v) {
        return __sync_sub_and_fetch(v, 1);
    }
    static inline void* InterlockedExchangePointer(void* volatile* target, void* value) {
        return __sync_lock_test_and_set(target, value);
    }
    static inline void* InterlockedCompareExchangePointer(void* volatile* dest, void* exch, void* comp) {
        return __sync_val_compare_and_swap(dest, comp, exch);
    }
    static inline LONG InterlockedIncrement(volatile LONG* v) {
        return __sync_add_and_fetch(v, 1);
    }
    static inline LONG InterlockedDecrement(volatile LONG* v) {
        return __sync_sub_and_fetch(v, 1);
    }
    static inline LONG InterlockedExchange(volatile LONG* dest, LONG val) {
        return __sync_lock_test_and_set(dest, val);
    }
    static inline LONG InterlockedCompareExchange(volatile LONG* dest, LONG exch, LONG comp) {
        return __sync_val_compare_and_swap(dest, comp, exch);
    }
    static inline LONG InterlockedExchangeAdd(volatile LONG* v, LONG add) {
        return __sync_fetch_and_add(v, add);
    }
    static inline void MemoryBarrier() {
        __sync_synchronize();
    }
    static inline void _ReadWriteBarrier() {
        __sync_synchronize();
    }
    static inline DWORD GetCurrentThreadId() {
        return static_cast<DWORD>(gettid());
    }
    static inline BOOL SwitchToThread() {
        sched_yield();
        return TRUE;
    }
#endif

#if defined(BO1_ENGINE_COMPAT)
    // Incluir assertive.h original una vez y hacer iassert variadico (phys_local.h en Clang)
    #include <universal/assertive.h>
    #undef iassert
    #define iassert(...) ((void)0)
    #undef vassert
    #define vassert(...) ((void)0)
#endif
