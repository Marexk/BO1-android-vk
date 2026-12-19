// Isolated FastFile-only VM test. These adapters must not be used to launch a game.
#include <clientscript/cscr_variable.h>
#include <clientscript/cscr_vm.h>
#include <clientscript/cscr_main.h>
#include <clientscript/cscr_compiler.h>
#include <universal/com_memory.h>
#include <universal/profile.h>
#include <universal/dvar.h>
#include <android/log.h>
#include <mutex>
#include <clientscript/cscr_stringlist.h>
#define VMLOG(...) __android_log_print(ANDROID_LOG_INFO, "BO1-GSC", __VA_ARGS__)

extern const dvar_s* com_sv_running;
bool FS_ModStackActive() { return false; }
int FS_ModStackNames(char (*)[64], int) { return 0; }
int FS_FOpenFileRead(const char*, int* file) { if (file) *file = 0; return -1; }
unsigned FS_Read(unsigned char*, unsigned, int) { return 0; }
void ReplaceString(const char** slot, char* input, const char* name, int type, scriptInstance_t inst) {
    auto* copy = CopyString(input, name, type, inst);
    if (*slot) FreeString(*slot, type, inst);
    *slot = copy;
}
void CL_ConsolePrint(int, int, const char* text, int, int, int) { VMLOG("%s", text); }

// PC profiling, automated headless tests and remote debugging are disabled.
unsigned long long g_svProfBuiltinTicks[SVPROF_MAX_BUILTINS]{};
unsigned int g_svProfBuiltinCalls[SVPROF_MAX_BUILTINS]{};
bool g_scrSPTraceEnabled = false;
void Scr_SP_BuildCodePosMap(scriptInstance_t) {}
void G_SP_MeasureFields(scriptInstance_t) {}
void G_SP_HeadlessRoundFields(scriptInstance_t) {}
void GScr_ModScriptPerfFields(scriptInstance_t) {}
void G_SP_MeasureNotify(scriptInstance_t, unsigned, unsigned, const VariableValue*) {}
void G_SP_HeadlessRoundNotify(scriptInstance_t, unsigned, unsigned) {}
void Scr_SP_TraceThread(scriptInstance_t, unsigned, const char*, const char*, unsigned) {}
bool Scr_SP_ReportRuntimeError(scriptInstance_t, const char*, const char* msg) {
    VMLOG("runtime error: %s", msg ? msg : "unknown");
    return false;
}
int Sys_IsRemoteDebugServer() { return 0; }
int Sys_UpdateDebugSocket() { return 0; }
int Sys_ReadDebugSocketInt() { return 0; }
char* Sys_ReadDebugSocketString() { return nullptr; }
void Sys_WriteDebugSocketInt(int) {}
void Sys_WriteDebugSocketString(char*) {}
void Sys_WriteDebugSocketMessageType(unsigned char) {}
void Sys_EndWriteDebugSocket() {}
void Sys_FlushDebugSocketData() {}
void Sys_AckDebugSocket() {}

// The alias script uses only VM opcodes. Reject any dependency on game bindings.
static thread_local bool unsupported;
static void Missing(const char* name) {
    unsupported = true;
    VMLOG("unavailable game binding: %s", name ? name : "?");
}
using Function = void(*)();
using Method = void(*)(scr_entref_t);
void Scr_AddStruct();
void Scr_DistanceSquared();
Function Scr_GetFunction(const char** name, int* type) {
    *type = 0;
    if (!std::strcmp(*name, "spawnstruct")) { *name = "spawnstruct"; return &Scr_AddStruct; }
    if (!std::strcmp(*name, "distancesquared")) { *name = "distancesquared"; return &Scr_DistanceSquared; }
    Missing(*name);
    return nullptr;
}
Method Scr_GetMethod(const char** n, int*) { Missing(*n); return nullptr; }
Function CScr_GetFunction(const char** n, int*) { Missing(*n); return nullptr; }
Method CScr_GetMethod(const char** n, int*) { Missing(*n); return nullptr; }
void Scr_GetObjectField(unsigned, unsigned, unsigned) { Missing("get field"); }
int Scr_SetObjectField(unsigned, unsigned, unsigned) { Missing("set field"); return 0; }
void CScr_GetObjectField(unsigned, unsigned, int, unsigned) { Missing("client get field"); }
int CScr_SetObjectField(unsigned, unsigned, int, unsigned) { Missing("client set field"); return 0; }

