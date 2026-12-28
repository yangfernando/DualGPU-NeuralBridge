// ============================================================================
// DualGPU-NeuralBridge Unified Producer (v2.3)
// Builds into TWO universal D3D12 + DLSS proxy targets from one single source:
//   1. core\xproc_proxy_version.dll (-DXPROC_BUILD_VERSION_PROXY):
//      Drop-in version.dll proxy for Streamline / delayed DXGI & standard D3D12+DLSS games.
//   2. core\xproc_proxy_xinput.dll (-DXPROC_BUILD_XINPUT_PROXY):
//      Drop-in xinput1_4.dll proxy for D3D12 + DLSS games importing XInput 1.4.
// ============================================================================
#include "../common/xproc_shared.h"
#include "../common/gpu_stage_time.h"
#include "../common/frame_flow.h"
#include <dxgi1_6.h>
#include <mmsystem.h>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <cwchar>
#include <algorithm>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "winmm.lib")

#ifdef XPROC_BUILD_XINPUT_PROXY
// Real System32\xinput1_4.dll export pointers (populated lazily outside DllMain)
extern "C" {
void* g_real_XInputGetState = nullptr;
void* g_real_XInputSetState = nullptr;
void* g_real_XInputGetCapabilities = nullptr;
void* g_real_XInputEnable = nullptr;
void* g_real_XInputGetBatteryInformation = nullptr;
void* g_real_XInputGetKeystroke = nullptr;
void* g_real_XInputGetAudioDeviceIds = nullptr;
void* g_real_Ord100 = nullptr;
void* g_real_Ord101 = nullptr;
void* g_real_Ord102 = nullptr;
void* g_real_Ord103 = nullptr;
void* g_real_Ord104 = nullptr;
void* g_real_Ord108 = nullptr;
void* g_real_Ord109 = nullptr;
}
static HMODULE g_hRealXInput = nullptr;
static INIT_ONCE g_initXInputOnce = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK InitRealXInputCb(PINIT_ONCE, PVOID, PVOID*) {
    wchar_t sysDir[MAX_PATH] = {};
    GetSystemDirectoryW(sysDir, MAX_PATH);
    wchar_t path[MAX_PATH] = {};
    swprintf_s(path, L"%s\\xinput1_4.dll", sysDir);
    g_hRealXInput = LoadLibraryW(path);
    if (!g_hRealXInput) return FALSE;
    g_real_XInputGetState              = (void*)GetProcAddress(g_hRealXInput, "XInputGetState");
    g_real_XInputSetState              = (void*)GetProcAddress(g_hRealXInput, "XInputSetState");
    g_real_XInputGetCapabilities       = (void*)GetProcAddress(g_hRealXInput, "XInputGetCapabilities");
    g_real_XInputEnable                = (void*)GetProcAddress(g_hRealXInput, "XInputEnable");
    g_real_XInputGetBatteryInformation = (void*)GetProcAddress(g_hRealXInput, "XInputGetBatteryInformation");
    g_real_XInputGetKeystroke          = (void*)GetProcAddress(g_hRealXInput, "XInputGetKeystroke");
    g_real_XInputGetAudioDeviceIds     = (void*)GetProcAddress(g_hRealXInput, "XInputGetAudioDeviceIds");
    g_real_Ord100                      = (void*)GetProcAddress(g_hRealXInput, (LPCSTR)(uintptr_t)100);
    g_real_Ord101                      = (void*)GetProcAddress(g_hRealXInput, (LPCSTR)(uintptr_t)101);
    g_real_Ord102                      = (void*)GetProcAddress(g_hRealXInput, (LPCSTR)(uintptr_t)102);
    g_real_Ord103                      = (void*)GetProcAddress(g_hRealXInput, (LPCSTR)(uintptr_t)103);
    g_real_Ord104                      = (void*)GetProcAddress(g_hRealXInput, (LPCSTR)(uintptr_t)104);
    g_real_Ord108                      = (void*)GetProcAddress(g_hRealXInput, (LPCSTR)(uintptr_t)108);
    g_real_Ord109                      = (void*)GetProcAddress(g_hRealXInput, (LPCSTR)(uintptr_t)109);
    return TRUE;
}

extern "C" void EnsureRealXInputLoaded() {
    InitOnceExecuteOnce(&g_initXInputOnce, InitRealXInputCb, nullptr, nullptr);
}
#endif

#ifdef XPROC_BUILD_VERSION_PROXY
// Real System32\version.dll export pointers (populated lazily outside DllMain)
extern "C" {
void* g_real_GetFileVersionInfoA = nullptr;
void* g_real_GetFileVersionInfoByHandle = nullptr;
void* g_real_GetFileVersionInfoExA = nullptr;
void* g_real_GetFileVersionInfoExW = nullptr;
void* g_real_GetFileVersionInfoSizeA = nullptr;
void* g_real_GetFileVersionInfoSizeExA = nullptr;
void* g_real_GetFileVersionInfoSizeExW = nullptr;
void* g_real_GetFileVersionInfoSizeW = nullptr;
void* g_real_GetFileVersionInfoW = nullptr;
void* g_real_VerFindFileA = nullptr;
void* g_real_VerFindFileW = nullptr;
void* g_real_VerInstallFileA = nullptr;
void* g_real_VerInstallFileW = nullptr;
void* g_real_VerLanguageNameA = nullptr;
void* g_real_VerLanguageNameW = nullptr;
void* g_real_VerQueryValueA = nullptr;
void* g_real_VerQueryValueW = nullptr;
}
static HMODULE g_hRealVersion = nullptr;
static INIT_ONCE g_initVersionOnce = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK InitRealVersionCb(PINIT_ONCE, PVOID, PVOID*) {
    wchar_t sysDir[MAX_PATH] = {};
    GetSystemDirectoryW(sysDir, MAX_PATH);
    wchar_t path[MAX_PATH] = {};
    swprintf_s(path, L"%s\\version.dll", sysDir);
    g_hRealVersion = LoadLibraryW(path);
    if (!g_hRealVersion) return FALSE;
    g_real_GetFileVersionInfoA        = (void*)GetProcAddress(g_hRealVersion, "GetFileVersionInfoA");
    g_real_GetFileVersionInfoByHandle = (void*)GetProcAddress(g_hRealVersion, "GetFileVersionInfoByHandle");
    g_real_GetFileVersionInfoExA      = (void*)GetProcAddress(g_hRealVersion, "GetFileVersionInfoExA");
    g_real_GetFileVersionInfoExW      = (void*)GetProcAddress(g_hRealVersion, "GetFileVersionInfoExW");
    g_real_GetFileVersionInfoSizeA    = (void*)GetProcAddress(g_hRealVersion, "GetFileVersionInfoSizeA");
    g_real_GetFileVersionInfoSizeExA  = (void*)GetProcAddress(g_hRealVersion, "GetFileVersionInfoSizeExA");
    g_real_GetFileVersionInfoSizeExW  = (void*)GetProcAddress(g_hRealVersion, "GetFileVersionInfoSizeExW");
    g_real_GetFileVersionInfoSizeW    = (void*)GetProcAddress(g_hRealVersion, "GetFileVersionInfoSizeW");
    g_real_GetFileVersionInfoW        = (void*)GetProcAddress(g_hRealVersion, "GetFileVersionInfoW");
    g_real_VerFindFileA               = (void*)GetProcAddress(g_hRealVersion, "VerFindFileA");
    g_real_VerFindFileW               = (void*)GetProcAddress(g_hRealVersion, "VerFindFileW");
    g_real_VerInstallFileA            = (void*)GetProcAddress(g_hRealVersion, "VerInstallFileA");
    g_real_VerInstallFileW            = (void*)GetProcAddress(g_hRealVersion, "VerInstallFileW");
    g_real_VerLanguageNameA           = (void*)GetProcAddress(g_hRealVersion, "VerLanguageNameA");
    g_real_VerLanguageNameW           = (void*)GetProcAddress(g_hRealVersion, "VerLanguageNameW");
    g_real_VerQueryValueA             = (void*)GetProcAddress(g_hRealVersion, "VerQueryValueA");
    g_real_VerQueryValueW             = (void*)GetProcAddress(g_hRealVersion, "VerQueryValueW");
    return TRUE;
}

extern "C" void EnsureRealVersionLoaded() {
    InitOnceExecuteOnce(&g_initVersionOnce, InitRealVersionCb, nullptr, nullptr);
}
#endif

typedef HRESULT (WINAPI *PFN_CreateDXGIFactory)(REFIID, void**);
typedef HRESULT (WINAPI *PFN_CreateDXGIFactory1)(REFIID, void**);
typedef HRESULT (WINAPI *PFN_CreateDXGIFactory2)(UINT, REFIID, void**);

typedef HRESULT (WINAPI *PFN_CreateSwapChain)(
    IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
typedef HRESULT (WINAPI *PFN_CreateSwapChainForHwnd)(
    IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**);
typedef HRESULT (WINAPI *PFN_Present)(IDXGISwapChain*, UINT, UINT);
typedef HRESULT (WINAPI *PFN_Present1)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
typedef HRESULT (WINAPI *PFN_ResizeBuffers)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
typedef HRESULT (WINAPI *PFN_SetColorSpace1)(IDXGISwapChain3*, DXGI_COLOR_SPACE_TYPE);
typedef HRESULT (WINAPI *PFN_ResizeBuffers1)(IDXGISwapChain3*, UINT, UINT, UINT, DXGI_FORMAT, UINT, const UINT*, IUnknown* const*);
typedef void    (WINAPI *PFN_ExecuteCommandLists)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
using PFN_LoadLibraryExW = HMODULE (WINAPI *)(LPCWSTR, HANDLE, DWORD);

typedef NVSDK_NGX_Result (__cdecl *PFN_NGX_EvaluateFeature)(
    ID3D12GraphicsCommandList*, void*, NVSDK_NGX_Parameter*, void*);
using PFN_NGX_CreateFeature = NVSDK_NGX_Result (__cdecl *)(
    ID3D12GraphicsCommandList*, uint32_t, NVSDK_NGX_Parameter*, void**);

static PFN_CreateDXGIFactory  g_real_CreateDXGIFactory  = nullptr;
static PFN_CreateDXGIFactory1 g_real_CreateDXGIFactory1 = nullptr;
static PFN_CreateDXGIFactory2 g_real_CreateDXGIFactory2 = nullptr;

static CRITICAL_SECTION g_cs;
static bool g_csInit = false;
static CRITICAL_SECTION g_capCs;
static bool g_capCsInit = false;
static bool g_isTarget = false;
static bool g_useEnhancedBarriers = false;
static int  g_iatPatchedCount = 0;
static bool g_inlineDxgiHooked = false;
static bool g_timerBoosted = false;
static int  g_blockInGameDlssG = 1;
static wchar_t g_xprocDir[MAX_PATH] = {};
static wchar_t g_exeBase[128] = {};

static PFN_CreateSwapChain        g_origCreateSwapChain = nullptr;
static PFN_CreateSwapChainForHwnd g_origCreateSwapChainForHwnd = nullptr;
static PFN_Present                g_origPresent = nullptr;
static PFN_Present1               g_origPresent1 = nullptr;
static PFN_ResizeBuffers          g_origResizeBuffers = nullptr;
static PFN_SetColorSpace1         g_origSetColorSpace1 = nullptr;
static PFN_ResizeBuffers1         g_origResizeBuffers1 = nullptr;
static PFN_ExecuteCommandLists    g_origExecuteCommandLists = nullptr;
static PFN_ExecuteCommandLists    g_origRawExecuteCommandLists = nullptr;
static bool g_rawExecChecked = false;
static bool g_rawExecHooked = false;
static PFN_LoadLibraryExW         g_origLoadLibraryExW = nullptr;
static bool g_loadLibHooked = false;
static PFN_NGX_EvaluateFeature    g_origNgxEval = nullptr;
static PFN_NGX_CreateFeature      g_origNgxCreate = nullptr;
static bool g_ngxHookAttempted = false;
static bool g_ngxHookInstalled = false;
static bool g_ngxCreateHooked = false;
static bool g_ngxCreateFlagsValid = false;
static int  g_ngxCreateFlags = 0;

static ID3D12Device*               g_dev = nullptr;
static ID3D12CommandQueue*         g_queue = nullptr;
static ID3D12CommandQueue*         g_copyQueue = nullptr;
static bool                        g_hasAsyncCopy = false;
static IDXGISwapChain3*            g_swapChain = nullptr;
static HWND                        g_gameHwnd = nullptr;
static uint32_t                    g_width = 0;
static uint32_t                    g_height = 0;
static DXGI_FORMAT                 g_format = DXGI_FORMAT_UNKNOWN;

static ID3D12Heap*                 g_sharedHeap = nullptr;
static ID3D12Resource*             g_sharedBuf = nullptr;
static HANDLE                      g_hSharedHeap = nullptr;
static ID3D12Fence*                g_sharedFence = nullptr;
static HANDLE                      g_hSharedFence = nullptr;
static HANDLE g_framePublished = nullptr, g_planeHandle = nullptr, g_releaseHandle = nullptr;
static HANDLE g_releaseEvent = nullptr;
static ID3D12Fence* g_planesReady = nullptr;
static ID3D12Fence* g_readerDone = nullptr;
static uint64_t g_slotWaits = 0, g_slotTimeouts = 0, g_dirTimeouts = 0, g_dmaTimeouts = 0;
static uint64_t g_splitUploads = 0;
static double g_slotWaitMs = 0, g_slotMaxMs = 0;

static ID3D12Fence*                g_dirReadyFence = nullptr;
static HANDLE                      g_dirReadyEv = nullptr;
static ID3D12Fence*                g_dmaDoneFence = nullptr;
static HANDLE                      g_dmaDoneEv = nullptr;
// Different game queues can finish out of order. Never let a newer capture
// on a fast queue satisfy an older capture's wait on another queue.
static constexpr uint32_t          kCapSlots = 4;
static ID3D12Fence*                g_capDoneFence[kCapSlots] = {};
static uint64_t                    g_capSlotAuxVal[kCapSlots] = {};
static GpuStageTime<kRingSlots>    g_stageColor, g_stageUpload, g_stageAux;
static bool                        g_stageStats = false;
static HANDLE                      g_capWaitEv = nullptr;
static ID3D12Fence*                g_auxDmaDoneFence = nullptr;
static HANDLE                      g_auxDmaDoneEv = nullptr;

static ID3D12CommandAllocator*     g_dirAlloc[kRingSlots] = {};
static ID3D12GraphicsCommandList*  g_dirCl = nullptr;
static ID3D12GraphicsCommandList7* g_dirCl7 = nullptr;
static ID3D12CommandAllocator*     g_dmaAlloc[kRingSlots] = {};
static ID3D12GraphicsCommandList*  g_dmaCl = nullptr;
static ID3D12CommandAllocator*     g_auxDmaAlloc[kRingSlots] = {};
static ID3D12GraphicsCommandList*  g_auxDmaCl = nullptr;


static ID3D12Resource*             g_stgColor[kRingSlots] = {};
static uint32_t                    g_stgColW = 0, g_stgColH = 0;
static DXGI_FORMAT                 g_stgColFmt = DXGI_FORMAT_UNKNOWN;

static ID3D12Resource*             g_stgDepth[kCapSlots] = {};
static uint32_t                    g_stgDepthW = 0, g_stgDepthH = 0;
static DXGI_FORMAT                 g_stgDepthFmt = DXGI_FORMAT_UNKNOWN;

static ID3D12Resource*             g_stgMVec[kCapSlots] = {};
static uint32_t                    g_stgMvW = 0, g_stgMvH = 0;
static DXGI_FORMAT                 g_stgMvFmt = DXGI_FORMAT_UNKNOWN;

static uint64_t                    g_slotDirVal[kRingSlots] = {};
static uint64_t                    g_slotDmaVal[kRingSlots] = {};
static uint64_t                    g_slotAuxDmaVal[kRingSlots] = {};
static uint64_t                    g_capSeq = 0;
static uint64_t                    g_capDoneSeq[kCapSlots] = {};
static uint64_t                    g_capSlotDmaVal[kCapSlots] = {};
static uint64_t                    g_auxSeq = 0;
static uint64_t                    g_earlyAuxDmaCount = 0;
static uint64_t                    g_totalAuxCapCount = 0;
static uint64_t                    g_capDupSkipCount = 0;
static uint64_t                    g_capBusySkipCount = 0;
static uint64_t                    g_capStaleDropCount = 0;
static uint64_t                    g_capDropFlushCount = 0;
static uint64_t                    g_capUnsubSkipCount = 0;
static uint64_t                    g_capCrossQueueCount = 0;
static uint64_t                    g_dropBusyCount = 0;
static uint64_t                    g_dirLagSum = 0;
static uint64_t                    g_capLagSum = 0;
static uint64_t                    g_dmaLagSum = 0;
static uint64_t                    g_lagSamples = 0;
static bool                        g_forceResetAfterDrop = false;
static bool                        g_wasBridgeActive = false;
static int                         g_earlyAuxDma = 0;

static HANDLE                      g_hShm = nullptr;
static XProcSharedMemory*          g_shm = nullptr;
static volatile uint64_t           g_frameCounter = 0;
static bool                        g_ready = false;
static bool                        g_workerLaunched = false;

static LARGE_INTEGER               g_qpcFreq = {};
static LARGE_INTEGER               g_nextPaceTick = {};

// Reflex-style Low-Latency Queue Cap + Adaptive JIT Pacer (eliminates GPU-bound queue buildup!)
//   LowLatencyMode=0 : Off
//   LowLatencyMode=1 : Reflex JIT (max 1 in-flight GPU frame + closed-loop JIT sleep, ~0% FPS loss)
//   LowLatencyMode=2 : Ultra 0-Queue (wait current frame GPU finish, lowest latency)
static int                         g_lowLatencyMode = 1;
static HANDLE                      g_reflexEv = nullptr;
static HANDLE                      g_hiResTimer = nullptr;
static INIT_ONCE                   g_hiResTimerOnce = INIT_ONCE_STATIC_INIT;
static double                      g_jitSleepMs = 0.0;
static LARGE_INTEGER               g_lastReflexLogTick = {};
static uint64_t                    g_reflexLogFrames = 0;
static double                      g_reflexWaitSumMs = 0.0;
static double                      g_reflexJitSumMs = 0.0;
static double                      g_reflexMaxWaitMs = 0.0;

struct PendingNgxCapture {
    uint64_t seq;
    uint64_t gpuDoneVal;
    LONGLONG submitQpc;
    uint32_t capSlot;
    uint32_t auxSlotIdx;
    bool     valid;
    bool     submitted;
    bool     sameQueue;
    uint32_t hasDepth;
    uint32_t depthW, depthH, depthFmt, depthPitch;
    uint32_t hasMVec;
    uint32_t mvW, mvH, mvFmt, mvPitch;
    float    mvScaleX, mvScaleY;
    int32_t  reset;
    uint32_t hasJitter;
    float    jitterX, jitterY;
    ID3D12CommandList* recordCl;
    bool     auxDmaDispatched;
};
static PendingNgxCapture g_capRing[kCapSlots] = {};
static bool g_loggedFirstNgx = false;
static bool g_loggedFirstPresent = false;
static thread_local bool g_inPresent = false;

static constexpr uint32_t kLogRingCap = 64;
static constexpr uint32_t kLogLineMax = 512;
struct AsyncLogRing {
    CRITICAL_SECTION cs;
    HANDLE           ev;
    HANDLE           thread;
    bool             csInit;
    volatile bool    inDllMain;
    volatile bool    threadStarted;
    volatile bool    shuttingDown;
    uint32_t         head;
    uint32_t         tail;
    uint32_t         count;
    char             lines[kLogRingCap][kLogLineMax];
};
static AsyncLogRing g_logRing = {};

static void WriteLogLineSync(const char* line) {
    if (!g_xprocDir[0] || !line || !line[0]) return;
    wchar_t logPath[MAX_PATH] = {};
    swprintf_s(logPath, L"%sproducer.log", g_xprocDir);
    FILE* f = nullptr;
    if (_wfopen_s(&f, logPath, L"a") == 0 && f) {
        fputs(line, f);
        fputc('\n', f);
        fclose(f);
    }
}

static DWORD WINAPI ProducerLogThreadProc(LPVOID) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    char batch[kLogRingCap][kLogLineMax];
    for (;;) {
        WaitForSingleObject(g_logRing.ev, 250);
        uint32_t n = 0;
        bool done = false;
        EnterCriticalSection(&g_logRing.cs);
        while (g_logRing.count > 0 && n < kLogRingCap) {
            strncpy_s(batch[n], g_logRing.lines[g_logRing.head], _TRUNCATE);
            g_logRing.head = (g_logRing.head + 1) % kLogRingCap;
            g_logRing.count--;
            n++;
        }
        done = (g_logRing.shuttingDown && g_logRing.count == 0);
        LeaveCriticalSection(&g_logRing.cs);

        if (n > 0 && g_xprocDir[0]) {
            wchar_t logPath[MAX_PATH] = {};
            swprintf_s(logPath, L"%sproducer.log", g_xprocDir);
            FILE* f = nullptr;
            if (_wfopen_s(&f, logPath, L"a") == 0 && f) {
                for (uint32_t i = 0; i < n; ++i) {
                    fputs(batch[i], f);
                    fputc('\n', f);
                }
                fclose(f);
            }
        }
        if (done) break;
    }
    return 0;
}

