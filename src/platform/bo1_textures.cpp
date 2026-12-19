#include "platform/bo1_textures.h"

#include <gfx_d3d/r_material.h>
#include <zlib.h>
#include <android/log.h>
#include <dirent.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

#define TEX_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "BO1-TEX", __VA_ARGS__)
#define TEX_LOGW(...) __android_log_print(ANDROID_LOG_WARN, "BO1-TEX", __VA_ARGS__)

namespace bo1 {

namespace {

inline uint16_t Rd16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t Rd32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

std::string ToLower(const std::string& s) {
    std::string r = s;
    for (char& c : r) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return r;
}

std::string NormalizeImageKey(const std::string& name) {
    std::string k = ToLower(name);
    // Quitar prefijo ',' de stub assets externos (ej. ",zombie_vending_jugg_c")
    while (!k.empty() && (k[0] == ',' || k[0] == '*')) {
        k.erase(k.begin());
    }
    for (char& c : k) if (c == '\\') c = '/';
    if (k.rfind("images/", 0) == 0) k = k.substr(7);
    if (k.size() > 4 && k.compare(k.size() - 4, 4, ".iwi") == 0) {
        k.resize(k.size() - 4);
    }
    return k;
}

inline void UnpackRgb565(uint16_t c, uint8_t& r, uint8_t& g, uint8_t& b) {
    uint8_t r5 = (c >> 11) & 0x1F;
    uint8_t g6 = (c >> 5)  & 0x3F;
    uint8_t b5 =  c        & 0x1F;
    r = static_cast<uint8_t>((r5 << 3) | (r5 >> 2));
    g = static_cast<uint8_t>((g6 << 2) | (g6 >> 4));
    b = static_cast<uint8_t>((b5 << 3) | (b5 >> 2));
}

inline void DecodeDxtColorBlock(const uint8_t* blk, uint8_t colors[4][4], bool dxt1AlphaMode) {
    uint16_t c0 = Rd16(blk);
    uint16_t c1 = Rd16(blk + 2);
    UnpackRgb565(c0, colors[0][0], colors[0][1], colors[0][2]); colors[0][3] = 255;
    UnpackRgb565(c1, colors[1][0], colors[1][1], colors[1][2]); colors[1][3] = 255;

    if (!dxt1AlphaMode || c0 > c1) {
        colors[2][0] = static_cast<uint8_t>((2 * colors[0][0] + colors[1][0] + 1) / 3);
        colors[2][1] = static_cast<uint8_t>((2 * colors[0][1] + colors[1][1] + 1) / 3);
        colors[2][2] = static_cast<uint8_t>((2 * colors[0][2] + colors[1][2] + 1) / 3);
        colors[2][3] = 255;

        colors[3][0] = static_cast<uint8_t>((colors[0][0] + 2 * colors[1][0] + 1) / 3);
        colors[3][1] = static_cast<uint8_t>((colors[0][1] + 2 * colors[1][1] + 1) / 3);
        colors[3][2] = static_cast<uint8_t>((colors[0][2] + 2 * colors[1][2] + 1) / 3);
        colors[3][3] = 255;
    } else {
        colors[2][0] = static_cast<uint8_t>((colors[0][0] + colors[1][0]) >> 1);
        colors[2][1] = static_cast<uint8_t>((colors[0][1] + colors[1][1]) >> 1);
        colors[2][2] = static_cast<uint8_t>((colors[0][2] + colors[1][2]) >> 1);
        colors[2][3] = 255;

        colors[3][0] = 0; colors[3][1] = 0; colors[3][2] = 0; colors[3][3] = 0;
    }
}

size_t MipByteSize(uint32_t w, uint32_t h, uint8_t iwiFmt) {
    uint32_t bw = std::max(1u, (w + 3u) >> 2);
    uint32_t bh = std::max(1u, (h + 3u) >> 2);
    switch (iwiFmt) {
        case 1:  return static_cast<size_t>(w) * h * 4;
        case 2:  return static_cast<size_t>(w) * h * 3;
        case 3:  return static_cast<size_t>(w) * h * 2;
        case 4:
        case 5:  return static_cast<size_t>(w) * h * 1;
        case 11: return static_cast<size_t>(bw) * bh * 8;
        case 12:
        case 13: return static_cast<size_t>(bw) * bh * 16;
        default: return 0;
    }
}

bool DecodeMipPixels(const uint8_t* src, uint32_t w, uint32_t h, uint8_t iwiFmt, RgbaTexture& out) {
    out.width = w;
    out.height = h;
    out.pixels.resize(static_cast<size_t>(w) * h * 4);
    uint8_t* dst = out.pixels.data();

    switch (iwiFmt) {
        case 1: // BGRA8 -> RGBA8
            for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
                dst[i*4 + 0] = src[i*4 + 2];
                dst[i*4 + 1] = src[i*4 + 1];
                dst[i*4 + 2] = src[i*4 + 0];
                dst[i*4 + 3] = src[i*4 + 3];
            }
            return true;
        case 2: // BGR8 -> RGBA8
            for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
                dst[i*4 + 0] = src[i*3 + 2];
                dst[i*4 + 1] = src[i*3 + 1];
                dst[i*4 + 2] = src[i*3 + 0];
                dst[i*4 + 3] = 255;
            }
            return true;
        case 3: // A8L8 -> RGBA8
            for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
                uint8_t l = src[i*2 + 0];
                uint8_t a = src[i*2 + 1];
                dst[i*4 + 0] = l; dst[i*4 + 1] = l; dst[i*4 + 2] = l; dst[i*4 + 3] = a;
            }
            return true;
        case 4: // L8
            for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
                uint8_t l = src[i];
                dst[i*4 + 0] = l; dst[i*4 + 1] = l; dst[i*4 + 2] = l; dst[i*4 + 3] = 255;
            }
            return true;
        case 5: // A8
            for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
                dst[i*4 + 0] = 255; dst[i*4 + 1] = 255; dst[i*4 + 2] = 255; dst[i*4 + 3] = src[i];
            }
            return true;
        case 11:
            DecodeDxt1ToRgba(src, w, h, dst);
            return true;
        case 12:
            DecodeDxt3ToRgba(src, w, h, dst);
            return true;
        case 13:
            DecodeDxt5ToRgba(src, w, h, dst);
            return true;
        default:
            return false;
    }
}

