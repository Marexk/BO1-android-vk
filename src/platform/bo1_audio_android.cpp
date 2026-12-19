// Authentic Phase 4 Native Android AAudio Mixer + BO1 SndBank / PCM16 / MSADPCM / WAV Decoder
// Uses real deserialized SndBank assets from FastFiles (LoadedSound) and .iwd streams (StreamedSound).

#include "platform/bo1_audio_android.h"
#include "platform/bo1_textures.h"

#include <aaudio/AAudio.h>
#include <android/log.h>
#include <sound/snd.h>
#include <sound/snd_bank.h>
#include <universal/com_files.h>

#define register
extern "C" {
#include "wmadec.h"
}
#undef register

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#define AUD_LOGI(...) __android_log_print(ANDROID_LOG_INFO,  "BO1-AUD", __VA_ARGS__)
#define AUD_LOGW(...) __android_log_print(ANDROID_LOG_WARN,  "BO1-AUD", __VA_ARGS__)
#define AUD_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "BO1-AUD", __VA_ARGS__)

namespace bo1::audio {

namespace {

constexpr int      kOutputSampleRate = 48000;
constexpr int      kMaxVoices        = 32;
constexpr size_t   kMaxCachedPcm     = 256;

struct DecodedPcm {
    std::vector<int16_t> samples; // interleaved mono or stereo
    uint32_t sampleRate = 48000;
    uint32_t channels   = 1;
    uint32_t frameCount = 0;
#ifndef NDEBUG
    int shotPeak = -1;
    unsigned clippedSamples = 0;
    int discardedPeak = 0;
#endif
};

struct ActiveVoice {
    std::shared_ptr<DecodedPcm> pcm;
    double   playCursor = 0.0;
    double   step       = 1.0;
    float    gainL      = 1.0f;
    float    gainR      = 1.0f;
    bool     looping    = false;
    bool     active     = false;
    uint32_t aliasId    = 0;
    uint64_t shotOrder  = 0;
    int      entNum     = -1;
    bool     isMusic    = false;
    bool     is3D       = false;
    float    worldPos[3]{};
    float    baseVol    = 1.0f;
    float    distMin    = 80.0f;
    float    distMax    = 1200.0f;
};

inline void Compute3DGains(const float worldPos[3], float baseVol, float dMin, float dMax,
                           float lx, float ly, float lz, float yawDeg,
                           float& outL, float& outR) {
    const float dx = worldPos[0] - lx;
    const float dy = worldPos[1] - ly;
    const float dz = worldPos[2] - lz;
    const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (dist >= dMax) {
        outL = 0.0f;
        outR = 0.0f;
        return;
    }
    float atten = 1.0f;
    if (dist > dMin && dMax > dMin) {
        atten = 1.0f - (dist - dMin) / (dMax - dMin);
        atten = atten * atten;
    }
    const float yawRad = yawDeg * (3.14159265f / 180.0f);
    const float rx = std::sin(yawRad);
    const float ry = -std::cos(yawRad);
    const float pan = (dist > 1.0f) ? std::max(-1.0f, std::min(1.0f, (dx * rx + dy * ry) / dist)) : 0.0f;
    outL = baseVol * atten * std::sqrt(0.5f * (1.0f - pan));
    outR = baseVol * atten * std::sqrt(0.5f * (1.0f + pan));
}

AAudioStream* g_stream = nullptr;
std::atomic<bool> g_muted{ false };
std::atomic<bool> g_ready{ false };

std::mutex g_voiceMtx;
ActiveVoice g_voices[kMaxVoices]{};
uint64_t g_shotOrder = 0;
float g_masterGain = 1.0f;
#ifndef NDEBUG
std::atomic<unsigned> g_silentCallbacks{0};
float g_mixPeak = 0;
#endif
uint32_t g_voiceRoundRobin = 0;

std::mutex g_bankMtx;
std::unordered_map<std::string, snd_alias_list_t*> g_aliasByName;
std::unordered_map<unsigned int, snd_alias_list_t*> g_aliasById;
std::unordered_map<const void*, std::shared_ptr<DecodedPcm>> g_loadedPcmCache;
std::unordered_map<std::string, std::shared_ptr<DecodedPcm>> g_streamPcmCache;
bo1::IwdTextureStore g_audioIwdStore;

int g_bankCount = 0;
int g_statFmt[9]{}; // 0..7 = snd_asset_format, 8 = unknown
int g_statStreamed = 0;
std::string g_sampleStreamName;
int g_playLogCount = 0;
int g_wmaDiagCount = 0;
WMADecodeContext g_wmaCtx{}; // guarded by g_bankMtx

std::atomic<float> g_listenerX{ 0.0f };
std::atomic<float> g_listenerY{ 0.0f };
std::atomic<float> g_listenerZ{ 0.0f };
std::atomic<float> g_listenerYawDeg{ 0.0f };

std::string ToLowerStr(const char* s) {
    std::string r;
    if (!s) return r;
    r.reserve(std::strlen(s));
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p) {
        r.push_back(static_cast<char>(std::tolower(*p)));
    }
    return r;
}

inline int16_t ClampS16(int v) {
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return static_cast<int16_t>(v);
}

inline uint16_t RdU16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}
inline int16_t RdS16(const uint8_t* p) {
    return static_cast<int16_t>(RdU16(p));
}
inline uint32_t RdU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