static thread_local unsigned returnedSize;
static thread_local bool matched;
static thread_local unsigned structId;
void AndroidObserveThreadResult(scriptInstance_t inst) {
    const auto* value = gScrVmPub[inst].top;
    if (value->type == VAR_POINTER && GetObjectType(inst, value->u.pointerValue) == VAR_OBJECT) {
        structId = value->u.pointerValue;
        return;
    }
    if (value->type == VAR_POINTER && GetObjectType(inst, value->u.pointerValue) == VAR_ARRAY)
        returnedSize = GetArraySize(inst, value->u.pointerValue);
    if (returnedSize != 4) return;
    for (unsigned i = 0; i < returnedSize; ++i) {
        const auto id = FindArrayVariable(inst, value->u.pointerValue, i);
        if (!id || GetValueType(inst, id) != VAR_STRING) return;
        const char* text = SL_ConvertToString(GetVariableValueAddress(inst, id)->u.stringValue, inst);
        if (!text || std::strcmp(text, i ? "c_ger_honorguard_body2" : "c_ger_honorguard_body1")) return;
    }
    matched = true;
}

namespace bo1::engine {
void RunAliasScript() {
    static std::once_flag once;
    std::call_once(once, [] {
        constexpr auto inst = SCRIPTINSTANCE_SERVER;
        char path[] = "xmodelalias/c_ger_honorguard_zomb_bodyalias";
        if (!gScrVarPub[inst].bInited || gScrVarPub[inst].timeArrayId) return;

        VMLOG("begin %s", path);
        Scr_BeginLoadScripts(inst, 1);
        const auto loaded = Scr_LoadScript(inst, path);
        const auto handle = loaded ? Scr_GetFunctionHandle(inst, path, "main") : 0;
        VMLOG("compiled file=%u handle=%d bytes=%u", loaded, handle, gScrCompilePub[inst].programLen);
        char structs[] = "codescripts/struct";
        auto file = Scr_LoadScript(inst, structs);
        auto init = file ? Scr_GetFunctionHandle(inst, structs, "initstructs") : 0;
        auto create = file ? Scr_GetFunctionHandle(inst, structs, "createstruct") : 0;
        auto find = file ? Scr_GetFunctionHandle(inst, structs, "findstruct") : 0;
        VMLOG("struct file=%u init=%d create=%d find=%d", file, init, create, find);
        char origin[] = "origin";
        const auto originIndex = SL_GetCanonicalString(inst, origin);
        Scr_PostCompileScripts(inst);
        Scr_EndLoadScripts(inst);
        Scr_EndLoadAnimTrees(inst);
        if (!handle || unsupported) { Scr_FreeScripts(inst, 1); return; }
        Scr_InitSystem(inst, 1);
        Scr_SetLoading(1, inst);
        Scr_AllocGameVariable(inst);
        Scr_SetLoading(0, inst);
        bool roundTrip = false;
        if (init && create && find) {
            auto initThread = Scr_ExecThread(inst, init, 0);
            if (initThread) Scr_FreeThread(initThread, inst);
            auto createThread = Scr_ExecThread(inst, create, 0);
            if (createThread) Scr_FreeThread(createThread, inst);
            VMLOG("InitStructs thread=%u CreateStruct thread=%u object=%u", initThread, createThread, structId);
            if (structId && originIndex) {
                const unsigned expected = structId;
                float position[] = {4.0f, 8.0f, 16.0f};
                Scr_AddVector(position, inst);
                Scr_SetStructField(expected, originIndex, inst);
                structId = 0;
                Scr_AddVector(position, inst);
                const auto hit = Scr_ExecThread(inst, find, 1);
                if (hit) Scr_FreeThread(hit, inst);
                const bool found = hit && structId == expected;
                structId = 0;
                position[0] += 10.0f;
                Scr_AddVector(position, inst);
                const auto miss = Scr_ExecThread(inst, find, 1);
                if (miss) Scr_FreeThread(miss, inst);
                roundTrip = found && miss && !structId;
                VMLOG("FindStruct hit=%d miss=%d", int(found), int(miss && !structId));
            }
        }
        auto thread = Scr_ExecThread(inst, handle, 0);
        if (thread) Scr_FreeThread(thread, inst);
        bool ok = roundTrip && matched && thread && !unsupported && returnedSize == 4 && !gScrVarPub[inst].error_message
                  && gScrVmPub[inst].top == gScrVmPub[inst].stack;
        Scr_ShutdownSystem(inst, 1, 1);
        Scr_FreeScripts(inst, 1);
        ok = ok && !gScrVarPub[inst].gameId && !gScrVarPub[inst].timeArrayId && !gScrVarPub[inst].programBuffer;
        VMLOG("executed thread=%u array=%u ok=%d", thread, returnedSize, int(ok));
    });
}
}
void Sys_WriteDebugSocketData(unsigned char*, int) {}
int ConDrawInput_CompareStrings(const char** a, const char** b) { return strcasecmp(*a, *b); }
