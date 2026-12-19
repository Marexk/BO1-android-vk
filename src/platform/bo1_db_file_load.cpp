// Port POSIX/Android de engine/database/db_file_load.cpp
// Soporta tanto IWffu100 (zlib estandar BO1 PC) como IWffr100 (raw sin compresion, usado por vel.gg)
// Reutiliza intactos db_auth.cpp, db_memory.cpp, db_stream.cpp, db_stream_load.cpp, db_load.cpp y db_assetnames.cpp

#include <database/db_file_load.h>
#include <database/db_auth.h>
#include <database/db_registry.h>
#include <database/db_memory.h>
#include <database/db_stream.h>
#include <database/db_stream_load.h>
#include <database/db_load.h>
#include <universal/assertive.h>
#include <qcommon/common.h>
#include <tl/tl_system.h>
#include <win32/win_shared.h>

#include <cstdio>
#include <cstring>
#include <algorithm>

volatile int g_totalSize = 0;
volatile unsigned int g_loadedSize = 0;
volatile unsigned int g_loadingAssets = 0;
volatile int g_totalExternalBytes = 0;
volatile unsigned int g_loadedExternalBytes = 0;
volatile int g_totalStreamBytes = 0;
int g_trackLoadProgress = 0;
bool g_minimumFastFileLoaded = false;
int g_totalWait = 0;

XAssetList *varXAssetList = nullptr;
XAssetList g_varXAssetList{};
DB_LoadData g_load{};

extern int g_dbTopAssetType;

namespace {
bool s_isRawFastFile = false;
} // namespace

double __cdecl DB_GetLoadedFraction() {
    if (!g_totalSize) return 0.0;
    double totalBytes = (double)g_totalSize * 262144.0;
    double loadedBytes = (double)g_loadedSize * 262144.0;
    if (loadedBytes > totalBytes) loadedBytes = totalBytes;
    if (g_loadedSize >= (unsigned int)g_totalSize) return 1.0;
    return (float)(loadedBytes / totalBytes);
}

bool __cdecl DB_FinishedLoadingAssets() {
    return g_loadingAssets == 0;
}

void __cdecl DB_ResetZoneSize(int trackLoadProgress) {
    g_totalSize = 0;
    g_loadedSize = 0;
    g_totalExternalBytes = 0;
    g_loadedExternalBytes = 0;
    g_totalStreamBytes = 0;
    g_trackLoadProgress = trackLoadProgress;
}

bool __cdecl DB_IsMinimumFastFileLoaded() {
    return g_minimumFastFileLoaded;
}

void __cdecl DB_ResetMinimumFastFileLoaded() {
    g_minimumFastFileLoaded = false;
}

void __cdecl DB_CancelLoadXFile() {
    if (g_load.compressBufferStart) {
        if (!s_isRawFastFile) {
            DB_AuthLoad_InflateEnd(&g_load.stream);
        }
        if (g_load.f) {
            std::fclose(static_cast<FILE*>(g_load.f));
            g_load.f = nullptr;
        }
        g_load.compressBufferStart = nullptr;
        g_load.compressBufferEnd = nullptr;
        s_isRawFastFile = false;
    }
}

signed __int32 DB_WaitXFileStage() {
    if (g_load.outstandingReads > 0) {
        --g_load.outstandingReads;
    }
    return (signed __int32)_InterlockedExchangeAdd(&g_loadedSize, 1u);
}

void __cdecl DB_LoadedExternalData(unsigned int size) {
    _InterlockedExchangeAdd(&g_loadedExternalBytes, size);
}

int __cdecl DB_ReadData() {
    if (!g_load.f) return 0;
    FILE* fp = static_cast<FILE*>(g_load.f);
    const size_t cap = static_cast<size_t>(g_load.compressBufferEnd - g_load.compressBufferStart);
    const size_t nread = std::fread(g_load.compressBufferStart, 1, cap, fp);
    if (nread == 0) return 0;
    g_load.stream.next_in = g_load.compressBufferStart;
    g_load.stream.avail_in = static_cast<uInt>(nread);
    ++g_load.outstandingReads;
    return 1;
}

void DB_ReadXFileStage() {
    if (g_load.f && g_load.stream.avail_in == 0) {
        DB_ReadData();
    }
}

void __cdecl DB_LoadXFileSetSize(int size) {
    g_load.deflateRemainingFileSize = size;
}

