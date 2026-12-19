#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

struct GfxImage;

namespace bo1 {

struct RgbaTexture {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> pixels; // width * height * 4 (RGBA8)
    bool hasAlphaCutout = false;
};

struct IwdEntry {
    int archiveIndex = -1;
    uint32_t localHeaderOffset = 0;
    uint16_t method = 0;
    uint32_t compSize = 0;
    uint32_t uncompSize = 0;
};

class IwdTextureStore {
public:
    // Indexa todos los *.iwd en los directorios indicados (ej: maps/<slug>/main y game/main)
    void ScanDirectories(const std::vector<std::string>& dirs);

    // Intenta cargar y decodificar a RGBA8 una textura por nombre (sin extension .iwi)
    // maxDim limita la resolucion usando la cadena de mipmaps nativa del .iwi (ej: 256)
    bool LoadIwiByName(const std::string& imageName, RgbaTexture& outTex, uint32_t maxDim = 256) const;

    // Decodifica un GfxImage embebido en FastFile (loadDef->resourceSize > 0) o cae a .iwd
    bool LoadGfxImage(const GfxImage* img, RgbaTexture& outTex, uint32_t maxDim = 256) const;

    // Lee un archivo de sonido (.wav) desde los .iwd indexados (busca tambien english/ y sound/)
    bool LoadSoundByPath(const std::string& relPath, std::vector<uint8_t>& outBytes) const;

    size_t IndexedImageCount() const { return entries_.size(); }
    size_t IndexedSoundCount() const { return soundEntries_.size(); }

private:
    bool IndexIwdFile(const std::string& path);
    bool ReadEntryBytes(const IwdEntry& e, std::vector<uint8_t>& outBytes) const;

    std::vector<std::string> archivePaths_;
    std::unordered_map<std::string, IwdEntry> entries_;
    std::unordered_map<std::string, IwdEntry> soundEntries_;
};

// Decodifica un buffer .iwi completo (v13) a RGBA8
bool DecodeIwiBuffer(const uint8_t* data, size_t size, RgbaTexture& outTex, uint32_t maxDim = 256);

// Decodificadores DXT1/DXT3/DXT5 -> RGBA8 (para GPUs moviles con BC=0 como Adreno 619)
void DecodeDxt1ToRgba(const uint8_t* src, uint32_t w, uint32_t h, uint8_t* dstRgba);
void DecodeDxt3ToRgba(const uint8_t* src, uint32_t w, uint32_t h, uint8_t* dstRgba);
void DecodeDxt5ToRgba(const uint8_t* src, uint32_t w, uint32_t h, uint8_t* dstRgba);

} // namespace bo1
