#pragma once

// Shim de tipos Direct3D 9 (layout exacto 32-bit) para compilar cabeceras de gfx_d3d/
// necesarias en database/db_load.cpp y db_assetnames.cpp sin depender del SDK de DirectX.

#include "Windows.h"

typedef uint32_t D3DCOLOR;

enum _D3DFORMAT : uint32_t {
    D3DFMT_UNKNOWN = 0,
    D3DFMT_R8G8B8 = 20,
    D3DFMT_A8R8G8B8 = 21,
    D3DFMT_X8R8G8B8 = 22,
    D3DFMT_R5G6B5 = 23,
    D3DFMT_A1R5G5B5 = 25,
    D3DFMT_A4R4G4B4 = 26,
    D3DFMT_A8 = 28,
    D3DFMT_A8B8G8R8 = 32,
    D3DFMT_G16R16 = 34,
    D3DFMT_L8 = 50,
    D3DFMT_A8L8 = 51,
    D3DFMT_D16 = 80,
    D3DFMT_D24S8 = 75,
    D3DFMT_D24X8 = 77,
    D3DFMT_INDEX16 = 101,
    D3DFMT_INDEX32 = 102,
    D3DFMT_R16F = 111,
    D3DFMT_G16R16F = 112,
    D3DFMT_A16B16G16R16F = 113,
    D3DFMT_R32F = 114,
    D3DFMT_G32R32F = 115,
    D3DFMT_A32B32G32R32F = 116,
    D3DFMT_DXT1 = 0x31545844,
    D3DFMT_DXT3 = 0x33545844,
    D3DFMT_DXT5 = 0x35545844,
};
typedef _D3DFORMAT D3DFORMAT;

enum _D3DPOOL : uint32_t {
    D3DPOOL_DEFAULT = 0,
    D3DPOOL_MANAGED = 1,
    D3DPOOL_SYSTEMMEM = 2,
    D3DPOOL_SCRATCH = 3,
};
typedef _D3DPOOL D3DPOOL;

enum _D3DRESOURCETYPE : uint32_t {
    D3DRTYPE_SURFACE = 1,
    D3DRTYPE_VOLUME = 2,
    D3DRTYPE_TEXTURE = 3,
    D3DRTYPE_VOLUMETEXTURE = 4,
    D3DRTYPE_CUBETEXTURE = 5,
    D3DRTYPE_VERTEXBUFFER = 6,
    D3DRTYPE_INDEXBUFFER = 7,
};
typedef _D3DRESOURCETYPE D3DRESOURCETYPE;

enum _D3DPRIMITIVETYPE : uint32_t {
    D3DPT_POINTLIST = 1,
    D3DPT_LINELIST = 2,
    D3DPT_LINESTRIP = 3,
    D3DPT_TRIANGLELIST = 4,
    D3DPT_TRIANGLESTRIP = 5,
    D3DPT_TRIANGLEFAN = 6,
};
typedef _D3DPRIMITIVETYPE D3DPRIMITIVETYPE;

enum _D3DCUBEMAP_FACES : uint32_t {
    D3DCUBEMAP_FACE_POSITIVE_X = 0,
    D3DCUBEMAP_FACE_NEGATIVE_X = 1,
    D3DCUBEMAP_FACE_POSITIVE_Y = 2,
    D3DCUBEMAP_FACE_NEGATIVE_Y = 3,
    D3DCUBEMAP_FACE_POSITIVE_Z = 4,
    D3DCUBEMAP_FACE_NEGATIVE_Z = 5,
};
typedef _D3DCUBEMAP_FACES D3DCUBEMAP_FACES;

enum _D3DMULTISAMPLE_TYPE : uint32_t {
    D3DMULTISAMPLE_NONE = 0,
};
typedef _D3DMULTISAMPLE_TYPE D3DMULTISAMPLE_TYPE;

enum _D3DTEXTUREFILTERTYPE : uint32_t {
    D3DTEXF_NONE = 0,
    D3DTEXF_POINT = 1,
    D3DTEXF_LINEAR = 2,
    D3DTEXF_ANISOTROPIC = 3,
};
typedef _D3DTEXTUREFILTERTYPE D3DTEXTUREFILTERTYPE;

enum _D3DSWAPEFFECT : uint32_t {
    D3DSWAPEFFECT_DISCARD = 1,
    D3DSWAPEFFECT_FLIP = 2,
    D3DSWAPEFFECT_COPY = 3,
};
typedef _D3DSWAPEFFECT D3DSWAPEFFECT;

enum _D3DDEVTYPE : uint32_t {
    D3DDEVTYPE_HAL = 1,
    D3DDEVTYPE_REF = 2,
};
typedef _D3DDEVTYPE D3DDEVTYPE;