uint8_t D3dFmtToIwiFmt(int d3dFmt) {
    switch (d3dFmt) {
        case D3DFMT_A8R8G8B8:
        case D3DFMT_X8R8G8B8: return 1;
        case D3DFMT_R8G8B8:   return 2;
        case D3DFMT_A8L8:     return 3;
        case D3DFMT_L8:       return 4;
        case D3DFMT_A8:       return 5;
        case D3DFMT_DXT1:     return 11;
        case D3DFMT_DXT3:     return 12;
        case D3DFMT_DXT5:     return 13;
        default:              return 0;
    }
}

} // namespace

void DecodeDxt1ToRgba(const uint8_t* src, uint32_t w, uint32_t h, uint8_t* dstRgba) {
    const uint32_t bw = std::max(1u, (w + 3u) >> 2);
    const uint32_t bh = std::max(1u, (h + 3u) >> 2);
    for (uint32_t by = 0; by < bh; ++by) {
        for (uint32_t bx = 0; bx < bw; ++bx) {
            const uint8_t* blk = src + (static_cast<size_t>(by) * bw + bx) * 8;
            uint8_t colors[4][4];
            DecodeDxtColorBlock(blk, colors, true);
            uint32_t idxBits = Rd32(blk + 4);
            for (uint32_t py = 0; py < 4; ++py) {
                uint32_t y = by * 4 + py;
                if (y >= h) continue;
                for (uint32_t px = 0; px < 4; ++px) {
                    uint32_t x = bx * 4 + px;
                    uint32_t ci = (idxBits >> (2 * (py * 4 + px))) & 3u;
                    if (x < w) {
                        uint8_t* p = dstRgba + (static_cast<size_t>(y) * w + x) * 4;
                        p[0] = colors[ci][0]; p[1] = colors[ci][1];
                        p[2] = colors[ci][2]; p[3] = colors[ci][3];
                    }
                }
            }
        }
    }
}