// Authentic Microsoft ADPCM (format 0x0002 / SND_ASSET_FORMAT_MSADPCM) decoder
bool DecodeMsAdpcm(const uint8_t* src, size_t srcSize,
                   uint32_t channels, uint32_t blockAlign, uint32_t sampleRate,
                   DecodedPcm& out) {
    if (!src || srcSize == 0 || (channels != 1 && channels != 2)) return false;
    if (blockAlign == 0) blockAlign = (channels == 1) ? 256u : 512u;
    const size_t headerBytes = channels * 7u;
    if (blockAlign <= headerBytes) return false;

    static constexpr int kAdaptTable[16] = {
        230, 230, 230, 230, 307, 409, 512, 614,
        768, 614, 512, 409, 307, 230, 230, 230
    };
    static constexpr int kCoeff1[7] = { 256, 512, 0, 192, 240, 460, 392 };
    static constexpr int kCoeff2[7] = { 0, -256, 0, 64, 0, -208, -232 };

    const size_t numBlocks = srcSize / blockAlign;
    if (numBlocks == 0) return false;

    const size_t samplesPerBlockPerCh = 2u + ((blockAlign - headerBytes) * 2u) / channels;
    out.samples.clear();
    out.samples.reserve(numBlocks * samplesPerBlockPerCh * channels);
    out.sampleRate = sampleRate ? sampleRate : 44100u;
    out.channels   = channels;

    for (size_t b = 0; b < numBlocks; ++b) {
        const uint8_t* blk = src + b * blockAlign;
        int c1[2]{}, c2[2]{}, delta[2]{}, samp1[2]{}, samp2[2]{};

        size_t pos = 0;
        for (uint32_t ch = 0; ch < channels; ++ch) {
            uint8_t pred = blk[pos++];
            if (pred >= 7) pred = 0;
            c1[ch] = kCoeff1[pred];
            c2[ch] = kCoeff2[pred];
        }
        for (uint32_t ch = 0; ch < channels; ++ch) { delta[ch] = RdS16(blk + pos); pos += 2; }
        for (uint32_t ch = 0; ch < channels; ++ch) { samp1[ch] = RdS16(blk + pos); pos += 2; }
        for (uint32_t ch = 0; ch < channels; ++ch) { samp2[ch] = RdS16(blk + pos); pos += 2; }

        // First two samples per channel (samp2 then samp1)
        for (uint32_t ch = 0; ch < channels; ++ch) out.samples.push_back(ClampS16(samp2[ch]));
        for (uint32_t ch = 0; ch < channels; ++ch) out.samples.push_back(ClampS16(samp1[ch]));

        auto decodeNibble = [&](uint32_t ch, uint8_t nib) -> int16_t {
            int signedNib = (nib & 0x8) ? (static_cast<int>(nib) - 16) : static_cast<int>(nib);
            int pred = ((samp1[ch] * c1[ch]) + (samp2[ch] * c2[ch])) / 256;
            pred += signedNib * delta[ch];
            int16_t s = ClampS16(pred);
            samp2[ch] = samp1[ch];
            samp1[ch] = s;
            delta[ch] = (kAdaptTable[nib & 0xF] * delta[ch]) / 256;
            if (delta[ch] < 16) delta[ch] = 16;
            return s;
        };

        if (channels == 1) {
            while (pos < blockAlign) {
                uint8_t byte = blk[pos++];
                out.samples.push_back(decodeNibble(0, (byte >> 4) & 0xF));
                out.samples.push_back(decodeNibble(0, byte & 0xF));
            }
        } else {
            while (pos < blockAlign) {
                uint8_t byte = blk[pos++];
                out.samples.push_back(decodeNibble(0, (byte >> 4) & 0xF));
                out.samples.push_back(decodeNibble(1, byte & 0xF));
            }
        }
    }

    out.frameCount = static_cast<uint32_t>(out.samples.size() / channels);
    return out.frameCount > 0;
}

// Authentic WMAv2 / xWMA (format 0x0161 / SND_ASSET_FORMAT_WMA) decoder via Rockbox libwma.
// Caller must hold g_bankMtx (WMADecodeContext and libwma tables are shared/static).
bool DecodeWmaBuffer(const uint8_t* src, size_t srcSize,
                     uint32_t channels, uint32_t sampleRate,
                     uint32_t blockAlign, uint32_t avgBytesPerSec,
                     uint32_t packetCount, uint32_t expectedFrames,
                     DecodedPcm& out) {
    if (!src || srcSize == 0 || (channels != 1 && channels != 2)) return false;
    if (sampleRate < 8000 || sampleRate > 96000) sampleRate = 44100u;
    if (blockAlign == 0) blockAlign = (channels == 1) ? 2230u : 4096u;
    if (avgBytesPerSec == 0) avgBytesPerSec = 6000u * channels;

    const size_t availPackets = srcSize / blockAlign;
    const size_t numPackets = (packetCount > 0 && packetCount <= availPackets)
                                  ? packetCount
                                  : availPackets;
    if (numPackets == 0) return false;

    std::memset(&g_wmaCtx, 0, sizeof(g_wmaCtx));
    asf_waveformatex_t wfx{};
    wfx.codec_id      = ASF_CODEC_ID_WMAV2;
    wfx.channels      = static_cast<uint16_t>(channels);
    wfx.rate          = sampleRate;
    wfx.bitrate       = avgBytesPerSec * 8u;
    wfx.blockalign    = static_cast<uint16_t>(blockAlign);
    wfx.bitspersample = 16;
    wfx.datalen       = 6;
    wfx.data[4]       = 0x1F; // FFmpeg xwma.c standard WMAv2 flags2
    wfx.data[5]       = 0x00;

    if (wma_decode_init(&g_wmaCtx, &wfx) < 0) {
        return false;
    }

    out.samples.clear();
    // libwma keeps overlap samples outside WMADecodeContext. Never carry
    // the previous asset's tail into the first block of a different sound.
    std::memset(g_wmaCtx.frame_out, 0, sizeof(*g_wmaCtx.frame_out));

    out.samples.reserve(numPackets * static_cast<size_t>(g_wmaCtx.frame_len) * channels);
    out.sampleRate = sampleRate;
    out.channels   = channels;

    int32_t rawPeak = 0;
    int totalFrames = 0;
    int errCount = 0;

    for (size_t p = 0; p < numPackets; ++p) {
        const uint8_t* pkt = src + p * blockAlign;
        if (wma_decode_superframe_init(&g_wmaCtx, pkt, static_cast<int>(blockAlign)) <= 0) {
            ++errCount;
            continue;
        }
        for (int f = 0; f < g_wmaCtx.nb_frames; ++f) {
            const int wlen = wma_decode_superframe_frame(&g_wmaCtx, pkt, static_cast<int>(blockAlign));
            if (wlen <= 0) {
                ++errCount;
                break;
            }
            for (int i = 0; i < wlen; ++i) {
                for (uint32_t ch = 0; ch < channels; ++ch) {
                    const int32_t v = (*g_wmaCtx.frame_out)[ch][i];
                    const int32_t av = (v < 0) ? -v : v;
                    if (av > rawPeak) rawPeak = av;
                    // Rockbox libwma outputs 16-bit audio in 3.29 fixed point (1<<29 = 536M);
                    // shift right by 15 keeps full dynamic range without clipping loud gunshots.
                    out.samples.push_back(ClampS16(v >> 15));
                }
            }
            totalFrames += wlen;
        }
    }

    if (expectedFrames > 0 && expectedFrames < static_cast<uint32_t>(totalFrames)) {
#ifndef NDEBUG
        for (size_t i = size_t(expectedFrames) * channels; i < out.samples.size(); ++i)
            out.discardedPeak = std::max(out.discardedPeak, std::abs(int(out.samples[i])));
#endif
        out.samples.resize(static_cast<size_t>(expectedFrames) * channels);
        totalFrames = static_cast<int>(expectedFrames);
    }

    if (g_wmaDiagCount < 6) {
        ++g_wmaDiagCount;
        AUD_LOGI("[WMA #%d] ch=%u sr=%u blk=%u pkts=%zu/%u frames=%d exp=%u errs=%d rawPeak=%d (>>14=%d >>16=%d)",
                 g_wmaDiagCount, channels, sampleRate, blockAlign,
                 numPackets, packetCount, totalFrames, expectedFrames, errCount,
                 rawPeak, rawPeak >> 14, rawPeak >> 16);
    }

    out.frameCount = static_cast<uint32_t>(out.samples.size() / channels);
    return out.frameCount > 0;
}

