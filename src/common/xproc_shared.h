#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d12.h>
#include <cstdint>

// DualGPU-NeuralBridge Cross-Process Neural Bridge Protocol (v2.3 - Universal D3D12 + DLSS)
// Process A (version.dll / xinput1_4.dll proxy on Game GPU) ->
// Process B (nvngx.dll_xproc_worker.exe on Display / DLSS 5 + MFG GPU)

static constexpr uint32_t kXProcMagic   = 0x58504E52; // 'XPNR'
static constexpr uint32_t kXProcVersion = 2;
static constexpr uint32_t kRingSlots    = 3;

// Max 4K 3840x2160 x 8 bytes (RGBA16F HDR Color / RGBA16F or RG32F 4K MotionVectors)
// 3840 * 8 = 30720 (256-byte aligned) -> 30720 * 2160 = 66,355,200 -> 64KB aligned = 66,387,968 (1013 * 65536)
static constexpr uint64_t kMaxPlaneBytes = 66387968ull; // 1013 * 65536 (~63.3 MB)
static constexpr uint64_t kMaxDepthBytes = 33226752ull; // 507 * 65536 (~31.7 MB, Depth <= 4 Bpp)
static constexpr uint64_t kColorOff      = 0ull;
static constexpr uint64_t kDepthOff      = kMaxPlaneBytes;
static constexpr uint64_t kMVecOff       = kMaxPlaneBytes + kMaxDepthBytes;
static constexpr uint64_t kSlotStride    = kMaxPlaneBytes * 2ull + kMaxDepthBytes; // ~158.3 MB
static constexpr uint64_t kTotalHeapSize = kSlotStride * kRingSlots; // ~475 MB

static constexpr const wchar_t* kShmName   = L"Local\\DualGpuNeuralBridgeShm_v2";
static constexpr const wchar_t* kHeapName  = L"Local\\DualGpuNeuralBridgeHeap_v2";
static constexpr const wchar_t* kFenceName = L"Local\\DualGpuNeuralBridgeFence_v2";

struct XProcSlotMeta {
    volatile uint64_t frameId;
    uint32_t colorWidth;
    uint32_t colorHeight;
    uint32_t colorFormat;
    uint32_t colorRowPitch;

    uint32_t hasDepth;
    uint32_t depthWidth;
    uint32_t depthHeight;
    uint32_t depthFormat;
    uint32_t depthRowPitch;

    uint32_t hasMVec;
    uint32_t mvWidth;
    uint32_t mvHeight;
    uint32_t mvFormat;
    uint32_t mvRowPitch;

    float    mvScaleX;
    float    mvScaleY;
    int32_t  reset;
    int32_t  depthInverted;

    uint32_t hasJitter;
    float    jitterX;
    float    jitterY;

    int64_t  publishQpc;
};

struct XProcLiveStats {
    volatile uint32_t reloadSeq;        // Incremented by Dashboard UI to trigger instant live INI hot-reload
    volatile uint32_t gameGpuLuidLow;   // Producer D3D12 adapter LUID.LowPart (prevents Worker picking same GPU!)
    volatile uint32_t workerGpuLuidLow; // Worker D3D12 adapter LUID.LowPart
    volatile uint32_t fgMultiLive;      // Active FG multiplier (1..4)
    volatile uint32_t presetLive;       // 1 = Full-FP8, 2 = Light-FP8
    volatile uint32_t viewModeLive;     // 0 = DLSS5+FG, 1 = Split, 2 = Input
    volatile uint32_t menuBypassLive;   // 1 = 2D menu bypass active
    volatile uint32_t isHdr;            // 1 = HDR10 / scRGB
    volatile uint32_t mvWidth;          // Current DLSS internal render width
    volatile uint32_t mvHeight;         // Current DLSS internal render height
    volatile float    baseFps;          // Real game FPS
    volatile float    presentFps;       // Output presented FPS (with MFG)
    volatile float    bridgeLatMs;      // Added bridge latency (ms)
    volatile float    gpuLatMs;         // Worker GPU + DMA latency (ms)
    volatile float    depthPct;         // % frames with Depth captured
    volatile float    mvecPct;          // % frames with MotionVectors captured
    volatile float    jitPct;           // % frames with Jitter captured
    volatile uint64_t skippedTotal;     // Cumulative skipped frames
    char              activeExe[128];   // Active game executable basename
    char              xprocDirUtf8[260];// Active xproc directory (UTF-8)
};