static void EnsureProducerLogThreadStarted() {
    if (g_logRing.threadStarted || g_logRing.inDllMain || !g_logRing.csInit || g_logRing.shuttingDown) return;
    EnterCriticalSection(&g_logRing.cs);
    if (!g_logRing.threadStarted && !g_logRing.shuttingDown) {
        if (!g_logRing.ev) g_logRing.ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (g_logRing.ev) {
            HANDLE h = CreateThread(nullptr, 0, ProducerLogThreadProc, nullptr, 0, nullptr);
            if (h) {
                g_logRing.thread = h;
                g_logRing.threadStarted = true;
            }
        }
    }
    LeaveCriticalSection(&g_logRing.cs);
}

static void Log(const char* fmt, ...) {
    if (!g_xprocDir[0]) return;
    char msg[kLogLineMax] = {};
    SYSTEMTIME st; GetLocalTime(&st);
    int prefixLen = _snprintf_s(msg, sizeof(msg), _TRUNCATE,
        "%02u:%02u:%02u.%03u [P:%lu] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, GetCurrentProcessId());
    if (prefixLen < 0) prefixLen = 0;
    if ((size_t)prefixLen < sizeof(msg) - 1) {
        va_list ap; va_start(ap, fmt);
        _vsnprintf_s(msg + prefixLen, sizeof(msg) - (size_t)prefixLen, _TRUNCATE, fmt, ap);
        va_end(ap);
    }

    if (g_logRing.inDllMain || !g_logRing.csInit || g_logRing.shuttingDown) {
        WriteLogLineSync(msg);
        return;
    }

    EnsureProducerLogThreadStarted();
    if (!g_logRing.threadStarted) {
        WriteLogLineSync(msg);
        return;
    }

    EnterCriticalSection(&g_logRing.cs);
    if (g_logRing.count >= kLogRingCap) {
        g_logRing.head = (g_logRing.head + 1) % kLogRingCap;
        g_logRing.count--;
    }
    strncpy_s(g_logRing.lines[g_logRing.tail], msg, _TRUNCATE);
    g_logRing.tail = (g_logRing.tail + 1) % kLogRingCap;
    g_logRing.count++;
    LeaveCriticalSection(&g_logRing.cs);
    if (g_logRing.ev) SetEvent(g_logRing.ev);
}

static inline D3D12_TEXTURE_BARRIER MakeTexBarrier(
    ID3D12Resource* res,
    D3D12_BARRIER_SYNC syncBefore, D3D12_BARRIER_ACCESS accBefore, D3D12_BARRIER_LAYOUT layBefore,
    D3D12_BARRIER_SYNC syncAfter,  D3D12_BARRIER_ACCESS accAfter,  D3D12_BARRIER_LAYOUT layAfter)
{
    D3D12_TEXTURE_BARRIER tb = {};
    tb.SyncBefore = syncBefore;
    tb.SyncAfter  = syncAfter;
    tb.AccessBefore = accBefore;
    tb.AccessAfter  = accAfter;
    tb.LayoutBefore = layBefore;
    tb.LayoutAfter  = layAfter;
    tb.pResource    = res;
    tb.Subresources.IndexOrFirstMipLevel = 0xFFFFFFFFu;
    tb.Flags = D3D12_TEXTURE_BARRIER_FLAG_NONE;
    return tb;
}

static ID3D12Resource* CreateVramStagingTex(uint32_t w, uint32_t h, DXGI_FORMAT fmt) {
    D3D12_HEAP_PROPERTIES hp = {};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    ID3D12Resource* res = nullptr;

    if (g_useEnhancedBarriers && g_dev) {
        ID3D12Device10* dev10 = nullptr;
        if (SUCCEEDED(g_dev->QueryInterface(IID_PPV_ARGS(&dev10))) && dev10) {
            D3D12_RESOURCE_DESC1 rd1 = {};
            rd1.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            rd1.Width = w; rd1.Height = h; rd1.DepthOrArraySize = 1; rd1.MipLevels = 1;
            rd1.Format = fmt; rd1.SampleDesc.Count = 1; rd1.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
            // Enhanced-Barrier layout transitions (LAYOUT_COMMON <-> LAYOUT_COPY_DEST) require Flags = NONE
            rd1.Flags = D3D12_RESOURCE_FLAG_NONE;
            dev10->CreateCommittedResource3(&hp, D3D12_HEAP_FLAG_NONE, &rd1,
                                            D3D12_BARRIER_LAYOUT_COMMON, nullptr, nullptr, 0, nullptr,
                                            IID_PPV_ARGS(&res));
            dev10->Release();
            if (res) return res;
        }
    }

    D3D12_RESOURCE_DESC rd = {};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = w; rd.Height = h; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
    rd.Format = fmt; rd.SampleDesc.Count = 1; rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
    if (FAILED(g_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&res)))) {
        rd.Flags = D3D12_RESOURCE_FLAG_NONE;
        if (FAILED(g_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&res)))) {
            return nullptr;
        }
    }
    return res;
}

static bool WaitFenceTimeoutMs(ID3D12Fence* fence, uint64_t val, HANDLE ev, DWORD timeoutMs) {
    if (!fence || val == 0 || fence->GetCompletedValue() >= val) return true;
    if (!ev) return false;
    ULONGLONG deadline = GetTickCount64() + timeoutMs;
    for (;;) {
        if (fence->GetCompletedValue() >= val) return true;
        ULONGLONG now = GetTickCount64();
        if (now >= deadline) return (fence->GetCompletedValue() >= val);
        DWORD remMs = (DWORD)(deadline - now);
        if (remMs == 0) remMs = 1;
        ResetEvent(ev);
        if (FAILED(fence->SetEventOnCompletion(val, ev))) {
            return (fence->GetCompletedValue() >= val);
        }
        if (fence->GetCompletedValue() >= val) return true;
        DWORD r = WaitForSingleObject(ev, remMs);
        if (fence->GetCompletedValue() >= val) return true;
        if (r == WAIT_TIMEOUT && timeoutMs <= 15) return false;
    }
}

static bool WaitForReader(uint64_t fid) {
    if (fid <= kRingSlots) return true;
    const auto done = g_readerDone ? g_readerDone->GetCompletedValue() : 0;
    const uint64_t consumed = g_shm->consumedFrameId;
    if (FrameSlotReleased(fid, done, consumed)) return true;
    if (!done && !consumed) return true; // legacy peers with no acknowledgements
    if (done == UINT64_MAX) return false;

    LARGE_INTEGER start{}, now{};
    QueryPerformanceCounter(&start);
    if (done) {
        // Only a saturated ring waits. The worker's GPU releases the slot
        // after its last read, independently of presenter or CPU scheduling.
        WaitFenceTimeoutMs(g_readerDone, fid - kRingSlots + 1, g_releaseEvent, 12);
    } else {
        // Older workers publish CPU acknowledgements only.
        while (g_shm->bridgeActive && g_shm->consumedFrameId < fid - kRingSlots) {
            QueryPerformanceCounter(&now);
            if (now.QuadPart - start.QuadPart >= g_qpcFreq.QuadPart / 500) break;
            SwitchToThread();
        }
    }
    QueryPerformanceCounter(&now);
    const double ms = 1000.0 * double(now.QuadPart - start.QuadPart) / double(g_qpcFreq.QuadPart);
    ++g_slotWaits;
    g_slotWaitMs += ms;
    g_slotMaxMs = std::max(g_slotMaxMs, ms);
    return FrameSlotReleased(fid, g_readerDone ? g_readerDone->GetCompletedValue() : 0,
                             g_shm->consumedFrameId);
}

struct DmaGuard {
    DmaGuard() { EnterCriticalSection(&g_cs); }
    ~DmaGuard() { LeaveCriticalSection(&g_cs); }
};

static void WaitAllInFlight() {
    DmaGuard guard;
    // A staging resize can happen before the current frame has been submitted.
    uint64_t dir = 0, dma = 0;
    for (unsigned i = 0; i < kRingSlots; ++i) {
        dir = std::max(dir, g_slotDirVal[i]);
        dma = std::max(dma, g_slotDmaVal[i]);
    }
    if (dir) WaitFenceTimeoutMs(g_dirReadyFence, dir, g_dirReadyEv, 1000);
    if (dma) WaitFenceTimeoutMs(g_dmaDoneFence, dma, g_dmaDoneEv, 1000);
    if (g_auxSeq > 0) {
        WaitFenceTimeoutMs(g_auxDmaDoneFence, g_auxSeq, g_auxDmaDoneEv, 1000);
    }
    if (g_capCsInit) {
        EnterCriticalSection(&g_capCs);
        for (unsigned i = 0; i < kCapSlots; ++i)
            if (g_capDoneSeq[i]) WaitFenceTimeoutMs(g_capDoneFence[i], g_capDoneSeq[i], g_capWaitEv, 1000);
        for (uint32_t i = 0; i < kCapSlots; ++i) {
            g_capRing[i].valid = false;
            g_capRing[i].submitted = false;
            g_capSlotDmaVal[i] = 0;
        }
        LeaveCriticalSection(&g_capCs);
    }
}

