#pragma once

#include <cstdint>
#include <string>

namespace bo1 {

// Layout exacto de 36 bytes de XFile en BO1 PC (ver engine/database/db_file_load.cpp:458)
struct Bo1XFileHeader {
    uint32_t size;
    uint32_t externalSize;
    uint32_t blockSize[7];
};
static_assert(sizeof(Bo1XFileHeader) == 36, "Bo1XFileHeader debe medir exactamente 36 bytes");

// Layout exacto de XAssetList en 32 bits (4 campos de 4 bytes = 16 bytes)
struct Bo1XAssetListHeader32 {
    int32_t  stringCount;
    uint32_t stringsPtr32;
    int32_t  assetCount;
    uint32_t assetsPtr32;
};
static_assert(sizeof(Bo1XAssetListHeader32) == 16, "Bo1XAssetListHeader32 debe medir 16 bytes en 32-bit");

struct FastFileProbeResult {
    bool ok = false;
    bool isSigned = false;
    bool isRaw = false; // IWffr100 (sin compresion zlib, usado por vel.gg)
    uint32_t version = 0;
    Bo1XFileHeader xfile{};
    Bo1XAssetListHeader32 assetList{};
    std::string error;
};

// Abre un .ff de BO1 PC, valida cabecera ("IWffu100"/"IWff0100", version 473)
// y descomprime los primeros bloques con el zlib original del motor BO1.
FastFileProbeResult ProbeBo1FastFile(const std::string& path);

} // namespace bo1
