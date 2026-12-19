#include <clientscript/cscr_variable.h>
#include <clientscript/cscr_vm.h>
#include <android/log.h>
#include <universal/com_memory.h>
#include <clientscript/cscr_parsetree.h>

namespace bo1::engine {
void InitServerVm() {
    constexpr auto inst = SCRIPTINSTANCE_SERVER;
    Scr_InitVariables(inst);
    Scr_Init(inst);
#ifndef NDEBUG
    const int mark = Hunk_SetMark();
    int firstValue = 1, replacement = 2;
    const char* key = "android/hunk_test";
    Hunk_SetDataForFile(0, key, &firstValue, [](int n) -> void* { return Hunk_Alloc(n, "VM test", 7); });
    bool valid = Hunk_FindDataForFile(0, "Android/Hunk_Test") == &firstValue;
    Hunk_OverrideDataForFile(0, key, &replacement);
    valid = valid && Hunk_FindDataForFile(0, key) == &replacement;
    Hunk_ClearToMark(mark);
    if (!valid || Hunk_FindDataForFile(0, key))
        __android_log_assert("Hunk", "BO1-ENG", "File index check failed");
    __android_log_print(ANDROID_LOG_INFO, "BO1-ENG", "Hunk file index OK");
    // Exercise chained 64 KiB parse arenas, including release and reuse.
    for (int pass = 0; pass < 2; ++pass) {
        Scr_InitAllocNode(inst);
        auto* first = Scr_AllocNode(inst, 4);
        first->stringValue = 123;
        for (int i = 0; i < 4096; ++i) {
            auto* next = Scr_AllocNode(inst, 4);
            next->stringValue = 456;
        }
        if (first->stringValue != 123)
            __android_log_assert("Scr_AllocNode", "BO1-ENG", "Parse arena overlap");
        Scr_ShutdownAllocNode(inst);
    }
    __android_log_print(ANDROID_LOG_INFO, "BO1-ENG", "Scr_AllocNode chained arenas OK");
#endif
    const auto& vm = gScrVmPub[inst];
    const auto& vars = gScrVarPub[inst];
    if (!vars.bInited || !gScrVarGlob[inst].variableList || !vars.tempVariable ||
        vm.top != vm.stack || vm.function_count || vm.inparamcount || vm.outparamcount) {
        __android_log_assert("Scr_Init", "BO1-ENG", "Invalid initial VM state");
    }
    __android_log_print(ANDROID_LOG_INFO, "BO1-ENG", "Scr_Init server OK tempVariable=%u stack=0",
                        static_cast<unsigned>(vars.tempVariable));
}

void InitClientVm() {
    constexpr auto inst = SCRIPTINSTANCE_CLIENT;
    if (gScrVarPub[inst].bInited) return;
    Scr_InitVariables(inst);
    Scr_Init(inst);
    const auto& vars = gScrVarPub[inst];
    __android_log_print(ANDROID_LOG_INFO, "BO1-ENG",
                        "[CSC-VM] Scr_Init client OK bInited=%d tempVariable=%u",
                        int(vars.bInited), static_cast<unsigned>(vars.tempVariable));
}
}

#ifndef NDEBUG
#include <clientscript/cscr_compiler.h>
#include <clientscript/cscr_parser.h>
#include <clientscript/cscr_stringlist.h>
#include <cstdio>
using _iobuf = FILE;
#include <clientscript/cscr_yacc.h>

namespace bo1::engine {
void CheckServerSyntax(const char* path, const char* source) {
    constexpr auto inst = SCRIPTINSTANCE_SERVER;
    auto& vars = gScrVarPub[inst];
    auto& compiler = gScrCompilePub[inst];
    auto& parser = gScrParserPub[inst];
    if (!vars.bInited || vars.evaluate || vars.error_message || compiler.script_loading) return;
    const auto oldFile = parser.scriptfilename;
    const auto oldInput = compiler.in_ptr;
    const auto oldBuffer = compiler.parseBuf;
    // Capture diagnostic errors instead of dropping the map during the syntax test.
    vars.evaluate = 1;
    Scr_InitAllocNode(inst);
    parser.scriptfilename = path;
    compiler.in_ptr = "+";
    compiler.parseBuf = source;
    sval_u tree{};
    constexpr unsigned char probeUser = 0x80;
    ScriptParse(inst, &tree, probeUser);
    const bool ok = tree.node && !vars.error_message;
    __android_log_print(ok ? ANDROID_LOG_INFO : ANDROID_LOG_ERROR, "BO1-ENG",
        "[GSC] ScriptParse %s ok=%d %s", path, int(ok), vars.error_message ? vars.error_message : "");
    Scr_ShutdownAllocNode(inst);
    SL_ShutdownSystem(inst, probeUser);
    compiler.in_ptr = oldInput;
    compiler.parseBuf = oldBuffer;
    parser.scriptfilename = oldFile;
    Scr_ClearErrorMessage(inst);
    vars.evaluate = 0;
}
}
#endif