static bool DB_RefillDeflateBuffer() {
    if (s_isRawFastFile) {
        FILE* fp = static_cast<FILE*>(g_load.f);
        size_t want = sizeof(g_load.deflateBuffer);
        if (g_load.deflateRemainingFileSize > 0 &&
            static_cast<size_t>(g_load.deflateRemainingFileSize) < want) {
            want = static_cast<size_t>(g_load.deflateRemainingFileSize);
        }
        size_t got = 0;
        // Primero vaciar cualquier byte pendiente en stream.next_in
        if (g_load.stream.avail_in > 0) {
            const size_t take = std::min<size_t>(want, g_load.stream.avail_in);
            std::memcpy(g_load.deflateBuffer, g_load.stream.next_in, take);
            g_load.stream.next_in += take;
            g_load.stream.avail_in -= static_cast<uInt>(take);
            got += take;
        }
        if (got < want && fp) {
            const size_t nread = std::fread(g_load.deflateBuffer + got, 1, want - got, fp);
            got += nread;
        }
        if (got == 0) return false;
        g_load.deflateBufferPos = 0;
        // Guardar fin valido usando deflateRemainingFileSize? Mejor leer exacto en DB_LoadXFileData
        return true;
    }
    return false;
}

void __cdecl DB_LoadXFileData(unsigned __int8 *pos, int size) {
    if (size <= 0) return;

    if (s_isRawFastFile) {
        int remaining = size;
        unsigned __int8* dst = pos;
        FILE* fp = static_cast<FILE*>(g_load.f);

        // Si quedan bytes sin consumir en el buffer de lectura inicial
        if (g_load.stream.avail_in > 0) {
            const int take = std::min<int>(remaining, static_cast<int>(g_load.stream.avail_in));
            std::memcpy(dst, g_load.stream.next_in, take);
            g_load.stream.next_in += take;
            g_load.stream.avail_in -= static_cast<uInt>(take);
            dst += take;
            remaining -= take;
        }

        if (remaining > 0) {
            const size_t nread = std::fread(dst, 1, static_cast<size_t>(remaining), fp);
            if (static_cast<int>(nread) != remaining) {
                DB_CancelLoadXFile();
                Com_Error(ERR_DROP, "Fastfile raw '%s' truncado (esperados %d, leidos %d)",
                          g_load.filename, remaining, static_cast<int>(nread));
                return;
            }
        }
        g_load.deflateRemainingFileSize -= size;
        return;
    }

    // Ruta IWffu100: descompresion streaming con el zlib original del motor
    g_load.stream.next_out = pos;
    g_load.stream.avail_out = static_cast<uInt>(size);

    while (g_load.stream.avail_out > 0) {
        if (g_load.stream.avail_in == 0) {
            if (!DB_ReadData()) {
                DB_CancelLoadXFile();
                Com_Error(ERR_DROP, "Fastfile '%s' EOF inesperado durante inflate", g_load.filename);
                return;
            }
        }
        const int err = DB_AuthLoad_Inflate(&g_load.stream, Z_NO_FLUSH);
        if (err != Z_OK && err != Z_STREAM_END) {
            DB_CancelLoadXFile();
            Com_Error(ERR_DROP, "Fastfile '%s' corrupto o ilegible (zlib err %i)", g_load.filename, err);
            return;
        }
        if (err == Z_STREAM_END && g_load.stream.avail_out > 0) {
            DB_CancelLoadXFile();
            Com_Error(ERR_DROP, "Fastfile '%s' termino antes de leer %d bytes", g_load.filename, size);
            return;
        }
    }
    g_load.deflateRemainingFileSize -= size;
}

unsigned __int8 *__cdecl DB_LoadXFileDataNullTerminated(unsigned __int8 *pos) {
    unsigned __int8 *origPos = pos;
    do {
        DB_LoadXFileData(pos, 1);
    } while (*pos++);
    return reinterpret_cast<unsigned __int8*>(static_cast<uintptr_t>(pos - origPos));
}

