#include "platform/android_fastfile_probe.h"
#include "compat/bo1_android_compat.h"

#include <zlib.h>
#include <cstdio>
#include <cstring>
#include <vector>

#ifdef __ANDROID__
#include <android/log.h>
#define FF_LOGI(...) __android_log_print(ANDROID_LOG_INFO,  "BO1-FF", __VA_ARGS__)
#define FF_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "BO1-FF", __VA_ARGS__)
#else
#define FF_LOGI(...) do { std::printf(__VA_ARGS__); std::printf("\n"); } while (0)
#define FF_LOGE(...) do { std::fprintf(stderr, __VA_ARGS__); std::fprintf(stderr, "\n"); } while (0)
#endif

namespace bo1 {

FastFileProbeResult ProbeBo1FastFile(const std::string& path) {
    FastFileProbeResult res{};

    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) {
        res.error = "No se pudo abrir FastFile: " + path;
        FF_LOGE("%s", res.error.c_str());
        return res;
    }

    uint8_t header[12] = {};
    if (std::fread(header, 1, sizeof(header), fp) != sizeof(header)) {
        std::fclose(fp);
        res.error = "FastFile demasiado pequeno (< 12 bytes)";
        FF_LOGE("%s", res.error.c_str());
        return res;
    }

    const bool unsignedFf = (std::memcmp(header, "IWffu100", 8) == 0);
    const bool rawFf      = (std::memcmp(header, "IWffr100", 8) == 0);
    const bool signedFf   = (std::memcmp(header, "IWff0100", 8) == 0);
    if (!unsignedFf && !rawFf && !signedFf) {
        std::fclose(fp);
        res.error = "Cabecera invalida (se esperaba IWffu100, IWffr100 o IWff0100)";
        FF_LOGE("%s", res.error.c_str());
        return res;
    }

    res.isSigned = signedFf;
    res.isRaw    = rawFf;
    std::memcpy(&res.version, header + 8, sizeof(uint32_t));
    if (res.version != 473u) {
        std::fclose(fp);
        res.error = "Version FastFile incompatible (se esperaba 473 para BO1 PC)";
        FF_LOGE("%s (leida=%u)", res.error.c_str(), res.version);
        return res;
    }

    if (res.isSigned) {
        std::fclose(fp);
        res.error = "FastFile firmado (IWff0100) no soportado en db_auth.cpp de este motor";
        FF_LOGE("%s", res.error.c_str());
        return res;
    }

    uint8_t outBuf[sizeof(Bo1XFileHeader) + sizeof(Bo1XAssetListHeader32)] = {};

    if (res.isRaw) {
        // IWffr100: stream crudo sin compresion zlib justo despues de la cabecera de 12 bytes
        if (std::fread(outBuf, 1, sizeof(outBuf), fp) != sizeof(outBuf)) {
            std::fclose(fp);
            res.error = "FastFile raw (IWffr100) truncado al leer XFile + XAssetList";
            FF_LOGE("%s", res.error.c_str());
            return res;
        }
        std::fclose(fp);
    } else {
        // IWffu100: descomprimimos los primeros 52 bytes usando el zlib original de BO1
        std::vector<uint8_t> inBuf(32768);
        z_stream strm{};
        int zerr = inflateInit_(&strm, "1.2.3", static_cast<int>(sizeof(z_stream)));
        if (zerr != Z_OK) {
            std::fclose(fp);
            res.error = "inflateInit_ fallo con codigo " + std::to_string(zerr);
            FF_LOGE("%s", res.error.c_str());
            return res;
        }

        strm.next_out  = outBuf;
        strm.avail_out = static_cast<uInt>(sizeof(outBuf));

        while (strm.avail_out > 0) {
            if (strm.avail_in == 0) {
                const size_t nread = std::fread(inBuf.data(), 1, inBuf.size(), fp);
                if (nread == 0) break;
                strm.next_in  = inBuf.data();
                strm.avail_in = static_cast<uInt>(nread);
            }
            zerr = inflate(&strm, Z_NO_FLUSH);
            if (zerr == Z_STREAM_END) break;
            if (zerr != Z_OK) {
                inflateEnd(&strm);
                std::fclose(fp);
                res.error = "inflate fallo con codigo " + std::to_string(zerr);
                FF_LOGE("%s", res.error.c_str());
                return res;
            }
        }

        inflateEnd(&strm);
        std::fclose(fp);

        if (strm.avail_out != 0) {
            res.error = "Stream zlib incompleto al leer XFile + XAssetList";
            FF_LOGE("%s", res.error.c_str());
            return res;
        }
    }

    std::memcpy(&res.xfile, outBuf, sizeof(Bo1XFileHeader));
    std::memcpy(&res.assetList, outBuf + sizeof(Bo1XFileHeader), sizeof(Bo1XAssetListHeader32));
    res.ok = true;

    FF_LOGI("FastFile OK (%s): %s | ver=%u | xfile.size=%u | ext=%u | strings=%d | assets=%d",
            res.isRaw ? "IWffr100/raw" : "IWffu100/zlib",
            path.c_str(), res.version, res.xfile.size, res.xfile.externalSize,
            res.assetList.stringCount, res.assetList.assetCount);
    return res;
}

} // namespace bo1
