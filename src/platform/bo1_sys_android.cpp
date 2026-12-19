#include <setjmp.h>
// Capa POSIX/Android permanente del motor BO1 (usada por Fases 1, 2, 3 y 4)
// Provee TLS (Sys_GetValue/Sys_SetValue), locks, memoria Hunk, logging y utilidades de sistema.

#include <universal/dvar.h>
#include <universal/com_math.h>
#include <universal/com_memory.h>
#include <universal/mem_userhunk.h>
#include <universal/q_shared.h>
#include <qcommon/cm_load.h>
#include <qcommon/cm_load_obj.h>
#include <qcommon/cm_trace.h>
#include <qcommon/common.h>
#include <qcommon/threads.h>
#include <win32/win_common.h>
#include <clientscript/cscr_stringlist.h>

#include <android/log.h>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include <unistd.h>

#define SYS_LOGI(...) __android_log_print(ANDROID_LOG_INFO,  "BO1-SYS", __VA_ARGS__)
#define SYS_LOGW(...) __android_log_print(ANDROID_LOG_WARN,  "BO1-SYS", __VA_ARGS__)
#define SYS_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "BO1-SYS", __VA_ARGS__)

extern TraceThreadInfo g_traceThreadInfo[15];

namespace {

// TLS por hilo para Sys_GetValue / Sys_SetValue (va_info en slot 1, traceThreadInfo en slot 3, etc.)
struct ThreadLocalSlots {
    jmp_buf errorJump{};
    void* values[32]{};
    alignas(16) unsigned char vaInfoBuf[16384]{}; // buffer para va_info_t de q_shared.cpp
    bool initialized = false;
};

thread_local ThreadLocalSlots t_tls{};

void EnsureTlsInit() {
    if (!t_tls.initialized) {
        t_tls.initialized = true;
        t_tls.values[2] = &t_tls.errorJump;
        t_tls.values[1] = t_tls.vaInfoBuf;        // TLS va_info para q_shared.cpp::va()
        t_tls.values[3] = &g_traceThreadInfo[0];  // TLS TraceThreadInfo para cm_trace.cpp!
    }
}

std::recursive_mutex g_critSections[64];
std::mutex g_fastLockMtx;

} // namespace

// =============================================================================
// TLS, hilos y sincronizacion (reemplaza win32/win_syscon + threads_win32)
// =============================================================================
void* __cdecl Sys_GetValue(int valueIndex) {
    EnsureTlsInit();
    if (valueIndex < 0 || valueIndex >= 32) return nullptr;
    return t_tls.values[valueIndex];
}

void __cdecl Sys_SetValue(int valueIndex, void* data) {
    EnsureTlsInit();
    if (valueIndex < 0 || valueIndex >= 32) return;
    t_tls.values[valueIndex] = data;
}

bool __cdecl Sys_IsMainThread()     { return true; }
bool __cdecl Sys_IsServerThread()   { return false; }
bool __cdecl Sys_IsRenderThread()   { return false; }
bool __cdecl Sys_IsDatabaseThread() { return false; }

void __cdecl Sys_LockWrite(FastCriticalSection* /*critSect*/)   { g_fastLockMtx.lock(); }
void __cdecl Sys_UnlockWrite(FastCriticalSection* /*critSect*/) { g_fastLockMtx.unlock(); }

void __cdecl Sys_EnterCriticalSection(CriticalSection critSect) {
    g_critSections[static_cast<unsigned>(critSect) % 64].lock();
}
void __cdecl Sys_LeaveCriticalSection(CriticalSection critSect) {
    g_critSections[static_cast<unsigned>(critSect) % 64].unlock();
}

void __cdecl NET_Sleep(unsigned int msec) {
    if (msec > 0) usleep(msec * 1000u);
}

void __cdecl Sys_SnapVector(float* v) {
    if (!v) return;
    v[0] = std::floor(v[0] + 0.5f);
    v[1] = std::floor(v[1] + 0.5f);
    v[2] = std::floor(v[2] + 0.5f);
}

