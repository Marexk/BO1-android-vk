#pragma once
#include <Windows.h>
#include <stdio.h>
#include <sys/stat.h>
struct IUnknown;
using tagPOINT = POINT;
inline char* GetCommandLineA() { static char empty[] = ""; return empty; }
inline int GetFileAttributesA(const char* path) {
    struct stat info{};
    return stat(path, &info) ? -1 : (S_ISDIR(info.st_mode) ? 16 : 128);
}
// The Android FastFile reader owns a FILE*. Only OPEN_EXISTING + GENERIC_READ.
inline HANDLE CreateFileA(const char* path, DWORD access, DWORD, void*, DWORD mode, DWORD, HANDLE) {
    if (mode != 3 || access != 0x80000000u) return (HANDLE)-1;
    FILE* file = fopen(path, "rb");
    return file ? file : (HANDLE)-1;
}
inline DWORD GetFileSize(HANDLE file, DWORD* high) {
    struct stat64 info{};
    if (fstat64(fileno(static_cast<FILE*>(file)), &info)) return (DWORD)-1;
    if (high) *high = static_cast<DWORD>(info.st_size >> 32);
    return static_cast<DWORD>(info.st_size);
}
inline int CloseHandle(HANDLE file) { return fclose(static_cast<FILE*>(file)) == 0; }
inline int ReadFile(HANDLE file, void* dest, DWORD size, DWORD* count, void*) {
    auto* stream = static_cast<FILE*>(file);
    *count = fread(dest, 1, size, stream);
    return !ferror(stream);
}
// CSV export is disabled for read-only assets.
inline int DeleteFileA(const char*) { return 0; }
inline int WriteFile(HANDLE, const void*, DWORD, DWORD* count, void*) { *count = 0; return 0; }
#include <setjmp.h>
#include <string.h>
#define _strdup strdup
#define _setjmp(slot) setjmp(*reinterpret_cast<jmp_buf*>(slot))
template<size_t N> inline char* _itoa(int value, char (&buf)[N], int base) {
    if (base != 10) return nullptr;
    snprintf(buf, N, "%d", value);
    return buf;
}
#define rename(from, to) (-1)