void DecodeDxt3ToRgba(const uint8_t* src, uint32_t w, uint32_t h, uint8_t* dstRgba) {
    const uint32_t bw = std::max(1u, (w + 3u) >> 2);
    const uint32_t bh = std::max(1u, (h + 3u) >> 2);
    for (uint32_t by = 0; by < bh; ++by) {
        for (uint32_t bx = 0; bx < bw; ++bx) {
            const uint8_t* blk = src + (static_cast<size_t>(by) * bw + bx) * 16;
            uint8_t colors[4][4];
            DecodeDxtColorBlock(blk + 8, colors, false);
            uint32_t idxBits = Rd32(blk + 12);
            for (uint32_t py = 0; py < 4; ++py) {
                uint32_t y = by * 4 + py;
                if (y >= h) continue;
                uint16_t aRow = Rd16(blk + py * 2);
                for (uint32_t px = 0; px < 4; ++px) {
                    uint32_t x = bx * 4 + px;
                    uint32_t ci = (idxBits >> (2 * (py * 4 + px))) & 3u;
                    uint8_t a4 = static_cast<uint8_t>((aRow >> (px * 4)) & 0xF);
                    if (x < w) {
                        uint8_t* p = dstRgba + (static_cast<size_t>(y) * w + x) * 4;
                        p[0] = colors[ci][0]; p[1] = colors[ci][1];
                        p[2] = colors[ci][2]; p[3] = static_cast<uint8_t>((a4 << 4) | a4);
                    }
                }
            }
        }
    }
}

void DecodeDxt5ToRgba(const uint8_t* src, uint32_t w, uint32_t h, uint8_t* dstRgba) {
    const uint32_t bw = std::max(1u, (w + 3u) >> 2);
    const uint32_t bh = std::max(1u, (h + 3u) >> 2);
    for (uint32_t by = 0; by < bh; ++by) {
        for (uint32_t bx = 0; bx < bw; ++bx) {
            const uint8_t* blk = src + (static_cast<size_t>(by) * bw + bx) * 16;
            uint8_t aPal[8];
            aPal[0] = blk[0];
            aPal[1] = blk[1];
            if (aPal[0] > aPal[1]) {
                for (int i = 1; i <= 6; ++i)
                    aPal[i + 1] = static_cast<uint8_t>(((7 - i) * aPal[0] + i * aPal[1] + 3) / 7);
            } else {
                for (int i = 1; i <= 4; ++i)
                    aPal[i + 1] = static_cast<uint8_t>(((5 - i) * aPal[0] + i * aPal[1] + 2) / 5);
                aPal[6] = 0;
                aPal[7] = 255;
            }
            uint64_t aBits = 0;
            for (int i = 0; i < 6; ++i) aBits |= (static_cast<uint64_t>(blk[2 + i]) << (8 * i));

            uint8_t colors[4][4];
            DecodeDxtColorBlock(blk + 8, colors, false);
            uint32_t idxBits = Rd32(blk + 12);

            for (uint32_t py = 0; py < 4; ++py) {
                uint32_t y = by * 4 + py;
                if (y >= h) continue;
                for (uint32_t px = 0; px < 4; ++px) {
                    uint32_t x = bx * 4 + px;
                    uint32_t bitIdx = py * 4 + px;
                    uint32_t ci = (idxBits >> (2 * bitIdx)) & 3u;
                    uint32_t ai = static_cast<uint32_t>((aBits >> (3 * bitIdx)) & 7u);
                    if (x < w) {
                        uint8_t* p = dstRgba + (static_cast<size_t>(y) * w + x) * 4;
                        p[0] = colors[ci][0]; p[1] = colors[ci][1];
                        p[2] = colors[ci][2]; p[3] = aPal[ai];
                    }
                }
            }
        }
    }
}