void Sys_Error(char* error, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, error);
    std::vsnprintf(buf, sizeof(buf), error ? error : "Sys_Error", ap);
    va_end(ap);
    SYS_LOGE("Sys_Error: %s", buf);
}

// =============================================================================
// Logging de consola BO1 -> Android logcat
// =============================================================================
void Com_PrintError(int /*channel*/, const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt ? fmt : "", ap);
    va_end(ap);
    SYS_LOGE("%s", buf);
}

void Com_PrintWarning(int /*channel*/, const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt ? fmt : "", ap);
    va_end(ap);
    SYS_LOGW("%s", buf);
}

void Com_DPrintf(int /*channel*/, const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt ? fmt : "", ap);
    va_end(ap);
    SYS_LOGI("[D] %s", buf);
}

void __cdecl Com_PrintMessage(int /*channel*/, char* msg, int /*error*/) {
    if (msg && msg[0]) SYS_LOGI("%s", msg);
}

bool __cdecl Com_LogFileOpen() { return false; }

__attribute__((weak)) int __cdecl Com_HashString(const char* fname, int len) {
    if (!fname) return 0;
    int hash = 0;
    for (int i = 0; fname[i] && (len <= 0 || i < len); ++i) {
        int c = std::tolower(static_cast<unsigned char>(fname[i]));
        if (c == '\\') c = '/';
        hash += c * (i + 119);
    }
    hash = (hash ^ (hash >> 10) ^ (hash >> 20));
    return hash;
}

__attribute__((weak)) int __cdecl StringTable_HashString(const char* string) {
    return Com_HashString(string, 0);
}

// =============================================================================
// Memoria Hunk ligera sobre POSIX malloc/posix_memalign (sin reservar 256 MB fijos en 32-bit)
// =============================================================================
void AndroidInitHunk();
void AndroidFreeTempHigh(char*) { Hunk_ClearTempMemoryHigh(); }

char* __cdecl CopyString(char* in, const char* /*name*/, int /*type*/, scriptInstance_t /*inst*/) {
    if (!in) return nullptr;
    size_t n = std::strlen(in) + 1;
    char* out = static_cast<char*>(std::malloc(n));
    if (out) std::memcpy(out, in, n);
    return out;
}

void __cdecl FreeString(const char* str, int /*type*/, scriptInstance_t /*inst*/) {
    std::free(const_cast<char*>(str));
}

// =============================================================================
// Matematicas reales (QuatMultiply, RotatePoint) y CM_InitBoxHull
// =============================================================================
__attribute__((weak)) void __cdecl QuatMultiply(const float* in1, const float* in2, float* out) {
    float r[4];
    r[0] = in1[3] * in2[0] + in1[0] * in2[3] + in1[1] * in2[2] - in1[2] * in2[1];
    r[1] = in1[3] * in2[1] - in1[0] * in2[2] + in1[1] * in2[3] + in1[2] * in2[0];
    r[2] = in1[3] * in2[2] + in1[0] * in2[1] - in1[1] * in2[0] + in1[2] * in2[3];
    r[3] = in1[3] * in2[3] - in1[0] * in2[0] - in1[1] * in2[1] - in1[2] * in2[2];
    std::memcpy(out, r, sizeof(r));
}

void __cdecl RotatePoint(float* point, const float (*mat)[3]) {
    float t[3] = { point[0], point[1], point[2] };
    point[0] = t[0] * mat[0][0] + t[1] * mat[0][1] + t[2] * mat[0][2];
    point[1] = t[0] * mat[1][0] + t[1] * mat[1][1] + t[2] * mat[1][2];
    point[2] = t[0] * mat[2][0] + t[1] * mat[2][1] + t[2] * mat[2][2];
}

// CM_InitBoxHull ahora viene directamente de engine/qcommon/cm_load_obj.cpp en libbo1_local_game.a!

#include <jni.h>
#include <clientscript/cscr_stringlist.h>