static bool EnsureStagingRing(ID3D12Resource** ring, uint32_t ringCount, uint32_t& curW, uint32_t& curH, DXGI_FORMAT& curFmt,
                              uint32_t w, uint32_t h, DXGI_FORMAT fmt) {
    if (ring[0] && curW == w && curH == h && curFmt == fmt) return true;
    EnterCriticalSection(&g_cs);
    if (ring[0] && curW == w && curH == h && curFmt == fmt) { LeaveCriticalSection(&g_cs); return true; }
    WaitAllInFlight();
    for (uint32_t i = 0; i < ringCount; ++i) {
        if (ring[i]) { ring[i]->Release(); ring[i] = nullptr; }
    }
    bool ok = true;
    for (uint32_t i = 0; i < ringCount; ++i) {
        ring[i] = CreateVramStagingTex(w, h, fmt);
        if (!ring[i]) ok = false;
    }
    if (ok) { curW = w; curH = h; curFmt = fmt; }
    LeaveCriticalSection(&g_cs);
    return ok;
}

static int DecodeModRmLen(const uint8_t* p, int i, bool* isRipRel) {
    uint8_t modrm = p[i++];
    uint8_t mod = (modrm >> 6) & 3;
    uint8_t rm  = modrm & 7;
    if (mod == 0 && rm == 5) { *isRipRel = true; return 0; }
    if (mod != 3 && rm == 4) {
        uint8_t sib = p[i++];
        if (mod == 0 && (sib & 7) == 5) i += 4;
    }
    if (mod == 1) i += 1;
    else if (mod == 2) i += 4;
    return i;
}

static int DecodePrologueInstrLen(const uint8_t* p, bool* isRipRel) {
    *isRipRel = false;
    int i = 0;
    uint8_t rex = 0;
    if ((p[i] & 0xF0) == 0x40) rex = p[i++];
    uint8_t op = p[i++];
    if (op >= 0x50 && op <= 0x5F) return i;
    if (op >= 0xB8 && op <= 0xBF) return i + ((rex & 0x08) ? 8 : 4);
    if (op == 0x83) {
        int next = DecodeModRmLen(p, i, isRipRel);
        return (next > 0) ? (next + 1) : 0;
    }
    if (op == 0x81 || op == 0xC7) {
        int next = DecodeModRmLen(p, i, isRipRel);
        return (next > 0) ? (next + 4) : 0;
    }
    if (op == 0x31 || op == 0x33 || op == 0x85 || op == 0x89 || op == 0x8B || op == 0x8D) {
        return DecodeModRmLen(p, i, isRipRel);
    }
    return 0;
}

static bool InstallInlineHook(void* target, void* detour, void** ppOrig) {
    uint8_t* p = (uint8_t*)target;
    int copied = 0;
    while (copied < 14) {
        bool ripRel = false;
        int len = DecodePrologueInstrLen(p + copied, &ripRel);
        if (len <= 0 || ripRel || copied + len > 32) {
            Log("InlineHook decode failed at offset=%d byte=0x%02X ripRel=%d", copied, p[copied], ripRel ? 1 : 0);
            return false;
        }
        copied += len;
    }
    uint8_t* tramp = (uint8_t*)VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) return false;
    memcpy(tramp, p, copied);
    tramp[copied + 0] = 0xFF;
    tramp[copied + 1] = 0x25;
    *(uint32_t*)(tramp + copied + 2) = 0;
    *(uint64_t*)(tramp + copied + 6) = (uint64_t)(p + copied);

    *ppOrig = tramp;
    MemoryBarrier();

    DWORD oldProt = 0;
    if (!VirtualProtect(p, copied, PAGE_EXECUTE_READWRITE, &oldProt)) {
        *ppOrig = nullptr;
        MemoryBarrier();
        VirtualFree(tramp, 0, MEM_RELEASE);
        return false;
    }
    p[0] = 0xFF;
    p[1] = 0x25;
    *(uint32_t*)(p + 2) = 0;
    *(uint64_t*)(p + 6) = (uint64_t)detour;
    for (int k = 14; k < copied; ++k) p[k] = 0x90;
    VirtualProtect(p, copied, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), p, copied);
    FlushInstructionCache(GetCurrentProcess(), tramp, 64);
    DWORD dummyProt = 0;
    VirtualProtect(tramp, 64, PAGE_EXECUTE_READ, &dummyProt);
    return true;
}

static bool ContainsIgnoreCaseW(const wchar_t* hay, const wchar_t* needle) {
    if (!hay || !needle || !*needle) return false;
    auto fold = [](wchar_t c) -> wchar_t {
        return (c >= L'A' && c <= L'Z') ? (wchar_t)(c + 32) : c;
    };
    for (const wchar_t* h = hay; *h; ++h) {
        const wchar_t* a = h;
        const wchar_t* b = needle;
        while (*a && *b && fold(*a) == fold(*b)) {
            ++a;
            ++b;
        }
        if (*b == L'\0') return true;
    }
    return false;
}