struct _D3DDISPLAYMODE {
    UINT Width;
    UINT Height;
    UINT RefreshRate;
    D3DFORMAT Format;
};
typedef _D3DDISPLAYMODE D3DDISPLAYMODE;

struct _D3DVERTEXELEMENT9 {
    WORD Stream;
    WORD Offset;
    BYTE Type;
    BYTE Method;
    BYTE Usage;
    BYTE UsageIndex;
};
typedef _D3DVERTEXELEMENT9 D3DVERTEXELEMENT9;
static_assert(sizeof(D3DVERTEXELEMENT9) == 8, "D3DVERTEXELEMENT9 == 8 bytes");

struct _D3DVIEWPORT9 {
    DWORD X;
    DWORD Y;
    DWORD Width;
    DWORD Height;
    float MinZ;
    float MaxZ;
};
typedef _D3DVIEWPORT9 D3DVIEWPORT9;

struct _D3DMATRIX {
    float m[4][4];
};
typedef _D3DMATRIX D3DMATRIX;

struct _D3DVECTOR {
    float x, y, z;
};
typedef _D3DVECTOR D3DVECTOR;

struct _D3DPRESENT_PARAMETERS_ {
    UINT BackBufferWidth;
    UINT BackBufferHeight;
    D3DFORMAT BackBufferFormat;
    UINT BackBufferCount;
    D3DMULTISAMPLE_TYPE MultiSampleType;
    DWORD MultiSampleQuality;
    D3DSWAPEFFECT SwapEffect;
    HWND hDeviceWindow;
    BOOL Windowed;
    BOOL EnableAutoDepthStencil;
    D3DFORMAT AutoDepthStencilFormat;
    DWORD Flags;
    UINT FullScreen_RefreshRateInHz;
    UINT PresentationInterval;
};
typedef _D3DPRESENT_PARAMETERS_ D3DPRESENT_PARAMETERS;

struct _D3DLOCKED_RECT {
    INT Pitch;
    void* pBits;
};
typedef _D3DLOCKED_RECT D3DLOCKED_RECT;

struct _D3DSURFACE_DESC {
    D3DFORMAT Format;
    D3DRESOURCETYPE Type;
    DWORD Usage;
    D3DPOOL Pool;
    D3DMULTISAMPLE_TYPE MultiSampleType;
    DWORD MultiSampleQuality;
    UINT Width;
    UINT Height;
};
typedef _D3DSURFACE_DESC D3DSURFACE_DESC;

struct _D3DCAPS9 {
    uint8_t opaque[304];
};
typedef _D3DCAPS9 D3DCAPS9;

struct _D3DADAPTER_IDENTIFIER9 {
    char Driver[512];
    char Description[512];
    char DeviceName[32];
    LARGE_INTEGER DriverVersion;
    DWORD VendorId;
    DWORD DeviceId;
    DWORD SubSysId;
    DWORD Revision;
    GUID DeviceIdentifier;
    DWORD WHQLLevel;
};
typedef _D3DADAPTER_IDENTIFIER9 D3DADAPTER_IDENTIFIER9;

// Interfaces D3D9 minimas (en structs BO1 solo son punteros de 4 bytes; Release() usado por r_utils.h)
struct ID3D9BaseStub {
    virtual ULONG AddRef() { return 1; }
    virtual ULONG Release() { return 0; }
    virtual ~ID3D9BaseStub() = default;
};

struct IDirect3D9 : ID3D9BaseStub {
    // No D3D9 format support on Vulkan.
    int CheckDeviceFormat(unsigned, int, int, unsigned, int, int) { return -1; }
};
struct IDirect3DDevice9 : ID3D9BaseStub {};
struct IDirect3DResource9 : ID3D9BaseStub {};
struct IDirect3DBaseTexture9 : IDirect3DResource9 {};
struct IDirect3DTexture9 : IDirect3DBaseTexture9 {};
struct IDirect3DVolumeTexture9 : IDirect3DBaseTexture9 {};
struct IDirect3DCubeTexture9 : IDirect3DBaseTexture9 {};
struct IDirect3DSurface9 : IDirect3DResource9 {};
struct IDirect3DVertexBuffer9 : IDirect3DResource9 {};
struct IDirect3DIndexBuffer9 : IDirect3DResource9 {};
struct IDirect3DVertexShader9 : ID3D9BaseStub {};
struct IDirect3DPixelShader9 : ID3D9BaseStub {};
struct IDirect3DVertexDeclaration9 : ID3D9BaseStub {};
struct IDirect3DQuery9 : ID3D9BaseStub {};
struct IDirect3DStateBlock9 : ID3D9BaseStub {};
struct IDirect3DSwapChain9 : ID3D9BaseStub {};