std::shared_ptr<DecodedPcm> DecodeLoadedSound(const LoadedSound* ls) {
    if (!ls) return nullptr;
    const snd_asset& a = ls->sound;
    if (!a.data || a.data_size == 0 || a.channel_count == 0 || a.channel_count > 2) return nullptr;

    auto it = g_loadedPcmCache.find(ls);
    if (it != g_loadedPcmCache.end()) return it->second;

    auto pcm = std::make_shared<DecodedPcm>();
    pcm->sampleRate = (a.frame_rate >= 8000 && a.frame_rate <= 96000) ? a.frame_rate : 44100u;
    pcm->channels   = a.channel_count;

    bool ok = false;
    if (a.format == SND_ASSET_FORMAT_PCMS16) {
        const size_t nSamp = a.data_size / 2u;
        pcm->samples.resize(nSamp);
        std::memcpy(pcm->samples.data(), a.data, nSamp * 2u);
        pcm->frameCount = static_cast<uint32_t>(nSamp / a.channel_count);
        ok = (pcm->frameCount > 0);
    } else if (a.format == SND_ASSET_FORMAT_IEEE) {
        const size_t nSamp = a.data_size / 4u;
        pcm->samples.resize(nSamp);
        const float* fsrc = reinterpret_cast<const float*>(a.data);
        for (size_t i = 0; i < nSamp; ++i) {
            pcm->samples[i] = ClampS16(static_cast<int>(fsrc[i] * 32767.0f));
        }
        pcm->frameCount = static_cast<uint32_t>(nSamp / a.channel_count);
        ok = (pcm->frameCount > 0);
    } else if (a.format == SND_ASSET_FORMAT_MSADPCM) {
        const uint8_t* raw = reinterpret_cast<const uint8_t*>(a.data);
        // Authentic BO1 MSADPCM blockAlign is always 262 * channels (snd_driver_xaudio2.cpp:410);
        // a.block_size is the streaming chunk size, not the ADPCM block align.
        const uint32_t blk = 262u * a.channel_count;
        ok = DecodeMsAdpcm(raw, a.data_size, a.channel_count, blk, pcm->sampleRate, *pcm);
    } else if (a.format == SND_ASSET_FORMAT_WMA) {
        const uint8_t* raw = reinterpret_cast<const uint8_t*>(a.data);
        // Authentic BO1 xWMA parameters from snd_driver_xaudio2.cpp:428-459
        const uint32_t blk = (a.channel_count == 1) ? 2230u : 4096u;
        const uint32_t avgBytes = 6000u * a.channel_count;
        ok = DecodeWmaBuffer(raw, a.data_size, a.channel_count, pcm->sampleRate,
                             blk, avgBytes, a.seek_table_count, a.frame_count, *pcm);
    }

    if (!ok) return nullptr;
    if (g_loadedPcmCache.size() >= kMaxCachedPcm) {
        g_loadedPcmCache.clear();
    }
    g_loadedPcmCache[ls] = pcm;
    return pcm;
}

