// Real Android POSIX filesystem layer (FS_*) over /storage/emulated/0/BO1/data
// Replaces Win32 FS_* calls cleanly for Phase 2 local server & FastFile runtime.

#include <universal/com_files.h>
#include <qcommon/files.h>
#include <universal/dvar.h>

#include <android/log.h>
#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <vector>

#define FS_LOGI(...) __android_log_print(ANDROID_LOG_INFO,  "BO1-FS", __VA_ARGS__)
#define FS_LOGW(...) __android_log_print(ANDROID_LOG_WARN,  "BO1-FS", __VA_ARGS__)

namespace bo1 {
const std::string& GetActiveDataRoot();
const std::string& GetActiveMapSlug();
} // namespace bo1

namespace {

constexpr int kMaxFsHandles = 64;

struct AndroidFsHandle {
    FILE* fp = nullptr;
    bool inUse = false;
    bool writable = false;
    int size = 0;
    std::string path;
};

std::mutex g_fsMtx;
AndroidFsHandle g_handles[kMaxFsHandles]{};

std::string NormalizeRelPath(const char* in) {
    if (!in) return {};
    std::string s(in);
    for (char& c : s) {
        if (c == '\\') c = '/';
    }
    while (!s.empty() && s.front() == '/') s.erase(s.begin());
    return s;
}

bool TryStatSize(const std::string& fullPath, int& outSize) {
    struct stat st{};
    if (stat(fullPath.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return false;
    outSize = static_cast<int>(st.st_size);
    return true;
}

std::string ResolveReadablePath(const char* qpath, int& outSize) {
    const std::string rel = NormalizeRelPath(qpath);
    if (rel.empty()) return {};
    if (rel[0] == '/' && TryStatSize(rel, outSize)) return rel;

    const std::string& root = bo1::GetActiveDataRoot();
    const std::string& slug = bo1::GetActiveMapSlug();

    std::vector<std::string> candidates;
    if (!slug.empty()) {
        candidates.push_back(root + "/maps/" + slug + "/raw/" + rel);
        candidates.push_back(root + "/maps/" + slug + "/main/" + rel);
        candidates.push_back(root + "/maps/" + slug + "/" + rel);
    }
    candidates.push_back(root + "/game/raw/" + rel);
    candidates.push_back(root + "/game/main/" + rel);
    candidates.push_back(root + "/game/" + rel);
    candidates.push_back(root + "/" + rel);

    for (const auto& c : candidates) {
        if (TryStatSize(c, outSize)) return c;
    }
    return {};
}

int AllocHandleLocked(FILE* fp, int size, bool writable, const std::string& path) {
    for (int i = 1; i < kMaxFsHandles; ++i) {
        if (!g_handles[i].inUse) {
            g_handles[i].fp = fp;
            g_handles[i].inUse = true;
            g_handles[i].writable = writable;
            g_handles[i].size = size;
            g_handles[i].path = path;
            return i;
        }
    }
    return 0;
}

} // namespace

// Dvars referenced by engine/server_mp/sv_init_mp.cpp and glass_load_obj.cpp
const dvar_s* fs_debug = nullptr;
const dvar_s* fs_gameDirVar = nullptr;

void Bo1_RegisterFsDvars() {
    if (!fs_debug)      fs_debug      = _Dvar_RegisterInt("fs_debug", 0, 0, 2, 0, "Enable file system debugging");
    if (!fs_gameDirVar) fs_gameDirVar = _Dvar_RegisterString("fs_game", "", 0, "Game data directory");
}

bool FS_ModsActive() { return false; }
bool FS_ModStackActive() { return false; }
int FS_ModStackNames(char (*/*names*/)[64], int /*max*/) { return 0; }

void __cdecl FS_DisablePureCheck(bool /*disable*/) {}
void __cdecl FS_Shutdown() {}
void __cdecl FS_ClearIwdReferences() {}
void __cdecl FS_Restart(int /*localClientNum*/, int /*checksumFeed*/) {}

void __cdecl FS_LoadedIwds(const char** checksums, const char** names) {
    if (checksums) *checksums = "";
    if (names) *names = "";
}

void __cdecl FS_ReferencedIwds(const char** checksums, const char** names) {
    if (checksums) *checksums = "";
    if (names) *names = "";
}

void __cdecl FS_ConvertPath(char* s) {
    if (!s) return;
    for (; *s; ++s) {
        if (*s == '\\' || *s == ':') *s = '/';
    }
}

char* __cdecl FS_GetMapBaseName(char* mapname) {
    static char base[128]{};
    base[0] = '\0';
    if (!mapname) return base;
    const char* slash = std::strrchr(mapname, '/');
    const char* bslash = std::strrchr(mapname, '\\');
    const char* start = mapname;
    if (slash && slash + 1 > start) start = slash + 1;
    if (bslash && bslash + 1 > start) start = bslash + 1;
    std::snprintf(base, sizeof(base), "%s", start);
    char* dot = std::strrchr(base, '.');
    if (dot) *dot = '\0';
    return base;
}

int __cdecl FS_FOpenFileRead(const char* filename, int* file) {
    if (file) *file = 0;
    if (!filename || !filename[0]) return -1;

    int size = 0;
    const std::string full = ResolveReadablePath(filename, size);
    if (full.empty()) return -1;

    if (!file) return size;

    FILE* fp = std::fopen(full.c_str(), "rb");
    if (!fp) return -1;

    std::lock_guard<std::mutex> lock(g_fsMtx);
    const int h = AllocHandleLocked(fp, size, false, full);
    if (!h) {
        std::fclose(fp);
        return -1;
    }
    *file = h;
    return size;
}

unsigned int __cdecl FS_Read(unsigned __int8* buffer, unsigned int len, int h) {
    if (!buffer || len == 0 || h <= 0 || h >= kMaxFsHandles) return 0;
    std::lock_guard<std::mutex> lock(g_fsMtx);
    if (!g_handles[h].inUse || !g_handles[h].fp) return 0;
    return static_cast<unsigned int>(std::fread(buffer, 1, len, g_handles[h].fp));
}

int __cdecl FS_Seek(int f, int offset, int origin) {
    if (f <= 0 || f >= kMaxFsHandles) return -1;
    std::lock_guard<std::mutex> lock(g_fsMtx);
    if (!g_handles[f].inUse || !g_handles[f].fp) return -1;
    int whence = SEEK_SET;
    if (origin == 0) whence = SEEK_CUR;      // FS_SEEK_CUR in CoD
    else if (origin == 1) whence = SEEK_END; // FS_SEEK_END
    else if (origin == 2) whence = SEEK_SET; // FS_SEEK_SET
    return std::fseek(g_handles[f].fp, offset, whence);
}

void __cdecl FS_FCloseFile(int h) {
    if (h <= 0 || h >= kMaxFsHandles) return;
    std::lock_guard<std::mutex> lock(g_fsMtx);
    if (g_handles[h].inUse) {
        if (g_handles[h].fp) std::fclose(g_handles[h].fp);
        g_handles[h] = AndroidFsHandle{};
    }
}

int __cdecl FS_ReadFile(const char* qpath, void** buffer) {
    if (buffer) *buffer = nullptr;
    int h = 0;
    const int len = FS_FOpenFileRead(qpath, &h);
    if (len < 0 || !h) return -1;
    if (!buffer) {
        FS_FCloseFile(h);
        return len;
    }
    unsigned __int8* mem = static_cast<unsigned __int8*>(std::malloc(static_cast<size_t>(len) + 1));
    if (!mem) {
        FS_FCloseFile(h);
        return -1;
    }
    const unsigned int got = FS_Read(mem, static_cast<unsigned int>(len), h);
    mem[got] = 0;
    FS_FCloseFile(h);
    *buffer = mem;
    return static_cast<int>(got);
}

void __cdecl FS_FreeFile(void* buffer) {
    std::free(buffer);
}

// Write/log operations stay read-only safe (never mutate PC/device game assets)
unsigned int __cdecl FS_FOpenFileByMode(char* qpath, int* f, fsMode_t mode) {
    if (f) *f = 0;
    if (mode == FS_READ) {
        const int sz = FS_FOpenFileRead(qpath, f);
        return sz >= 0 ? static_cast<unsigned int>(sz) : 0u;
    }
    return 0u;
}

int __cdecl FS_FOpenFileWrite(char* /*filename*/) { return 0; }
int __cdecl FS_FOpenTextFileWrite(char* /*filename*/) { return 0; }
int __cdecl FS_OpenFileOverwrite(const char* /*qpath*/) { return 0; }
int __cdecl FS_SV_FOpenFileWrite(char* /*filename*/, char* /*dir*/) { return 0; }
unsigned int __cdecl FS_Write(char* /*buffer*/, unsigned int /*len*/, int /*h*/) { return 0; }
int __cdecl FS_WriteFile(char* /*filename*/, char* /*buffer*/, unsigned int /*size*/) { return 0; }

void FS_Printf(int /*h*/, char* /*fmt*/, ...) {}

const char** __cdecl FS_ListFiles(const char* path, char* extension, FsListBehavior_e /*behavior*/, int* numfiles) {
    if (numfiles) *numfiles = 0;
    std::vector<std::string> found;
    const std::string rel = NormalizeRelPath(path);
    const std::string& root = bo1::GetActiveDataRoot();
    const std::string& slug = bo1::GetActiveMapSlug();

    std::vector<std::string> dirs;
    if (!slug.empty()) dirs.push_back(root + "/maps/" + slug + "/raw/" + rel);
    dirs.push_back(root + "/game/raw/" + rel);
    dirs.push_back(root + "/game/" + rel);

    std::string extFilter = extension ? extension : "";
    if (!extFilter.empty() && extFilter[0] != '.') extFilter = "." + extFilter;

    for (const auto& d : dirs) {
        DIR* dir = opendir(d.c_str());
        if (!dir) continue;
        while (struct dirent* ent = readdir(dir)) {
            if (!ent->d_name || ent->d_name[0] == '.') continue;
            std::string name(ent->d_name);
            if (!extFilter.empty()) {
                if (name.size() < extFilter.size()) continue;
                if (strcasecmp(name.c_str() + name.size() - extFilter.size(), extFilter.c_str()) != 0) continue;
            }
            if (std::find(found.begin(), found.end(), name) == found.end()) {
                found.push_back(std::move(name));
            }
        }
        closedir(dir);
    }

    if (found.empty()) return nullptr;
    const char** list = static_cast<const char**>(std::calloc(found.size() + 1, sizeof(const char*)));
    if (!list) return nullptr;
    for (size_t i = 0; i < found.size(); ++i) {
        list[i] = strdup(found[i].c_str());
    }
    if (numfiles) *numfiles = static_cast<int>(found.size());
    return list;
}

void __cdecl FS_FreeFileList(const char** list) {
    if (!list) return;
    for (size_t i = 0; list[i]; ++i) {
        std::free(const_cast<char*>(list[i]));
    }
    std::free(list);
}

int __cdecl FS_GetFileList(const char* path, char* extension, FsListBehavior_e behavior, char* listbuf, int bufsize) {
    if (!listbuf || bufsize <= 0) return 0;
    listbuf[0] = '\0';
    int count = 0;
    const char** files = FS_ListFiles(path, extension, behavior, &count);
    if (!files || count <= 0) return 0;
    int written = 0;
    int offset = 0;
    for (int i = 0; i < count; ++i) {
        const int len = static_cast<int>(std::strlen(files[i])) + 1;
        if (offset + len > bufsize) break;
        std::memcpy(listbuf + offset, files[i], static_cast<size_t>(len));
        offset += len;
        ++written;
    }
    FS_FreeFileList(files);
    return written;
}
