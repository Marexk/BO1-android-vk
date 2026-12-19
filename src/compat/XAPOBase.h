#pragma once
#include "XAudio2.h"
#include <cstring>

typedef uint32_t UINT32;
typedef const GUID& REFIID;

#ifndef STDMETHODCALLTYPE
#define STDMETHODCALLTYPE
#endif
#ifndef E_POINTER
#define E_POINTER ((HRESULT)0x80004003L)
#endif
#ifndef E_NOINTERFACE
#define E_NOINTERFACE ((HRESULT)0x80004002L)
#endif

static inline bool operator==(const GUID& a, const GUID& b) {
    return std::memcmp(&a, &b, sizeof(GUID)) == 0;
}
static inline bool operator!=(const GUID& a, const GUID& b) {
    return !(a == b);
}

struct __declspec(uuid("00000000-0000-0000-C000-000000000046")) IUnknown {
    virtual HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) = 0;
    virtual ULONG   STDMETHODCALLTYPE AddRef() = 0;
    virtual ULONG   STDMETHODCALLTYPE Release() = 0;
    virtual ~IUnknown() = default;
};

struct IXAPO : public IUnknown {};
struct IXAPOParameters : public IUnknown {
    virtual void STDMETHODCALLTYPE SetParameters(const void*, UINT32) {}
    virtual void STDMETHODCALLTYPE GetParameters(void*, UINT32) {}
};

struct XAPO_REGISTRATION_PROPERTIES {
    GUID clsid;
    WCHAR FriendlyName[256];
    WCHAR CopyrightInfo[256];
    UINT32 MajorVersion;
    UINT32 MinorVersion;
    UINT32 Flags;
    UINT32 MinInputBufferCount;
    UINT32 MaxInputBufferCount;
    UINT32 MinOutputBufferCount;
    UINT32 MaxOutputBufferCount;
};

struct XAPO_LOCKFORPROCESS_BUFFER_PARAMETERS {
    const WAVEFORMATEX* pFormat;
    UINT32 MaxFrameCount;
};

struct XAPO_PROCESS_BUFFER_PARAMETERS {
    void* pBuffer;
    uint32_t BufferFlags;
    UINT32 ValidFrameCount;
};

struct CXAPOBase : public IXAPO {
    LONG m_lReferenceCount = 1;
    explicit CXAPOBase(const XAPO_REGISTRATION_PROPERTIES* = nullptr) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    ULONG   STDMETHODCALLTYPE AddRef() override { return ++m_lReferenceCount; }
    ULONG   STDMETHODCALLTYPE Release() override { return --m_lReferenceCount; }
};