std::shared_ptr<DecodedPcm> DecodeStreamedWav(const char* filename) {
    if (!filename || !filename[0]) return nullptr;
    std::string key = ToLowerStr(filename);
    auto it = g_streamPcmCache.find(key);
    if (it != g_streamPcmCache.end()) return it->second;

    // Normalize Windows backslashes to forward slashes for .iwd / POSIX FS
    std::string normPath = filename;
    std::replace(normPath.begin(), normPath.end(), '\\', '/');

    // 1. Try mounted .iwd archives first (music, character VO, localized_English_iw*.iwd)
    std::vector<uint8_t> iwdBytes;
    const uint8_t* bytes = nullptr;
    size_t sz = 0;
    void* fileBuf = nullptr;

    if (g_audioIwdStore.LoadSoundByPath(normPath, iwdBytes) && iwdBytes.size() > 56) {
        bytes = iwdBytes.data();
        sz = iwdBytes.size();
    } else {
        // 2. Fallback to loose files via FS_ReadFile
        const std::string candidates[4] = {
            normPath,
            std::string("english/") + normPath,
            std::string("sound/") + normPath,
            std::string("english/sound/") + normPath
        };
        int fileLen = 0;
        for (const std::string& cand : candidates) {
            fileLen = FS_ReadFile(cand.c_str(), &fileBuf);
            if (fileLen > 56 && fileBuf) break;
            if (fileBuf) { FS_FreeFile(fileBuf); fileBuf = nullptr; }
        }
        if (fileLen <= 56 || !fileBuf) {
            if (fileBuf) FS_FreeFile(fileBuf);
            g_streamPcmCache[key] = nullptr;
            return nullptr;
        }
        bytes = static_cast<const uint8_t*>(fileBuf);
        sz = static_cast<size_t>(fileLen);
    }
    std::shared_ptr<DecodedPcm> result;

    // 1. Authentic BO1 binary snd_asset stream format (used by all BO1 PC .wav streams in .iwd)
    const uint32_t bo1Ver     = RdU32(bytes + 0x00);
    const uint32_t bo1Frames  = RdU32(bytes + 0x04);
    const uint32_t bo1Rate    = RdU32(bytes + 0x08);
    const uint32_t bo1Ch      = RdU32(bytes + 0x0C);
    const uint32_t bo1HdrSize = RdU32(bytes + 0x10);
    const uint32_t bo1Fmt     = RdU32(bytes + 0x1C);
    const uint32_t bo1SeekCnt = RdU32(bytes + 0x28);
    const uint32_t bo1DataSz  = RdU32(bytes + 0x30);

    if (bo1Ver == 1 && (bo1Ch == 1 || bo1Ch == 2) &&
        bo1Rate >= 8000 && bo1Rate <= 96000 &&
        bo1HdrSize >= 56 && bo1HdrSize < sz && bo1DataSz > 0) {
        const size_t availData = std::min<size_t>(bo1DataSz, sz - bo1HdrSize);
        const uint8_t* payload = bytes + bo1HdrSize;
        auto pcm = std::make_shared<DecodedPcm>();
        pcm->sampleRate = bo1Rate;
        pcm->channels   = bo1Ch;
        bool ok = false;
        if (bo1Fmt == SND_ASSET_FORMAT_PCMS16) {
            const size_t nSamp = availData / 2u;
            pcm->samples.resize(nSamp);
            std::memcpy(pcm->samples.data(), payload, nSamp * 2u);
            pcm->frameCount = static_cast<uint32_t>(nSamp / bo1Ch);
            ok = (pcm->frameCount > 0);
        } else if (bo1Fmt == SND_ASSET_FORMAT_IEEE) {
            const size_t nSamp = availData / 4u;
            pcm->samples.resize(nSamp);
            const float* fsrc = reinterpret_cast<const float*>(payload);
            for (size_t i = 0; i < nSamp; ++i) pcm->samples[i] = ClampS16(static_cast<int>(fsrc[i] * 32767.0f));
            pcm->frameCount = static_cast<uint32_t>(nSamp / bo1Ch);
            ok = (pcm->frameCount > 0);
        } else if (bo1Fmt == SND_ASSET_FORMAT_MSADPCM) {
            ok = DecodeMsAdpcm(payload, availData, bo1Ch, 262u * bo1Ch, bo1Rate, *pcm);
        } else if (bo1Fmt == SND_ASSET_FORMAT_WMA) {
            const uint32_t blk = (bo1Ch == 1) ? 2230u : 4096u;
            ok = DecodeWmaBuffer(payload, availData, bo1Ch, bo1Rate, blk, 6000u * bo1Ch, bo1SeekCnt, bo1Frames, *pcm);
        }
        if (ok) result = pcm;
    }

    // 2. Fallback: standard RIFF WAVE / XWMA container
    const bool isWave = (!result && sz >= 44 && std::memcmp(bytes, "RIFF", 4) == 0 &&
                         (std::memcmp(bytes + 8, "WAVE", 4) == 0 || std::memcmp(bytes + 8, "XWMA", 4) == 0));
    if (isWave) {
        uint16_t fmtTag = 0, ch = 0, blockAlign = 0, bitsPerSample = 0;
        uint32_t sampleRate = 44100, avgBytesPerSec = 0;
        const uint8_t* dataPtr = nullptr;
        uint32_t dataSize = 0;

        size_t pos = 12;
        while (pos + 8 <= sz) {
            const uint32_t chunkSize = RdU32(bytes + pos + 4);
            if (pos + 8 + chunkSize > sz) break;
            if (std::memcmp(bytes + pos, "fmt ", 4) == 0 && chunkSize >= 16) {
                fmtTag         = RdU16(bytes + pos + 8);
                ch             = RdU16(bytes + pos + 10);
                sampleRate     = RdU32(bytes + pos + 12);
                avgBytesPerSec = RdU32(bytes + pos + 16);
                blockAlign     = RdU16(bytes + pos + 20);
                bitsPerSample  = RdU16(bytes + pos + 22);
            } else if (std::memcmp(bytes + pos, "data", 4) == 0) {
                dataPtr  = bytes + pos + 8;
                dataSize = chunkSize;
                break;
            }
            pos += 8 + chunkSize + (chunkSize & 1u);
        }

        if (dataPtr && dataSize > 0 && (ch == 1 || ch == 2)) {
            auto pcm = std::make_shared<DecodedPcm>();
            pcm->sampleRate = sampleRate ? sampleRate : 44100u;
            pcm->channels   = ch;
            bool ok = false;
            if (fmtTag == 1 && bitsPerSample == 16) {
                const size_t nSamp = dataSize / 2u;
                pcm->samples.resize(nSamp);
                std::memcpy(pcm->samples.data(), dataPtr, nSamp * 2u);
                pcm->frameCount = static_cast<uint32_t>(nSamp / ch);
                ok = (pcm->frameCount > 0);
            } else if (fmtTag == 2) {
                ok = DecodeMsAdpcm(dataPtr, dataSize, ch, blockAlign, sampleRate, *pcm);
            } else if (fmtTag == 0x0161) {
                ok = DecodeWmaBuffer(dataPtr, dataSize, ch, sampleRate,
                                     blockAlign, avgBytesPerSec, 0, 0, *pcm);
            }
            if (ok) result = pcm;
        }
    }

    if (fileBuf) FS_FreeFile(fileBuf);
    if (g_streamPcmCache.size() >= 32) g_streamPcmCache.clear();
    g_streamPcmCache[key] = result;
    return result;
}