static bool IsBlockedDlssGPathSafe(LPCWSTR lpLibFileName) {
    __try {
        return ContainsIgnoreCaseW(lpLibFileName, L"sl_dlss_g") ||
               ContainsIgnoreCaseW(lpLibFileName, L"sl.dlss_g") ||
               ContainsIgnoreCaseW(lpLibFileName, L"nvngx_dlssg");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static HMODULE WINAPI Hook_LoadLibraryExW(LPCWSTR lpLibFileName, HANDLE hFile, DWORD dwFlags) {
    if (g_blockInGameDlssG != 0 && lpLibFileName != nullptr && IsBlockedDlssGPathSafe(lpLibFileName)) {
        static volatile LONG s_blockLogCount = 0;
        if (InterlockedIncrement(&s_blockLogCount) <= 16) {
            Log("Blocked in-game DLSS-G module on Game GPU: %ls", lpLibFileName);
        }
        SetLastError(ERROR_MOD_NOT_FOUND);
        return nullptr;
    }
    return g_origLoadLibraryExW(lpLibFileName, hFile, dwFlags);
}

static void TryInstallDlssGBlockerHook() {
    if (!g_isTarget || g_blockInGameDlssG == 0 || g_loadLibHooked) return;
    HMODULE hKb = GetModuleHandleW(L"kernelbase.dll");
    if (!hKb) return;
    void* fn = (void*)GetProcAddress(hKb, "LoadLibraryExW");
    if (!fn) return;
    if (InstallInlineHook(fn, (void*)Hook_LoadLibraryExW, (void**)&g_origLoadLibraryExW)) {
        g_loadLibHooked = true;
        Log("HOOK LIVE: kernelbase.dll!LoadLibraryExW (in-game DLSS-G blocker)");
    } else {
        Log("WARNING: Failed to install LoadLibraryExW DLSS-G blocker hook");
    }
}

static bool PatchVtable(void* obj, size_t index, void* hookFn, void** ppOrig) {
    if (!obj) return false;
    void** vtbl = *(void***)obj;
    if (!vtbl || vtbl[index] == hookFn) return true;
    DWORD oldProt = 0;
    if (!VirtualProtect(&vtbl[index], sizeof(void*), PAGE_EXECUTE_READWRITE, &oldProt)) return false;
    if (!*ppOrig) *ppOrig = vtbl[index];
    vtbl[index] = hookFn;
    VirtualProtect(&vtbl[index], sizeof(void*), oldProt, &oldProt);
    return true;
}

static void EnsureRawQueueExecHook(ID3D12GraphicsCommandList* cl);

static void CaptureNgxBuffers(ID3D12GraphicsCommandList* cl, NVSDK_NGX_Parameter* params) {
    if (!g_ready || !g_shm || !g_shm->bridgeActive || !cl || !params || !g_sharedBuf) return;

    ID3D12Resource* pMVec = nullptr;
    ID3D12Resource* pDepth = nullptr;
    params->Get("MotionVectors", &pMVec);
    params->Get("Depth", &pDepth);
    if (!pMVec) return;

    if (!g_rawExecChecked) EnsureRawQueueExecHook(cl);

    InterlockedIncrement(&g_shm->ngxEvalCount);

    float sx = 1.0f, sy = 1.0f;
    float jx = 0.0f, jy = 0.0f;
    uint32_t hasJit = 0;
    int reset = 0;
    uint32_t rw = 0, rh = 0;
    if (params->Get("MV.Scale.X", &sx) != NVSDK_NGX_Result_Success) sx = 1.0f;
    if (params->Get("MV.Scale.Y", &sy) != NVSDK_NGX_Result_Success) sy = 1.0f;
    if (params->Get("Jitter.Offset.X", &jx) == NVSDK_NGX_Result_Success &&
        params->Get("Jitter.Offset.Y", &jy) == NVSDK_NGX_Result_Success) {
        hasJit = 1;
    }
    params->Get("Reset", &reset);
    params->Get("DLSS.Render.Subrect.Dimensions.Width", &rw);
    params->Get("DLSS.Render.Subrect.Dimensions.Height", &rh);

    uint32_t mvBaseX = 0, mvBaseY = 0, depthBaseX = 0, depthBaseY = 0;
    params->Get("MV.Subrect.Base.X", &mvBaseX);
    params->Get("MV.Subrect.Base.Y", &mvBaseY);
    params->Get("Depth.Subrect.Base.X", &depthBaseX);
    params->Get("Depth.Subrect.Base.Y", &depthBaseY);

    D3D12_RESOURCE_DESC mvDesc = pMVec->GetDesc();
    D3D12_RESOURCE_DESC depthDesc = {};
    if (pDepth) depthDesc = pDepth->GetDesc();

    bool mvIsFullRes = false;
    if (g_ngxCreateFlagsValid) {
        mvIsFullRes = ((g_ngxCreateFlags & 0x02) == 0);
    } else if (rw > 0 && rh > 0 &&
               (uint32_t)mvDesc.Width == g_width && mvDesc.Height == g_height &&
               (pDepth == nullptr || ((uint32_t)depthDesc.Width == rw && depthDesc.Height == rh)) &&
               (rw < g_width || rh < g_height)) {
        mvIsFullRes = true;
    }

    DmaGuard guard;
    EnterCriticalSection(&g_capCs);
    for (uint32_t i = 0; i < kCapSlots; ++i) {
        if (g_capRing[i].valid && !g_capRing[i].submitted && g_capRing[i].recordCl == cl) {
            g_capDupSkipCount++;
            LeaveCriticalSection(&g_capCs);
            return;
        }
    }
    uint64_t mySeq = ++g_capSeq;
    // Even a discarded capture may have an in-flight early copy. Prefer a
    // different free slot over stalling the renderer or reusing its source.
    uint32_t capSlot = kCapSlots;
    for (uint32_t j = 0; j < kCapSlots; ++j) {
        uint32_t i = (uint32_t)((mySeq + j) % kCapSlots);
        if (!g_capDoneFence[i] || g_capRing[i].valid ||
            (g_capDoneSeq[i] && g_capDoneFence[i]->GetCompletedValue() < g_capDoneSeq[i]) ||
            (g_capSlotAuxVal[i] && g_auxDmaDoneFence->GetCompletedValue() < g_capSlotAuxVal[i]) ||
            (g_capSlotDmaVal[i] && g_dmaDoneFence->GetCompletedValue() < g_capSlotDmaVal[i])) continue;
        capSlot = i;
        break;
    }
    if (capSlot == kCapSlots) ++g_capBusySkipCount;
    LeaveCriticalSection(&g_capCs);
    if (capSlot == kCapSlots) return;

    PendingNgxCapture cap = {};
    cap.seq = mySeq;
    cap.capSlot = capSlot;
    cap.valid = true;
    cap.submitted = false;
    cap.mvScaleX = sx; cap.mvScaleY = sy;
    cap.reset = reset;
    cap.hasJitter = hasJit; cap.jitterX = jx; cap.jitterY = jy;
    cap.recordCl = cl;
    cap.auxDmaDispatched = false;

    ID3D12GraphicsCommandList7* cl7 = nullptr;
    if (g_useEnhancedBarriers) cl->QueryInterface(IID_PPV_ARGS(&cl7));

    auto stageVramPlane = [&](const char* planeName, ID3D12Resource** stgRing,
                              uint32_t& stgW, uint32_t& stgH, DXGI_FORMAT& stgFmt, uint64_t maxBytes,
                              ID3D12Resource* src,
                              uint32_t reqW, uint32_t reqH, uint32_t reqBaseX, uint32_t reqBaseY,
                              uint32_t& outW, uint32_t& outH, uint32_t& outFmt, uint32_t& outPitch) -> bool {
        D3D12_RESOURCE_DESC d = src->GetDesc();
        if (d.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D) return false;
        DXGI_FORMAT copyFmt = ResolveCopyableFormat(d.Format);
        uint32_t bpp = BytesPerPixel(copyFmt);
        if (bpp == 0) return false;
        uint32_t baseX = (reqBaseX < (uint32_t)d.Width) ? reqBaseX : 0u;
        uint32_t baseY = (reqBaseY < d.Height) ? reqBaseY : 0u;
        uint32_t w = (reqW > 0) ? std::min(reqW, (uint32_t)d.Width - baseX) : ((uint32_t)d.Width - baseX);
        uint32_t h = (reqH > 0) ? std::min(reqH, d.Height - baseY) : (d.Height - baseY);
        if (w == 0 || h == 0) return false;
        uint32_t pitch = AlignUp(w * bpp, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
        if ((uint64_t)pitch * h > maxBytes) {
            static bool s_loggedDrop = false;
            if (!s_loggedDrop) {
                s_loggedDrop = true;
                Log("WARNING: %s plane dropped (%ux%u fmt=%u pitch=%u bytes=%llu > max=%llu)",
                    planeName, w, h, (unsigned)copyFmt, pitch,
                    (unsigned long long)((uint64_t)pitch * h), (unsigned long long)maxBytes);
            }
            return false;
        }
        if (!g_hasAsyncCopy) return false;
        if (!EnsureStagingRing(stgRing, kCapSlots, stgW, stgH, stgFmt, w, h, copyFmt)) return false;

        ID3D12Resource* dst = stgRing[capSlot];
        if (g_useEnhancedBarriers && cl7) {
            D3D12_TEXTURE_BARRIER pre = MakeTexBarrier(
                dst,
                D3D12_BARRIER_SYNC_NONE, D3D12_BARRIER_ACCESS_NO_ACCESS, D3D12_BARRIER_LAYOUT_COMMON,
                D3D12_BARRIER_SYNC_COPY, D3D12_BARRIER_ACCESS_COPY_DEST, D3D12_BARRIER_LAYOUT_COPY_DEST);
            D3D12_BARRIER_GROUP gPre = {};
            gPre.Type = D3D12_BARRIER_TYPE_TEXTURE; gPre.NumBarriers = 1; gPre.pTextureBarriers = &pre;
            cl7->Barrier(1, &gPre);

            D3D12_TEXTURE_COPY_LOCATION dstLoc = { dst, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
            D3D12_TEXTURE_COPY_LOCATION srcLoc = { src, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
            D3D12_BOX box = { baseX, baseY, 0, baseX + w, baseY + h, 1 };
            cl->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, &box);

            D3D12_TEXTURE_BARRIER post = MakeTexBarrier(
                dst,
                D3D12_BARRIER_SYNC_COPY, D3D12_BARRIER_ACCESS_COPY_DEST, D3D12_BARRIER_LAYOUT_COPY_DEST,
                D3D12_BARRIER_SYNC_NONE, D3D12_BARRIER_ACCESS_NO_ACCESS, D3D12_BARRIER_LAYOUT_COMMON);
            D3D12_BARRIER_GROUP gPost = {};
            gPost.Type = D3D12_BARRIER_TYPE_TEXTURE; gPost.NumBarriers = 1; gPost.pTextureBarriers = &post;
            cl7->Barrier(1, &gPost);
        } else {
            D3D12_RESOURCE_BARRIER bPre[2] = {};
            bPre[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            bPre[0].Transition = { src, 0, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE };
            bPre[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            bPre[1].Transition = { dst, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST };
            cl->ResourceBarrier(2, bPre);

            D3D12_TEXTURE_COPY_LOCATION dstLoc = { dst, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
            D3D12_TEXTURE_COPY_LOCATION srcLoc = { src, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
            D3D12_BOX box = { baseX, baseY, 0, baseX + w, baseY + h, 1 };
            cl->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, &box);

            D3D12_RESOURCE_BARRIER bPost[2] = {};
            bPost[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            bPost[0].Transition = { src, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE };
            bPost[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            bPost[1].Transition = { dst, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON };
            cl->ResourceBarrier(2, bPost);
        }
        outW = w; outH = h; outFmt = (uint32_t)copyFmt; outPitch = pitch;
        return true;
    };

    uint32_t mvTargetW = mvIsFullRes
        ? ((g_width > 0) ? std::min((uint32_t)mvDesc.Width, g_width) : (uint32_t)mvDesc.Width)
        : ((rw > 0 && rw <= (uint32_t)mvDesc.Width) ? rw : (uint32_t)mvDesc.Width);
    uint32_t mvTargetH = mvIsFullRes
        ? ((g_height > 0) ? std::min(mvDesc.Height, g_height) : mvDesc.Height)
        : ((rh > 0 && rh <= mvDesc.Height) ? rh : mvDesc.Height);
    uint32_t depthTargetW = (pDepth && rw > 0 && rw <= (uint32_t)depthDesc.Width) ? rw : (uint32_t)depthDesc.Width;
    uint32_t depthTargetH = (pDepth && rh > 0 && rh <= depthDesc.Height) ? rh : depthDesc.Height;

    if (g_useEnhancedBarriers && cl7 && g_hasAsyncCopy) {
        D3D12_GLOBAL_BARRIER gbPre = {};
        gbPre.SyncBefore   = D3D12_BARRIER_SYNC_ALL;
        gbPre.SyncAfter    = D3D12_BARRIER_SYNC_COPY;
        gbPre.AccessBefore = D3D12_BARRIER_ACCESS_NO_ACCESS;
        gbPre.AccessAfter  = D3D12_BARRIER_ACCESS_NO_ACCESS;
        D3D12_BARRIER_GROUP gPre = {};
        gPre.Type = D3D12_BARRIER_TYPE_GLOBAL;
        gPre.NumBarriers = 1;
        gPre.pGlobalBarriers = &gbPre;
        cl7->Barrier(1, &gPre);
    }

    if (stageVramPlane("MVec", g_stgMVec, g_stgMvW, g_stgMvH, g_stgMvFmt, kMaxPlaneBytes, pMVec,
                       mvTargetW, mvTargetH, mvBaseX, mvBaseY,
                       cap.mvW, cap.mvH, cap.mvFmt, cap.mvPitch)) cap.hasMVec = 1;
    if (pDepth && stageVramPlane("Depth", g_stgDepth, g_stgDepthW, g_stgDepthH, g_stgDepthFmt, kMaxDepthBytes, pDepth,
                                 depthTargetW, depthTargetH, depthBaseX, depthBaseY,
                                 cap.depthW, cap.depthH, cap.depthFmt, cap.depthPitch)) cap.hasDepth = 1;

    if (g_useEnhancedBarriers && cl7 && (cap.hasMVec || cap.hasDepth)) {
        D3D12_GLOBAL_BARRIER gbPost = {};
        gbPost.SyncBefore   = D3D12_BARRIER_SYNC_COPY;
        gbPost.SyncAfter    = D3D12_BARRIER_SYNC_ALL;
        gbPost.AccessBefore = D3D12_BARRIER_ACCESS_NO_ACCESS;
        gbPost.AccessAfter  = D3D12_BARRIER_ACCESS_NO_ACCESS;
        D3D12_BARRIER_GROUP gPost = {};
        gPost.Type = D3D12_BARRIER_TYPE_GLOBAL;
        gPost.NumBarriers = 1;
        gPost.pGlobalBarriers = &gbPost;
        cl7->Barrier(1, &gPost);
    }
    if (cl7) cl7->Release();

    if (cap.hasMVec || cap.hasDepth) {
        EnterCriticalSection(&g_capCs);
        g_capRing[capSlot] = cap;
        LeaveCriticalSection(&g_capCs);
    }
    if (!g_loggedFirstNgx) {
        g_loggedFirstNgx = true;
        Log("FIRST DLSS/RR CAPTURE (enhBarrier=%d asyncDMA=%d rawExecHook=%d mvFullRes=%d flagsValid=%d flags=0x%X mvBase=(%u,%u)): MVec=%ux%u(raw=%ux%u fmt=%u->%u) Depth=%ux%u(raw=%ux%u fmt=%u->%u) scale=(%.3f,%.3f) jitter=%u(%.3f,%.3f) reset=%d",
            g_useEnhancedBarriers ? 1 : 0, g_hasAsyncCopy ? 1 : 0, g_rawExecHooked ? 1 : 0,
            mvIsFullRes ? 1 : 0, g_ngxCreateFlagsValid ? 1 : 0, (unsigned)g_ngxCreateFlags,
            mvBaseX, mvBaseY,
            cap.mvW, cap.mvH, (unsigned)mvDesc.Width, mvDesc.Height, (unsigned)mvDesc.Format, cap.mvFmt,
            cap.depthW, cap.depthH, (unsigned)depthDesc.Width, depthDesc.Height, (unsigned)depthDesc.Format, cap.depthFmt,
            sx, sy, hasJit, jx, jy, reset);
    }
}

static NVSDK_NGX_Result __cdecl Hook_NGX_CreateFeature(
    ID3D12GraphicsCommandList* cl, uint32_t featureId, NVSDK_NGX_Parameter* params, void** outHandle)
{
    if ((featureId == 1u || featureId == 13u) && params != nullptr) {
        int flags = 0;
        if (params->Get("DLSS.Feature.Create.Flags", &flags) == NVSDK_NGX_Result_Success) {
            g_ngxCreateFlagsValid = true;
            g_ngxCreateFlags = flags;
            Log("NGX CreateFeature(id=%u): flags=0x%X (isHDR=%d mvLowRes=%d mvJittered=%d depthInv=%d)",
                featureId, (unsigned)flags,
                (flags & 0x01) ? 1 : 0, (flags & 0x02) ? 1 : 0,
                (flags & 0x04) ? 1 : 0, (flags & 0x08) ? 1 : 0);
        }
    }
    return g_origNgxCreate(cl, featureId, params, outHandle);
}

static NVSDK_NGX_Result __cdecl Hook_NGX_EvaluateFeature(
    ID3D12GraphicsCommandList* cl, void* handle, NVSDK_NGX_Parameter* params, void* cb)
{
    if (g_useEnhancedBarriers) {
        // Enhanced Barriers mode: evaluate first so Depth/MVec are guaranteed in LAYOUT_COMMON
        NVSDK_NGX_Result res = g_origNgxEval(cl, handle, params, cb);
        if (res == NVSDK_NGX_Result_Success) CaptureNgxBuffers(cl, params);
        return res;
    } else {
        // Legacy Barriers mode (standard D3D12 resource states): capture before evaluate while in NON_PIXEL_SHADER_RESOURCE
        CaptureNgxBuffers(cl, params);
        return g_origNgxEval(cl, handle, params, cb);
    }
}

static void TryInstallNgxHook() {
    if (g_ngxHookInstalled || g_ngxHookAttempted) return;
    HMODULE hCore = GetModuleHandleW(L"_nvngx.dll");
    if (!hCore) return;
    g_ngxHookAttempted = true;
    void* fnCreate = (void*)GetProcAddress(hCore, "NVSDK_NGX_D3D12_CreateFeature");
    if (fnCreate && InstallInlineHook(fnCreate, (void*)Hook_NGX_CreateFeature, (void**)&g_origNgxCreate)) {
        g_ngxCreateHooked = true;
        Log("HOOK LIVE: _nvngx.dll!NVSDK_NGX_D3D12_CreateFeature @ %p (tramp=%p)", fnCreate, (void*)g_origNgxCreate);
    } else if (fnCreate) {
        Log("WARNING: Failed to hook _nvngx.dll!NVSDK_NGX_D3D12_CreateFeature @ %p", fnCreate);
    }
    void* fn = (void*)GetProcAddress(hCore, "NVSDK_NGX_D3D12_EvaluateFeature");
    if (!fn) {
        Log("WARNING: _nvngx.dll loaded but NVSDK_NGX_D3D12_EvaluateFeature not found");
        return;
    }
    if (InstallInlineHook(fn, (void*)Hook_NGX_EvaluateFeature, (void**)&g_origNgxEval)) {
        g_ngxHookInstalled = true;
        Log("HOOK LIVE: _nvngx.dll!NVSDK_NGX_D3D12_EvaluateFeature @ %p (tramp=%p)", fn, (void*)g_origNgxEval);
    } else {
        Log("ERROR: Failed to install inline hook on _nvngx.dll!NVSDK_NGX_D3D12_EvaluateFeature");
    }
}

static void LaunchWorkerProcess() {
    if (g_workerLaunched) return;
    g_workerLaunched = true;

    wchar_t workerPath[MAX_PATH] = {};
    swprintf_s(workerPath, L"%snvngx.dll_xproc_worker.exe", g_xprocDir);
    wchar_t workDir[MAX_PATH] = {};
    wcscpy_s(workDir, g_xprocDir);
    size_t wl = wcslen(workDir);
    if (wl > 3 && workDir[wl - 1] == L'\\') workDir[wl - 1] = L'\0';

    STARTUPINFOW si = {}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (CreateProcessW(workerPath, nullptr, nullptr, nullptr, FALSE, 0, nullptr, workDir, &si, &pi)) {
        Log("Launched Process B worker: pid=%lu path=%ls", pi.dwProcessId, workerPath);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else {
        Log("ERROR: Failed to launch worker %ls (err=%lu)", workerPath, GetLastError());
    }
}

static void OnQueueExecuteCommandLists(
    ID3D12CommandQueue* self, UINT NumCommandLists, ID3D12CommandList* const* ppCommandLists)
{
    if (self == g_copyQueue || !g_ready || !g_shm || !g_shm->bridgeActive ||
        NumCommandLists == 0 || !ppCommandLists) {
        return;
    }
    if (NumCommandLists == 1 && ppCommandLists[0] == g_dirCl) {
        return;
    }

    int hitCapIdx = -1;
    uint64_t hitSeq = 0;
    EnterCriticalSection(&g_capCs);
    for (uint32_t s = 0; s < kCapSlots; ++s) {
        PendingNgxCapture& e = g_capRing[s];
        if (!e.valid || e.submitted || e.recordCl == nullptr) continue;
        bool hitCl = false;
        for (UINT i = 0; i < NumCommandLists; ++i) {
            if (ppCommandLists[i] == e.recordCl) { hitCl = true; break; }
        }
        if (hitCl) {
            const uint64_t doneVal = g_capDoneSeq[s] + 1;
            if (FAILED(self->Signal(g_capDoneFence[s], doneVal))) {
                // Submitted work with no completion marker cannot be reused.
                e.valid = false;
                g_capDoneSeq[s] = UINT64_MAX;
                Log("ERROR: capture signal failed, quarantining slot %u", s);
                continue;
            }
            g_capDoneSeq[s] = doneVal;
            e.gpuDoneVal = doneVal;
            e.submitted = true;
            e.sameQueue = (self == g_queue);
            LARGE_INTEGER qpcNow = {};
            QueryPerformanceCounter(&qpcNow);
            e.submitQpc = qpcNow.QuadPart;
            if (self != g_queue) g_capCrossQueueCount++;
            hitCapIdx = (int)s;
            hitSeq = e.seq;
        }
    }
    LeaveCriticalSection(&g_capCs);

    if (hitCapIdx >= 0 && g_earlyAuxDma != 0 && g_hasAsyncCopy && g_auxDmaCl) {
        if (!TryEnterCriticalSection(&g_cs)) return;
        PendingNgxCapture localCap = {};
        bool canEarly = false;
        EnterCriticalSection(&g_capCs);
        PendingNgxCapture& e = g_capRing[hitCapIdx];
        if (e.valid && e.submitted && e.seq == hitSeq && !e.auxDmaDispatched && (e.hasDepth || e.hasMVec)) {
            int otherSubmitted = 0;
            for (uint32_t s = 0; s < kCapSlots; ++s) {
                if ((int)s != hitCapIdx && g_capRing[s].valid && g_capRing[s].submitted) otherSubmitted++;
            }
            if (otherSubmitted == 0) {
                localCap = e;
                canEarly = true;
            }
        }
        LeaveCriticalSection(&g_capCs);

        if (canEarly) {
            uint64_t nextFid = g_frameCounter + 1;
            uint32_t auxSlotIdx = (uint32_t)(nextFid % kRingSlots);
            bool prevColorDone = (g_slotDmaVal[auxSlotIdx] == 0) ||
                (g_dmaDoneFence && g_dmaDoneFence->GetCompletedValue() >= g_slotDmaVal[auxSlotIdx]);
            bool prevAuxDone = (g_slotAuxDmaVal[auxSlotIdx] == 0) ||
                (g_auxDmaDoneFence && g_auxDmaDoneFence->GetCompletedValue() >= g_slotAuxDmaVal[auxSlotIdx]);
            bool slotConsumed = FrameSlotReleased(nextFid,
                g_readerDone ? g_readerDone->GetCompletedValue() : 0, g_shm->consumedFrameId);
            bool depthReady = !localCap.hasDepth || (g_stgDepth[localCap.capSlot] && localCap.depthW == g_stgDepthW && localCap.depthH == g_stgDepthH);
            bool mvecReady  = !localCap.hasMVec  || (g_stgMVec[localCap.capSlot]  && localCap.mvW == g_stgMvW       && localCap.mvH == g_stgMvH);

            if (prevColorDone && prevAuxDone && slotConsumed && depthReady && mvecReady) {
                uint64_t auxVal = g_auxSeq + 1;
                uint64_t slotBase = (uint64_t)auxSlotIdx * kSlotStride;
                if (FAILED(g_auxDmaAlloc[auxSlotIdx]->Reset()) ||
                    FAILED(g_auxDmaCl->Reset(g_auxDmaAlloc[auxSlotIdx], nullptr))) {
                    LeaveCriticalSection(&g_cs);
                    return;
                }
                g_stageAux.begin(g_auxDmaCl, auxSlotIdx);
                if (localCap.hasDepth) {
                    D3D12_TEXTURE_COPY_LOCATION dst = {};
                    dst.pResource = g_sharedBuf;
                    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                    dst.PlacedFootprint.Offset = slotBase + kDepthOff;
                    dst.PlacedFootprint.Footprint = { (DXGI_FORMAT)localCap.depthFmt, localCap.depthW, localCap.depthH, 1, localCap.depthPitch };
                    D3D12_TEXTURE_COPY_LOCATION src = { g_stgDepth[localCap.capSlot], D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
                    g_auxDmaCl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
                }
                if (localCap.hasMVec) {
                    D3D12_TEXTURE_COPY_LOCATION dst = {};
                    dst.pResource = g_sharedBuf;
                    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                    dst.PlacedFootprint.Offset = slotBase + kMVecOff;
                    dst.PlacedFootprint.Footprint = { (DXGI_FORMAT)localCap.mvFmt, localCap.mvW, localCap.mvH, 1, localCap.mvPitch };
                    D3D12_TEXTURE_COPY_LOCATION src = { g_stgMVec[localCap.capSlot], D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
                    g_auxDmaCl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
                }
                g_stageAux.end(g_auxDmaCl, auxSlotIdx);
                // The queue that actually executed NGX owns this signal.
                if (SUCCEEDED(g_auxDmaCl->Close()) && SUCCEEDED(g_copyQueue->Wait(
                        g_capDoneFence[localCap.capSlot], localCap.gpuDoneVal))) {
                    ID3D12CommandList* auxLists[] = { g_auxDmaCl };
                    g_copyQueue->ExecuteCommandLists(1, auxLists);
                    if (FAILED(g_copyQueue->Signal(g_auxDmaDoneFence, auxVal))) {
                        g_capSlotAuxVal[localCap.capSlot] = UINT64_MAX;
                        g_earlyAuxDma = 0;
                        LeaveCriticalSection(&g_cs);
                        return;
                    }
                    g_stageAux.submitted(auxSlotIdx);
                    g_auxSeq = auxVal;
                    g_capSlotAuxVal[localCap.capSlot] = auxVal;
                    g_slotAuxDmaVal[auxSlotIdx] = auxVal;
                    g_earlyAuxDmaCount++;
                    EnterCriticalSection(&g_capCs);
                    if (g_capRing[hitCapIdx].valid && g_capRing[hitCapIdx].seq == hitSeq) {
                        g_capRing[hitCapIdx].auxSlotIdx = auxSlotIdx;
                        g_capRing[hitCapIdx].auxDmaDispatched = true;
                    }
                    LeaveCriticalSection(&g_capCs);
                }
            }
        }
        LeaveCriticalSection(&g_cs);
    }
}

static void WINAPI Hook_ExecuteCommandLists(
    ID3D12CommandQueue* self, UINT NumCommandLists, ID3D12CommandList* const* ppCommandLists)
{
    g_origExecuteCommandLists(self, NumCommandLists, ppCommandLists);
    OnQueueExecuteCommandLists(self, NumCommandLists, ppCommandLists);
}

static void WINAPI Hook_RawExecuteCommandLists(
    ID3D12CommandQueue* self, UINT NumCommandLists, ID3D12CommandList* const* ppCommandLists)
{
    g_origRawExecuteCommandLists(self, NumCommandLists, ppCommandLists);
    OnQueueExecuteCommandLists(self, NumCommandLists, ppCommandLists);
}

static void EnsureRawQueueExecHook(ID3D12GraphicsCommandList* cl) {
    if (g_rawExecChecked || !cl) return;
    EnterCriticalSection(&g_cs);
    if (!g_rawExecChecked) {
        g_rawExecChecked = true;
        ID3D12Device* evalDev = nullptr;
        if (SUCCEEDED(cl->GetDevice(IID_PPV_ARGS(&evalDev))) && evalDev) {
            D3D12_COMMAND_QUEUE_DESC qd = {};
            qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            ID3D12CommandQueue* tmpQ = nullptr;
            if (SUCCEEDED(evalDev->CreateCommandQueue(&qd, IID_PPV_ARGS(&tmpQ))) && tmpQ) {
                void** vtbl = *(void***)tmpQ;
                if (vtbl && vtbl[10] != (void*)Hook_ExecuteCommandLists && vtbl[10] != (void*)Hook_RawExecuteCommandLists) {
                    if (PatchVtable(tmpQ, 10, (void*)Hook_RawExecuteCommandLists, (void**)&g_origRawExecuteCommandLists)) {
                        g_rawExecHooked = true;
                    }
                }
                tmpQ->Release();
            }
            evalDev->Release();
        }
    }
    LeaveCriticalSection(&g_cs);
}

static void InitSharedTransport(ID3D12Device* dev, ID3D12CommandQueue* q, IDXGISwapChain3* sc, HWND hwnd, uint32_t w, uint32_t h, DXGI_FORMAT fmt) {
    EnterCriticalSection(&g_cs);
    if (g_ready) { LeaveCriticalSection(&g_cs); return; }

    QueryPerformanceFrequency(&g_qpcFreq);
    timeBeginPeriod(1);
    g_timerBoosted = true;

    g_dev = dev; g_dev->AddRef();
    g_queue = q; g_queue->AddRef();
    g_swapChain = sc; g_swapChain->AddRef();
    g_gameHwnd = hwnd;
    g_width = w; g_height = h; g_format = fmt;

    LUID luid = dev->GetAdapterLuid();

    g_hShm = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(XProcSharedMemory), kShmName);
    if (g_hShm) {
        g_shm = (XProcSharedMemory*)MapViewOfFile(g_hShm, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(XProcSharedMemory));
        if (g_shm) {
            memset(g_shm, 0, sizeof(XProcSharedMemory));
            g_shm->magic = kXProcMagic;
            g_shm->version = kXProcVersion;
            g_shm->producerPid = GetCurrentProcessId();
            g_shm->gameHwnd = (uint64_t)(uintptr_t)hwnd;
            g_shm->gameWidth = w;
            g_shm->gameHeight = h;
            g_shm->gameFormat = (uint32_t)fmt;
            g_shm->gameColorSpace = 0xFFFFFFFFu;
            g_shm->generation = 1;
            g_shm->live.gameGpuLuidLow = luid.LowPart;
            WideCharToMultiByte(CP_UTF8, 0, g_exeBase, -1, g_shm->live.activeExe, sizeof(g_shm->live.activeExe), nullptr, nullptr);
            WideCharToMultiByte(CP_UTF8, 0, g_xprocDir, -1, g_shm->live.xprocDirUtf8, sizeof(g_shm->live.xprocDirUtf8), nullptr, nullptr);
        }
    }

    D3D12_HEAP_DESC hd = {};
    hd.SizeInBytes = kTotalHeapSize;
    hd.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
    hd.Properties.CreationNodeMask = 1;
    hd.Properties.VisibleNodeMask = 1;
    hd.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    hd.Flags = D3D12_HEAP_FLAG_SHARED | D3D12_HEAP_FLAG_SHARED_CROSS_ADAPTER;
    HRESULT hrHeap = dev->CreateHeap(&hd, IID_PPV_ARGS(&g_sharedHeap));
    HRESULT hrHeapHandle = SUCCEEDED(hrHeap) ? dev->CreateSharedHandle(g_sharedHeap, nullptr, GENERIC_ALL, kHeapName, &g_hSharedHeap) : hrHeap;

    D3D12_RESOURCE_DESC bd = {};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    bd.Width = kTotalHeapSize; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1;
    bd.Format = DXGI_FORMAT_UNKNOWN; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    bd.Flags = D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER;
    HRESULT hrBuf = SUCCEEDED(hrHeap) ? dev->CreatePlacedResource(g_sharedHeap, 0, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&g_sharedBuf)) : hrHeap;

    HRESULT hrFence = dev->CreateFence(0, D3D12_FENCE_FLAG_SHARED | D3D12_FENCE_FLAG_SHARED_CROSS_ADAPTER, IID_PPV_ARGS(&g_sharedFence));
    HRESULT hrFenceHandle = SUCCEEDED(hrFence) ? dev->CreateSharedHandle(g_sharedFence, nullptr, GENERIC_ALL, kFenceName, &g_hSharedFence) : hrFence;

    dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_dirReadyFence));
    g_dirReadyEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_reflexEv   = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_dmaDoneFence));
    g_dmaDoneEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    for (auto& f : g_capDoneFence)
        dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&f));
    g_capWaitEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    if (g_xprocDir[0]) {
        wchar_t iniPath[MAX_PATH] = {};
        swprintf_s(iniPath, L"%sxproc_mgpu.ini", g_xprocDir);
        g_lowLatencyMode = (int)GetPrivateProfileIntW(L"XPROC", L"LowLatencyMode", 1, iniPath);
        if (g_lowLatencyMode < 0 || g_lowLatencyMode > 2) g_lowLatencyMode = 1;
        const bool tequila = _wcsicmp(g_exeBase, L"tequila.exe") == 0;
        g_earlyAuxDma = (int)GetPrivateProfileIntW(L"XPROC", L"EarlyAuxDMA", tequila, iniPath);
        g_stageStats = GetPrivateProfileIntW(L"XPROC", L"GpuStageStats", tequila, iniPath) != 0;
        if (GetPrivateProfileIntW(L"XPROC", L"FrameFlow", tequila, iniPath)) {
            const FrameFlowNames names(GetCurrentProcessId());
            g_framePublished = CreateEventW(nullptr, FALSE, FALSE, names.published);
            g_releaseEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (g_releaseEvent) g_readerDone = CreateFlowFence(dev, names.released, g_releaseHandle);
            if (g_earlyAuxDma) g_planesReady = CreateFlowFence(dev, names.planes, g_planeHandle);
            Log("FrameFlow: wake=%d planes=%d release=%d", !!g_framePublished, !!g_planesReady, !!g_readerDone);
        }
    }
    if (g_earlyAuxDma != 0) {
        dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_auxDmaDoneFence));
        g_auxDmaDoneEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    }
    QueryPerformanceCounter(&g_lastReflexLogTick);

    D3D12_COMMAND_QUEUE_DESC cqd = {};
    cqd.Type = D3D12_COMMAND_LIST_TYPE_COPY;
    cqd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
    HRESULT hrCopyQ = dev->CreateCommandQueue(&cqd, IID_PPV_ARGS(&g_copyQueue));

    bool clOk = true;
    for (uint32_t i = 0; i < kRingSlots; ++i) {
        if (FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g_dirAlloc[i])))) clOk = false;
    }
    if (clOk) {
        if (FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_dirAlloc[0], nullptr, IID_PPV_ARGS(&g_dirCl)))) clOk = false;
        else {
            g_dirCl->Close();
            g_dirCl->QueryInterface(IID_PPV_ARGS(&g_dirCl7));
        }
    }

    bool dmaClOk = SUCCEEDED(hrCopyQ) && g_copyQueue != nullptr;
    if (dmaClOk) {
        for (uint32_t i = 0; i < kRingSlots; ++i) {
            if (FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COPY, IID_PPV_ARGS(&g_dmaAlloc[i])))) dmaClOk = false;
        }
        if (dmaClOk) {
            if (FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COPY, g_dmaAlloc[0], nullptr, IID_PPV_ARGS(&g_dmaCl)))) dmaClOk = false;
            else g_dmaCl->Close();
        }
    }
    g_hasAsyncCopy = dmaClOk;

    bool auxOk = (g_earlyAuxDma != 0) && dmaClOk && g_auxDmaDoneFence != nullptr && g_auxDmaDoneEv != nullptr;
    if (auxOk) {
        for (uint32_t i = 0; i < kRingSlots; ++i) {
            if (FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COPY, IID_PPV_ARGS(&g_auxDmaAlloc[i])))) auxOk = false;
        }
        if (auxOk) {
            if (FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COPY, g_auxDmaAlloc[0], nullptr, IID_PPV_ARGS(&g_auxDmaCl)))) auxOk = false;
            else g_auxDmaCl->Close();
        }
    }
    if (!auxOk && g_auxDmaCl) { g_auxDmaCl->Release(); g_auxDmaCl = nullptr; }

    if (g_stageStats) {
        g_stageColor.init(dev, g_queue);
        g_stageUpload.init(dev, g_copyQueue);
        if (auxOk) g_stageAux.init(dev, g_copyQueue);
    }
    Log("InitSharedTransport v2.3 (exe=%ls enhBarrier=%d iat=%d inline=%d cl7=%d asyncDMA=%d earlyAux=%d lowLat=%d): luid=0x%08X %ux%u fmt=%u heap=0x%08X(h=0x%08X) buf=0x%08X fence=0x%08X(h=0x%08X)",
        g_exeBase, g_useEnhancedBarriers ? 1 : 0, g_iatPatchedCount, g_inlineDxgiHooked ? 1 : 0,
        g_dirCl7 ? 1 : 0, g_hasAsyncCopy ? 1 : 0, (g_earlyAuxDma != 0 && g_auxDmaCl != nullptr) ? 1 : 0, g_lowLatencyMode, luid.LowPart, w, h, (unsigned)fmt,
        (unsigned)hrHeap, (unsigned)hrHeapHandle, (unsigned)hrBuf, (unsigned)hrFence, (unsigned)hrFenceHandle);

    if (g_shm && SUCCEEDED(hrHeapHandle) && SUCCEEDED(hrBuf) && SUCCEEDED(hrFenceHandle) && clOk) {
        PatchVtable(q, 10, (void*)Hook_ExecuteCommandLists, (void**)&g_origExecuteCommandLists);
        g_ready = true;
        TryInstallNgxHook();
        LaunchWorkerProcess();
    }
    LeaveCriticalSection(&g_cs);
}