void __cdecl DB_LoadXFileInternal() {
    char magic[8] = {};
    unsigned int version = 0;
    XFile file{};

    g_totalWait = 0;
    s_isRawFastFile = false;

    if (!DB_ReadData() || g_load.stream.avail_in < 12) {
        DB_CancelLoadXFile();
        Com_Error(ERR_DROP, "Fastfile for zone '%s' is empty or too small.", g_load.filename);
        return;
    }

    std::memcpy(magic, g_load.stream.next_in, 8);
    g_load.stream.next_in += 8;
    g_load.stream.avail_in -= 8;

    const bool isUnsignedZlib = (std::memcmp(magic, "IWffu100", 8) == 0);
    const bool isRaw          = (std::memcmp(magic, "IWffr100", 8) == 0);
    const bool isSigned       = (std::memcmp(magic, "IWff0100", 8) == 0);

    if (!isUnsignedZlib && !isRaw && !isSigned) {
        DB_CancelLoadXFile();
        Com_Error(ERR_DROP, "Fastfile for zone '%s' has unknown magic.", g_load.filename);
        return;
    }

    std::memcpy(&version, g_load.stream.next_in, 4);
    g_load.stream.next_in += 4;
    g_load.stream.avail_in -= 4;

    if (version != 473u) {
        DB_CancelLoadXFile();
        Com_Error(ERR_DROP, "Fastfile '%s' version %u != 473.", g_load.filename, version);
        return;
    }

    if (isSigned) {
        DB_CancelLoadXFile();
        Com_Error(ERR_DROP, "Fastfile '%s' is signed (IWff0100), not supported.", g_load.filename);
        return;
    }

    if (isRaw) {
        s_isRawFastFile = true;
    } else {
        const int err = DB_AuthLoad_InflateInit(&g_load.stream, false);
        if (err != 0) {
            DB_CancelLoadXFile();
            Com_Error(ERR_DROP, "Fastfile '%s' inflateInit failed (%d).", g_load.filename, err);
            return;
        }
    }

    DB_LoadXFileSetSize(36);
    DB_LoadXFileData(reinterpret_cast<unsigned __int8*>(&file), 36);
    DB_LoadXFileSetSize(static_cast<int>(file.size));

    Com_Printf(16, "Loading fastfile '%s' (%s, size=%u, ext=%u)\n",
               g_load.filename, s_isRawFastFile ? "IWffr100" : "IWffu100",
               file.size, file.externalSize);

    DB_AllocXBlocks(file.blockSize, g_load.filename, g_load.blocks, g_load.allocType, g_load.flags);
    DB_InitStreams(g_load.blocks);
    Load_XAssetListCustom();
    DB_PushStreamPos(4u);
    if (varXAssetList->assets) {
        varXAssetList->assets = AllocLoad_FxElemVisStateSample();
        varXAsset = varXAssetList->assets;
        Load_XAssetArrayCustom(varXAssetList->assetCount);
    }
    DB_PopStreamPos();
    Load_DelayStream();
    if (g_loadingAssets > 0) --g_loadingAssets;
    DB_MarkAssetTypeUsageDirty();
    DB_LoadDelayedImages();

    Com_Printf(10, "Loaded fastfile '%s' in %ims (strings=%d, assets=%d)\n",
               g_load.filename, Sys_Milliseconds() - g_load.startTime,
               varXAssetList->stringList.count, varXAssetList->assetCount);

    if ((g_load.flags & 1) != 0) {
        g_minimumFastFileLoaded = true;
    }
    DB_CancelLoadXFile();
}

void Load_XAssetListCustom() {
    varXAssetList = &g_varXAssetList;
    DB_LoadXFileData(reinterpret_cast<unsigned __int8*>(&g_varXAssetList), 16);
    DB_PushStreamPos(4u);
    varScriptStringList = &varXAssetList->stringList;
    Load_ScriptStringList(0);
    DB_PopStreamPos();
}

void __cdecl Load_XAssetArrayCustom(int count) {
    Load_Stream(true, reinterpret_cast<unsigned __int8*>(varXAsset), 8 * count);
    XAsset *var = varXAsset;
    for (int i = 0; i < count; ++i) {
        skipShaderCreationHack = (i == skipLoadingMaterialsHack);
        varXAsset = var;
        g_dbTopAssetType = var->type;
        Load_XAsset(0);
        ++var;
        if (g_load.abort) break;
    }
    g_dbTopAssetType = -1;
}

char __cdecl DB_LoadXFile(
    const char *path,
    void *f,
    const char *filename,
    XBlock *blocks,
    void (__cdecl *interrupt)(),
    unsigned __int8 *buf,
    int allocType,
    int flags)
{
    (void)path;
    std::memset(&g_load, 0, sizeof(g_load));
    g_load.f = f;
    g_load.filename = filename;
    g_load.flags = flags;
    g_load.blocks = blocks;
    g_load.interrupt = interrupt;
    g_load.allocType = allocType;
    g_load.startTime = Sys_Milliseconds();
    g_load.compressBufferStart = buf;
    g_load.compressBufferEnd = buf + 0x80000;
    g_load.stream.next_in = buf;
    g_load.stream.avail_in = 0;
    g_load.deflateBufferPos = 0x8000;
    DB_LoadXFileInternal();
    return 1;
}