// Only used on allocator failure until cscr_variable and cscr_vm are linked.
void Android_Scr_DumpScriptThreads(scriptInstance_t inst) {
    SYS_LOGW("No VM thread dump available for instance %d", int(inst));
}
void Android_Scr_DumpScriptVariablesDefault(scriptInstance_t inst) {
    SYS_LOGW("No VM variable dump available for instance %d", int(inst));
}
void Android_Scr_TerminalError(const char* error, scriptInstance_t inst) {
    __android_log_assert("script memory", "BO1-SYS", "instance %d: %s", int(inst), error);
}

static bool CheckScriptStrings(scriptInstance_t inst) {
    char sample[] = "bo1_android_sl_probe";
    const auto id = SL_GetString(sample, 0, inst);
    if (!id) return false;
    const auto second = SL_GetString(sample, 0, inst);
    if (!second) return false;
    SL_RemoveRefToString(inst, second);
    const char* value = SL_ConvertToString(id, inst);
    const bool ok = id == second && value && !std::strcmp(value, sample);
    SL_RemoveRefToString(inst, id);
    SYS_LOGI("SL probe inst=%d id=%u ok=%d", int(inst), id, int(ok));
    return ok;
}

// Initialize before Java can start either the render thread or the map loader.
extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM*, void*) {
    AndroidInitHunk();
    SL_Init(SCRIPTINSTANCE_SERVER);
    SL_Init(SCRIPTINSTANCE_CLIENT);
    if (!CheckScriptStrings(SCRIPTINSTANCE_SERVER) || !CheckScriptStrings(SCRIPTINSTANCE_CLIENT)) return JNI_ERR;
    return JNI_VERSION_1_6;
}

char* Z_TryVirtualAlloc(int size, const char*, int) {
    return size > 0 ? static_cast<char*>(std::calloc(1, size)) : nullptr;
}
char* Z_VirtualAlloc(int size, const char* name, int type) {
    char* p = Z_TryVirtualAlloc(size, name, type);
    if (!p) __android_log_assert("Z_VirtualAlloc", "BO1-SYS", "Allocation failed: %d", size);
    return p;
}


// ARMv7 user hunks use 4 KiB offsets. Android maps the full reservation up front.
#include <sys/mman.h>
#include <unistd.h>
#include <unordered_map>
namespace {
std::mutex reservationMutex;
std::unordered_map<void*, size_t> reservations;
}
void* Z_VirtualReserve(int size) {
    if (size <= 0) __android_log_assert("size", "BO1-SYS", "Invalid reservation: %d", size);
    void* ptr = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (ptr == MAP_FAILED) __android_log_assert("mmap", "BO1-SYS", "Cannot reserve %d", size);
    std::lock_guard<std::mutex> guard(reservationMutex);
    reservations.emplace(ptr, size);
    return ptr;
}
void Z_VirtualCommit(char*, int, int) {} // demand-paged by mmap
void Z_VirtualDecommit(char* ptr, int size, int) {
    if (size <= 0) return;
    const long page = sysconf(_SC_PAGESIZE);
    if (page <= 0 || uintptr_t(ptr) % page || size % page || madvise(ptr, size, MADV_DONTNEED))
        std::memset(ptr, 0, size);
}
void Z_VirtualFree(void* ptr, int) {
    std::lock_guard<std::mutex> guard(reservationMutex);
    const auto it = reservations.find(ptr);
    if (it == reservations.end()) { std::free(ptr); return; }
    munmap(ptr, it->second);
    reservations.erase(it);
}

// PC memory profiler is not running on Android.
void track_userhunk_alloc(int, int, const char*, int) {}
void track_userhunk_free(void*) {}
void track_userhunk_freerange(void*, unsigned int) {}

// PC Monkey automation is unavailable; compiler diagnostics go to logcat.
void Monkey_GrabComPrints(bool) {}
void Monkey_Error(const char* message) {
    // The VM calls Monkey_Error(NULL) after every opcode to feed the PC debugger.
    // Android has no debugger, so logging the NULL calls floods logcat (~40k lines/s).
    if (message && message[0]) SYS_LOGW("Script compiler: %s", message);
}