aaudio_data_callback_result_t AudioDataCallback(
    AAudioStream* /*stream*/,
    void* /*userData*/,
    void* audioData,
    int32_t numFrames) {
    float* out = static_cast<float*>(audioData);
    std::memset(out, 0, static_cast<size_t>(numFrames) * 2u * sizeof(float));

    if (g_muted.load(std::memory_order_relaxed)) {
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }

    std::unique_lock<std::mutex> lk(g_voiceMtx, std::try_to_lock);
    if (!lk.owns_lock()) {
#ifndef NDEBUG
        g_silentCallbacks.fetch_add(1, std::memory_order_relaxed);
#endif
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }

    constexpr float kInv32768 = 1.0f / 32768.0f;
    for (int v = 0; v < kMaxVoices; ++v) {
        ActiveVoice& vc = g_voices[v];
        if (!vc.active || !vc.pcm || vc.pcm->frameCount == 0) continue;

        const int16_t* src = vc.pcm->samples.data();
        const uint32_t ch  = vc.pcm->channels;
        const uint32_t fc  = vc.pcm->frameCount;
        const float gL     = vc.gainL * kInv32768;
        const float gR     = vc.gainR * kInv32768;

        for (int32_t f = 0; f < numFrames; ++f) {
            const uint32_t i0 = static_cast<uint32_t>(vc.playCursor);
            if (i0 >= fc) {
                if (vc.looping) {
                    vc.playCursor = 0.0;
                    continue;
                } else {
                    vc.active = false;
                    vc.pcm.reset();
                    break;
                }
            }
            const uint32_t i1 = (i0 + 1u < fc) ? (i0 + 1u) : i0;
            const float frac = static_cast<float>(vc.playCursor - static_cast<double>(i0));

            float sL, sR;
            if (ch == 1) {
                const float s = src[i0] + (src[i1] - src[i0]) * frac;
                sL = s; sR = s;
            } else {
                sL = src[i0 * 2 + 0] + (src[i1 * 2 + 0] - src[i0 * 2 + 0]) * frac;
                sR = src[i0 * 2 + 1] + (src[i1 * 2 + 1] - src[i0 * 2 + 1]) * frac;
            }
            out[f * 2 + 0] += sL * gL;
            out[f * 2 + 1] += sR * gR;
            vc.playCursor += vc.step;
        }
    }

    // Linked peak limiter. Preserve stereo balance and avoid the discontinuity
    // from switching abruptly from unity to tanh at full scale.
    constexpr float ceiling = 0.98f;
    constexpr float release = 1.0f / (0.080f * kOutputSampleRate);
    for (int32_t f = 0; f < numFrames; ++f) {
        float& l = out[2 * f];
        float& r = out[2 * f + 1];
        const float peak = std::max(std::fabs(l), std::fabs(r));
#ifndef NDEBUG
        g_mixPeak = std::max(g_mixPeak, peak);
#endif
        const float target = peak > ceiling ? ceiling / peak : 1.0f;
        g_masterGain = std::min(target, g_masterGain + (1.0f - g_masterGain) * release);
        l *= g_masterGain;
        r *= g_masterGain;
    }

    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void PlayAliasListInternal(snd_alias_list_t* list,
                           const float* worldPos,
                           float volumeScale,
                           bool forceLoop = false,
                           int entNum = -1,
                           bool isMusic = false, bool localShot = false) {
    if (!g_ready.load() || !list || !list->head || list->count <= 0) return;

    // Select alias round-robin across variants (like BO1's sequence counter)
    const int idx = (list->sequence++) % list->count;
    const snd_alias_t& al = list->head[idx];
    if (!al.soundFile) return;

    std::shared_ptr<DecodedPcm> pcm;
    int dbgFmt = -1;
    uint32_t dbgSize = 0;
    const char* dbgStream = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_bankMtx);
        if (al.soundFile->type == 1 && al.soundFile->u.loadSnd) {
            dbgFmt  = static_cast<int>(al.soundFile->u.loadSnd->sound.format);
            dbgSize = al.soundFile->u.loadSnd->sound.data_size;
            pcm = DecodeLoadedSound(al.soundFile->u.loadSnd);
        } else if (al.soundFile->type == 2 && al.soundFile->u.streamSnd && al.soundFile->u.streamSnd->filename) {
            dbgStream = al.soundFile->u.streamSnd->filename;
            pcm = DecodeStreamedWav(dbgStream);
        }
#ifndef NDEBUG
        if (localShot && pcm && pcm->shotPeak < 0) {
            pcm->shotPeak = 0;
            for (int sample : pcm->samples) {
                pcm->shotPeak = std::max(pcm->shotPeak, std::abs(sample));
                if (sample == -32768 || sample == 32767) ++pcm->clippedSamples;
            }
        }
#endif
    }
    if (g_playLogCount < 20) {
        ++g_playLogCount;
        AUD_LOGI("[PLAY #%d] alias='%s' type=%u exists=%u fmt=%d sz=%u stream='%s' -> frames=%u",
                 g_playLogCount, list->name ? list->name : "?",
                 unsigned(al.soundFile->type), unsigned(al.soundFile->exists),
                 dbgFmt, dbgSize, dbgStream ? dbgStream : "",
                 pcm ? pcm->frameCount : 0u);
    }
    if (!pcm || pcm->frameCount == 0) return;

    // Volume: volMax is 0..65535 fixed point (65535 = 1.0)
    float vol = (al.volMax > 0) ? (static_cast<float>(al.volMax) / 65535.0f) : 0.85f;
    vol = std::max(0.05f, std::min(1.0f, vol)) * volumeScale;

    // Pitch: pitchMin/pitchMax are 0..65535 (32768 = 1.0 in BO1)
    float pitch = 1.0f;
    if (al.pitchMin > 4000 && al.pitchMax >= al.pitchMin) {
        pitch = static_cast<float>(al.pitchMin + ((list->sequence * 37) % std::max(1, al.pitchMax - al.pitchMin + 1))) / 32768.0f;
        pitch = std::max(0.5f, std::min(2.0f, pitch));
    }

    float gainL = vol, gainR = vol;
    float dMin = (al.distMin > 0) ? static_cast<float>(al.distMin) : (forceLoop ? 40.0f : 80.0f);
    float dMax = (al.distMax > dMin) ? static_cast<float>(al.distMax) : (forceLoop ? 420.0f : 1200.0f);
    if (worldPos) {
        const float lx = g_listenerX.load(std::memory_order_relaxed);
        const float ly = g_listenerY.load(std::memory_order_relaxed);
        const float lz = g_listenerZ.load(std::memory_order_relaxed);
        const float yaw = g_listenerYawDeg.load(std::memory_order_relaxed);
        Compute3DGains(worldPos, vol, dMin, dMax, lx, ly, lz, yaw, gainL, gainR);
        // For one-shots outside hearing range, skip spawning; for 3D loops, keep alive at gain=0
        // so they smoothly fade in when the player walks near them (e.g. meteors, perk machines).
        if (!forceLoop && gainL <= 0.0001f && gainR <= 0.0001f) return;
    }

    const bool isLoop = forceLoop || ((al.flags & 1u) != 0);
    const double step = (static_cast<double>(pcm->sampleRate) / static_cast<double>(kOutputSampleRate)) * static_cast<double>(pitch);

    std::unique_lock<std::mutex> lk(g_voiceMtx);
    int slot = -1;
    if (localShot) {
        // SND_Limit: local first-person shots share the same emitter and
        // priority. Apply both alias limits before allocating another voice.
        unsigned count = 0;
        int oldest = -1;
        for (int i = 0; i < kMaxVoices; ++i) {
            const auto& v = g_voices[i];
            if (!v.active || !v.shotOrder || v.aliasId != list->id) continue;
            ++count;
            if (oldest < 0 || v.shotOrder < g_voices[oldest].shotOrder) oldest = i;
        }
        auto allow = [&](unsigned mode, unsigned limit) {
            if (mode == SND_LIMIT_NONE || count < limit) return true;
            if (mode != SND_LIMIT_OLDEST || oldest < 0) return false;
            slot = oldest;
            --count;
            return true;
        };
        if (!allow((al.flags >> 25) & 3u, al.limitCount) ||
            !allow((al.flags >> 27) & 3u, al.entityLimitCount)) return;
    } else if (isMusic) {
        for (int i = 0; i < kMaxVoices; ++i) {
            if (g_voices[i].active && g_voices[i].isMusic) { slot = i; break; }
        }
    } else if (entNum >= 0 && forceLoop) {
        for (int i = 0; i < kMaxVoices; ++i) {
            if (g_voices[i].active && g_voices[i].entNum == entNum && g_voices[i].looping) { slot = i; break; }
        }
    }
    if (slot < 0) {
        for (int i = 0; i < kMaxVoices; ++i) {
            if (!g_voices[i].active) { slot = i; break; }
        }
    }
    if (slot < 0) {
        // Avoid stealing the active music slot
        for (int tries = 0; tries < kMaxVoices; ++tries) {
            int cand = static_cast<int>((g_voiceRoundRobin++) % kMaxVoices);
            if (!g_voices[cand].isMusic) { slot = cand; break; }
        }
        if (slot < 0) slot = 0;
    }
    ActiveVoice& vc = g_voices[slot];
    vc.pcm        = std::move(pcm);
    vc.playCursor = 0.0;
    vc.step       = step;
    vc.gainL      = gainL * 0.85f;
    vc.gainR      = gainR * 0.85f;
    vc.looping    = isLoop;
    vc.aliasId    = list->id;
    vc.shotOrder  = localShot ? ++g_shotOrder : 0;
    vc.entNum     = entNum;
    vc.isMusic    = isMusic;
    vc.is3D       = (worldPos != nullptr);
    if (worldPos) {
        vc.worldPos[0] = worldPos[0];
        vc.worldPos[1] = worldPos[1];
        vc.worldPos[2] = worldPos[2];
    }
    vc.baseVol    = vol * 0.85f;
    vc.distMin    = dMin;
    vc.distMax    = dMax;
    vc.active     = true;
