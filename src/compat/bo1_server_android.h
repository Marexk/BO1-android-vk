#pragma once
#include "bo1_android_compat.h"
#include <Windows.h>
#include <time.h>
#include <errno.h>
struct IDirect3DTexture9;
struct IDirect3DDevice9;
using LPDIRECT3DTEXTURE9 = IDirect3DTexture9*;
using LPDIRECT3DDEVICE9 = IDirect3DDevice9*;
inline int QueryPerformanceFrequency(LARGE_INTEGER* value) {
    value->QuadPart = 1000000000LL;
    return 1;
}
inline int QueryPerformanceCounter(LARGE_INTEGER* value) {
    timespec ts{};
    if (clock_gettime(CLOCK_MONOTONIC, &ts)) return 0;
    value->QuadPart = ts.tv_sec * 1000000000LL + ts.tv_nsec;
    return 1;
}
inline void Sleep(unsigned ms) {
    timespec ts{static_cast<time_t>(ms/1000), static_cast<long>(ms%1000)*1000000L};
    while (nanosleep(&ts, &ts) && errno == EINTR) {}
}
inline unsigned AndroidExchange(volatile unsigned* p, unsigned v) {
    return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST);
}
#define _strlwr I_strlwr
#include <pthread.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <sys/stat.h>
using _iobuf = FILE;
using SRWLOCK = pthread_rwlock_t;
#define SRWLOCK_INIT PTHREAD_RWLOCK_INITIALIZER
inline void AcquireSRWLockExclusive(SRWLOCK* p) { pthread_rwlock_wrlock(p); }
inline void AcquireSRWLockShared(SRWLOCK* p) { pthread_rwlock_rdlock(p); }
inline void ReleaseSRWLockExclusive(SRWLOCK* p) { pthread_rwlock_unlock(p); }
inline void ReleaseSRWLockShared(SRWLOCK* p) { pthread_rwlock_unlock(p); }
template<class T, size_t N> constexpr size_t _countof(T(&)[N]) { return N; }
#define ARRAYSIZE(x) _countof(x)
#define _TRUNCATE ((size_t)-1)
#define strtok_s strtok_r
#define sscanf_s sscanf
template<size_t N, class... Args>
int sprintf_s(char (&out)[N], const char* format, Args... args) {
    return snprintf(out, N, format, args...);
}
template<size_t N> int strcpy_s(char (&out)[N], const char* src) {
    if (strlen(src) >= N) { out[0] = 0; return ERANGE; }
    strcpy(out, src);
    return 0;
}
template<size_t N> int strncpy_s(char (&out)[N], const char* src, size_t count) {
    const size_t len = strnlen(src, count < N ? count : N);
    const size_t n = len < N ? len : N-1;
    memcpy(out, src, n);
    out[n] = 0;
    return len >= N ? ERANGE : 0;
}
template<size_t N> char* _itoa(int value, char (&out)[N], int base) {
    if (base != 10) return nullptr;
    snprintf(out, N, "%d", value);
    return out;
}
inline int fopen_s(FILE** file, const char* path, const char* mode) {
    *file = fopen(path, mode);
    return *file ? 0 : errno;
}
inline void ExitProcess(int code) { std::exit(code); }
template<class... Args>
int sprintf_s(char* out, size_t size, const char* format, Args... args) {
    const int n = snprintf(out, size, format, args...);
    if (n < 0 || static_cast<size_t>(n) >= size) {
        if (size) out[0] = 0;
        return -1;
    }
    return n;
}