bool DecodeIwiBuffer(const uint8_t* data, size_t size, RgbaTexture& outTex, uint32_t maxDim) {
    if (!data || size < 48) return false;
    if (data[0] != 'I' || data[1] != 'W' || data[2] != 'i') return false;

    const uint8_t fmt   = data[4];
    const uint8_t flags = data[5];
    const uint32_t baseW = Rd16(data + 6);
    const uint32_t baseH = Rd16(data + 8);
    if (baseW == 0 || baseH == 0 || baseW > 4096 || baseH > 4096) return false;

    const bool noMips = (flags & 0x02) != 0;
    const bool isCube = (flags & 0x04) != 0;
    const uint32_t faces = isCube ? 6u : 1u;

    // Construir tabla de offsets de mips (en IWi v13: mips pequenos primero desde offset 48, mip 0 al final)
    uint32_t mipCount = 1;
    if (!noMips) {
        uint32_t m = std::max(baseW, baseH);
        while (m > 1) { m >>= 1; ++mipCount; }
    }

    size_t cursor = 48;
    struct MipInfo { uint32_t w, h; size_t off, len; };
    std::vector<MipInfo> mips(mipCount);

    for (int lvl = static_cast<int>(mipCount) - 1; lvl >= 0; --lvl) {
        uint32_t mw = std::max(1u, baseW >> lvl);
        uint32_t mh = std::max(1u, baseH >> lvl);
        size_t oneFace = MipByteSize(mw, mh, fmt);
        if (oneFace == 0) return false;
        mips[lvl] = { mw, mh, cursor, oneFace };
        cursor += oneFace * faces;
    }

    // Elegir el mip mas nitido que quepa en maxDim y dentro de los bytes disponibles del archivo
    int chosen = -1;
    for (int lvl = 0; lvl < static_cast<int>(mipCount); ++lvl) {
        if (mips[lvl].off + mips[lvl].len <= size) {
            if (chosen == -1) chosen = lvl;
            if (std::max(mips[lvl].w, mips[lvl].h) <= maxDim) {
                chosen = lvl;
                break;
            }
        }
    }
    if (chosen < 0) return false;

    return DecodeMipPixels(data + mips[chosen].off, mips[chosen].w, mips[chosen].h, fmt, outTex);
}

void IwdTextureStore::ScanDirectories(const std::vector<std::string>& dirs) {
    archivePaths_.clear();
    entries_.clear();
    soundEntries_.clear();

    std::vector<std::string> iwds;
    for (const auto& dir : dirs) {
        DIR* d = opendir(dir.c_str());
        if (!d) continue;
        std::vector<std::string> local;
        while (dirent* ent = readdir(d)) {
            std::string name = ent->d_name;
            if (name.size() > 4 && ToLower(name.substr(name.size() - 4)) == ".iwd") {
                local.push_back(dir + "/" + name);
            }
        }
        closedir(d);
        std::sort(local.begin(), local.end());
        iwds.insert(iwds.end(), local.begin(), local.end());
    }

    for (const auto& path : iwds) {
        IndexIwdFile(path);
    }
    TEX_LOGI("Indexados %zu archivos .iwd (%zu imagenes .iwi, %zu sonidos .wav disponibles)",
             archivePaths_.size(), entries_.size(), soundEntries_.size());
}