#ifndef NDEBUG
    if (localShot) {
        const float mixPeak = g_mixPeak;
        g_mixPeak = 0;
        const float gain = g_masterGain;
        const unsigned gaps = g_silentCallbacks.exchange(0, std::memory_order_relaxed);
        const int peak = vc.pcm->shotPeak;
        const int discarded = vc.pcm->discardedPeak;
        const unsigned clipped = vc.pcm->clippedSamples;
        const unsigned rate = vc.pcm->sampleRate, frames = vc.pcm->frameCount, channels = vc.pcm->channels;
        lk.unlock();
        AUD_LOGI("[SHOT] %s variant=%d/%d fmt=%d rate=%u ch=%u frames=%u peak=%d discarded=%d clipped=%u pitch=%.3f vol=%.3f loop=%d priorMix=%.3f gain=%.3f gaps=%u",
                 list->name ? list->name : "?", idx, int(list->count), dbgFmt, rate, channels, frames,
                 peak, discarded, clipped, pitch, vol, int(isLoop), mixPeak, gain, gaps);
    }
#endif
}

} // namespace

bool InitAudioEngine() {
    if (g_ready.load()) return true;

    AAudioStreamBuilder* builder = nullptr;
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK || !builder) {
        AUD_LOGE("AAudio_createStreamBuilder failed");
        return false;
    }
    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setSampleRate(builder, kOutputSampleRate);
    AAudioStreamBuilder_setChannelCount(builder, 2);
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setDataCallback(builder, AudioDataCallback, nullptr);

    aaudio_result_t r = AAudioStreamBuilder_openStream(builder, &g_stream);
    AAudioStreamBuilder_delete(builder);
    if (r != AAUDIO_OK || !g_stream) {
        AUD_LOGE("AAudioStreamBuilder_openStream failed: %d", static_cast<int>(r));
        g_stream = nullptr;
        return false;
    }

    r = AAudioStream_requestStart(g_stream);
    if (r != AAUDIO_OK) {
        AUD_LOGE("AAudioStream_requestStart failed: %d", static_cast<int>(r));
        AAudioStream_close(g_stream);
        g_stream = nullptr;
        return false;
    }

    g_ready.store(true);
    AUD_LOGI("AAudio 48kHz stereo low-latency mixer started (framesPerBurst=%d)",
             AAudioStream_getFramesPerBurst(g_stream));
    return true;
}