static void FlushSubmittedCapsAndMarkReset() {
    EnterCriticalSection(&g_capCs);
    for (uint32_t i = 0; i < kCapSlots; ++i) {
        if (g_capRing[i].valid && g_capRing[i].submitted) {
            g_capRing[i].valid = false;
            g_capDropFlushCount++;
        }
    }
    LeaveCriticalSection(&g_capCs);
    g_forceResetAfterDrop = true;
}

static void ProduceFrameBeforePresent(IDXGISwapChain* sc) {
    if (!g_ready || (IDXGISwapChain*)g_swapChain != sc) return;
    if (!g_ngxHookInstalled) TryInstallNgxHook();
    if (!g_shm) return;

    DmaGuard guard;
    InterlockedIncrement(&g_shm->presentCount);
    if (!g_shm->bridgeActive) {
        if (g_wasBridgeActive) {
            g_wasBridgeActive = false;
            EnterCriticalSection(&g_capCs);
            for (uint32_t i = 0; i < kCapSlots; ++i) {
                g_capRing[i].valid = false;
                g_capRing[i].submitted = false;
            }
            LeaveCriticalSection(&g_capCs);
            g_forceResetAfterDrop = true;
        }
        return;
    }
    g_wasBridgeActive = true;

    uint64_t fid = ++g_frameCounter;
    uint32_t slotIdx = (uint32_t)(fid % kRingSlots);
    uint64_t slotBase = (uint64_t)slotIdx * kSlotStride;

    if (g_slotDirVal[slotIdx] > 0 && !WaitFenceTimeoutMs(g_dirReadyFence, g_slotDirVal[slotIdx], g_dirReadyEv, 100)) {
        ++g_dirTimeouts;
        FlushSubmittedCapsAndMarkReset();
        --g_frameCounter;
        g_dropBusyCount++;
        return;
    }
    if (g_slotDmaVal[slotIdx] > 0 && !WaitFenceTimeoutMs(g_dmaDoneFence, g_slotDmaVal[slotIdx], g_dmaDoneEv, 100)) {
        ++g_dmaTimeouts;
        FlushSubmittedCapsAndMarkReset();
        --g_frameCounter;
        g_dropBusyCount++;
        return;
    }
    // Early planes and final color are submitted to the SAME COPY queue.
    // Its FIFO order covers early DMA before the shared signal, including
    // a dropped prediction. Only allocator/source reuse needs the aux fence.
    if (!WaitForReader(fid)) {
        ++g_slotTimeouts;
        FlushSubmittedCapsAndMarkReset();
        --g_frameCounter;
        ++g_dropBusyCount;
        return;
    }

    UINT bbIdx = g_swapChain->GetCurrentBackBufferIndex();
    ID3D12Resource* bb = nullptr;
    if (FAILED(g_swapChain->GetBuffer(bbIdx, IID_PPV_ARGS(&bb))) || !bb) {
        FlushSubmittedCapsAndMarkReset();
        --g_frameCounter;
        return;
    }

    D3D12_RESOURCE_DESC bd = bb->GetDesc();
    DXGI_FORMAT copyFmt = ResolveCopyableFormat(bd.Format);
    uint32_t bpp = BytesPerPixel(copyFmt);
    uint32_t w = (uint32_t)bd.Width;
    uint32_t h = bd.Height;
    uint32_t pitch = AlignUp(w * bpp, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);

    if (bpp > 0 && (uint64_t)pitch * h <= kMaxPlaneBytes) {
        LARGE_INTEGER pubQpc = {};
        QueryPerformanceCounter(&pubQpc);

        if (g_hasAsyncCopy && EnsureStagingRing(g_stgColor, kRingSlots, g_stgColW, g_stgColH, g_stgColFmt, w, h, copyFmt)) {
            ID3D12Resource* stgCol = g_stgColor[slotIdx];
            g_dirAlloc[slotIdx]->Reset();
            g_dirCl->Reset(g_dirAlloc[slotIdx], nullptr);
            g_stageColor.begin(g_dirCl, slotIdx);

            if (g_useEnhancedBarriers && g_dirCl7) {
                D3D12_TEXTURE_BARRIER pre[2] = {
                    MakeTexBarrier(bb,
                        D3D12_BARRIER_SYNC_ALL,  D3D12_BARRIER_ACCESS_COMMON,      D3D12_BARRIER_LAYOUT_PRESENT,
                        D3D12_BARRIER_SYNC_COPY, D3D12_BARRIER_ACCESS_COPY_SOURCE, D3D12_BARRIER_LAYOUT_COPY_SOURCE),
                    MakeTexBarrier(stgCol,
                        D3D12_BARRIER_SYNC_NONE, D3D12_BARRIER_ACCESS_NO_ACCESS,   D3D12_BARRIER_LAYOUT_COMMON,
                        D3D12_BARRIER_SYNC_COPY, D3D12_BARRIER_ACCESS_COPY_DEST,   D3D12_BARRIER_LAYOUT_COPY_DEST)
                };
                D3D12_BARRIER_GROUP gPre = {};
                gPre.Type = D3D12_BARRIER_TYPE_TEXTURE; gPre.NumBarriers = 2; gPre.pTextureBarriers = pre;
                g_dirCl7->Barrier(1, &gPre);

                D3D12_TEXTURE_COPY_LOCATION dLoc = { stgCol, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
                D3D12_TEXTURE_COPY_LOCATION sLoc = { bb,     D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
                g_dirCl->CopyTextureRegion(&dLoc, 0, 0, 0, &sLoc, nullptr);

                D3D12_TEXTURE_BARRIER post[2] = {
                    MakeTexBarrier(bb,
                        D3D12_BARRIER_SYNC_COPY, D3D12_BARRIER_ACCESS_COPY_SOURCE, D3D12_BARRIER_LAYOUT_COPY_SOURCE,
                        D3D12_BARRIER_SYNC_NONE, D3D12_BARRIER_ACCESS_NO_ACCESS,   D3D12_BARRIER_LAYOUT_PRESENT),
                    MakeTexBarrier(stgCol,
                        D3D12_BARRIER_SYNC_COPY, D3D12_BARRIER_ACCESS_COPY_DEST,   D3D12_BARRIER_LAYOUT_COPY_DEST,
                        D3D12_BARRIER_SYNC_NONE, D3D12_BARRIER_ACCESS_NO_ACCESS,   D3D12_BARRIER_LAYOUT_COMMON)
                };
                D3D12_BARRIER_GROUP gPost = {};
                gPost.Type = D3D12_BARRIER_TYPE_TEXTURE; gPost.NumBarriers = 2; gPost.pTextureBarriers = post;
                g_dirCl7->Barrier(1, &gPost);
            } else {
                D3D12_RESOURCE_BARRIER bPre[2] = {};
                bPre[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                bPre[0].Transition = { bb, 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE };
                bPre[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                bPre[1].Transition = { stgCol, 0, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST };
                g_dirCl->ResourceBarrier(2, bPre);

                D3D12_TEXTURE_COPY_LOCATION dLoc = { stgCol, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
                D3D12_TEXTURE_COPY_LOCATION sLoc = { bb,     D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
                g_dirCl->CopyTextureRegion(&dLoc, 0, 0, 0, &sLoc, nullptr);

                D3D12_RESOURCE_BARRIER bPost[2] = {};
                bPost[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                bPost[0].Transition = { bb, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT };
                bPost[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                bPost[1].Transition = { stgCol, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON };
                g_dirCl->ResourceBarrier(2, bPost);
            }

            g_stageColor.end(g_dirCl, slotIdx);
            HRESULT hrCloseDir = g_dirCl->Close();
            if (FAILED(hrCloseDir)) {
                Log("ERROR: g_dirCl->Close() failed hr=0x%08X (skipping frame)", (unsigned)hrCloseDir);
                FlushSubmittedCapsAndMarkReset();
                --g_frameCounter;
                bb->Release();
                return;
            }
            ID3D12CommandList* dirLists[] = { g_dirCl };
            g_queue->ExecuteCommandLists(1, dirLists);
            g_queue->Signal(g_dirReadyFence, fid);
            g_slotDirVal[slotIdx] = fid;
            g_stageColor.submitted(slotIdx);

            PendingNgxCapture cap = {};
            bool hasValidCap = false;
            EnterCriticalSection(&g_capCs);
            if (g_qpcFreq.QuadPart > 0) {
                for (uint32_t i = 0; i < kCapSlots; ++i) {
                    if (g_capRing[i].valid && g_capRing[i].submitted) {
                        double ageMs = (double)(pubQpc.QuadPart - g_capRing[i].submitQpc) * 1000.0 / (double)g_qpcFreq.QuadPart;
                        if (ageMs > 250.0) {
                            g_capRing[i].valid = false;
                            g_capStaleDropCount++;
                        }
                    }
                }
            }
            int bestIdx = -1;
            uint64_t bestSeq = 0;
            uint32_t unsubCount = 0;
            for (uint32_t i = 0; i < kCapSlots; ++i) {
                if (!g_capRing[i].valid) continue;
                if (g_capRing[i].submitted) {
                    if (bestIdx < 0 || g_capRing[i].seq > bestSeq) {
                        bestSeq = g_capRing[i].seq;
                        bestIdx = (int)i;
                    }
                } else {
                    unsubCount++;
                }
            }
            if (bestIdx >= 0) {
                cap = g_capRing[bestIdx];
                hasValidCap = true;
                for (uint32_t i = 0; i < kCapSlots; ++i) {
                    if (g_capRing[i].valid && g_capRing[i].submitted) {
                        g_capRing[i].valid = false;
                        if ((int)i != bestIdx) g_capStaleDropCount++;
                    }
                }
            } else if (unsubCount > 0) {
                g_capUnsubSkipCount++;
            }
            LeaveCriticalSection(&g_capCs);

            g_dmaAlloc[slotIdx]->Reset();
            g_dmaCl->Reset(g_dmaAlloc[slotIdx], nullptr);
            g_stageUpload.begin(g_dmaCl, slotIdx);

            {
                D3D12_TEXTURE_COPY_LOCATION dst = {};
                dst.pResource = g_sharedBuf;
                dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                dst.PlacedFootprint.Offset = slotBase + kColorOff;
                dst.PlacedFootprint.Footprint = { copyFmt, w, h, 1, pitch };
                D3D12_TEXTURE_COPY_LOCATION src = { stgCol, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
                g_dmaCl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
            }
            bool skipAuxCopy = (cap.auxDmaDispatched && cap.auxSlotIdx == slotIdx);
            if (hasValidCap && (cap.hasDepth || cap.hasMVec)) g_totalAuxCapCount++;
            if (hasValidCap && !skipAuxCopy && cap.hasDepth && cap.capSlot < kCapSlots &&
                g_stgDepth[cap.capSlot] && cap.depthW == g_stgDepthW && cap.depthH == g_stgDepthH) {
                D3D12_TEXTURE_COPY_LOCATION dst = {};
                dst.pResource = g_sharedBuf;
                dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                dst.PlacedFootprint.Offset = slotBase + kDepthOff;
                dst.PlacedFootprint.Footprint = { (DXGI_FORMAT)cap.depthFmt, cap.depthW, cap.depthH, 1, cap.depthPitch };
                D3D12_TEXTURE_COPY_LOCATION src = { g_stgDepth[cap.capSlot], D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
                g_dmaCl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
            }
            if (hasValidCap && !skipAuxCopy && cap.hasMVec && cap.capSlot < kCapSlots &&
                g_stgMVec[cap.capSlot] && cap.mvW == g_stgMvW && cap.mvH == g_stgMvH) {
                D3D12_TEXTURE_COPY_LOCATION dst = {};
                dst.pResource = g_sharedBuf;
                dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                dst.PlacedFootprint.Offset = slotBase + kMVecOff;
                dst.PlacedFootprint.Footprint = { (DXGI_FORMAT)cap.mvFmt, cap.mvW, cap.mvH, 1, cap.mvPitch };
                D3D12_TEXTURE_COPY_LOCATION src = { g_stgMVec[cap.capSlot], D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
                g_dmaCl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
            }
            g_stageUpload.end(g_dmaCl, slotIdx);
            g_dmaCl->Close();

            XProcSlotMeta& m = g_shm->slots[slotIdx];
            m.colorWidth = w; m.colorHeight = h; m.colorFormat = (uint32_t)copyFmt; m.colorRowPitch = pitch;
            if (hasValidCap) {
                m.hasDepth = cap.hasDepth; m.depthWidth = cap.depthW; m.depthHeight = cap.depthH;
                m.depthFormat = cap.depthFmt; m.depthRowPitch = cap.depthPitch;
                m.hasMVec = cap.hasMVec; m.mvWidth = cap.mvW; m.mvHeight = cap.mvH;
                m.mvFormat = cap.mvFmt; m.mvRowPitch = cap.mvPitch;
                m.mvScaleX = cap.mvScaleX; m.mvScaleY = cap.mvScaleY; m.reset = cap.reset;
                m.depthInverted = g_ngxCreateFlagsValid ? ((g_ngxCreateFlags & 0x08) ? 1u : 0u) : 1u;
                m.hasJitter = cap.hasJitter; m.jitterX = cap.jitterX; m.jitterY = cap.jitterY;
            } else {
                m.hasDepth = 0; m.hasMVec = 0; m.mvScaleX = 1.0f; m.mvScaleY = 1.0f; m.reset = 1; m.depthInverted = 1;
                m.hasJitter = 0; m.jitterX = 0.0f; m.jitterY = 0.0f;
            }
            if (g_forceResetAfterDrop) {
                m.reset = 1;
                g_forceResetAfterDrop = false;
            }
            m.publishQpc = pubQpc.QuadPart;
            MemoryBarrier();
            m.frameId = fid;

            // Only signal an early prediction once this exact capture won
            // selection. Otherwise both planes follow the normal upload.
            const bool split = g_planesReady && skipAuxCopy && hasValidCap;
            if (split) {
                if (FAILED(g_copyQueue->Signal(g_planesReady, fid))) {
                    Log("ERROR: early plane signal failed");
                    g_shm->shutdownFlag = 1;
                    bb->Release();
                    return;
                }
                ++g_splitUploads;
            }
            g_copyQueue->Wait(g_dirReadyFence, fid);
            if (hasValidCap && !skipAuxCopy && cap.gpuDoneVal > 0) {
                g_copyQueue->Wait(g_capDoneFence[cap.capSlot], cap.gpuDoneVal);
            }
            ID3D12CommandList* dmaLists[] = { g_dmaCl };
            g_copyQueue->ExecuteCommandLists(1, dmaLists);
            if (g_planesReady && !split && FAILED(g_copyQueue->Signal(g_planesReady, fid))) {
                Log("ERROR: fallback plane signal failed");
                g_shm->shutdownFlag = 1;
                bb->Release();
                return;
            }
            g_copyQueue->Signal(g_sharedFence, fid);
            g_copyQueue->Signal(g_dmaDoneFence, fid);
            g_slotDmaVal[slotIdx] = fid;
            g_stageUpload.submitted(slotIdx);
            if (hasValidCap && cap.capSlot < kCapSlots) {
                EnterCriticalSection(&g_capCs);
                g_capSlotDmaVal[cap.capSlot] = fid;
                LeaveCriticalSection(&g_capCs);
            }
            g_shm->latestFrameId = fid;
            if (g_framePublished) SetEvent(g_framePublished);

            {
                uint64_t dirDone = g_dirReadyFence ? g_dirReadyFence->GetCompletedValue() : fid;
                uint64_t dmaDone = g_sharedFence ? g_sharedFence->GetCompletedValue() : fid;
                uint64_t dirLag = (fid > dirDone) ? (fid - dirDone) : 0;
                uint64_t dmaLag = (fid > dmaDone) ? (fid - dmaDone) : 0;
                uint64_t capLag = 0;
                if (hasValidCap && cap.gpuDoneVal > 0) {
                    uint64_t capDone = g_capDoneFence[cap.capSlot]->GetCompletedValue();
                    capLag = (cap.gpuDoneVal > capDone) ? (cap.gpuDoneVal - capDone) : 0;
                }
                g_dirLagSum += dirLag;
                g_capLagSum += capLag;
                g_dmaLagSum += dmaLag;
                g_lagSamples++;
            }

            if (!g_loggedFirstPresent) {
                g_loggedFirstPresent = true;
                Log("FIRST FRAME PUBLISHED (AsyncDMA): fid=%llu color=%ux%u(fmt=%u) hasDepth=%u hasMVec=%u hasJitter=%u",
                    (unsigned long long)fid, w, h, (unsigned)copyFmt, m.hasDepth, m.hasMVec, m.hasJitter);
            }
        }
    }
    bb->Release();
}

static BOOL CALLBACK InitHiResTimerCb(PINIT_ONCE, PVOID, PVOID*) {
    g_hiResTimer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    return TRUE;
}

static void SleepUntilTargetQpc(LONGLONG targetTick) {
    if (g_qpcFreq.QuadPart == 0) return;
    InitOnceExecuteOnce(&g_hiResTimerOnce, InitHiResTimerCb, nullptr, nullptr);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    double remMs = (double)(targetTick - now.QuadPart) * 1000.0 / (double)g_qpcFreq.QuadPart;
    if (remMs <= 0.0) return;

    if (g_hiResTimer) {
        if (remMs > 0.55) {
            double timerMs = remMs - 0.35;
            LARGE_INTEGER due;
            due.QuadPart = -(LONGLONG)(timerMs * 10000.0);
            if (due.QuadPart < 0 && SetWaitableTimer(g_hiResTimer, &due, 0, nullptr, nullptr, FALSE)) {
                WaitForSingleObject(g_hiResTimer, (DWORD)(timerMs + 50.0));
            }
        }
        for (;;) {
            QueryPerformanceCounter(&now);
            if (now.QuadPart >= targetTick) break;
            YieldProcessor();
        }
    } else {
        for (;;) {
            QueryPerformanceCounter(&now);
            if (now.QuadPart >= targetTick) break;
            double r = (double)(targetTick - now.QuadPart) * 1000.0 / (double)g_qpcFreq.QuadPart;
            if (r > 2.0) Sleep(1);
            else YieldProcessor();
        }
    }
}

static void SleepPreciseMs(double ms) {
    if (ms <= 0.15 || g_qpcFreq.QuadPart == 0) return;
    LARGE_INTEGER start;
    QueryPerformanceCounter(&start);
    LONGLONG target = start.QuadPart + (LONGLONG)(ms * (double)g_qpcFreq.QuadPart / 1000.0);
    SleepUntilTargetQpc(target);
}

static void ReflexLowLatencyWait() {
    if (!g_ready || !g_shm || !g_shm->bridgeActive || !g_dirReadyFence || !g_reflexEv || g_qpcFreq.QuadPart == 0) {
        g_jitSleepMs = 0.0;
        return;
    }

    // Live-reload LowLatencyMode immediately on Dashboard reloadSeq (zero Present() disk polling)
    static uint32_t s_lastReloadSeq = 0;
    uint32_t curSeq = g_shm->live.reloadSeq;
    if (g_xprocDir[0] && curSeq != s_lastReloadSeq) {
        s_lastReloadSeq = curSeq;
        wchar_t iniPath[MAX_PATH] = {};
        swprintf_s(iniPath, L"%sxproc_mgpu.ini", g_xprocDir);
        int newMode = (int)GetPrivateProfileIntW(L"XPROC", L"LowLatencyMode", 1, iniPath);
        if (newMode < 0 || newMode > 2) newMode = 1;
        if (newMode != g_lowLatencyMode) {
            g_lowLatencyMode = newMode;
            g_jitSleepMs = 0.0;
            Log("LowLatencyMode reloaded -> %d (0=Off, 1=ReflexJIT, 2=Ultra0Queue, seq=%u)", g_lowLatencyMode, curSeq);
        }
    }

    double waitMs = 0.0;
    double appliedJitMs = 0.0;
    if (g_lowLatencyMode == 0) {
        g_jitSleepMs = 0.0;
    } else {
        uint64_t fid = g_frameCounter;
        if (fid >= 2) {
            // Mode 1 (Reflex JIT): cap game GPU in-flight frames to <= 1 (fid - 1), eliminating 2-3 frame queue pileups.
            // Mode 2 (Ultra 0-Queue): wait for current frame (fid) to finish on game GPU (0 frames queued ahead).
            uint64_t targetVal = (g_lowLatencyMode == 2) ? fid : (fid - 1);
            if (g_dirReadyFence->GetCompletedValue() < targetVal) {
                LARGE_INTEGER t0, t1;
                QueryPerformanceCounter(&t0);
                WaitFenceTimeoutMs(g_dirReadyFence, targetVal, g_reflexEv, 100);
                QueryPerformanceCounter(&t1);
                waitMs = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)g_qpcFreq.QuadPart;
            }

            if (g_lowLatencyMode == 1) {
                // Closed-loop Reflex JIT controller with anti-windup protection
                if (waitMs > 15.0) {
                    g_jitSleepMs *= 0.5;
                } else {
                    constexpr double kTargetWaitMs = 2.5;
                    double err = waitMs - kTargetWaitMs;
                    if (err > 0.0) {
                        g_jitSleepMs += std::min(err, 4.0) * 0.15;
                    } else {
                        g_jitSleepMs += err * 0.60;
                        if (waitMs < 0.5) g_jitSleepMs *= 0.5;
                    }
                }
                if (g_jitSleepMs < 0.0) g_jitSleepMs = 0.0;
                if (g_jitSleepMs > 8.0) g_jitSleepMs = 8.0;

                if (g_jitSleepMs > 0.3) {
                    appliedJitMs = g_jitSleepMs;
                    SleepPreciseMs(appliedJitMs);
                }
            } else {
                g_jitSleepMs = 0.0;
            }
        }
    }

    g_reflexLogFrames++;
    g_reflexWaitSumMs += waitMs;
    g_reflexJitSumMs += appliedJitMs;
    if (waitMs > g_reflexMaxWaitMs) g_reflexMaxWaitMs = waitMs;

    LARGE_INTEGER tEnd;
    QueryPerformanceCounter(&tEnd);
    double sec = (double)(tEnd.QuadPart - g_lastReflexLogTick.QuadPart) / (double)g_qpcFreq.QuadPart;
    if (sec >= 5.0 && g_reflexLogFrames > 0) {
        DmaGuard guard;
        if (g_stageStats) {
            Log("FLOW: split=%llu slotWait=%llu totalMs=%.3f maxMs=%.3f timeouts(reader=%llu dir=%llu dma=%llu)",
                g_splitUploads, g_slotWaits, g_slotWaitMs, g_slotMaxMs, g_slotTimeouts, g_dirTimeouts, g_dmaTimeouts);
            g_splitUploads = g_slotWaits = g_slotTimeouts = g_dirTimeouts = g_dmaTimeouts = 0;
            g_slotWaitMs = g_slotMaxMs = 0;
            Log("GPU-STAGE ms: color=%.3f earlyAux=%.3f upload=%.3f samples=%u/%u/%u",
                g_stageColor.ms(), g_stageAux.ms(), g_stageUpload.ms(),
                g_stageColor.count(), g_stageAux.count(), g_stageUpload.count());
            g_stageColor.resetStats(); g_stageAux.resetStats(); g_stageUpload.resetStats();
        }
        double avgDirLag = g_lagSamples ? ((double)g_dirLagSum / (double)g_lagSamples) : 0.0;
        double avgCapLag = g_lagSamples ? ((double)g_capLagSum / (double)g_lagSamples) : 0.0;
        double avgDmaLag = g_lagSamples ? ((double)g_dmaLagSum / (double)g_lagSamples) : 0.0;
        Log("REFLEX(mode=%d): avgWait=%.2fms (max=%.2fms) | avgJit=%.2fms | curJit=%.2fms | earlyDMA=%llu/%llu | capSkip=%llu(busy=%llu,stale=%llu,flush=%llu,unsub=%llu,xQ=%llu) | dropBusy=%llu | frames=%llu | lag(dir=%.2f,cap=%.2f,dma=%.2f)",
            g_lowLatencyMode,
            g_reflexWaitSumMs / (double)g_reflexLogFrames,
            g_reflexMaxWaitMs,
            g_reflexJitSumMs / (double)g_reflexLogFrames,
            g_jitSleepMs,
            (unsigned long long)g_earlyAuxDmaCount,
            (unsigned long long)g_totalAuxCapCount,
            (unsigned long long)g_capDupSkipCount,
            (unsigned long long)g_capBusySkipCount,
            (unsigned long long)g_capStaleDropCount,
            (unsigned long long)g_capDropFlushCount,
            (unsigned long long)g_capUnsubSkipCount,
            (unsigned long long)g_capCrossQueueCount,
            (unsigned long long)g_dropBusyCount,
            (unsigned long long)g_reflexLogFrames,
            avgDirLag, avgCapLag, avgDmaLag);
        g_reflexLogFrames = 0;
        g_reflexWaitSumMs = 0.0;
        g_reflexJitSumMs = 0.0;
        g_reflexMaxWaitMs = 0.0;
        g_earlyAuxDmaCount = 0;
        g_totalAuxCapCount = 0;
        g_capDupSkipCount = 0;
        g_capBusySkipCount = 0;
        g_capStaleDropCount = 0;
        g_capDropFlushCount = 0;
        g_capUnsubSkipCount = 0;
        g_capCrossQueueCount = 0;
        g_dropBusyCount = 0;
        g_dirLagSum = 0;
        g_capLagSum = 0;
        g_dmaLagSum = 0;
        g_lagSamples = 0;
        g_lastReflexLogTick = tEnd;
    }
}

static void PaceProducerAfterPresent() {
    if (!g_ready || !g_shm || !g_shm->bridgeActive) {
        g_nextPaceTick.QuadPart = 0;
        return;
    }
    float targetFps = g_shm->targetProducerFps;
    if (targetFps < 20.0f || targetFps > 360.0f || g_qpcFreq.QuadPart == 0) {
        g_nextPaceTick.QuadPart = 0;
        return;
    }

    double targetMs = 1000.0 / (double)targetFps;
    LONGLONG stepTicks = (LONGLONG)(targetMs * (double)g_qpcFreq.QuadPart / 1000.0);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);

    if (g_nextPaceTick.QuadPart == 0 ||
        now.QuadPart - g_nextPaceTick.QuadPart > stepTicks * 2 ||
        g_nextPaceTick.QuadPart - now.QuadPart > stepTicks * 2) {
        g_nextPaceTick.QuadPart = now.QuadPart + stepTicks;
        return;
    }

    SleepUntilTargetQpc(g_nextPaceTick.QuadPart);
    QueryPerformanceCounter(&now);
    g_nextPaceTick.QuadPart = std::max(g_nextPaceTick.QuadPart + stepTicks, now.QuadPart + stepTicks / 2);
}

static HRESULT WINAPI Hook_Present(IDXGISwapChain* self, UINT SyncInterval, UINT Flags) {
    if (!g_inPresent) {
        g_inPresent = true;
        ProduceFrameBeforePresent(self);
        HRESULT hr = g_origPresent(self, SyncInterval, Flags);
        if ((IDXGISwapChain*)g_swapChain == self) {
            ReflexLowLatencyWait();
            PaceProducerAfterPresent();
        }
        g_inPresent = false;
        return hr;
    }
    return g_origPresent(self, SyncInterval, Flags);
}

static HRESULT WINAPI Hook_Present1(IDXGISwapChain1* self, UINT SyncInterval, UINT PresentFlags, const DXGI_PRESENT_PARAMETERS* pParams) {
    if (!g_inPresent) {
        g_inPresent = true;
        ProduceFrameBeforePresent(self);
        HRESULT hr = g_origPresent1(self, SyncInterval, PresentFlags, pParams);
        if ((IDXGISwapChain*)g_swapChain == self) {
            ReflexLowLatencyWait();
            PaceProducerAfterPresent();
        }
        g_inPresent = false;
        return hr;
    }
    return g_origPresent1(self, SyncInterval, PresentFlags, pParams);
}

static void OnSwapChainResized(const char* tag) {
    DXGI_SWAP_CHAIN_DESC1 d = {};
    if (SUCCEEDED(g_swapChain->GetDesc1(&d))) {
        g_width = d.Width; g_height = d.Height; g_format = d.Format;
        g_shm->gameWidth = d.Width; g_shm->gameHeight = d.Height; g_shm->gameFormat = (uint32_t)d.Format;
        InterlockedIncrement(&g_shm->generation);
        Log("%s: %ux%u fmt=%u gen=%u", tag, d.Width, d.Height, (unsigned)d.Format, (unsigned)g_shm->generation);
    }
}

static HRESULT WINAPI Hook_ResizeBuffers(IDXGISwapChain* self, UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat, UINT SwapChainFlags) {
    if (g_ready && (IDXGISwapChain*)g_swapChain == self) WaitAllInFlight();
    HRESULT hr = g_origResizeBuffers(self, BufferCount, Width, Height, NewFormat, SwapChainFlags);
    if (SUCCEEDED(hr) && g_ready && (IDXGISwapChain*)g_swapChain == self && g_shm) {
        OnSwapChainResized("ResizeBuffers");
    }
    return hr;
}

static HRESULT WINAPI Hook_SetColorSpace1(IDXGISwapChain3* self, DXGI_COLOR_SPACE_TYPE ColorSpace) {
    HRESULT hr = g_origSetColorSpace1(self, ColorSpace);
    if (SUCCEEDED(hr) && g_ready && g_swapChain == self && g_shm) {
        g_shm->gameColorSpace = (uint32_t)ColorSpace;
        Log("SetColorSpace1: cs=%u", (unsigned)ColorSpace);
    }
    return hr;
}

static HRESULT WINAPI Hook_ResizeBuffers1(
    IDXGISwapChain3* self, UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat,
    UINT SwapChainFlags, const UINT* pCreationNodeMask, IUnknown* const* ppPresentQueue)
{
    if (g_ready && g_swapChain == self) WaitAllInFlight();
    HRESULT hr = g_origResizeBuffers1(self, BufferCount, Width, Height, NewFormat, SwapChainFlags, pCreationNodeMask, ppPresentQueue);
    if (SUCCEEDED(hr) && g_ready && g_swapChain == self && g_shm) {
        OnSwapChainResized("ResizeBuffers1");
    }
    return hr;
}

static void AttachSwapChainHooks(IUnknown* pDevice, IDXGISwapChain* sc, HWND hWnd, uint32_t w, uint32_t h, DXGI_FORMAT fmt) {
    if (!sc || !pDevice || w < 1280 || h < 720) return;
    ID3D12CommandQueue* q = nullptr;
    if (SUCCEEDED(pDevice->QueryInterface(IID_PPV_ARGS(&q))) && q) {
        ID3D12Device* dev = nullptr;
        IDXGISwapChain3* sc3 = nullptr;
        if (SUCCEEDED(q->GetDevice(IID_PPV_ARGS(&dev))) && dev &&
            SUCCEEDED(sc->QueryInterface(IID_PPV_ARGS(&sc3))) && sc3) {
            PatchVtable(sc3, 8,  (void*)Hook_Present,        (void**)&g_origPresent);
            PatchVtable(sc3, 13, (void*)Hook_ResizeBuffers,  (void**)&g_origResizeBuffers);
            PatchVtable(sc3, 22, (void*)Hook_Present1,       (void**)&g_origPresent1);
            PatchVtable(sc3, 38, (void*)Hook_SetColorSpace1, (void**)&g_origSetColorSpace1);
            PatchVtable(sc3, 39, (void*)Hook_ResizeBuffers1, (void**)&g_origResizeBuffers1);
            InitSharedTransport(dev, q, sc3, hWnd, w, h, fmt);
            sc3->Release();
            dev->Release();
        }
        q->Release();
    }
}

static HRESULT WINAPI Hook_CreateSwapChain(
    IDXGIFactory* self, IUnknown* pDevice, DXGI_SWAP_CHAIN_DESC* pDesc, IDXGISwapChain** ppSc)
{
    HRESULT hr = g_origCreateSwapChain(self, pDevice, pDesc, ppSc);
    if (SUCCEEDED(hr) && ppSc && *ppSc && pDesc) {
        AttachSwapChainHooks(pDevice, *ppSc, pDesc->OutputWindow,
            pDesc->BufferDesc.Width, pDesc->BufferDesc.Height, pDesc->BufferDesc.Format);
    }
    return hr;
}

static HRESULT WINAPI Hook_CreateSwapChainForHwnd(
    IDXGIFactory2* self, IUnknown* pDevice, HWND hWnd, const DXGI_SWAP_CHAIN_DESC1* pDesc,
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFs, IDXGIOutput* pOut, IDXGISwapChain1** ppSc)
{
    HRESULT hr = g_origCreateSwapChainForHwnd(self, pDevice, hWnd, pDesc, pFs, pOut, ppSc);
    if (SUCCEEDED(hr) && ppSc && *ppSc && pDesc) {
        AttachSwapChainHooks(pDevice, *ppSc, hWnd, pDesc->Width, pDesc->Height, pDesc->Format);
    }
    return hr;
}

static void HookFactoryIfTarget(void* fac) {
    if (!g_isTarget || !fac) return;
    IDXGIFactory2* f2 = nullptr;
    if (SUCCEEDED(((IUnknown*)fac)->QueryInterface(IID_PPV_ARGS(&f2))) && f2) {
        PatchVtable(f2, 10, (void*)Hook_CreateSwapChain,        (void**)&g_origCreateSwapChain);
        PatchVtable(f2, 15, (void*)Hook_CreateSwapChainForHwnd, (void**)&g_origCreateSwapChainForHwnd);
        f2->Release();
    }
}

static DWORD WINAPI DxgiVtableHookThread(LPVOID) {
    HMODULE hDxgi = LoadLibraryW(L"dxgi.dll");
    if (!hDxgi) {
        Log("DxgiVtableHookThread: LoadLibraryW(dxgi.dll) failed (err=%lu)", GetLastError());
        return 0;
    }
    auto pCreate1 = (PFN_CreateDXGIFactory1)GetProcAddress(hDxgi, "CreateDXGIFactory1");
    auto pCreate2 = (PFN_CreateDXGIFactory2)GetProcAddress(hDxgi, "CreateDXGIFactory2");
    bool hooked = false;
    if (pCreate1) {
        IDXGIFactory2* f2 = nullptr;
        if (SUCCEEDED(pCreate1(IID_PPV_ARGS(&f2))) && f2) {
            HookFactoryIfTarget(f2);
            f2->Release();
            hooked = true;
        }
    }
    if (pCreate2) {
        IDXGIFactory2* f2 = nullptr;
        if (SUCCEEDED(pCreate2(0, IID_PPV_ARGS(&f2))) && f2) {
            HookFactoryIfTarget(f2);
            f2->Release();
            hooked = true;
        }
    }
    if (hooked) {
        Log("DXGI vtable hook live (CreateSwapChain + CreateSwapChainForHwnd)");
    } else {
        Log("DxgiVtableHookThread: failed to create temporary IDXGIFactory2");
    }
    return 0;
}

static HRESULT WINAPI Hook_CreateDXGIFactory(REFIID riid, void** ppFactory) {
    HRESULT hr = g_real_CreateDXGIFactory ? g_real_CreateDXGIFactory(riid, ppFactory) : E_FAIL;
    if (SUCCEEDED(hr) && ppFactory && *ppFactory) HookFactoryIfTarget(*ppFactory);
    return hr;
}
static HRESULT WINAPI Hook_CreateDXGIFactory1(REFIID riid, void** ppFactory) {
    HRESULT hr = g_real_CreateDXGIFactory1 ? g_real_CreateDXGIFactory1(riid, ppFactory) : E_FAIL;
    if (SUCCEEDED(hr) && ppFactory && *ppFactory) HookFactoryIfTarget(*ppFactory);
    return hr;
}
static HRESULT WINAPI Hook_CreateDXGIFactory2(UINT Flags, REFIID riid, void** ppFactory) {
    HRESULT hr = g_real_CreateDXGIFactory2 ? g_real_CreateDXGIFactory2(Flags, riid, ppFactory) : E_FAIL;
    if (SUCCEEDED(hr) && ppFactory && *ppFactory) HookFactoryIfTarget(*ppFactory);
    return hr;
}

static int PatchModuleDxgiIat(HMODULE hMod) {
    if (!hMod) return 0;
    uint8_t* base = (uint8_t*)hMod;
    auto* dos = (IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || (uint32_t)dos->e_lfanew >= 0x10000u) return 0;
    auto* nt = (IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return 0;
    uint32_t imgSize = nt->OptionalHeader.SizeOfImage;
    auto& impDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!impDir.VirtualAddress || !impDir.Size ||
        impDir.VirtualAddress >= imgSize || impDir.Size > imgSize - impDir.VirtualAddress) {
        return 0;
    }

    int patched = 0;
    auto* desc = (IMAGE_IMPORT_DESCRIPTOR*)(base + impDir.VirtualAddress);
    const uint8_t* impEnd = base + impDir.VirtualAddress + impDir.Size;
    for (; (const uint8_t*)(desc + 1) <= impEnd && desc->Name; ++desc) {
        if (desc->Name >= imgSize) continue;
        const char* dllName = (const char*)(base + desc->Name);
        if (strnlen(dllName, imgSize - desc->Name) >= imgSize - desc->Name) continue;
        if (_stricmp(dllName, "dxgi.dll") != 0) continue;
        uint32_t oftRva = desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk;
        if (!oftRva || !desc->FirstThunk || oftRva >= imgSize || desc->FirstThunk >= imgSize) continue;
        auto* oft = (IMAGE_THUNK_DATA64*)(base + oftRva);
        auto* ft  = (IMAGE_THUNK_DATA64*)(base + desc->FirstThunk);
        for (; (const uint8_t*)(oft + 1) <= base + imgSize && (const uint8_t*)(ft + 1) <= base + imgSize && oft->u1.AddressOfData; ++oft, ++ft) {
            if (IMAGE_SNAP_BY_ORDINAL64(oft->u1.Ordinal)) continue;
            if (oft->u1.AddressOfData >= imgSize) continue;
            auto* ibn = (IMAGE_IMPORT_BY_NAME*)(base + oft->u1.AddressOfData);
            if ((const uint8_t*)ibn->Name >= base + imgSize) continue;
            const char* fn = (const char*)ibn->Name;
            if (strnlen(fn, (size_t)((base + imgSize) - (const uint8_t*)fn)) >= (size_t)((base + imgSize) - (const uint8_t*)fn)) continue;
            void* hook = nullptr;
            void** origSlot = nullptr;
            if (strcmp(fn, "CreateDXGIFactory") == 0) {
                hook = (void*)Hook_CreateDXGIFactory; origSlot = (void**)&g_real_CreateDXGIFactory;
            } else if (strcmp(fn, "CreateDXGIFactory1") == 0) {
                hook = (void*)Hook_CreateDXGIFactory1; origSlot = (void**)&g_real_CreateDXGIFactory1;
            } else if (strcmp(fn, "CreateDXGIFactory2") == 0) {
                hook = (void*)Hook_CreateDXGIFactory2; origSlot = (void**)&g_real_CreateDXGIFactory2;
            }
            if (hook && origSlot) {
                DWORD oldProt = 0;
                if (VirtualProtect(&ft->u1.Function, sizeof(void*), PAGE_READWRITE, &oldProt)) {
                    if (!*origSlot) *origSlot = (void*)ft->u1.Function;
                    ft->u1.Function = (ULONGLONG)hook;
                    VirtualProtect(&ft->u1.Function, sizeof(void*), oldProt, &oldProt);
                    patched++;
                }
            }
        }
    }
    return patched;
}

static int PatchMainLocalDepDxgiIat(HMODULE hMain) {
    if (!hMain) return 0;
    wchar_t mainDir[MAX_PATH] = {};
    DWORD mainLen = GetModuleFileNameW(hMain, mainDir, MAX_PATH);
    if (mainLen == 0 || mainLen >= MAX_PATH) return 0;
    wchar_t* slash = wcsrchr(mainDir, L'\\');
    if (!slash) return 0;
    *(slash + 1) = L'\0';
    size_t mainDirLen = wcslen(mainDir);

    const uint8_t* base = (const uint8_t*)hMain;
    auto* dos = (const IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || (uint32_t)dos->e_lfanew >= 0x10000u) return 0;
    auto* nt = (const IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return 0;
    uint32_t imgSize = nt->OptionalHeader.SizeOfImage;
    auto& impDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!impDir.VirtualAddress || !impDir.Size ||
        impDir.VirtualAddress >= imgSize || impDir.Size > imgSize - impDir.VirtualAddress) {
        return 0;
    }

    int patched = 0;
    int localChecked = 0;
    auto* desc = (const IMAGE_IMPORT_DESCRIPTOR*)(base + impDir.VirtualAddress);
    const uint8_t* impEnd = base + impDir.VirtualAddress + impDir.Size;
    for (; (const uint8_t*)(desc + 1) <= impEnd && desc->Name; ++desc) {
        if (desc->Name >= imgSize) continue;
        const char* dllName = (const char*)(base + desc->Name);
        if (strnlen(dllName, imgSize - desc->Name) >= imgSize - desc->Name) continue;
        if (_stricmp(dllName, "dxgi.dll") == 0) continue;

        HMODULE hDep = GetModuleHandleA(dllName);
        if (!hDep || hDep == hMain) continue;

        wchar_t depPath[MAX_PATH] = {};
        DWORD depLen = GetModuleFileNameW(hDep, depPath, MAX_PATH);
        if (depLen == 0 || depLen >= MAX_PATH || depLen <= mainDirLen) continue;
        if (_wcsnicmp(depPath, mainDir, mainDirLen) != 0) continue;
        if (wcschr(depPath + mainDirLen, L'\\') != nullptr) continue;

        patched += PatchModuleDxgiIat(hDep);
        if (++localChecked >= 32) break;
    }
    return patched;
}

static void ResolveXProcDir(HINSTANCE hinst) {
    wchar_t modPath[MAX_PATH] = {};
    if (GetModuleFileNameW(hinst, modPath, MAX_PATH) == 0) return;
    wchar_t* slash = wcsrchr(modPath, L'\\');
    if (!slash) return;
    *slash = L'\0';
    swprintf_s(g_xprocDir, L"%s\\xproc\\", modPath);
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID lpReserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinst);
        InitializeCriticalSection(&g_cs);
        g_csInit = true;
        InitializeCriticalSection(&g_capCs);
        g_capCsInit = true;
        InitializeCriticalSection(&g_logRing.cs);
        g_logRing.csInit = true;
        g_logRing.inDllMain = true;
        ResolveXProcDir(hinst);

        wchar_t exePath[MAX_PATH] = {};
        if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0) {
            const wchar_t* base = wcsrchr(exePath, L'\\');
            base = base ? (base + 1) : exePath;
            wcsncpy_s(g_exeBase, base, _TRUNCATE);
        }

        wchar_t iniPath[MAX_PATH] = {};
        swprintf_s(iniPath, L"%sxproc_mgpu.ini", g_xprocDir);
        wchar_t cfgTarget[128] = {};
        GetPrivateProfileStringW(L"XPROC", L"TargetExe", L"", cfgTarget, 128, iniPath);
        int cfgEnh = (int)GetPrivateProfileIntW(L"XPROC", L"EnhancedBarriers", 0, iniPath);
        g_blockInGameDlssG = (int)GetPrivateProfileIntW(L"XPROC", L"BlockInGameDlssG", 1, iniPath);

        HMODULE hMain = GetModuleHandleW(nullptr);

        // Activate purely from xproc_mgpu.ini TargetExe (exact filename match or "*" wildcard)
        g_isTarget = (cfgTarget[0] != 0) &&
            (wcscmp(cfgTarget, L"*") == 0 || _wcsicmp(cfgTarget, g_exeBase) == 0);
        g_useEnhancedBarriers = (cfgEnh > 0);

        if (g_isTarget) {
            TryInstallDlssGBlockerHook();
            if (hMain) g_iatPatchedCount += PatchModuleDxgiIat(hMain);
            if (hMain) g_iatPatchedCount += PatchMainLocalDepDxgiIat(hMain);

            // Fallback for Streamline (sl.interposer.dll) or delayed/dynamic dxgi.dll loading:
            // Spawn a background thread outside DllMain Loader Lock to patch CDXGIFactory vtable slots 10 & 15.
            if (g_iatPatchedCount == 0) {
                HANDLE hHookThread = CreateThread(nullptr, 0, DxgiVtableHookThread, nullptr, 0, nullptr);
                if (hHookThread) {
                    g_inlineDxgiHooked = true;
                    CloseHandle(hHookThread);
                }
            }
            Log("Producer v2.3 attached: exe=%ls enhBarrier=%d iat=%d inlineDxgi=%d targetCfg=%ls xprocDir=%ls",
                g_exeBase, g_useEnhancedBarriers ? 1 : 0, g_iatPatchedCount, g_inlineDxgiHooked ? 1 : 0,
                cfgTarget[0] ? cfgTarget : L"(none)", g_xprocDir);
        }
        g_logRing.inDllMain = false;
    } else if (reason == DLL_PROCESS_DETACH) {
        if (g_shm) g_shm->shutdownFlag = 1;
        g_logRing.shuttingDown = true;
        if (g_logRing.ev) SetEvent(g_logRing.ev);
        if (lpReserved == nullptr && g_logRing.thread) {
            WaitForSingleObject(g_logRing.thread, 500);
        }
        if (g_logRing.thread) { CloseHandle(g_logRing.thread); g_logRing.thread = nullptr; }
        if (g_logRing.ev) { CloseHandle(g_logRing.ev); g_logRing.ev = nullptr; }
        if (g_hiResTimer) { CloseHandle(g_hiResTimer); g_hiResTimer = nullptr; }
        if (g_framePublished) CloseHandle(g_framePublished);
        if (g_planeHandle) CloseHandle(g_planeHandle);
        if (g_releaseHandle) CloseHandle(g_releaseHandle);
        if (g_releaseEvent) CloseHandle(g_releaseEvent);
        if (g_capWaitEv) { CloseHandle(g_capWaitEv); g_capWaitEv = nullptr; }
        if (g_auxDmaDoneEv) { CloseHandle(g_auxDmaDoneEv); g_auxDmaDoneEv = nullptr; }
        if (g_reflexEv) { CloseHandle(g_reflexEv); g_reflexEv = nullptr; }
        if (g_timerBoosted) timeEndPeriod(1);
    }
    return TRUE;
}