bool IwdTextureStore::IndexIwdFile(const std::string& path) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return false;

    std::fseek(fp, 0, SEEK_END);
    const long fileLen = std::ftell(fp);
    if (fileLen < 22) { std::fclose(fp); return false; }

    // Buscar firma EOCD (0x06054b50) en los ultimos 65 KB
    const long tailSize = std::min<long>(fileLen, 65557);
    std::vector<uint8_t> tail(static_cast<size_t>(tailSize));
    std::fseek(fp, fileLen - tailSize, SEEK_SET);
    if (std::fread(tail.data(), 1, tail.size(), fp) != tail.size()) {
        std::fclose(fp);
        return false;
    }

    long eocdPos = -1;
    for (long i = tailSize - 22; i >= 0; --i) {
        if (Rd32(tail.data() + i) == 0x06054b50u) {
            eocdPos = i;
            break;
        }
    }
    if (eocdPos < 0) { std::fclose(fp); return false; }

    const uint16_t cdCount = Rd16(tail.data() + eocdPos + 10);
    const uint32_t cdSize  = Rd32(tail.data() + eocdPos + 12);
    const uint32_t cdOff   = Rd32(tail.data() + eocdPos + 16);
    if (static_cast<long>(cdOff + cdSize) > fileLen) { std::fclose(fp); return false; }

    std::vector<uint8_t> cd(cdSize);
    std::fseek(fp, static_cast<long>(cdOff), SEEK_SET);
    if (std::fread(cd.data(), 1, cdSize, fp) != cdSize) {
        std::fclose(fp);
        return false;
    }
    std::fclose(fp);

    const int archiveIdx = static_cast<int>(archivePaths_.size());
    archivePaths_.push_back(path);

    size_t pos = 0;
    for (uint16_t i = 0; i < cdCount && pos + 46 <= cdSize; ++i) {
        if (Rd32(cd.data() + pos) != 0x02014b50u) break;
        const uint16_t method   = Rd16(cd.data() + pos + 10);
        const uint32_t compSize = Rd32(cd.data() + pos + 20);
        const uint32_t uncompSz = Rd32(cd.data() + pos + 24);
        const uint16_t nameLen  = Rd16(cd.data() + pos + 28);
        const uint16_t extraLen = Rd16(cd.data() + pos + 30);
        const uint16_t commLen  = Rd16(cd.data() + pos + 32);
        const uint32_t locOff   = Rd32(cd.data() + pos + 42);

        if (pos + 46 + nameLen > cdSize) break;
        std::string fname(reinterpret_cast<const char*>(cd.data() + pos + 46), nameLen);
        pos += 46 + nameLen + extraLen + commLen;

        if (fname.size() > 4) {
            const std::string ext = ToLower(fname.substr(fname.size() - 4));
            if (ext == ".iwi") {
                std::string key = NormalizeImageKey(fname);
                entries_[key] = IwdEntry{ archiveIdx, locOff, method, compSize, uncompSz };
            } else if (ext == ".wav") {
                std::string key = ToLower(fname);
                std::replace(key.begin(), key.end(), '\\', '/');
                soundEntries_[key] = IwdEntry{ archiveIdx, locOff, method, compSize, uncompSz };
            }
        }
    }
    return true;
}