void ShutdownAudioEngine() {
    g_ready.store(false);
    if (g_stream) {
        AAudioStream_requestStop(g_stream);
        AAudioStream_close(g_stream);
        g_stream = nullptr;
    }
    std::lock_guard<std::mutex> lk(g_voiceMtx);
    for (int i = 0; i < kMaxVoices; ++i) {
        g_voices[i].active = false;
        g_voices[i].pcm.reset();
    }
}

void SetAudioMuted(bool muted) {
    g_muted.store(muted, std::memory_order_relaxed);
}

void ClearSoundBanks() {
    {
        std::lock_guard<std::mutex> lk(g_voiceMtx);
        g_masterGain = 1.0f;
        for (int i = 0; i < kMaxVoices; ++i) {
            g_voices[i].active = false;
            g_voices[i].pcm.reset();
        }
    }
    std::lock_guard<std::mutex> lk(g_bankMtx);
    g_aliasByName.clear();
    g_aliasById.clear();
    g_loadedPcmCache.clear();
    g_streamPcmCache.clear();
    g_bankCount = 0;
    std::memset(g_statFmt, 0, sizeof(g_statFmt));
    g_statStreamed = 0;
    g_sampleStreamName.clear();
    g_playLogCount = 0;
}

void SetAudioIwdStore(bo1::IwdTextureStore&& store) {
    std::lock_guard<std::mutex> lk(g_bankMtx);
    g_audioIwdStore = std::move(store);
    AUD_LOGI("[IWD-AUD] Mounted IWD store with %zu streamed .wav entries", g_audioIwdStore.IndexedSoundCount());
}

bool DecodeMountedIwiTexture(const char* imageName, bo1::RgbaTexture& outTex, uint32_t maxDim) {
    if (!imageName || !imageName[0]) return false;
    std::lock_guard<std::mutex> lk(g_bankMtx);
    return g_audioIwdStore.LoadIwiByName(imageName, outTex, maxDim);
}

void RegisterSoundBank(const SndBank* bank) {
    if (!bank || !bank->alias || bank->aliasCount == 0) return;
    std::lock_guard<std::mutex> lk(g_bankMtx);
    ++g_bankCount;
    for (unsigned int i = 0; i < bank->aliasCount; ++i) {
        snd_alias_list_t* list = &bank->alias[i];
        if (!list->name || !list->name[0]) continue;
        g_aliasByName[ToLowerStr(list->name)] = list;
        if (list->id != 0) g_aliasById[list->id] = list;

        if (list->head && list->count > 0 && list->head[0].soundFile) {
            const SoundFile* sf = list->head[0].soundFile;
            if (sf->type == 1 && sf->u.loadSnd) {
                const int fmt = static_cast<int>(sf->u.loadSnd->sound.format);
                g_statFmt[(fmt >= 0 && fmt < 8) ? fmt : 8]++;
            } else if (sf->type == 2) {
                ++g_statStreamed;
                if (g_sampleStreamName.empty() && sf->u.streamSnd && sf->u.streamSnd->filename) {
                    g_sampleStreamName = sf->u.streamSnd->filename;
                }
            }
        }
    }
}

