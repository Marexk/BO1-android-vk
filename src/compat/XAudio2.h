#pragma once
#include "Windows.h"

struct IXAudio2;
struct IXAudio2MasteringVoice;
struct IXAudio2SubmixVoice;
struct IXAudio2SourceVoice;
struct IXAudio2Voice;
struct IXAudio2VoiceCallback { virtual ~IXAudio2VoiceCallback() = default; };
struct IXAudio2EngineCallback { virtual ~IXAudio2EngineCallback() = default; };
struct XAUDIO2_BUFFER {
    uint32_t Flags;
    uint32_t AudioBytes;
    const uint8_t* pAudioData;
    uint32_t PlayBegin;
    uint32_t PlayLength;
    uint32_t LoopBegin;
    uint32_t LoopLength;
    uint32_t LoopCount;
    void* pContext;
};
struct XAUDIO2_VOICE_STATE {
    void* pCurrentBufferContext;
    uint32_t BuffersQueued;
    uint64_t SamplesPlayed;
};
struct XAUDIO2_DEVICE_DETAILS {
    WCHAR DeviceID[256];
    WCHAR DisplayName[256];
    uint32_t Role;
    WAVEFORMATEX OutputFormat;
};