bool IwdTextureStore::ReadEntryBytes(const IwdEntry& e, std::vector<uint8_t>& outBytes) const {
    if (e.archiveIndex < 0 || e.archiveIndex >= static_cast<int>(archivePaths_.size())) return false;
    FILE* fp = std::fopen(archivePaths_[e.archiveIndex].c_str(), "rb");
    if (!fp) return false;

    uint8_t lhdr[30];
    std::fseek(fp, static_cast<long>(e.localHeaderOffset), SEEK_SET);
    if (std::fread(lhdr, 1, 30, fp) != 30 || Rd32(lhdr) != 0x04034b50u) {
        std::fclose(fp);
        return false;
    }
    const uint16_t nameLen  = Rd16(lhdr + 26);
    const uint16_t extraLen = Rd16(lhdr + 28);
    std::fseek(fp, nameLen + extraLen, SEEK_CUR);

    if (e.method == 0) {
        outBytes.resize(e.uncompSize);
        bool ok = std::fread(outBytes.data(), 1, e.uncompSize, fp) == e.uncompSize;
        std::fclose(fp);
        return ok;
    }
    if (e.method == 8) {
        std::vector<uint8_t> comp(e.compSize);
        if (std::fread(comp.data(), 1, e.compSize, fp) != e.compSize) {
            std::fclose(fp);
            return false;
        }
        std::fclose(fp);

        outBytes.resize(e.uncompSize);
        z_stream strm{};
        if (inflateInit2(&strm, -MAX_WBITS) != Z_OK) return false;
        strm.next_in = comp.data();
        strm.avail_in = static_cast<uInt>(comp.size());
        strm.next_out = outBytes.data();
        strm.avail_out = static_cast<uInt>(outBytes.size());
        int r = inflate(&strm, Z_FINISH);
        inflateEnd(&strm);
        return (r == Z_STREAM_END || r == Z_OK) && strm.avail_out == 0;
    }

    std::fclose(fp);
    return false;
}

bool IwdTextureStore::LoadIwiByName(const std::string& imageName, RgbaTexture& outTex, uint32_t maxDim) const {
    std::string key = NormalizeImageKey(imageName);
    auto it = entries_.find(key);
    if (it == entries_.end()) return false;

    std::vector<uint8_t> iwiBytes;
    if (!ReadEntryBytes(it->second, iwiBytes)) return false;
    return DecodeIwiBuffer(iwiBytes.data(), iwiBytes.size(), outTex, maxDim);
}

bool IwdTextureStore::LoadGfxImage(const GfxImage* img, RgbaTexture& outTex, uint32_t maxDim) const {
    if (!img) return false;

    // 1. Si viene embebida dentro del FastFile (loadDef->resourceSize > 0)
    const GfxImageLoadDef* ld = img->texture.loadDef;
    if (ld && ld->resourceSize > 0 && img->width > 0 && img->height > 0 && img->mapType == 3) {
        uint8_t iwiFmt = D3dFmtToIwiFmt(ld->format);
        if (iwiFmt != 0) {
            // En loadDef (FastFile), mip 0 va primero en ld->data[0]
            size_t off = 0;
            uint32_t w = img->width, h = img->height;
            uint8_t levels = std::max<uint8_t>(1, ld->levelCount);
            for (uint8_t lvl = 0; lvl < levels; ++lvl) {
                size_t sz = MipByteSize(w, h, iwiFmt);
                if (sz == 0 || off + sz > static_cast<size_t>(ld->resourceSize)) break;
                if (std::max(w, h) <= maxDim || lvl + 1 == levels) {
                    if (DecodeMipPixels(ld->data + off, w, h, iwiFmt, outTex)) return true;
                    break;
                }
                off += sz;
                w = std::max(1u, w >> 1);
                h = std::max(1u, h >> 1);
            }
        }
    }

    // 2. Buscar archivo .iwi en los .iwd del mapa y del juego base
    if (img->name && img->name[0]) {
        return LoadIwiByName(img->name, outTex, maxDim);
    }
    return false;
}

bool IwdTextureStore::LoadSoundByPath(const std::string& relPath, std::vector<uint8_t>& outBytes) const {
    if (relPath.empty() || soundEntries_.empty()) return false;
    std::string norm = ToLower(relPath);
    std::replace(norm.begin(), norm.end(), '\\', '/');
    const std::string cands[4] = {
        norm,
        std::string("english/") + norm,
        std::string("sound/") + norm,
        std::string("english/sound/") + norm
    };
    for (const std::string& c : cands) {
        auto it = soundEntries_.find(c);
        if (it != soundEntries_.end()) {
            return ReadEntryBytes(it->second, outBytes);
        }
    }
    return false;
}

} // namespace bo1