struct XProcSharedMemory {
    uint32_t magic;
    uint32_t version;
    volatile uint32_t producerPid;
    volatile uint32_t workerPid;
    volatile uint64_t gameHwnd;
    volatile uint32_t gameWidth;
    volatile uint32_t gameHeight;
    volatile uint32_t gameFormat;
    volatile uint32_t gameColorSpace;   // 0xFFFFFFFF = unset; otherwise DXGI_COLOR_SPACE_TYPE from SetColorSpace1
    volatile uint32_t shutdownFlag;
    volatile uint32_t generation;
    volatile uint64_t latestFrameId;
    volatile uint32_t ngxEvalCount;
    volatile uint32_t presentCount;

    volatile uint32_t bridgeActive;
    volatile float    targetProducerFps;
    volatile uint64_t consumedFrameId;

    XProcSlotMeta  slots[kRingSlots];
    XProcLiveStats live;
};

// Standard NVIDIA NGX Parameter COM-like interface
typedef uint32_t NVSDK_NGX_Result;
static constexpr NVSDK_NGX_Result NVSDK_NGX_Result_Success = 0x00000001;

struct ID3D11Resource;
struct NVSDK_NGX_Parameter {
    virtual void Set(const char *InName, unsigned long long InValue) = 0;
    virtual void Set(const char *InName, float InValue) = 0;
    virtual void Set(const char *InName, double InValue) = 0;
    virtual void Set(const char *InName, unsigned int InValue) = 0;
    virtual void Set(const char *InName, int InValue) = 0;
    virtual void Set(const char *InName, ID3D11Resource *InValue) = 0;
    virtual void Set(const char *InName, ID3D12Resource *InValue) = 0;
    virtual void Set(const char *InName, void *InValue) = 0;

    virtual NVSDK_NGX_Result Get(const char *InName, unsigned long long *OutValue) const = 0;
    virtual NVSDK_NGX_Result Get(const char *InName, float *OutValue) const = 0;
    virtual NVSDK_NGX_Result Get(const char *InName, double *OutValue) const = 0;
    virtual NVSDK_NGX_Result Get(const char *InName, unsigned int *OutValue) const = 0;
    virtual NVSDK_NGX_Result Get(const char *InName, int *OutValue) const = 0;
    virtual NVSDK_NGX_Result Get(const char *InName, ID3D11Resource **OutValue) const = 0;
    virtual NVSDK_NGX_Result Get(const char *InName, ID3D12Resource **OutValue) const = 0;
    virtual NVSDK_NGX_Result Get(const char *InName, void **OutValue) const = 0;

    virtual void Reset() = 0;
};

struct NVSDK_NGX_LoggingInfo {
    void (__stdcall *LoggingCallback)(const char *message, int loggingLevel, int sourceComponent);
    int MinimumLoggingLevel;
    bool DisableOtherLoggingSinks;
};
struct NVSDK_NGX_PathListInfo {
    const wchar_t * const *Path;
    unsigned int Length;
};
struct NVSDK_NGX_FeatureCommonInfo {
    NVSDK_NGX_PathListInfo PathListInfo;
    void *InternalData;
    NVSDK_NGX_LoggingInfo LoggingInfo;
};

inline uint32_t AlignUp(uint32_t v, uint32_t a) {
    return (v + a - 1u) & ~(a - 1u);
}

inline uint32_t BytesPerPixel(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R11G11B10_FLOAT:
        case DXGI_FORMAT_R16G16_FLOAT:
        case DXGI_FORMAT_R16G16_UNORM:
        case DXGI_FORMAT_R16G16_SNORM:
        case DXGI_FORMAT_R32_FLOAT:
        case DXGI_FORMAT_D32_FLOAT:
        case DXGI_FORMAT_R32_TYPELESS:
        case DXGI_FORMAT_D24_UNORM_S8_UINT:
        case DXGI_FORMAT_R24G8_TYPELESS:
        case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
            return 4;
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_UNORM:
        case DXGI_FORMAT_R32G32_FLOAT:
            return 8;
        case DXGI_FORMAT_R16_FLOAT:
        case DXGI_FORMAT_R16_UNORM:
        case DXGI_FORMAT_D16_UNORM:
        case DXGI_FORMAT_R16_TYPELESS:
            return 2;
        default:
            return 0;
    }
}

inline DXGI_FORMAT ResolveCopyableFormat(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R32_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT:
            return DXGI_FORMAT_R32_FLOAT;
        case DXGI_FORMAT_R32G8X24_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
            return DXGI_FORMAT_R32_FLOAT;
        case DXGI_FORMAT_R24G8_TYPELESS:
        case DXGI_FORMAT_D24_UNORM_S8_UINT:
            return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        case DXGI_FORMAT_R16_TYPELESS:
        case DXGI_FORMAT_D16_UNORM:
            return DXGI_FORMAT_R16_UNORM;
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
            return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_R16G16_TYPELESS:
            return DXGI_FORMAT_R16G16_FLOAT;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
            return DXGI_FORMAT_R16G16B16A16_FLOAT;
        default:
            return fmt;
    }
}