void LogSoundBankStats() {
    std::lock_guard<std::mutex> lk(g_bankMtx);
    AUD_LOGI("[SNDBANK] banks=%d aliases=%zu | PCM16=%d IEEE=%d XMA4=%d MP3=%d MSADPCM=%d WMA=%d unk=%d | streamed=%d (ex='%s')",
             g_bankCount, g_aliasByName.size(),
             g_statFmt[0], g_statFmt[3], g_statFmt[4], g_statFmt[5], g_statFmt[6], g_statFmt[7], g_statFmt[8],
             g_statStreamed, g_sampleStreamName.c_str());

    auto sampleFor = [&](const char* sub) -> std::string {
        std::string out;
        int n = 0;
        for (const auto& kv : g_aliasByName) {
            if (kv.first.find(sub) != std::string::npos) {
                if (n > 0) out += ",";
                out += kv.first;
                if (++n >= 4) break;
            }
        }
        return out;
    };
    AUD_LOGI("[SNDBANK-EX] mus=[%s] step=[%s] melee=[%s] bul=[%s] zmb=[%s]",
             sampleFor("mus_").c_str(), sampleFor("step_").c_str(),
             sampleFor("melee_").c_str(), sampleFor("bul_").c_str(),
             sampleFor("zmb_").c_str());
}

snd_alias_list_t* FindSoundAliasByName(const char* name) {
    if (!name || !name[0]) return nullptr;
    std::lock_guard<std::mutex> lk(g_bankMtx);
    auto it = g_aliasByName.find(ToLowerStr(name));
    return (it != g_aliasByName.end()) ? it->second : nullptr;
}

snd_alias_list_t* FindSoundAliasById(unsigned int id) {
    if (id == 0) return nullptr;
    std::lock_guard<std::mutex> lk(g_bankMtx);
    auto it = g_aliasById.find(id);
    return (it != g_aliasById.end()) ? it->second : nullptr;
}

void UpdateListener(const float pos[3], const float yawDeg) {
    if (!pos) return;
    g_listenerX.store(pos[0], std::memory_order_relaxed);
    g_listenerY.store(pos[1], std::memory_order_relaxed);
    g_listenerZ.store(pos[2], std::memory_order_relaxed);
    g_listenerYawDeg.store(yawDeg, std::memory_order_relaxed);

    // Dynamically update 3D distance attenuation & stereo pan for all active 3D voices
    std::unique_lock<std::mutex> lk(g_voiceMtx, std::try_to_lock);
    if (!lk.owns_lock()) return;
    for (int i = 0; i < kMaxVoices; ++i) {
        ActiveVoice& vc = g_voices[i];
        if (!vc.active || !vc.is3D) continue;
        Compute3DGains(vc.worldPos, vc.baseVol, vc.distMin, vc.distMax,
                       pos[0], pos[1], pos[2], yawDeg, vc.gainL, vc.gainR);
    }
}

void PlayLocalShot(const char* aliasName, float volumeScale) {
    if (!aliasName || !*aliasName) return;
    // SND_PlaySoundAlias visits the secondary chain before picking a variant.
    // Keep the original loop compatibility check and bound malformed cycles.
    snd_alias_list_t* layers[11]{};
    int count = 0;
    auto* list = FindSoundAliasByName(aliasName);
    while (list && list->head && list->count > 0 && count < 11) {
        if (std::find(layers, layers + count, list) != layers + count) break;
        if (count && ((layers[count - 1]->head->flags ^ list->head->flags) & 1u)) break;
        layers[count++] = list;
        const char* next = list->head->secondaryname;
        if (!next || !*next) break;
        list = FindSoundAliasByName(next);
    }
    while (count)
        PlayAliasListInternal(layers[--count], nullptr, volumeScale, false, -1, false, true);
}

void PlayAlias2D(const char* aliasName, float volumeScale) {
    if (!aliasName || !aliasName[0]) return;
    PlayAliasListInternal(FindSoundAliasByName(aliasName), nullptr, volumeScale);
}

void PlayAliasId2D(unsigned int aliasId, float volumeScale) {
    if (aliasId == 0) return;
    PlayAliasListInternal(FindSoundAliasById(aliasId), nullptr, volumeScale);
}

void PlayAlias3D(const char* aliasName, const float worldPos[3], float volumeScale) {
    if (!aliasName || !aliasName[0]) return;
    PlayAliasListInternal(FindSoundAliasByName(aliasName), worldPos, volumeScale);
}

void PlayAliasId3D(unsigned int aliasId, const float worldPos[3], float volumeScale) {
    if (aliasId == 0) return;
    PlayAliasListInternal(FindSoundAliasById(aliasId), worldPos, volumeScale);
}

void PlayLoopAliasId3D(int entNum, unsigned int aliasId, const float* worldPos, float volumeScale) {
    if (aliasId == 0) return;
    PlayAliasListInternal(FindSoundAliasById(aliasId), worldPos, volumeScale, true, entNum, false);
}

void StopLoopByEntity(int entNum) {
    std::lock_guard<std::mutex> lk(g_voiceMtx);
    for (int i = 0; i < kMaxVoices; ++i) {
        if (g_voices[i].active && g_voices[i].entNum == entNum && g_voices[i].looping) {
            g_voices[i].active = false;
            g_voices[i].pcm.reset();
        }
    }
}

void PlayMusicAlias(const char* aliasName, float volumeScale) {
    if (!aliasName || !aliasName[0]) return;
    snd_alias_list_t* list = FindSoundAliasByName(aliasName);
    if (!list) return;
    PlayAliasListInternal(list, nullptr, volumeScale, false, -2, true);
}

void StopMusic() {
    std::lock_guard<std::mutex> lk(g_voiceMtx);
    for (int i = 0; i < kMaxVoices; ++i) {
        if (g_voices[i].active && g_voices[i].isMusic) {
            g_voices[i].active = false;
            g_voices[i].pcm.reset();
        }
    }
}

const char* FindFirstAliasWithPrefix(const char* prefix) {
    if (!prefix || !prefix[0]) return nullptr;
    std::string p = ToLowerStr(prefix);
    std::lock_guard<std::mutex> lk(g_bankMtx);
    for (const auto& kv : g_aliasByName) {
        if (kv.first.rfind(p, 0) == 0 && kv.second && kv.second->name) {
            return kv.second->name;
        }
    }
    return nullptr;
}

} // namespace bo1::audio
