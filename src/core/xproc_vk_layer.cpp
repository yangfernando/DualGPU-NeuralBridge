// ============================================================================
// DualGPU-NeuralBridge Vulkan Producer Implicit Layer (v2.3)
// Zero external Vulkan SDK dependencies (uses src/common/vk_minimal.h).
// Same-GPU Vulkan <-> D3D12 Shared Linear VRAM Buffer + Timeline Semaphore ->
// D3D12 Async Copy Queue -> Cross-Adapter Shared Heap -> Process B Worker.
// ============================================================================
#include "../common/xproc_shared.h"
#include "../common/vk_minimal.h"
#include <dxgi1_6.h>
#include <mmsystem.h>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <cwchar>
#include <algorithm>
#include <vector>
#include <unordered_map>
#include <atomic>
#include <mutex>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "winmm.lib")

// ============================================================================
// Global State & Configuration
// ============================================================================
static CRITICAL_SECTION g_cs;
static bool g_csInit = false;
static CRITICAL_SECTION g_capCs;
struct ScopedLock {
    CRITICAL_SECTION& cs;
    explicit ScopedLock(CRITICAL_SECTION& c) : cs(c) { EnterCriticalSection(&cs); }
    ~ScopedLock() { LeaveCriticalSection(&cs); }
    ScopedLock(const ScopedLock&) = delete;
    ScopedLock& operator=(const ScopedLock&) = delete;
};
static CRITICAL_SECTION g_vkMapCs;
static bool g_vkMapCsInit = false;

static bool g_isTarget = false;
static int  g_blockInGameDlssG = 1;
static uint32_t g_workerGpuLuidLow = 0;
static int  g_lowLatencyMode = 1;
static bool g_timerBoosted = false;
static wchar_t g_dllDir[MAX_PATH] = {};
static wchar_t g_xprocDir[MAX_PATH] = {};
static wchar_t g_exeBase[128] = {};

// In-game DLSS-G blocker hook state
using PFN_LoadLibraryExW = HMODULE (WINAPI *)(LPCWSTR, HANDLE, DWORD);
static PFN_LoadLibraryExW g_origLoadLibraryExW = nullptr;
static bool g_loadLibHooked = false;

// NVIDIA NGX Vulkan hook state
using PFN_NGX_VK_CreateFeature  = NVSDK_NGX_Result (__cdecl *)(VkCommandBuffer, uint32_t, NVSDK_NGX_Parameter*, void**);
using PFN_NGX_VK_CreateFeature1 = NVSDK_NGX_Result (__cdecl *)(VkDevice, VkCommandBuffer, uint32_t, NVSDK_NGX_Parameter*, void**);
using PFN_NGX_VK_EvaluateFeature = NVSDK_NGX_Result (__cdecl *)(VkCommandBuffer, void*, NVSDK_NGX_Parameter*, void*);

static PFN_NGX_VK_CreateFeature   g_origNgxVkCreate  = nullptr;
static PFN_NGX_VK_CreateFeature1  g_origNgxVkCreate1 = nullptr;
static PFN_NGX_VK_EvaluateFeature g_origNgxVkEval    = nullptr;
static bool g_ngxHookAttempted = false;
static bool g_ngxHookInstalled = false;
static bool g_ngxCreateFlagsValid = false;
static int  g_ngxCreateFlags = 0;

// Thread-local re-entrancy guards
static thread_local bool g_inLayerSubmit = false;
static thread_local bool g_inPresent = false;

// ============================================================================
// Asynchronous Logger (never stalls Present / Vulkan hot paths)
// ============================================================================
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
    if (!g_isTarget || !g_xprocDir[0] || !line || !line[0]) return;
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
    if (!g_isTarget || !g_xprocDir[0]) return;
    char msg[kLogLineMax] = {};
    SYSTEMTIME st; GetLocalTime(&st);
    int prefixLen = _snprintf_s(msg, sizeof(msg), _TRUNCATE,
        "%02u:%02u:%02u.%03u [P-VK:%lu] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, GetCurrentProcessId());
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

// ============================================================================
// Vulkan Layer Dispatch Structures & Tables
// ============================================================================
struct InstanceInfo {
    VkInstance instance;
    void*      dispatchKey;
    PFN_vkGetInstanceProcAddr nextGIPA;
    PFN_vkDestroyInstance nextDestroyInstance;
    PFN_vkEnumeratePhysicalDevices nextEnumeratePhysicalDevices;
    PFN_vkEnumeratePhysicalDeviceGroups nextEnumeratePhysicalDeviceGroups;
    PFN_vkEnumeratePhysicalDeviceGroups nextEnumeratePhysicalDeviceGroupsKHR;
    PFN_vkGetPhysicalDeviceProperties nextGetPhysicalDeviceProperties;
    PFN_vkGetPhysicalDeviceProperties2 nextGetPhysicalDeviceProperties2;
    PFN_vkGetPhysicalDeviceMemoryProperties nextGetPhysicalDeviceMemoryProperties;
    PFN_vkEnumerateDeviceExtensionProperties nextEnumerateDeviceExtensionProperties;
    PFN_vkCreateDevice nextCreateDevice;
    PFN_vkCreateWin32SurfaceKHR nextCreateWin32SurfaceKHR;
    PFN_vkDestroySurfaceKHR nextDestroySurfaceKHR;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR nextGetPhysicalDeviceSurfaceCapabilitiesKHR;
};

struct PhysDevEntry {
    VkPhysicalDevice physDev;
    InstanceInfo*    inst;
};

struct CaptureImage {
    VkFormat format;
    VkExtent3D extent;
    uint64_t serial;
    VkFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    // Longshot keeps its two single-subresource NGX inputs in GENERAL across
    // command buffers. A conflicting recording permanently opts this image out.
    bool persistentCandidate = false;
    bool submittedGeneral = false;
};
struct ImageTransition {
    VkImageSubresourceRange range;
    VkImageLayout layout;
    uint64_t serial;
};

struct DeviceInfo {
    // Recording order across threads is not GPU order.
    bool longshot = false;
    uint64_t imageSerial = 0;
    std::unordered_map<VkImage, CaptureImage> images;
    std::unordered_map<VkCommandBuffer, std::unordered_map<VkImage, ImageTransition>> transitions;
    PFN_vkCreateImage nextCreateImage;
    PFN_vkDestroyImage nextDestroyImage;
    PFN_vkCmdPipelineBarrier2 nextBarrier2, nextBarrier2KHR;
    VkDevice         device;
    void*            dispatchKey;
    VkPhysicalDevice physicalDevice;
    InstanceInfo*    inst;
    uint32_t         luidLow;
    bool             luidValid;
    uint32_t         vendorId;
    VkPhysicalDeviceMemoryProperties memProps;
    PFN_vkSetDeviceLoaderData pfnSetDeviceLoaderData;
    PFN_vkGetDeviceProcAddr nextGDPA;
    PFN_vkDestroyDevice nextDestroyDevice;
    PFN_vkGetDeviceQueue nextGetDeviceQueue;
    PFN_vkGetDeviceQueue2 nextGetDeviceQueue2;
    PFN_vkCreateSwapchainKHR nextCreateSwapchainKHR;
    PFN_vkDestroySwapchainKHR nextDestroySwapchainKHR;
    PFN_vkGetSwapchainImagesKHR nextGetSwapchainImagesKHR;
    PFN_vkQueuePresentKHR nextQueuePresentKHR;
    PFN_vkCreateCommandPool nextCreateCommandPool;
    PFN_vkDestroyCommandPool nextDestroyCommandPool;
    PFN_vkAllocateCommandBuffers nextAllocateCommandBuffers;
    PFN_vkFreeCommandBuffers nextFreeCommandBuffers;
    PFN_vkResetCommandBuffer nextResetCommandBuffer;
    PFN_vkBeginCommandBuffer nextBeginCommandBuffer;
    PFN_vkEndCommandBuffer nextEndCommandBuffer;
    PFN_vkCreateBuffer nextCreateBuffer;
    PFN_vkDestroyBuffer nextDestroyBuffer;
    PFN_vkGetBufferMemoryRequirements nextGetBufferMemoryRequirements;
    PFN_vkAllocateMemory nextAllocateMemory;
    PFN_vkFreeMemory nextFreeMemory;
    PFN_vkBindBufferMemory nextBindBufferMemory;
    PFN_vkGetMemoryWin32HandlePropertiesKHR nextGetMemoryWin32HandlePropertiesKHR;
    PFN_vkCreateSemaphore nextCreateSemaphore;
    PFN_vkDestroySemaphore nextDestroySemaphore;
    PFN_vkImportSemaphoreWin32HandleKHR nextImportSemaphoreWin32HandleKHR;
    PFN_vkGetSemaphoreCounterValue nextGetSemaphoreCounterValue;
    PFN_vkQueueSubmit nextQueueSubmit;
    PFN_vkQueueSubmit2 nextQueueSubmit2;
    PFN_vkQueueSubmit2 nextQueueSubmit2KHR;
    PFN_vkQueueWaitIdle nextQueueWaitIdle;
    PFN_vkDeviceWaitIdle nextDeviceWaitIdle;
    PFN_vkCmdPipelineBarrier nextCmdPipelineBarrier;
    PFN_vkCmdCopyImageToBuffer nextCmdCopyImageToBuffer;
};

struct QueueEntry {
    VkQueue     queue;
    DeviceInfo* dev;
    uint32_t    queueFamilyIndex;
};

struct SurfaceEntry {
    VkSurfaceKHR surface;
    HWND         hwnd;
};

struct SwapchainEntry {
    VkSwapchainKHR swapchain;
    DeviceInfo*    dev;
    HWND           hwnd;
    uint32_t       width;
    uint32_t       height;
    VkFormat       vkFormat;
    DXGI_FORMAT    dxgiFormat;
    uint32_t       dxgiColorSpace;
    bool           supportsTransferSrc;
    std::vector<VkImage> images;
    // Reacquiring an image protects reuse of its present-wait semaphore.
    std::vector<VkSemaphore> presentReady;
};

static std::vector<InstanceInfo*>   g_instances;
static std::vector<PhysDevEntry>    g_physDevs;
static std::vector<DeviceInfo*>     g_devices;
static std::vector<QueueEntry>      g_queues;
static std::vector<SurfaceEntry>    g_surfaces;
static std::vector<SwapchainEntry*> g_swapchains;

static InstanceInfo* FindInstance(VkInstance inst) {
    if (!inst) return nullptr;
    EnterCriticalSection(&g_vkMapCs);
    void* dk = *(void**)inst;
    InstanceInfo* found = nullptr;
    for (auto* e : g_instances) {
        if (e->instance == inst || e->dispatchKey == dk) { found = e; break; }
    }
    LeaveCriticalSection(&g_vkMapCs);
    return found;
}

static InstanceInfo* FindInstanceByPhysDev(VkPhysicalDevice pd) {
    if (!pd) return nullptr;
    EnterCriticalSection(&g_vkMapCs);
    InstanceInfo* found = nullptr;
    for (const auto& p : g_physDevs) {
        if (p.physDev == pd) { found = p.inst; break; }
    }
    if (!found) {
        void* dk = *(void**)pd;
        for (auto* e : g_instances) {
            if (e->dispatchKey == dk) { found = e; break; }
        }
    }
    if (!found && g_instances.size() == 1) {
        found = g_instances[0];
    }
    LeaveCriticalSection(&g_vkMapCs);
    return found;
}

static DeviceInfo* FindDevice(VkDevice dev) {
    if (!dev) return nullptr;
    EnterCriticalSection(&g_vkMapCs);
    void* dk = *(void**)dev;
    DeviceInfo* found = nullptr;
    for (auto* d : g_devices) {
        if (d->device == dev || d->dispatchKey == dk) { found = d; break; }
    }
    LeaveCriticalSection(&g_vkMapCs);
    return found;
}

static DeviceInfo* FindDeviceByHandleKey(void* dispatchableHandle) {
    if (!dispatchableHandle) return nullptr;
    void* dk = *(void**)dispatchableHandle;
    EnterCriticalSection(&g_vkMapCs);
    DeviceInfo* found = nullptr;
    for (auto* d : g_devices) {
        if (d->dispatchKey == dk) { found = d; break; }
    }
    LeaveCriticalSection(&g_vkMapCs);
    return found;
}

static QueueEntry FindQueue(VkQueue q) {
    QueueEntry out = { q, nullptr, 0 };
    if (!q) return out;
    EnterCriticalSection(&g_vkMapCs);
    for (const auto& e : g_queues) {
        if (e.queue == q) { out = e; break; }
    }
    LeaveCriticalSection(&g_vkMapCs);
    if (!out.dev) {
        out.dev = FindDeviceByHandleKey((void*)q);
        out.queueFamilyIndex = 0;
    }
    return out;
}

static HWND FindSurfaceHwnd(VkSurfaceKHR surf) {
    if (!surf) return nullptr;
    HWND hwnd = nullptr;
    EnterCriticalSection(&g_vkMapCs);
    for (const auto& s : g_surfaces) {
        if (s.surface == surf) { hwnd = s.hwnd; break; }
    }
    LeaveCriticalSection(&g_vkMapCs);
    return hwnd;
}

static SwapchainEntry* FindSwapchain(VkSwapchainKHR sc) {
    if (!sc) return nullptr;
    SwapchainEntry* out = nullptr;
    EnterCriticalSection(&g_vkMapCs);
    for (auto* s : g_swapchains) {
        if (s->swapchain == sc) { out = s; break; }
    }
    LeaveCriticalSection(&g_vkMapCs);
    return out;
}

// ============================================================================
// Same-GPU D3D12 Bridge, Shared Linear Buffers & NGX Capture State
// ============================================================================
struct SharedLinearBuf {
    ID3D12Resource* d3dBuf   = nullptr;
    HANDLE          ntHandle = nullptr;
    VkBuffer        vkBuf    = VK_NULL_HANDLE;
    VkDeviceMemory  vkMem    = VK_NULL_HANDLE;
    uint32_t        width    = 0;
    uint32_t        height   = 0;
    uint32_t        rowPitch = 0;
    DXGI_FORMAT     dxgiFmt  = DXGI_FORMAT_UNKNOWN;
    uint64_t        byteSize = 0;
};

static constexpr uint32_t kCapSlots = 4;

static DeviceInfo*                g_activeDev = nullptr;
static VkSwapchainKHR             g_activeSwapchain = VK_NULL_HANDLE;
static HWND                       g_gameHwnd = nullptr;
static uint32_t                   g_width = 0;
static uint32_t                   g_height = 0;
static DXGI_FORMAT                g_format = DXGI_FORMAT_UNKNOWN;

static ID3D12Device*              g_d3dDev = nullptr;
static ID3D12CommandQueue*        g_copyQueue = nullptr;
static ID3D12CommandAllocator*    g_dmaAlloc[kRingSlots] = {};
static ID3D12GraphicsCommandList* g_dmaCl = nullptr;
static bool                       g_hasAsyncCopy = false;

static ID3D12Heap*                g_sharedHeap = nullptr;
static ID3D12Resource*            g_sharedBuf = nullptr;
static HANDLE                     g_hSharedHeap = nullptr;
static ID3D12Fence*               g_sharedFence = nullptr;
static HANDLE                     g_hSharedFence = nullptr;

static ID3D12Fence*               g_dmaDoneFence = nullptr;
static HANDLE                     g_dmaDoneEv = nullptr;
static ID3D12Fence*               g_vkColorReadyFence = nullptr;
static HANDLE                     g_hVkColorReadyFence = nullptr;
static HANDLE                     g_vkColorReadyEv = nullptr;
static VkSemaphore                g_vkColorReadySem = VK_NULL_HANDLE;

static ID3D12Fence*               g_vkCapReadyFence = nullptr;
static HANDLE                     g_hVkCapReadyFence = nullptr;
static HANDLE                     g_vkCapWaitEv = nullptr;
static VkSemaphore                g_vkCapReadySem = VK_NULL_HANDLE;

static HANDLE                     g_reflexEv = nullptr;
static HANDLE                     g_hiResTimer = nullptr;
static INIT_ONCE                  g_hiResTimerOnce = INIT_ONCE_STATIC_INIT;

static VkCommandPool              g_vkCmdPool[kRingSlots] = {};
static uint32_t                   g_vkCmdPoolFamily[kRingSlots] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
static VkCommandBuffer            g_vkCmdBuf[kRingSlots] = {};

static SharedLinearBuf            g_stgColor[kRingSlots] = {};
static SharedLinearBuf            g_stgDepth[kCapSlots] = {};
static SharedLinearBuf            g_stgMVec[kCapSlots] = {};

static uint64_t                   g_slotVkVal[kRingSlots] = {};
static uint64_t                   g_slotDmaVal[kRingSlots] = {};
static uint64_t                   g_capSeq = 0;
static uint64_t                   g_capDoneSeq = 0;
static uint64_t                   g_capSlotDmaVal[kCapSlots] = {};

static uint64_t                   g_totalAuxCapCount = 0;
static uint64_t                   g_capDupSkipCount = 0;
static uint64_t                   g_capBusySkipCount = 0;
static uint64_t                   g_capStaleDropCount = 0;
static uint64_t                   g_capDropFlushCount = 0;
static uint64_t                   g_capUnsubSkipCount = 0;
static uint64_t                   g_dropBusyCount = 0;
static uint64_t                   g_vkLagSum = 0;
static uint64_t                   g_capLagSum = 0;
static uint64_t                   g_dmaLagSum = 0;
static uint64_t                   g_lagSamples = 0;
static bool                       g_forceResetAfterDrop = false;
static bool                       g_wasBridgeActive = false;

static HANDLE                     g_hShm = nullptr;
static XProcSharedMemory*         g_shm = nullptr;
static volatile uint64_t          g_frameCounter = 0;
static std::atomic<bool>          g_ready{false};
static HANDLE                     g_workerProcess = nullptr;
static bool                       g_loggedFirstNgx = false;
static bool                       g_loggedFirstPresent = false;

static LARGE_INTEGER              g_qpcFreq = {};
static LARGE_INTEGER              g_nextPaceTick = {};
static double                     g_jitSleepMs = 0.0;
static LARGE_INTEGER              g_lastReflexLogTick = {};
static uint64_t                   g_reflexLogFrames = 0;
static double                     g_reflexWaitSumMs = 0.0;
static double                     g_reflexJitSumMs = 0.0;
static double                     g_reflexMaxWaitMs = 0.0;

struct PendingVkNgxCapture {
    uint64_t        seq;
    uint64_t        gpuDoneVal;
    LONGLONG        submitQpc;
    uint32_t        capSlot;
    bool            valid;
    bool            submitted;
    uint32_t        hasDepth;
    uint32_t        depthW, depthH, depthFmt, depthPitch;
    uint32_t        hasMVec;
    uint32_t        mvW, mvH, mvFmt, mvPitch;
    float           mvScaleX, mvScaleY;
    int32_t         reset;
    uint32_t        hasJitter;
    float           jitterX, jitterY;
    VkCommandBuffer recordCmdBuf;
};
static PendingVkNgxCapture g_capRing[kCapSlots] = {};

// ============================================================================
// Format Mapping & Synchronization Helpers
// ============================================================================
static DXGI_FORMAT VkSwapchainFormatToDxgi(VkFormat fmt) {
    switch (fmt) {
        case VK_FORMAT_B8G8R8A8_UNORM:
        case VK_FORMAT_B8G8R8A8_SRGB:
            return DXGI_FORMAT_B8G8R8A8_UNORM;
        case VK_FORMAT_R8G8B8A8_UNORM:
        case VK_FORMAT_R8G8B8A8_SRGB:
            return DXGI_FORMAT_R8G8B8A8_UNORM;
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
            return DXGI_FORMAT_R10G10B10A2_UNORM;
        case VK_FORMAT_R16G16B16A16_SFLOAT:
            return DXGI_FORMAT_R16G16B16A16_FLOAT;
        default:
            return DXGI_FORMAT_UNKNOWN;
    }
}

static uint32_t VkColorSpaceToDxgi(VkColorSpaceKHR cs) {
    switch (cs) {
        case VK_COLOR_SPACE_HDR10_ST2084_EXT:
            return (uint32_t)DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
        case VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT:
            return (uint32_t)DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
        case VK_COLOR_SPACE_SRGB_NONLINEAR_KHR:
        case VK_COLOR_SPACE_EXTENDED_SRGB_NONLINEAR_EXT:
            return (uint32_t)DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
        default:
            return 0xFFFFFFFFu;
    }
}

static bool MapVkDepthFormat(VkFormat fmt, DXGI_FORMAT& outDxgi, VkFlags& outAspect) {
    switch (fmt) {
        case VK_FORMAT_D32_SFLOAT:
        case VK_FORMAT_D32_SFLOAT_S8_UINT:
            outDxgi = DXGI_FORMAT_R32_FLOAT;
            outAspect = VK_IMAGE_ASPECT_DEPTH_BIT;
            return true;
        case VK_FORMAT_R32_SFLOAT:
            outDxgi = DXGI_FORMAT_R32_FLOAT;
            outAspect = VK_IMAGE_ASPECT_COLOR_BIT;
            return true;
        case VK_FORMAT_D16_UNORM:
            outDxgi = DXGI_FORMAT_R16_UNORM;
            outAspect = VK_IMAGE_ASPECT_DEPTH_BIT;
            return true;
        case VK_FORMAT_R16_UNORM:
            outDxgi = DXGI_FORMAT_R16_UNORM;
            outAspect = VK_IMAGE_ASPECT_COLOR_BIT;
            return true;
        default:
            return false;
    }
}

static bool MapVkMVecFormat(VkFormat fmt, DXGI_FORMAT& outDxgi, VkFlags& outAspect) {
    switch (fmt) {
        case VK_FORMAT_R16G16_SFLOAT:
            outDxgi = DXGI_FORMAT_R16G16_FLOAT;
            outAspect = VK_IMAGE_ASPECT_COLOR_BIT;
            return true;
        case VK_FORMAT_R32G32_SFLOAT:
            outDxgi = DXGI_FORMAT_R32G32_FLOAT;
            outAspect = VK_IMAGE_ASPECT_COLOR_BIT;
            return true;
        case VK_FORMAT_R16G16B16A16_SFLOAT:
            outDxgi = DXGI_FORMAT_R16G16B16A16_FLOAT;
            outAspect = VK_IMAGE_ASPECT_COLOR_BIT;
            return true;
        default:
            return false;
    }
}

static bool WaitFenceTimeoutMs(ID3D12Fence* fence, uint64_t val, HANDLE ev, DWORD timeoutMs) {
    if (val == 0) return true;
    if (!fence) return false;
    if (fence->GetCompletedValue() >= val) return true;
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

// Only wait on values from successful submissions. The current Present may
// already have reserved a frame number without having signalled either queue.
static bool WaitAllInFlight() {
    ScopedLock guard(g_capCs);
    for (uint32_t i = 0; i < kRingSlots; ++i) {
        if (!WaitFenceTimeoutMs(g_vkColorReadyFence, g_slotVkVal[i], g_vkColorReadyEv, 1000) ||
            !WaitFenceTimeoutMs(g_dmaDoneFence, g_slotDmaVal[i], g_dmaDoneEv, 1000)) return false;
    }
    return WaitFenceTimeoutMs(g_vkCapReadyFence, g_capDoneSeq, g_vkCapWaitEv, 1000);
}

static void DestroySharedLinearBuf(DeviceInfo* dev, SharedLinearBuf& b) {
    if (dev && dev->device) {
        if (b.vkBuf != VK_NULL_HANDLE && dev->nextDestroyBuffer) {
            dev->nextDestroyBuffer(dev->device, b.vkBuf, nullptr);
        }
        if (b.vkMem != VK_NULL_HANDLE && dev->nextFreeMemory) {
            dev->nextFreeMemory(dev->device, b.vkMem, nullptr);
        }
    }
    b.vkBuf = VK_NULL_HANDLE;
    b.vkMem = VK_NULL_HANDLE;
    if (b.ntHandle) { CloseHandle(b.ntHandle); b.ntHandle = nullptr; }
    if (b.d3dBuf)   { b.d3dBuf->Release(); b.d3dBuf = nullptr; }
    b.width = b.height = b.rowPitch = 0;
    b.dxgiFmt = DXGI_FORMAT_UNKNOWN;
    b.byteSize = 0;
}

static bool CreateSharedLinearBuf(DeviceInfo* dev, SharedLinearBuf& b, uint32_t w, uint32_t h, DXGI_FORMAT dxgiFmt) {
    if (!dev || !g_d3dDev || !dev->nextCreateBuffer || !dev->nextGetBufferMemoryRequirements ||
        !dev->nextGetMemoryWin32HandlePropertiesKHR || !dev->nextAllocateMemory || !dev->nextBindBufferMemory) {
        return false;
    }
    uint32_t bpp = BytesPerPixel(dxgiFmt);
    if (bpp == 0 || w == 0 || h == 0) return false;
    uint32_t pitch = AlignUp(w * bpp, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
    uint64_t byteSize = (uint64_t)pitch * h;

    D3D12_HEAP_PROPERTIES hp = {};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC bd = {};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Alignment = 0;
    bd.Width = byteSize;
    bd.Height = 1;
    bd.DepthOrArraySize = 1;
    bd.MipLevels = 1;
    bd.Format = DXGI_FORMAT_UNKNOWN;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    bd.Flags = D3D12_RESOURCE_FLAG_NONE;

    if (FAILED(g_d3dDev->CreateCommittedResource(
            &hp, D3D12_HEAP_FLAG_SHARED, &bd, D3D12_RESOURCE_STATE_COMMON,
            nullptr, IID_PPV_ARGS(&b.d3dBuf))) || !b.d3dBuf) {
        DestroySharedLinearBuf(dev, b);
        return false;
    }
    if (FAILED(g_d3dDev->CreateSharedHandle(b.d3dBuf, nullptr, GENERIC_ALL, nullptr, &b.ntHandle)) || !b.ntHandle) {
        DestroySharedLinearBuf(dev, b);
        return false;
    }

    VkExternalMemoryBufferCreateInfo extBuf = {};
    extBuf.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
    extBuf.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;

    VkBufferCreateInfo bci = {};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.pNext = &extBuf;
    bci.size = byteSize;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    if (dev->nextCreateBuffer(dev->device, &bci, nullptr, &b.vkBuf) != VK_SUCCESS || b.vkBuf == VK_NULL_HANDLE) {
        DestroySharedLinearBuf(dev, b);
        return false;
    }

    VkMemoryRequirements memReq = {};
    dev->nextGetBufferMemoryRequirements(dev->device, b.vkBuf, &memReq);

    VkMemoryWin32HandlePropertiesKHR hProps = {};
    hProps.sType = VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR;
    if (dev->nextGetMemoryWin32HandlePropertiesKHR(
            dev->device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT, b.ntHandle, &hProps) != VK_SUCCESS) {
        DestroySharedLinearBuf(dev, b);
        return false;
    }

    uint32_t validBits = memReq.memoryTypeBits & hProps.memoryTypeBits;
    uint32_t chosenIdx = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < dev->memProps.memoryTypeCount && i < VK_MAX_MEMORY_TYPES; ++i) {
        if ((validBits & (1u << i)) != 0) {
            if ((dev->memProps.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0) {
                chosenIdx = i;
                break;
            }
            if (chosenIdx == 0xFFFFFFFFu) chosenIdx = i;
        }
    }
    if (chosenIdx == 0xFFFFFFFFu) {
        DestroySharedLinearBuf(dev, b);
        return false;
    }

    VkImportMemoryWin32HandleInfoKHR impInfo = {};
    impInfo.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR;
    impInfo.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;
    impInfo.handle = b.ntHandle;

    VkMemoryDedicatedAllocateInfo dedInfo = {};
    dedInfo.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    dedInfo.pNext = &impInfo;
    dedInfo.buffer = b.vkBuf;

    VkMemoryAllocateInfo mai = {};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.pNext = &dedInfo;
    mai.allocationSize = (memReq.size > byteSize) ? memReq.size : byteSize;
    mai.memoryTypeIndex = chosenIdx;

    if (dev->nextAllocateMemory(dev->device, &mai, nullptr, &b.vkMem) != VK_SUCCESS || b.vkMem == VK_NULL_HANDLE) {
        DestroySharedLinearBuf(dev, b);
        return false;
    }
    if (dev->nextBindBufferMemory(dev->device, b.vkBuf, b.vkMem, 0) != VK_SUCCESS) {
        DestroySharedLinearBuf(dev, b);
        return false;
    }

    b.width = w;
    b.height = h;
    b.rowPitch = pitch;
    b.dxgiFmt = dxgiFmt;
    b.byteSize = byteSize;
    return true;
}

// Callers own this slot and have checked both its Vulkan and DMA completion.
// Never retire the entire ring on a resize: other commands may still reference it.
static bool EnsureLinearStagingSlot(DeviceInfo* dev, SharedLinearBuf& cur,
                                    uint32_t w, uint32_t h, DXGI_FORMAT fmt) {
    if (cur.vkBuf && cur.d3dBuf && cur.width == w && cur.height == h && cur.dxgiFmt == fmt) return true;
    SharedLinearBuf replacement{};
    if (!CreateSharedLinearBuf(dev, replacement, w, h, fmt)) return false;
    DestroySharedLinearBuf(dev, cur);
    cur = replacement;
    return true;
}

static bool EnsurePerSlotVkCmd(DeviceInfo* dev, uint32_t slotIdx, uint32_t queueFamilyIndex) {
    if (g_vkCmdBuf[slotIdx] != VK_NULL_HANDLE && g_vkCmdPoolFamily[slotIdx] == queueFamilyIndex) {
        return true;
    }
    if (g_vkCmdBuf[slotIdx] != VK_NULL_HANDLE && g_vkCmdPool[slotIdx] != VK_NULL_HANDLE && dev->nextFreeCommandBuffers) {
        dev->nextFreeCommandBuffers(dev->device, g_vkCmdPool[slotIdx], 1, &g_vkCmdBuf[slotIdx]);
        g_vkCmdBuf[slotIdx] = VK_NULL_HANDLE;
    }
    if (g_vkCmdPool[slotIdx] != VK_NULL_HANDLE && dev->nextDestroyCommandPool) {
        dev->nextDestroyCommandPool(dev->device, g_vkCmdPool[slotIdx], nullptr);
        g_vkCmdPool[slotIdx] = VK_NULL_HANDLE;
    }

    VkCommandPoolCreateInfo cpci = {};
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = queueFamilyIndex;
    if (dev->nextCreateCommandPool(dev->device, &cpci, nullptr, &g_vkCmdPool[slotIdx]) != VK_SUCCESS) {
        return false;
    }

    VkCommandBufferAllocateInfo cbai = {};
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = g_vkCmdPool[slotIdx];
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    if (dev->nextAllocateCommandBuffers(dev->device, &cbai, &g_vkCmdBuf[slotIdx]) != VK_SUCCESS) {
        return false;
    }
    if (dev->pfnSetDeviceLoaderData) {
        dev->pfnSetDeviceLoaderData(dev->device, (void*)g_vkCmdBuf[slotIdx]);
    }
    g_vkCmdPoolFamily[slotIdx] = queueFamilyIndex;
    return true;
}

// ============================================================================
// Inline x64 Prologue Hook & In-Game DLSS-G Blocker
// ============================================================================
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

// ============================================================================
// NVIDIA NGX Vulkan Capture & Hooks
// ============================================================================
static VkResult VKAPI_CALL Hook_vkCreateImage(VkDevice device, const VkImageCreateInfo* ci,
                                             const void* allocator, VkImage* image) {
    auto* dev = FindDevice(device);
    if (!dev || !dev->nextCreateImage) return VK_ERROR_DEVICE_LOST;
    VkResult r = dev->nextCreateImage(device, ci, allocator, image);
    DXGI_FORMAT fmt{};
    VkFlags aspect{};
    if (r == VK_SUCCESS && ci && image && ci->samples == 1 && ci->extent.depth == 1 &&
        (MapVkMVecFormat(ci->format, fmt, aspect) || MapVkDepthFormat(ci->format, fmt, aspect))) {
        ScopedLock lock(g_vkMapCs);
        const bool persistent = dev->longshot && ci->mipLevels == 1 && ci->arrayLayers == 1 &&
            (ci->format == VK_FORMAT_R16G16_SFLOAT || ci->format == VK_FORMAT_R32_SFLOAT) &&
            (ci->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        dev->images[*image] = {ci->format, ci->extent, ++dev->imageSerial, ci->usage, persistent};
    }
    return r;
}

static void VKAPI_CALL Hook_vkDestroyImage(VkDevice device, VkImage image, const void* allocator) {
    auto* dev = FindDevice(device);
    if (!dev || !dev->nextDestroyImage) return;
    {
        ScopedLock lock(g_vkMapCs);
        dev->images.erase(image);
    }
    dev->nextDestroyImage(device, image, allocator);
}

static void ForgetRecording(DeviceInfo* dev, VkCommandBuffer cb) {
    {
        ScopedLock lock(g_vkMapCs);
        dev->transitions.erase(cb);
    }
    ScopedLock lock(g_capCs);
    for (auto& cap : g_capRing) {
        if (cap.recordCmdBuf == cb && !cap.submitted) cap = {};
    }
}

static VkResult VKAPI_CALL Hook_vkBeginCommandBuffer(VkCommandBuffer cb, const VkCommandBufferBeginInfo* info) {
    auto* dev = FindDeviceByHandleKey(cb);
    if (!dev || !dev->nextBeginCommandBuffer) return VK_ERROR_DEVICE_LOST;
    VkResult r = dev->nextBeginCommandBuffer(cb, info);
    if (r == VK_SUCCESS) ForgetRecording(dev, cb);
    return r;
}

static void VKAPI_CALL Hook_vkFreeCommandBuffers(VkDevice device, VkCommandPool pool,
                                                 uint32_t count, const VkCommandBuffer* buffers) {
    auto* dev = FindDevice(device);
    if (!dev || !dev->nextFreeCommandBuffers) return;
    for (uint32_t i = 0; i < count; ++i) ForgetRecording(dev, buffers[i]);
    dev->nextFreeCommandBuffers(device, pool, count, buffers);
}

template<class Barrier>
static void TrackTransitions(DeviceInfo* dev, VkCommandBuffer cb, uint32_t count, const Barrier* barriers) {
    if (!count || !barriers) return;
    ScopedLock lock(g_vkMapCs);
    for (uint32_t i = 0; i < count; ++i) {
        const auto& b = barriers[i];
        auto image = dev->images.find(b.image);
        if (image == dev->images.end()) continue;
        // A queue ownership transfer cannot establish ownership here on its own.
        auto layout = b.srcQueueFamilyIndex == b.dstQueueFamilyIndex ? b.newLayout : VK_IMAGE_LAYOUT_UNDEFINED;
        if (layout != VK_IMAGE_LAYOUT_GENERAL || !(b.subresourceRange.aspectMask & VK_IMAGE_ASPECT_COLOR_BIT))
            image->second.persistentCandidate = false;
        dev->transitions[cb][b.image] = {b.subresourceRange, layout, image->second.serial};
    }
}

static void VKAPI_CALL Hook_vkCmdPipelineBarrier(VkCommandBuffer cb, VkFlags src, VkFlags dst, VkFlags flags,
    uint32_t nm, const void* mem, uint32_t nb, const void* buf, uint32_t ni, const VkImageMemoryBarrier* img) {
    auto* dev = FindDeviceByHandleKey(cb);
    if (!dev || !dev->nextCmdPipelineBarrier) return;
    dev->nextCmdPipelineBarrier(cb, src, dst, flags, nm, mem, nb, buf, ni, img);
    TrackTransitions(dev, cb, ni, img);
}

template<bool khr>
static void VKAPI_CALL Barrier2(VkCommandBuffer cb, const VkDependencyInfo* info) {
    auto* dev = FindDeviceByHandleKey(cb);
    if (!dev) return;
    auto next = khr ? dev->nextBarrier2KHR : dev->nextBarrier2;
    if (!next) return;
    next(cb, info);
    if (info) TrackTransitions(dev, cb, info->imageMemoryBarrierCount, info->pImageMemoryBarriers);
}

static bool CaptureLayout(DeviceInfo* dev, VkCommandBuffer cb, const NVSDK_NGX_ImageViewInfo_VK& iv,
                          VkFlags aspect, VkImageLayout& layout, const char* plane = nullptr) {
    ScopedLock lock(g_vkMapCs);
    auto image = dev->images.find(iv.Image);
    auto cmd = dev->transitions.find(cb);
    auto reject = [&](const char* reason) {
        if (plane && (g_capSeq <= 6 || (g_capSeq % 600) == 0)) {
            const CaptureImage* info = image == dev->images.end() ? nullptr : &image->second;
            Log("VK capture skip: %s %s seq=%llu fmt=%u view=%ux%u aspect=%x mip=%u layer=%u image=%llu extent=%ux%u usage=0x%x persistent=%u submitted=%u",
                plane, reason, g_capSeq, (unsigned)iv.Format, iv.Width, iv.Height, iv.SubresourceRange.aspectMask,
                iv.SubresourceRange.baseMipLevel, iv.SubresourceRange.baseArrayLayer,
                info ? info->serial : 0, info ? info->extent.width : 0, info ? info->extent.height : 0,
                info ? info->usage : 0, info && info->persistentCandidate, info && info->submittedGeneral);
        }
        return false;
    };
    if (image == dev->images.end()) return reject("untracked");
    if (!(image->second.usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) return reject("no-transfer-src");
    const ImageTransition* transition = nullptr;
    if (cmd != dev->transitions.end()) {
        auto it = cmd->second.find(iv.Image);
        if (it != cmd->second.end()) transition = &it->second;
    }
    const auto& info = image->second;
    ImageTransition persistent{{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}, VK_IMAGE_LAYOUT_GENERAL, info.serial};
    if (!transition) {
        if (!info.persistentCandidate || !info.submittedGeneral) return reject("no-image-transition");
        transition = &persistent;
    }
    if (transition->serial != info.serial) return reject("recycled-handle");
    const auto& range = transition->range;
    const auto& view = iv.SubresourceRange;
    uint32_t mip = view.baseMipLevel;
    if (!(range.aspectMask & view.aspectMask & aspect) || mip < range.baseMipLevel ||
        mip - range.baseMipLevel >= range.levelCount || view.baseArrayLayer < range.baseArrayLayer ||
        view.baseArrayLayer - range.baseArrayLayer >= range.layerCount || mip >= 32 ||
        image->second.format != iv.Format || iv.Width > std::max(1u, image->second.extent.width >> mip) ||
        iv.Height > std::max(1u, image->second.extent.height >> mip)) return reject("subresource");
    if (iv.Format == VK_FORMAT_D32_SFLOAT_S8_UINT && !(range.aspectMask & VK_IMAGE_ASPECT_STENCIL_BIT)) return false;
    layout = transition->layout;
    if (transition == &persistent && plane && (g_capSeq <= 6 || g_capSeq % 3600 == 0))
        Log("VK capture: %s submitted GENERAL image=%llu seq=%llu", plane, info.serial, g_capSeq);
    return layout != VK_IMAGE_LAYOUT_UNDEFINED || reject("undefined-layout");
}

static void CaptureVkNgxBuffers(VkCommandBuffer cmdBuf, NVSDK_NGX_Parameter* params) {
    if (!g_ready || !g_shm || !g_shm->bridgeActive || !cmdBuf || !params || !g_sharedBuf) return;

    DeviceInfo* dev = FindDeviceByHandleKey((void*)cmdBuf);
    if (dev != g_activeDev) return;
    if (!dev || !dev->nextCmdPipelineBarrier || !dev->nextCmdCopyImageToBuffer) return;

    void* mvPtr = nullptr;
    void* depthPtr = nullptr;
    params->Get("MotionVectors", &mvPtr);
    params->Get("Depth", &depthPtr);
    auto* pMvRes = (const NVSDK_NGX_Resource_VK*)mvPtr;
    auto* pDepthRes = (const NVSDK_NGX_Resource_VK*)depthPtr;

    if (!pMvRes || pMvRes->Type != NVSDK_NGX_RESOURCE_VK_TYPE_VK_IMAGEVIEW ||
        pMvRes->Resource.ImageViewInfo.Image == VK_NULL_HANDLE ||
        pMvRes->Resource.ImageViewInfo.Width == 0 || pMvRes->Resource.ImageViewInfo.Height == 0) {
        return;
    }
    if (pDepthRes && (pDepthRes->Type != NVSDK_NGX_RESOURCE_VK_TYPE_VK_IMAGEVIEW ||
                      pDepthRes->Resource.ImageViewInfo.Image == VK_NULL_HANDLE ||
                      pDepthRes->Resource.ImageViewInfo.Width == 0 || pDepthRes->Resource.ImageViewInfo.Height == 0)) {
        pDepthRes = nullptr;
    }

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
    params->Get("DLSS.Input.MV.Subrect.Base.X", &mvBaseX);
    params->Get("DLSS.Input.MV.Subrect.Base.Y", &mvBaseY);
    params->Get("DLSS.Input.Depth.Subrect.Base.X", &depthBaseX);
    params->Get("DLSS.Input.Depth.Subrect.Base.Y", &depthBaseY);

    const auto& mvImg = pMvRes->Resource.ImageViewInfo;
    bool mvIsFullRes = false;
    if (g_ngxCreateFlagsValid) {
        mvIsFullRes = ((g_ngxCreateFlags & 0x02) == 0);
    } else if (rw > 0 && rh > 0 &&
               mvImg.Width == g_width && mvImg.Height == g_height &&
               (pDepthRes == nullptr || (pDepthRes->Resource.ImageViewInfo.Width == rw &&
                                         pDepthRes->Resource.ImageViewInfo.Height == rh)) &&
               (rw < g_width || rh < g_height)) {
        mvIsFullRes = true;
    }

    // A recorded command may still be submitted, and a dropped capture can
    // still be executing on the GPU. Neither slot is available for reuse.
    ScopedLock capture(g_capCs);
    uint32_t capSlot = kCapSlots;
    const auto vkDone = g_vkCapReadyFence->GetCompletedValue();
    const auto dmaDone = g_dmaDoneFence->GetCompletedValue();
    if (vkDone == UINT64_MAX || dmaDone == UINT64_MAX) return;
    for (uint32_t i = 0; i < kCapSlots; ++i) {
        const auto& e = g_capRing[i];
        if (e.valid && !e.submitted && e.recordCmdBuf == cmdBuf) {
            ++g_capDupSkipCount;
            return;
        }
        if (!e.valid && e.gpuDoneVal <= vkDone && g_capSlotDmaVal[i] <= dmaDone && capSlot == kCapSlots)
            capSlot = i;
    }
    if (capSlot == kCapSlots) {
        ++g_capBusySkipCount;
        return;
    }
    const uint64_t mySeq = ++g_capSeq;

    PendingVkNgxCapture cap = {};
    cap.seq = mySeq;
    cap.capSlot = capSlot;
    cap.valid = true;
    cap.submitted = false;
    cap.mvScaleX = sx;
    cap.mvScaleY = sy;
    cap.reset = reset;
    cap.hasJitter = hasJit;
    cap.jitterX = jx;
    cap.jitterY = jy;
    cap.recordCmdBuf = cmdBuf;

    auto stageVkPlane = [&](const char* planeName, SharedLinearBuf* stgRing, uint64_t maxBytes,
                            const NVSDK_NGX_Resource_VK* res, bool isDepth,
                            uint32_t reqW, uint32_t reqH, uint32_t reqBaseX, uint32_t reqBaseY,
                            uint32_t& outW, uint32_t& outH, uint32_t& outFmt, uint32_t& outPitch) -> bool {
        const auto& iv = res->Resource.ImageViewInfo;
        DXGI_FORMAT dxgiFmt = DXGI_FORMAT_UNKNOWN;
        VkFlags aspect = 0;
        bool fmtOk = isDepth ? MapVkDepthFormat(iv.Format, dxgiFmt, aspect)
                             : MapVkMVecFormat(iv.Format, dxgiFmt, aspect);
        VkImageLayout oldLayout{};
        if (!fmtOk) {
            if (mySeq <= 6 || mySeq % 600 == 0) Log("VK capture skip: %s format=%u", planeName, (unsigned)iv.Format);
            return false;
        }
        if (!CaptureLayout(dev, cmdBuf, iv, aspect, oldLayout, planeName)) return false;
        if (reqBaseX >= iv.Width || reqBaseY >= iv.Height) return false;
        uint32_t bpp = BytesPerPixel(dxgiFmt);
        if (bpp == 0) return false;

        const uint32_t baseX = reqBaseX, baseY = reqBaseY;
        uint32_t w = (reqW > 0) ? std::min(reqW, iv.Width - baseX) : (iv.Width - baseX);
        uint32_t h = (reqH > 0) ? std::min(reqH, iv.Height - baseY) : (iv.Height - baseY);
        if (w == 0 || h == 0) return false;
        uint32_t pitch = AlignUp(w * bpp, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
        if ((uint64_t)pitch * h > maxBytes) {
            static bool s_loggedDrop = false;
            if (!s_loggedDrop) {
                s_loggedDrop = true;
                Log("WARNING: %s plane dropped (%ux%u vkFmt=%u dxgiFmt=%u pitch=%u bytes=%llu > max=%llu)",
                    planeName, w, h, (unsigned)iv.Format, (unsigned)dxgiFmt, pitch,
                    (unsigned long long)((uint64_t)pitch * h), (unsigned long long)maxBytes);
            }
            return false;
        }
        if (!g_hasAsyncCopy) return false;
        if (!EnsureLinearStagingSlot(dev, stgRing[capSlot], w, h, dxgiFmt)) {
            if (mySeq <= 6 || mySeq % 600 == 0) Log("VK capture skip: %s staging allocation", planeName);
            return false;
        }

        VkFlags appAccess = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        uint32_t baseMip = iv.SubresourceRange.baseMipLevel;
        uint32_t baseLayer = iv.SubresourceRange.baseArrayLayer;

        VkImageMemoryBarrier pre = {};
        pre.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        pre.srcAccessMask = appAccess;
        pre.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        pre.oldLayout = oldLayout;
        // GENERAL is a valid copy source. Keep persistent images in that layout
        // and still order the transfer against application reads and writes.
        pre.newLayout = oldLayout == VK_IMAGE_LAYOUT_GENERAL ? oldLayout : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        pre.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        pre.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        pre.image = iv.Image;
        // Combined depth/stencil layouts must transition both aspects together.
        VkFlags barrierAspect = aspect;
        if (iv.Format == VK_FORMAT_D32_SFLOAT_S8_UINT) barrierAspect |= VK_IMAGE_ASPECT_STENCIL_BIT;
        pre.subresourceRange = { barrierAspect, baseMip, 1, baseLayer, 1 };
        dev->nextCmdPipelineBarrier(cmdBuf, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                    0, 0, nullptr, 0, nullptr, 1, &pre);

        VkBufferImageCopy region = {};
        region.bufferOffset = 0;
        region.bufferRowLength = pitch / bpp;
        region.bufferImageHeight = h;
        region.imageSubresource = { aspect, baseMip, baseLayer, 1 };
        region.imageOffset = { (int32_t)baseX, (int32_t)baseY, 0 };
        region.imageExtent = { w, h, 1 };
        dev->nextCmdCopyImageToBuffer(cmdBuf, iv.Image, pre.newLayout,
                                      stgRing[capSlot].vkBuf, 1, &region);

        VkImageMemoryBarrier post = {};
        post.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        post.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        post.dstAccessMask = appAccess;
        post.oldLayout = pre.newLayout;
        post.newLayout = oldLayout;
        post.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        post.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        post.image = iv.Image;
        post.subresourceRange = pre.subresourceRange;
        dev->nextCmdPipelineBarrier(cmdBuf, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                    0, 0, nullptr, 0, nullptr, 1, &post);

        outW = w;
        outH = h;
        outFmt = (uint32_t)dxgiFmt;
        outPitch = pitch;
        return true;
    };

    uint32_t mvTargetW = mvIsFullRes
        ? ((g_width > 0) ? std::min(mvImg.Width, g_width) : mvImg.Width)
        : ((rw > 0 && rw <= mvImg.Width) ? rw : mvImg.Width);
    uint32_t mvTargetH = mvIsFullRes
        ? ((g_height > 0) ? std::min(mvImg.Height, g_height) : mvImg.Height)
        : ((rh > 0 && rh <= mvImg.Height) ? rh : mvImg.Height);

    uint32_t depthTargetW = 0, depthTargetH = 0;
    if (pDepthRes) {
        const auto& dImg = pDepthRes->Resource.ImageViewInfo;
        depthTargetW = (rw > 0 && rw <= dImg.Width) ? rw : dImg.Width;
        depthTargetH = (rh > 0 && rh <= dImg.Height) ? rh : dImg.Height;
    }

    if (stageVkPlane("MVec", g_stgMVec, kMaxPlaneBytes, pMvRes, false,
                     mvTargetW, mvTargetH, mvBaseX, mvBaseY,
                     cap.mvW, cap.mvH, cap.mvFmt, cap.mvPitch)) {
        cap.hasMVec = 1;
    }
    if (pDepthRes && stageVkPlane("Depth", g_stgDepth, kMaxDepthBytes, pDepthRes, true,
                                  depthTargetW, depthTargetH, depthBaseX, depthBaseY,
                                  cap.depthW, cap.depthH, cap.depthFmt, cap.depthPitch)) {
        cap.hasDepth = 1;
    }

    if (!cap.hasMVec && !cap.hasDepth) return;
    g_capRing[capSlot] = cap;

    if (!g_loggedFirstNgx) {
        g_loggedFirstNgx = true;
        Log("FIRST VK DLSS/RR CAPTURE (mvFullRes=%d flagsValid=%d flags=0x%X): MVec=%ux%u(vkFmt=%u->%u) Depth=%ux%u(vkFmt=%u->%u) scale=(%.3f,%.3f) jitter=%u(%.3f,%.3f) reset=%d",
            mvIsFullRes ? 1 : 0, g_ngxCreateFlagsValid ? 1 : 0, (unsigned)g_ngxCreateFlags,
            cap.mvW, cap.mvH, (unsigned)mvImg.Format, cap.mvFmt,
            cap.depthW, cap.depthH, pDepthRes ? (unsigned)pDepthRes->Resource.ImageViewInfo.Format : 0u, cap.depthFmt,
            sx, sy, hasJit, jx, jy, reset);
    }
}

static NVSDK_NGX_Result __cdecl Hook_NGX_VK_CreateFeature(
    VkCommandBuffer cmdBuf, uint32_t featureId, NVSDK_NGX_Parameter* params, void** outHandle)
{
    if ((featureId == 1u || featureId == 13u) && params != nullptr) {
        int flags = 0;
        if (params->Get("DLSS.Feature.Create.Flags", &flags) == NVSDK_NGX_Result_Success) {
            g_ngxCreateFlagsValid = true;
            g_ngxCreateFlags = flags;
            Log("NGX VK CreateFeature(id=%u): flags=0x%X (isHDR=%d mvLowRes=%d mvJittered=%d depthInv=%d)",
                featureId, (unsigned)flags,
                (flags & 0x01) ? 1 : 0, (flags & 0x02) ? 1 : 0,
                (flags & 0x04) ? 1 : 0, (flags & 0x08) ? 1 : 0);
        }
    }
    return g_origNgxVkCreate(cmdBuf, featureId, params, outHandle);
}

static NVSDK_NGX_Result __cdecl Hook_NGX_VK_CreateFeature1(
    VkDevice dev, VkCommandBuffer cmdBuf, uint32_t featureId, NVSDK_NGX_Parameter* params, void** outHandle)
{
    if ((featureId == 1u || featureId == 13u) && params != nullptr) {
        int flags = 0;
        if (params->Get("DLSS.Feature.Create.Flags", &flags) == NVSDK_NGX_Result_Success) {
            g_ngxCreateFlagsValid = true;
            g_ngxCreateFlags = flags;
            Log("NGX VK CreateFeature1(id=%u): flags=0x%X (isHDR=%d mvLowRes=%d mvJittered=%d depthInv=%d)",
                featureId, (unsigned)flags,
                (flags & 0x01) ? 1 : 0, (flags & 0x02) ? 1 : 0,
                (flags & 0x04) ? 1 : 0, (flags & 0x08) ? 1 : 0);
        }
    }
    return g_origNgxVkCreate1(dev, cmdBuf, featureId, params, outHandle);
}

static NVSDK_NGX_Result __cdecl Hook_NGX_VK_EvaluateFeature(
    VkCommandBuffer cmdBuf, void* handle, NVSDK_NGX_Parameter* params, void* cb)
{
    NVSDK_NGX_Result res = g_origNgxVkEval(cmdBuf, handle, params, cb);
    if (res == NVSDK_NGX_Result_Success) {
        CaptureVkNgxBuffers(cmdBuf, params);
    }
    return res;
}

static void TryInstallVkNgxHook() {
    if (!g_isTarget || g_ngxHookInstalled || g_ngxHookAttempted) return;
    HMODULE hCore = GetModuleHandleW(L"_nvngx.dll");
    if (!hCore) return;
    g_ngxHookAttempted = true;

    void* fnCreate = (void*)GetProcAddress(hCore, "NVSDK_NGX_VULKAN_CreateFeature");
    if (fnCreate && InstallInlineHook(fnCreate, (void*)Hook_NGX_VK_CreateFeature, (void**)&g_origNgxVkCreate)) {
        Log("HOOK LIVE: _nvngx.dll!NVSDK_NGX_VULKAN_CreateFeature @ %p", fnCreate);
    }
    void* fnCreate1 = (void*)GetProcAddress(hCore, "NVSDK_NGX_VULKAN_CreateFeature1");
    if (fnCreate1 && InstallInlineHook(fnCreate1, (void*)Hook_NGX_VK_CreateFeature1, (void**)&g_origNgxVkCreate1)) {
        Log("HOOK LIVE: _nvngx.dll!NVSDK_NGX_VULKAN_CreateFeature1 @ %p", fnCreate1);
    }
    void* fnEval = (void*)GetProcAddress(hCore, "NVSDK_NGX_VULKAN_EvaluateFeature");
    if (!fnEval) {
        Log("WARNING: _nvngx.dll loaded but NVSDK_NGX_VULKAN_EvaluateFeature not found");
        return;
    }
    if (InstallInlineHook(fnEval, (void*)Hook_NGX_VK_EvaluateFeature, (void**)&g_origNgxVkEval)) {
        g_ngxHookInstalled = true;
        Log("HOOK LIVE: _nvngx.dll!NVSDK_NGX_VULKAN_EvaluateFeature @ %p", fnEval);
    } else {
        Log("ERROR: Failed to install inline hook on _nvngx.dll!NVSDK_NGX_VULKAN_EvaluateFeature");
    }
}

// ============================================================================
// Worker Launch, Same-GPU D3D12 Transport Init & Reflex Pacing
// ============================================================================
static void LaunchWorkerProcess() {
    if (g_workerProcess) return;

    wchar_t workerPath[MAX_PATH] = {};
    swprintf_s(workerPath, L"%snvngx.dll_xproc_worker.exe", g_xprocDir);
    if (GetFileAttributesW(workerPath) == INVALID_FILE_ATTRIBUTES && g_dllDir[0]) {
        swprintf_s(workerPath, L"%snvngx.dll_xproc_worker.exe", g_dllDir);
    }

    wchar_t workDir[MAX_PATH] = {};
    wcscpy_s(workDir, g_xprocDir);
    size_t wl = wcslen(workDir);
    if (wl > 3 && workDir[wl - 1] == L'\\') workDir[wl - 1] = L'\0';

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (CreateProcessW(workerPath, nullptr, nullptr, nullptr, FALSE, 0, nullptr, workDir, &si, &pi)) {
        Log("Launched Process B worker: pid=%lu path=%ls", pi.dwProcessId, workerPath);
        CloseHandle(pi.hThread);
        g_workerProcess = pi.hProcess;
    } else {
        Log("ERROR: Failed to launch worker %ls (err=%lu)", workerPath, GetLastError());
    }
}

static ID3D12Device* CreateD3D12DeviceForLuid(uint32_t targetLuidLow, bool luidValid) {
    IDXGIFactory1* fac = nullptr;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&fac))) || !fac) return nullptr;

    IDXGIAdapter1* chosen = nullptr;
    for (UINT i = 0; ; ++i) {
        IDXGIAdapter1* ad = nullptr;
        if (fac->EnumAdapters1(i, &ad) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 desc = {};
        if (SUCCEEDED(ad->GetDesc1(&desc)) && (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) {
            if (luidValid && desc.AdapterLuid.LowPart == targetLuidLow) {
                chosen = ad;
                break;
            }
            if (!luidValid && desc.VendorId == 0x10DE &&
                (g_workerGpuLuidLow == 0 || desc.AdapterLuid.LowPart != g_workerGpuLuidLow)) {
                chosen = ad;
                break;
            }
        }
        ad->Release();
    }
    fac->Release();
    if (!chosen) return nullptr;

    ID3D12Device* dev = nullptr;
    D3D12CreateDevice(chosen, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&dev));
    chosen->Release();
    return dev;
}

static bool CreateImportedTimelineSem(DeviceInfo* dev, HANDLE ntFenceHandle, VkSemaphore& outSem) {
    if (!dev || !ntFenceHandle || !dev->nextCreateSemaphore || !dev->nextImportSemaphoreWin32HandleKHR) return false;
    VkSemaphoreTypeCreateInfo stci = {};
    stci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    stci.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    stci.initialValue = 0;

    VkSemaphoreCreateInfo sci = {};
    sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    sci.pNext = &stci;

    if (dev->nextCreateSemaphore(dev->device, &sci, nullptr, &outSem) != VK_SUCCESS || outSem == VK_NULL_HANDLE) {
        return false;
    }

    VkImportSemaphoreWin32HandleInfoKHR imp = {};
    imp.sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR;
    imp.semaphore = outSem;
    imp.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT;
    imp.handle = ntFenceHandle;
    if (dev->nextImportSemaphoreWin32HandleKHR(dev->device, &imp) != VK_SUCCESS) {
        if (dev->nextDestroySemaphore) dev->nextDestroySemaphore(dev->device, outSem, nullptr);
        outSem = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

static void CleanupBridgeResources(DeviceInfo* dev);

static void InitSharedTransport(DeviceInfo* dev, VkSwapchainKHR sc, HWND hwnd,
                                uint32_t w, uint32_t h, DXGI_FORMAT fmt, uint32_t cs) {
    EnterCriticalSection(&g_cs);
    if (g_ready || g_activeDev) { LeaveCriticalSection(&g_cs); return; }

    // Do not reset another producer's live mapping or a retiring worker's state.
    g_hShm = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(XProcSharedMemory), kShmName);
    if (!g_hShm || GetLastError() == ERROR_ALREADY_EXISTS) {
        Log("Vulkan transport unavailable: mapping busy or creation failed (%lu)", GetLastError());
        if (g_hShm) CloseHandle(g_hShm);
        g_hShm = nullptr;
        LeaveCriticalSection(&g_cs);
        return;
    }

    QueryPerformanceFrequency(&g_qpcFreq);
    timeBeginPeriod(1);
    g_timerBoosted = true;

    g_activeDev = dev;
    g_activeSwapchain = sc;
    g_gameHwnd = hwnd;
    g_width = w;
    g_height = h;
    g_format = fmt;

    g_d3dDev = CreateD3D12DeviceForLuid(dev->luidLow, dev->luidValid);
    if (!g_d3dDev) {
        Log("ERROR: CreateD3D12DeviceForLuid failed (luidLow=0x%08X valid=%d)", dev->luidLow, dev->luidValid ? 1 : 0);
        CleanupBridgeResources(dev);
        LeaveCriticalSection(&g_cs);
        return;
    }
    LUID luid = g_d3dDev->GetAdapterLuid();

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
            g_shm->gameColorSpace = cs;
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
    HRESULT hrHeap = g_d3dDev->CreateHeap(&hd, IID_PPV_ARGS(&g_sharedHeap));
    HRESULT hrHeapHandle = SUCCEEDED(hrHeap) ? g_d3dDev->CreateSharedHandle(g_sharedHeap, nullptr, GENERIC_ALL, kHeapName, &g_hSharedHeap) : hrHeap;

    D3D12_RESOURCE_DESC bd = {};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    bd.Width = kTotalHeapSize; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1;
    bd.Format = DXGI_FORMAT_UNKNOWN; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    bd.Flags = D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER;
    HRESULT hrBuf = SUCCEEDED(hrHeap) ? g_d3dDev->CreatePlacedResource(g_sharedHeap, 0, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&g_sharedBuf)) : hrHeap;

    HRESULT hrFence = g_d3dDev->CreateFence(0, D3D12_FENCE_FLAG_SHARED | D3D12_FENCE_FLAG_SHARED_CROSS_ADAPTER, IID_PPV_ARGS(&g_sharedFence));
    HRESULT hrFenceHandle = SUCCEEDED(hrFence) ? g_d3dDev->CreateSharedHandle(g_sharedFence, nullptr, GENERIC_ALL, kFenceName, &g_hSharedFence) : hrFence;

    g_d3dDev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_dmaDoneFence));
    g_dmaDoneEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_reflexEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    HRESULT hrVkColF = g_d3dDev->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&g_vkColorReadyFence));
    HRESULT hrVkColH = SUCCEEDED(hrVkColF) ? g_d3dDev->CreateSharedHandle(g_vkColorReadyFence, nullptr, GENERIC_ALL, nullptr, &g_hVkColorReadyFence) : hrVkColF;
    g_vkColorReadyEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    HRESULT hrVkCapF = g_d3dDev->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&g_vkCapReadyFence));
    HRESULT hrVkCapH = SUCCEEDED(hrVkCapF) ? g_d3dDev->CreateSharedHandle(g_vkCapReadyFence, nullptr, GENERIC_ALL, nullptr, &g_hVkCapReadyFence) : hrVkCapF;
    g_vkCapWaitEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    bool vkColSemOk = SUCCEEDED(hrVkColH) && CreateImportedTimelineSem(dev, g_hVkColorReadyFence, g_vkColorReadySem);
    bool vkCapSemOk = SUCCEEDED(hrVkCapH) && CreateImportedTimelineSem(dev, g_hVkCapReadyFence, g_vkCapReadySem);

    D3D12_COMMAND_QUEUE_DESC cqd = {};
    cqd.Type = D3D12_COMMAND_LIST_TYPE_COPY;
    cqd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
    HRESULT hrCopyQ = g_d3dDev->CreateCommandQueue(&cqd, IID_PPV_ARGS(&g_copyQueue));

    bool dmaClOk = SUCCEEDED(hrCopyQ) && g_copyQueue != nullptr;
    if (dmaClOk) {
        for (uint32_t i = 0; i < kRingSlots; ++i) {
            if (FAILED(g_d3dDev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COPY, IID_PPV_ARGS(&g_dmaAlloc[i])))) dmaClOk = false;
        }
        if (dmaClOk) {
            if (FAILED(g_d3dDev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COPY, g_dmaAlloc[0], nullptr, IID_PPV_ARGS(&g_dmaCl)))) dmaClOk = false;
            else g_dmaCl->Close();
        }
    }
    g_hasAsyncCopy = dmaClOk;

    if (g_xprocDir[0]) {
        wchar_t iniPath[MAX_PATH] = {};
        swprintf_s(iniPath, L"%sxproc_mgpu.ini", g_xprocDir);
        g_lowLatencyMode = (int)GetPrivateProfileIntW(L"XPROC", L"LowLatencyMode", 1, iniPath);
        if (g_lowLatencyMode < 0 || g_lowLatencyMode > 2) g_lowLatencyMode = 1;
    }
    QueryPerformanceCounter(&g_lastReflexLogTick);

    Log("InitSharedTransport-VK v2.3 (exe=%ls lowLat=%d): luid=0x%08X %ux%u fmt=%u cs=%u heap=0x%08X(h=0x%08X) buf=0x%08X fence=0x%08X(h=0x%08X) vkColSem=%d vkCapSem=%d dma=%d",
        g_exeBase, g_lowLatencyMode, luid.LowPart, w, h, (unsigned)fmt, cs,
        (unsigned)hrHeap, (unsigned)hrHeapHandle, (unsigned)hrBuf, (unsigned)hrFence, (unsigned)hrFenceHandle,
        vkColSemOk ? 1 : 0, vkCapSemOk ? 1 : 0, dmaClOk ? 1 : 0);

    if (g_shm && SUCCEEDED(hrHeapHandle) && SUCCEEDED(hrBuf) && SUCCEEDED(hrFenceHandle) &&
        g_dmaDoneFence && g_dmaDoneEv && g_vkColorReadyEv && g_vkCapWaitEv &&
        dmaClOk && vkColSemOk && vkCapSemOk) {
        g_ready = true;
        TryInstallVkNgxHook();
        LaunchWorkerProcess();
    } else {
        CleanupBridgeResources(dev);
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
    if (!g_ready || !g_shm || !g_shm->bridgeActive || !g_vkColorReadyFence || !g_reflexEv || g_qpcFreq.QuadPart == 0) {
        g_jitSleepMs = 0.0;
        return;
    }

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
            uint64_t targetVal = (g_lowLatencyMode == 2) ? fid : (fid - 1);
            if (g_vkColorReadyFence->GetCompletedValue() < targetVal) {
                LARGE_INTEGER t0, t1;
                QueryPerformanceCounter(&t0);
                WaitFenceTimeoutMs(g_vkColorReadyFence, targetVal, g_reflexEv, 100);
                QueryPerformanceCounter(&t1);
                waitMs = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)g_qpcFreq.QuadPart;
            }

            if (g_lowLatencyMode == 1) {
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
        ScopedLock statsLock(g_capCs);
        double avgVkLag = g_lagSamples ? ((double)g_vkLagSum / (double)g_lagSamples) : 0.0;
        double avgCapLag = g_lagSamples ? ((double)g_capLagSum / (double)g_lagSamples) : 0.0;
        double avgDmaLag = g_lagSamples ? ((double)g_dmaLagSum / (double)g_lagSamples) : 0.0;
        Log("REFLEX-VK(mode=%d): avgWait=%.2fms (max=%.2fms) | avgJit=%.2fms | curJit=%.2fms | auxCap=%llu | capSkip=%llu(busy=%llu,stale=%llu,flush=%llu,unsub=%llu) | dropBusy=%llu | frames=%llu | lag(vk=%.2f,cap=%.2f,dma=%.2f)",
            g_lowLatencyMode,
            g_reflexWaitSumMs / (double)g_reflexLogFrames,
            g_reflexMaxWaitMs,
            g_reflexJitSumMs / (double)g_reflexLogFrames,
            g_jitSleepMs,
            (unsigned long long)g_totalAuxCapCount,
            (unsigned long long)g_capDupSkipCount,
            (unsigned long long)g_capBusySkipCount,
            (unsigned long long)g_capStaleDropCount,
            (unsigned long long)g_capDropFlushCount,
            (unsigned long long)g_capUnsubSkipCount,
            (unsigned long long)g_dropBusyCount,
            (unsigned long long)g_reflexLogFrames,
            avgVkLag, avgCapLag, avgDmaLag);
        g_reflexLogFrames = 0;
        g_reflexWaitSumMs = 0.0;
        g_reflexJitSumMs = 0.0;
        g_reflexMaxWaitMs = 0.0;
        g_totalAuxCapCount = 0;
        g_capDupSkipCount = 0;
        g_capBusySkipCount = 0;
        g_capStaleDropCount = 0;
        g_capDropFlushCount = 0;
        g_capUnsubSkipCount = 0;
        g_dropBusyCount = 0;
        g_vkLagSum = 0;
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

// ============================================================================
// Vulkan Layer Hooked Entrypoints
// ============================================================================
// Some games create a short-lived discovery instance before the rendering
// instance. The loader may unload the layer between them. The logging thread
// and process-wide callbacks must never outlive the module that owns them.
static void StartTargetRuntime() {
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(&g_isTarget), &module)) {
        g_isTarget = false; // Pass through without starting callbacks or threads.
        return;
    }
    TryInstallDlssGBlockerHook();
    Log("Producer-VK runtime ready: exe=%ls workerLuid=0x%08X blockDlssG=%d lowLat=%d xprocDir=%ls",
        g_exeBase, g_workerGpuLuidLow, g_blockInGameDlssG, g_lowLatencyMode, g_xprocDir);
}

static VkResult VKAPI_CALL Hook_vkCreateInstance(
    const VkInstanceCreateInfo* pCreateInfo, const void* pAllocator, VkInstance* pInstance)
{
    if (!pCreateInfo || !pInstance) return VK_ERROR_INITIALIZATION_FAILED;

    VkLayerInstanceCreateInfo* linkInfo = nullptr;
    PFN_vkGetInstanceProcAddr nextGIPA = nullptr;
    for (const VkBaseInStructure* p = (const VkBaseInStructure*)pCreateInfo->pNext; p; p = p->pNext) {
        if (p->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO) {
            auto* lic = (VkLayerInstanceCreateInfo*)p;
            if (lic->function == VK_LAYER_LINK_INFO && lic->u.pLayerInfo) {
                linkInfo = lic;
                nextGIPA = lic->u.pLayerInfo->pfnNextGetInstanceProcAddr;
                lic->u.pLayerInfo = lic->u.pLayerInfo->pNext;
                break;
            }
        }
    }
    if (!linkInfo || !nextGIPA) return VK_ERROR_INITIALIZATION_FAILED;

    auto nextCreateInstance = (PFN_vkCreateInstance)nextGIPA(VK_NULL_HANDLE, "vkCreateInstance");
    if (!nextCreateInstance) return VK_ERROR_INITIALIZATION_FAILED;

    VkInstanceCreateInfo modCi = *pCreateInfo;
    std::vector<const char*> enabledExts;
    if (g_isTarget) {
        const auto* appInfo = (const VkApplicationInfo*)pCreateInfo->pApplicationInfo;
        uint32_t appApi = appInfo ? appInfo->apiVersion : 0;
        if (appApi < VK_API_VERSION_1_1) {
            auto nextEnumInstExt = (PFN_vkEnumerateInstanceExtensionProperties)nextGIPA(
                VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties");
            std::vector<VkExtensionProperties> supExts;
            if (nextEnumInstExt) {
                uint32_t cnt = 0;
                if (nextEnumInstExt(nullptr, &cnt, nullptr) == VK_SUCCESS && cnt > 0) {
                    supExts.resize(cnt);
                    nextEnumInstExt(nullptr, &cnt, supExts.data());
                }
            }
            auto hasSupInstExt = [&](const char* name) -> bool {
                for (const auto& e : supExts) {
                    if (strcmp(e.extensionName, name) == 0) return true;
                }
                return false;
            };
            for (uint32_t i = 0; i < pCreateInfo->enabledExtensionCount; ++i) {
                enabledExts.push_back(pCreateInfo->ppEnabledExtensionNames[i]);
            }
            auto addInstExtIfNeeded = [&](const char* name) {
                if (!hasSupInstExt(name)) return;
                for (const char* cur : enabledExts) {
                    if (strcmp(cur, name) == 0) return;
                }
                enabledExts.push_back(name);
            };
            addInstExtIfNeeded("VK_KHR_get_physical_device_properties2");
            addInstExtIfNeeded("VK_KHR_external_memory_capabilities");
            addInstExtIfNeeded("VK_KHR_external_semaphore_capabilities");
            modCi.enabledExtensionCount = (uint32_t)enabledExts.size();
            modCi.ppEnabledExtensionNames = enabledExts.empty() ? nullptr : enabledExts.data();
        }
    }

    VkResult res = nextCreateInstance(&modCi, pAllocator, pInstance);
    if (res != VK_SUCCESS || !*pInstance) return res;

    if (g_isTarget) {
        // Run once, outside DllMain, even if several instances are created.
        static std::once_flag startOnce;
        std::call_once(startOnce, StartTargetRuntime);
    }

    auto* info = new InstanceInfo();
    memset(info, 0, sizeof(InstanceInfo));
    info->instance = *pInstance;
    info->dispatchKey = *(void**)(*pInstance);
    info->nextGIPA = nextGIPA;
    info->nextDestroyInstance = (PFN_vkDestroyInstance)nextGIPA(*pInstance, "vkDestroyInstance");
    info->nextEnumeratePhysicalDevices = (PFN_vkEnumeratePhysicalDevices)nextGIPA(*pInstance, "vkEnumeratePhysicalDevices");
    info->nextEnumeratePhysicalDeviceGroups = (PFN_vkEnumeratePhysicalDeviceGroups)nextGIPA(*pInstance, "vkEnumeratePhysicalDeviceGroups");
    info->nextEnumeratePhysicalDeviceGroupsKHR = (PFN_vkEnumeratePhysicalDeviceGroups)nextGIPA(*pInstance, "vkEnumeratePhysicalDeviceGroupsKHR");
    info->nextGetPhysicalDeviceProperties = (PFN_vkGetPhysicalDeviceProperties)nextGIPA(*pInstance, "vkGetPhysicalDeviceProperties");
    info->nextGetPhysicalDeviceProperties2 = (PFN_vkGetPhysicalDeviceProperties2)nextGIPA(*pInstance, "vkGetPhysicalDeviceProperties2");
    if (!info->nextGetPhysicalDeviceProperties2) {
        info->nextGetPhysicalDeviceProperties2 = (PFN_vkGetPhysicalDeviceProperties2)nextGIPA(*pInstance, "vkGetPhysicalDeviceProperties2KHR");
    }
    info->nextGetPhysicalDeviceMemoryProperties = (PFN_vkGetPhysicalDeviceMemoryProperties)nextGIPA(*pInstance, "vkGetPhysicalDeviceMemoryProperties");
    info->nextEnumerateDeviceExtensionProperties = (PFN_vkEnumerateDeviceExtensionProperties)nextGIPA(*pInstance, "vkEnumerateDeviceExtensionProperties");
    info->nextCreateDevice = (PFN_vkCreateDevice)nextGIPA(*pInstance, "vkCreateDevice");
    info->nextCreateWin32SurfaceKHR = (PFN_vkCreateWin32SurfaceKHR)nextGIPA(*pInstance, "vkCreateWin32SurfaceKHR");
    info->nextDestroySurfaceKHR = (PFN_vkDestroySurfaceKHR)nextGIPA(*pInstance, "vkDestroySurfaceKHR");
    info->nextGetPhysicalDeviceSurfaceCapabilitiesKHR = (PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR)nextGIPA(*pInstance, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");

    EnterCriticalSection(&g_vkMapCs);
    g_instances.push_back(info);
    LeaveCriticalSection(&g_vkMapCs);
    return res;
}

static void VKAPI_CALL Hook_vkDestroyInstance(VkInstance instance, const void* pAllocator) {
    InstanceInfo* info = FindInstance(instance);
    if (!info) return;
    PFN_vkDestroyInstance nextFn = info->nextDestroyInstance;
    EnterCriticalSection(&g_vkMapCs);
    g_physDevs.erase(std::remove_if(g_physDevs.begin(), g_physDevs.end(),
        [info](const PhysDevEntry& p) { return p.inst == info; }), g_physDevs.end());
    g_instances.erase(std::remove(g_instances.begin(), g_instances.end(), info), g_instances.end());
    LeaveCriticalSection(&g_vkMapCs);
    delete info;
    if (nextFn) nextFn(instance, pAllocator);
}

static VkResult VKAPI_CALL Hook_vkEnumeratePhysicalDevices(
    VkInstance instance, uint32_t* pPhysicalDeviceCount, VkPhysicalDevice* pPhysicalDevices)
{
    InstanceInfo* inst = FindInstance(instance);
    if (!inst || !inst->nextEnumeratePhysicalDevices) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult res = inst->nextEnumeratePhysicalDevices(instance, pPhysicalDeviceCount, pPhysicalDevices);
    if ((res == VK_SUCCESS || res == VK_INCOMPLETE) && pPhysicalDeviceCount && pPhysicalDevices && *pPhysicalDeviceCount > 0) {
        EnterCriticalSection(&g_vkMapCs);
        for (uint32_t i = 0; i < *pPhysicalDeviceCount; ++i) {
            bool exists = false;
            for (auto& p : g_physDevs) {
                if (p.physDev == pPhysicalDevices[i]) { p.inst = inst; exists = true; break; }
            }
            if (!exists) g_physDevs.push_back({ pPhysicalDevices[i], inst });
        }
        LeaveCriticalSection(&g_vkMapCs);

        if (g_isTarget && g_workerGpuLuidLow != 0 && res == VK_SUCCESS && *pPhysicalDeviceCount > 1 &&
            inst->nextGetPhysicalDeviceProperties2) {
            std::vector<VkPhysicalDevice> preferred;
            std::vector<VkPhysicalDevice> others;
            for (uint32_t i = 0; i < *pPhysicalDeviceCount; ++i) {
                VkPhysicalDeviceIDProperties idProps = {};
                idProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
                VkPhysicalDeviceProperties2 props2 = {};
                props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
                props2.pNext = &idProps;
                inst->nextGetPhysicalDeviceProperties2(pPhysicalDevices[i], &props2);

                uint32_t luidLow = 0;
                memcpy(&luidLow, idProps.deviceLUID, sizeof(uint32_t));
                bool isPrimaryRenderNv = (props2.properties.vendorID == 0x10DE &&
                                          idProps.deviceLUIDValid &&
                                          luidLow != g_workerGpuLuidLow);
                if (isPrimaryRenderNv) preferred.push_back(pPhysicalDevices[i]);
                else others.push_back(pPhysicalDevices[i]);
            }
            if (!preferred.empty()) {
                uint32_t outIdx = 0;
                for (VkPhysicalDevice pd : preferred) pPhysicalDevices[outIdx++] = pd;
                for (VkPhysicalDevice pd : others)    pPhysicalDevices[outIdx++] = pd;
                static bool s_loggedReorder = false;
                if (!s_loggedReorder) {
                    s_loggedReorder = true;
                    Log("vkEnumeratePhysicalDevices: prioritized non-worker NVIDIA GPU(s) (%zu/%u) first (workerLuid=0x%08X)",
                        preferred.size(), *pPhysicalDeviceCount, g_workerGpuLuidLow);
                }
            }
        }
    }
    return res;
}

static VkResult HandleEnumeratePhysicalDeviceGroupsCommon(
    InstanceInfo* inst,
    PFN_vkEnumeratePhysicalDeviceGroups nextFn,
    VkInstance instance,
    uint32_t* pGroupCount,
    VkPhysicalDeviceGroupProperties* pGroupProps)
{
    if (!inst || !nextFn) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult res = nextFn(instance, pGroupCount, pGroupProps);
    if ((res == VK_SUCCESS || res == VK_INCOMPLETE) && pGroupCount && pGroupProps && *pGroupCount > 0) {
        EnterCriticalSection(&g_vkMapCs);
        for (uint32_t g = 0; g < *pGroupCount; ++g) {
            for (uint32_t i = 0; i < pGroupProps[g].physicalDeviceCount && i < VK_MAX_DEVICE_GROUP_SIZE; ++i) {
                VkPhysicalDevice pd = pGroupProps[g].physicalDevices[i];
                bool exists = false;
                for (auto& p : g_physDevs) {
                    if (p.physDev == pd) { p.inst = inst; exists = true; break; }
                }
                if (!exists) g_physDevs.push_back({ pd, inst });
            }
        }
        LeaveCriticalSection(&g_vkMapCs);

        if (g_isTarget && g_workerGpuLuidLow != 0 && res == VK_SUCCESS && *pGroupCount > 1 &&
            inst->nextGetPhysicalDeviceProperties2) {
            std::vector<VkPhysicalDeviceGroupProperties> preferred;
            std::vector<VkPhysicalDeviceGroupProperties> others;
            for (uint32_t g = 0; g < *pGroupCount; ++g) {
                bool isPrimaryRenderNv = false;
                for (uint32_t i = 0; i < pGroupProps[g].physicalDeviceCount && i < VK_MAX_DEVICE_GROUP_SIZE; ++i) {
                    VkPhysicalDeviceIDProperties idProps = {};
                    idProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
                    VkPhysicalDeviceProperties2 props2 = {};
                    props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
                    props2.pNext = &idProps;
                    inst->nextGetPhysicalDeviceProperties2(pGroupProps[g].physicalDevices[i], &props2);

                    uint32_t luidLow = 0;
                    memcpy(&luidLow, idProps.deviceLUID, sizeof(uint32_t));
                    if (props2.properties.vendorID == 0x10DE &&
                        idProps.deviceLUIDValid &&
                        luidLow != g_workerGpuLuidLow) {
                        isPrimaryRenderNv = true;
                        break;
                    }
                }
                if (isPrimaryRenderNv) preferred.push_back(pGroupProps[g]);
                else others.push_back(pGroupProps[g]);
            }
            if (!preferred.empty()) {
                uint32_t outIdx = 0;
                for (const auto& gp : preferred) pGroupProps[outIdx++] = gp;
                for (const auto& gp : others)    pGroupProps[outIdx++] = gp;
                static bool s_loggedGroupReorder = false;
                if (!s_loggedGroupReorder) {
                    s_loggedGroupReorder = true;
                    Log("vkEnumeratePhysicalDeviceGroups: prioritized non-worker NVIDIA GPU group(s) (%zu/%u) first (workerLuid=0x%08X)",
                        preferred.size(), *pGroupCount, g_workerGpuLuidLow);
                }
            }
        }
    }
    return res;
}

static VkResult VKAPI_CALL Hook_vkEnumeratePhysicalDeviceGroups(
    VkInstance instance, uint32_t* pGroupCount, VkPhysicalDeviceGroupProperties* pGroupProps)
{
    InstanceInfo* inst = FindInstance(instance);
    return HandleEnumeratePhysicalDeviceGroupsCommon(
        inst, inst ? inst->nextEnumeratePhysicalDeviceGroups : nullptr, instance, pGroupCount, pGroupProps);
}

static VkResult VKAPI_CALL Hook_vkEnumeratePhysicalDeviceGroupsKHR(
    VkInstance instance, uint32_t* pGroupCount, VkPhysicalDeviceGroupProperties* pGroupProps)
{
    InstanceInfo* inst = FindInstance(instance);
    return HandleEnumeratePhysicalDeviceGroupsCommon(
        inst, inst ? inst->nextEnumeratePhysicalDeviceGroupsKHR : nullptr, instance, pGroupCount, pGroupProps);
}

static VkResult VKAPI_CALL Hook_vkCreateDevice(
    VkPhysicalDevice physicalDevice, const VkDeviceCreateInfo* pCreateInfo,
    const void* pAllocator, VkDevice* pDevice)
{
    if (!pCreateInfo || !pDevice) return VK_ERROR_INITIALIZATION_FAILED;
    InstanceInfo* inst = FindInstanceByPhysDev(physicalDevice);
    if (!inst || !inst->nextGIPA) return VK_ERROR_INITIALIZATION_FAILED;

    VkLayerDeviceCreateInfo* linkInfo = nullptr;
    PFN_vkGetInstanceProcAddr nextGIPA = nullptr;
    PFN_vkGetDeviceProcAddr nextGDPA = nullptr;
    PFN_vkSetDeviceLoaderData pfnSetDevLoaderData = nullptr;

    for (const VkBaseInStructure* p = (const VkBaseInStructure*)pCreateInfo->pNext; p; p = p->pNext) {
        if (p->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO) {
            auto* ldc = (VkLayerDeviceCreateInfo*)p;
            if (ldc->function == VK_LAYER_LINK_INFO && ldc->u.pLayerInfo && !linkInfo) {
                linkInfo = ldc;
                nextGIPA = ldc->u.pLayerInfo->pfnNextGetInstanceProcAddr;
                nextGDPA = ldc->u.pLayerInfo->pfnNextGetDeviceProcAddr;
                ldc->u.pLayerInfo = ldc->u.pLayerInfo->pNext;
            } else if (ldc->function == VK_LOADER_DATA_CALLBACK && !pfnSetDevLoaderData) {
                pfnSetDevLoaderData = ldc->u.pfnSetDeviceLoaderData;
            }
        }
    }
    if (!linkInfo || !nextGIPA || !nextGDPA) return VK_ERROR_INITIALIZATION_FAILED;

    auto nextCreateDevice = (PFN_vkCreateDevice)nextGIPA(inst->instance, "vkCreateDevice");
    if (!nextCreateDevice) return VK_ERROR_INITIALIZATION_FAILED;

    if (!g_isTarget) {
        VkResult res = nextCreateDevice(physicalDevice, pCreateInfo, pAllocator, pDevice);
        if (res == VK_SUCCESS && *pDevice) {
            auto* d = new DeviceInfo();
            d->device = *pDevice;
            d->dispatchKey = *(void**)(*pDevice);
            d->physicalDevice = physicalDevice;
            d->inst = inst;
            d->pfnSetDeviceLoaderData = pfnSetDevLoaderData;
            d->nextGDPA = nextGDPA;
            d->nextDestroyDevice = (PFN_vkDestroyDevice)nextGDPA(*pDevice, "vkDestroyDevice");
            EnterCriticalSection(&g_vkMapCs);
            g_devices.push_back(d);
            LeaveCriticalSection(&g_vkMapCs);
        }
        return res;
    }

    // Target process: query supported extensions and inject Win32 interop + timeline semaphore
    std::vector<VkExtensionProperties> supExts;
    if (inst->nextEnumerateDeviceExtensionProperties) {
        uint32_t cnt = 0;
        if (inst->nextEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &cnt, nullptr) == VK_SUCCESS && cnt > 0) {
            supExts.resize(cnt);
            inst->nextEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &cnt, supExts.data());
        }
    }
    auto hasSupExt = [&](const char* name) -> bool {
        for (const auto& e : supExts) {
            if (strcmp(e.extensionName, name) == 0) return true;
        }
        return false;
    };

    std::vector<const char*> enabledExts;
    for (uint32_t i = 0; i < pCreateInfo->enabledExtensionCount; ++i) {
        enabledExts.push_back(pCreateInfo->ppEnabledExtensionNames[i]);
    }
    auto addExtIfNeeded = [&](const char* name) {
        if (!hasSupExt(name)) return;
        for (const char* cur : enabledExts) {
            if (strcmp(cur, name) == 0) return;
        }
        enabledExts.push_back(name);
    };
    addExtIfNeeded("VK_KHR_external_memory");
    addExtIfNeeded("VK_KHR_external_memory_win32");
    addExtIfNeeded("VK_KHR_external_semaphore");
    addExtIfNeeded("VK_KHR_external_semaphore_win32");
    addExtIfNeeded("VK_KHR_dedicated_allocation");
    addExtIfNeeded("VK_KHR_get_memory_requirements2");
    addExtIfNeeded("VK_KHR_timeline_semaphore");

    VkDeviceCreateInfo modCi = *pCreateInfo;
    modCi.enabledExtensionCount = (uint32_t)enabledExts.size();
    modCi.ppEnabledExtensionNames = enabledExts.empty() ? nullptr : enabledExts.data();

    // Ensure timelineSemaphore is enabled in pNext without ever creating duplicate feature structs
    VkPhysicalDeviceVulkan12Features* vk12Node = nullptr;
    VkPhysicalDeviceTimelineSemaphoreFeatures* tsNode = nullptr;
    for (const VkBaseInStructure* p = (const VkBaseInStructure*)modCi.pNext; p; p = p->pNext) {
        if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES && !vk12Node) {
            vk12Node = (VkPhysicalDeviceVulkan12Features*)p;
        } else if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES && !tsNode) {
            tsNode = (VkPhysicalDeviceTimelineSemaphoreFeatures*)p;
        }
    }

    auto isWritablePtr = [](const void* ptr, size_t sz) -> bool {
        MEMORY_BASIC_INFORMATION mbi = {};
        if (VirtualQuery(ptr, &mbi, sizeof(mbi)) == 0) return false;
        if (mbi.State != MEM_COMMIT) return false;
        DWORD p = mbi.Protect & 0xFFu;
        bool wr = (p == PAGE_READWRITE || p == PAGE_EXECUTE_READWRITE ||
                   p == PAGE_WRITECOPY || p == PAGE_EXECUTE_WRITECOPY);
        return wr && ((const uint8_t*)ptr + sz <= (const uint8_t*)mbi.BaseAddress + mbi.RegionSize);
    };

    VkBool32* patchedFlagPtr = nullptr;
    VkBool32  savedFlagVal = VK_FALSE;
    VkPhysicalDeviceTimelineSemaphoreFeatures addedTsFeat = {};

    if (vk12Node) {
        if (!vk12Node->timelineSemaphore && isWritablePtr(&vk12Node->timelineSemaphore, sizeof(VkBool32))) {
            savedFlagVal = vk12Node->timelineSemaphore;
            vk12Node->timelineSemaphore = VK_TRUE;
            patchedFlagPtr = &vk12Node->timelineSemaphore;
        }
    } else if (tsNode) {
        if (!tsNode->timelineSemaphore && isWritablePtr(&tsNode->timelineSemaphore, sizeof(VkBool32))) {
            savedFlagVal = tsNode->timelineSemaphore;
            tsNode->timelineSemaphore = VK_TRUE;
            patchedFlagPtr = &tsNode->timelineSemaphore;
        }
    } else {
        addedTsFeat.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES;
        addedTsFeat.pNext = (void*)modCi.pNext;
        addedTsFeat.timelineSemaphore = VK_TRUE;
        modCi.pNext = &addedTsFeat;
    }

    VkResult res = nextCreateDevice(physicalDevice, &modCi, pAllocator, pDevice);
    if (patchedFlagPtr) {
        *patchedFlagPtr = savedFlagVal;
    }
    if (res != VK_SUCCESS || !*pDevice) return res;

    auto* d = new DeviceInfo();
    d->longshot = _wcsicmp(g_exeBase, L"longshot-game.exe") == 0;
    d->device = *pDevice;
    d->dispatchKey = *(void**)(*pDevice);
    d->physicalDevice = physicalDevice;
    d->inst = inst;
    d->pfnSetDeviceLoaderData = pfnSetDevLoaderData;
    d->nextGDPA = nextGDPA;

    if (inst->nextGetPhysicalDeviceProperties2) {
        VkPhysicalDeviceIDProperties idProps = {};
        idProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
        VkPhysicalDeviceProperties2 props2 = {};
        props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        props2.pNext = &idProps;
        inst->nextGetPhysicalDeviceProperties2(physicalDevice, &props2);
        d->vendorId = props2.properties.vendorID;
        d->luidValid = (idProps.deviceLUIDValid != VK_FALSE);
        memcpy(&d->luidLow, idProps.deviceLUID, sizeof(uint32_t));
    } else if (inst->nextGetPhysicalDeviceProperties) {
        VkPhysicalDeviceProperties props = {};
        inst->nextGetPhysicalDeviceProperties(physicalDevice, &props);
        d->vendorId = props.vendorID;
    }
    if (inst->nextGetPhysicalDeviceMemoryProperties) {
        inst->nextGetPhysicalDeviceMemoryProperties(physicalDevice, &d->memProps);
    }

    VkDevice dv = *pDevice;
    d->nextDestroyDevice             = (PFN_vkDestroyDevice)nextGDPA(dv, "vkDestroyDevice");
    d->nextGetDeviceQueue            = (PFN_vkGetDeviceQueue)nextGDPA(dv, "vkGetDeviceQueue");
    d->nextGetDeviceQueue2           = (PFN_vkGetDeviceQueue2)nextGDPA(dv, "vkGetDeviceQueue2");
    d->nextCreateSwapchainKHR        = (PFN_vkCreateSwapchainKHR)nextGDPA(dv, "vkCreateSwapchainKHR");
    d->nextDestroySwapchainKHR       = (PFN_vkDestroySwapchainKHR)nextGDPA(dv, "vkDestroySwapchainKHR");
    d->nextGetSwapchainImagesKHR     = (PFN_vkGetSwapchainImagesKHR)nextGDPA(dv, "vkGetSwapchainImagesKHR");
    d->nextQueuePresentKHR           = (PFN_vkQueuePresentKHR)nextGDPA(dv, "vkQueuePresentKHR");
    d->nextCreateCommandPool         = (PFN_vkCreateCommandPool)nextGDPA(dv, "vkCreateCommandPool");
    d->nextDestroyCommandPool        = (PFN_vkDestroyCommandPool)nextGDPA(dv, "vkDestroyCommandPool");
    d->nextAllocateCommandBuffers    = (PFN_vkAllocateCommandBuffers)nextGDPA(dv, "vkAllocateCommandBuffers");
    d->nextFreeCommandBuffers        = (PFN_vkFreeCommandBuffers)nextGDPA(dv, "vkFreeCommandBuffers");
    d->nextResetCommandBuffer        = (PFN_vkResetCommandBuffer)nextGDPA(dv, "vkResetCommandBuffer");
    d->nextBeginCommandBuffer        = (PFN_vkBeginCommandBuffer)nextGDPA(dv, "vkBeginCommandBuffer");
    d->nextEndCommandBuffer          = (PFN_vkEndCommandBuffer)nextGDPA(dv, "vkEndCommandBuffer");
    d->nextCreateImage = (PFN_vkCreateImage)nextGDPA(dv, "vkCreateImage");
    d->nextDestroyImage = (PFN_vkDestroyImage)nextGDPA(dv, "vkDestroyImage");
    d->nextBarrier2 = (PFN_vkCmdPipelineBarrier2)nextGDPA(dv, "vkCmdPipelineBarrier2");
    d->nextBarrier2KHR = (PFN_vkCmdPipelineBarrier2)nextGDPA(dv, "vkCmdPipelineBarrier2KHR");
    d->nextCreateBuffer              = (PFN_vkCreateBuffer)nextGDPA(dv, "vkCreateBuffer");
    d->nextDestroyBuffer             = (PFN_vkDestroyBuffer)nextGDPA(dv, "vkDestroyBuffer");
    d->nextGetBufferMemoryRequirements = (PFN_vkGetBufferMemoryRequirements)nextGDPA(dv, "vkGetBufferMemoryRequirements");
    d->nextAllocateMemory            = (PFN_vkAllocateMemory)nextGDPA(dv, "vkAllocateMemory");
    d->nextFreeMemory                = (PFN_vkFreeMemory)nextGDPA(dv, "vkFreeMemory");
    d->nextBindBufferMemory          = (PFN_vkBindBufferMemory)nextGDPA(dv, "vkBindBufferMemory");
    d->nextGetMemoryWin32HandlePropertiesKHR = (PFN_vkGetMemoryWin32HandlePropertiesKHR)nextGDPA(dv, "vkGetMemoryWin32HandlePropertiesKHR");
    d->nextCreateSemaphore           = (PFN_vkCreateSemaphore)nextGDPA(dv, "vkCreateSemaphore");
    d->nextDestroySemaphore          = (PFN_vkDestroySemaphore)nextGDPA(dv, "vkDestroySemaphore");
    d->nextImportSemaphoreWin32HandleKHR = (PFN_vkImportSemaphoreWin32HandleKHR)nextGDPA(dv, "vkImportSemaphoreWin32HandleKHR");
    d->nextGetSemaphoreCounterValue  = (PFN_vkGetSemaphoreCounterValue)nextGDPA(dv, "vkGetSemaphoreCounterValue");
    if (!d->nextGetSemaphoreCounterValue) {
        d->nextGetSemaphoreCounterValue = (PFN_vkGetSemaphoreCounterValue)nextGDPA(dv, "vkGetSemaphoreCounterValueKHR");
    }
    d->nextQueueSubmit               = (PFN_vkQueueSubmit)nextGDPA(dv, "vkQueueSubmit");
    d->nextQueueSubmit2              = (PFN_vkQueueSubmit2)nextGDPA(dv, "vkQueueSubmit2");
    d->nextQueueSubmit2KHR           = (PFN_vkQueueSubmit2)nextGDPA(dv, "vkQueueSubmit2KHR");
    d->nextQueueWaitIdle             = (PFN_vkQueueWaitIdle)nextGDPA(dv, "vkQueueWaitIdle");
    d->nextDeviceWaitIdle            = (PFN_vkDeviceWaitIdle)nextGDPA(dv, "vkDeviceWaitIdle");
    d->nextCmdPipelineBarrier        = (PFN_vkCmdPipelineBarrier)nextGDPA(dv, "vkCmdPipelineBarrier");
    d->nextCmdCopyImageToBuffer      = (PFN_vkCmdCopyImageToBuffer)nextGDPA(dv, "vkCmdCopyImageToBuffer");

    EnterCriticalSection(&g_vkMapCs);
    g_devices.push_back(d);
    LeaveCriticalSection(&g_vkMapCs);

    Log("vkCreateDevice: dev=%p vendor=0x%04X luidLow=0x%08X(valid=%d) exts=%zu",
        (void*)dv, d->vendorId, d->luidLow, d->luidValid ? 1 : 0, enabledExts.size());
    return res;
}

static void CleanupBridgeResources(DeviceInfo* dev) {
    if (!dev || dev != g_activeDev) return;
    EnterCriticalSection(&g_cs);
    if (dev == g_activeDev) {
        g_ready = false;
        if (g_shm) {
            g_shm->bridgeActive = 0;
            g_shm->shutdownFlag = 1;
        }
        if (dev->nextDeviceWaitIdle) dev->nextDeviceWaitIdle(dev->device);
        if (!WaitAllInFlight()) {
            Log("Vulkan teardown: waiting for outstanding DMA before releasing shared buffers");
            for (auto v : g_slotDmaVal) {
                if (v && g_dmaDoneFence && g_dmaDoneFence->GetCompletedValue() < v)
                    g_dmaDoneFence->SetEventOnCompletion(v, nullptr);
            }
        }
        if (g_workerProcess) {
            if (WaitForSingleObject(g_workerProcess, 5000) != WAIT_OBJECT_0)
                Log("Vulkan worker still exiting; leave its mapping untouched");
            CloseHandle(g_workerProcess);
            g_workerProcess = nullptr;
        }

        for (uint32_t i = 0; i < kRingSlots; ++i) DestroySharedLinearBuf(dev, g_stgColor[i]);
        for (uint32_t i = 0; i < kCapSlots; ++i)  DestroySharedLinearBuf(dev, g_stgDepth[i]);
        for (uint32_t i = 0; i < kCapSlots; ++i)  DestroySharedLinearBuf(dev, g_stgMVec[i]);

        for (uint32_t i = 0; i < kRingSlots; ++i) {
            if (g_vkCmdBuf[i] != VK_NULL_HANDLE && g_vkCmdPool[i] != VK_NULL_HANDLE && dev->nextFreeCommandBuffers) {
                dev->nextFreeCommandBuffers(dev->device, g_vkCmdPool[i], 1, &g_vkCmdBuf[i]);
                g_vkCmdBuf[i] = VK_NULL_HANDLE;
            }
            if (g_vkCmdPool[i] != VK_NULL_HANDLE && dev->nextDestroyCommandPool) {
                dev->nextDestroyCommandPool(dev->device, g_vkCmdPool[i], nullptr);
                g_vkCmdPool[i] = VK_NULL_HANDLE;
            }
            g_vkCmdPoolFamily[i] = 0xFFFFFFFFu;
        }
        if (g_vkColorReadySem != VK_NULL_HANDLE && dev->nextDestroySemaphore) {
            dev->nextDestroySemaphore(dev->device, g_vkColorReadySem, nullptr);
            g_vkColorReadySem = VK_NULL_HANDLE;
        }
        if (g_vkCapReadySem != VK_NULL_HANDLE && dev->nextDestroySemaphore) {
            dev->nextDestroySemaphore(dev->device, g_vkCapReadySem, nullptr);
            g_vkCapReadySem = VK_NULL_HANDLE;
        }
        auto release = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
        auto close = [](HANDLE& h) { if (h) { CloseHandle(h); h = nullptr; } };
        release(g_dmaCl);
        for (auto& alloc : g_dmaAlloc) release(alloc);
        release(g_copyQueue);
        release(g_sharedBuf);
        close(g_hSharedHeap);
        close(g_hSharedFence);
        close(g_hVkColorReadyFence);
        close(g_hVkCapReadyFence);
        release(g_sharedHeap);
        release(g_sharedFence);
        release(g_dmaDoneFence);
        release(g_vkColorReadyFence);
        release(g_vkCapReadyFence);
        release(g_d3dDev);
        close(g_dmaDoneEv);
        close(g_vkColorReadyEv);
        close(g_vkCapWaitEv);
        close(g_reflexEv);
        if (g_shm) { UnmapViewOfFile(g_shm); g_shm = nullptr; }
        close(g_hShm);
        if (g_timerBoosted) { timeEndPeriod(1); g_timerBoosted = false; }

        g_activeDev = nullptr;
        g_activeSwapchain = VK_NULL_HANDLE;
        g_gameHwnd = nullptr;
        g_width = g_height = 0;
        g_format = DXGI_FORMAT_UNKNOWN;
        g_frameCounter = 0;
        g_capSeq = g_capDoneSeq = 0;
        for (auto& cap : g_capRing) cap = {};
        for (auto& v : g_capSlotDmaVal) v = 0;
        for (auto& v : g_slotVkVal) v = 0;
        for (auto& v : g_slotDmaVal) v = 0;
        g_hasAsyncCopy = g_wasBridgeActive = g_forceResetAfterDrop = false;
        g_loggedFirstPresent = g_loggedFirstNgx = g_ngxCreateFlagsValid = false;
        g_nextPaceTick = {};
        g_jitSleepMs = 0;
    }
    LeaveCriticalSection(&g_cs);
}

static void VKAPI_CALL Hook_vkDestroyDevice(VkDevice device, const void* pAllocator) {
    DeviceInfo* dev = FindDevice(device);
    if (!dev) return;
    if (dev == g_activeDev) CleanupBridgeResources(dev);
    PFN_vkDestroyDevice nextFn = dev->nextDestroyDevice;
    EnterCriticalSection(&g_vkMapCs);
    g_queues.erase(std::remove_if(g_queues.begin(), g_queues.end(),
        [dev](const QueueEntry& q) { return q.dev == dev; }), g_queues.end());
    for (auto* sc : g_swapchains) {
        if (sc->dev == dev) sc->dev = nullptr;
    }
    g_devices.erase(std::remove(g_devices.begin(), g_devices.end(), dev), g_devices.end());
    LeaveCriticalSection(&g_vkMapCs);
    delete dev;
    if (nextFn) nextFn(device, pAllocator);
}

static void VKAPI_CALL Hook_vkGetDeviceQueue(
    VkDevice device, uint32_t queueFamilyIndex, uint32_t queueIndex, VkQueue* pQueue)
{
    DeviceInfo* dev = FindDevice(device);
    if (!dev || !dev->nextGetDeviceQueue) return;
    dev->nextGetDeviceQueue(device, queueFamilyIndex, queueIndex, pQueue);
    if (pQueue && *pQueue) {
        EnterCriticalSection(&g_vkMapCs);
        bool updated = false;
        for (auto& q : g_queues) {
            if (q.queue == *pQueue) { q.dev = dev; q.queueFamilyIndex = queueFamilyIndex; updated = true; break; }
        }
        if (!updated) g_queues.push_back({ *pQueue, dev, queueFamilyIndex });
        LeaveCriticalSection(&g_vkMapCs);
    }
}

static void VKAPI_CALL Hook_vkGetDeviceQueue2(
    VkDevice device, const VkDeviceQueueInfo2* pQueueInfo, VkQueue* pQueue)
{
    DeviceInfo* dev = FindDevice(device);
    if (!dev || !dev->nextGetDeviceQueue2) return;
    dev->nextGetDeviceQueue2(device, pQueueInfo, pQueue);
    if (pQueue && *pQueue && pQueueInfo) {
        EnterCriticalSection(&g_vkMapCs);
        bool updated = false;
        for (auto& q : g_queues) {
            if (q.queue == *pQueue) { q.dev = dev; q.queueFamilyIndex = pQueueInfo->queueFamilyIndex; updated = true; break; }
        }
        if (!updated) g_queues.push_back({ *pQueue, dev, pQueueInfo->queueFamilyIndex });
        LeaveCriticalSection(&g_vkMapCs);
    }
}

static VkResult VKAPI_CALL Hook_vkCreateWin32SurfaceKHR(
    VkInstance instance, const VkWin32SurfaceCreateInfoKHR* pCreateInfo,
    const void* pAllocator, VkSurfaceKHR* pSurface)
{
    InstanceInfo* inst = FindInstance(instance);
    if (!inst || !inst->nextCreateWin32SurfaceKHR) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult res = inst->nextCreateWin32SurfaceKHR(instance, pCreateInfo, pAllocator, pSurface);
    if (res == VK_SUCCESS && pSurface && *pSurface && pCreateInfo) {
        EnterCriticalSection(&g_vkMapCs);
        g_surfaces.push_back({ *pSurface, pCreateInfo->hwnd });
        LeaveCriticalSection(&g_vkMapCs);
    }
    return res;
}

static void VKAPI_CALL Hook_vkDestroySurfaceKHR(
    VkInstance instance, VkSurfaceKHR surface, const void* pAllocator)
{
    InstanceInfo* inst = FindInstance(instance);
    if (!inst) return;
    EnterCriticalSection(&g_vkMapCs);
    g_surfaces.erase(std::remove_if(g_surfaces.begin(), g_surfaces.end(),
        [surface](const SurfaceEntry& s) { return s.surface == surface; }), g_surfaces.end());
    LeaveCriticalSection(&g_vkMapCs);
    if (inst->nextDestroySurfaceKHR) inst->nextDestroySurfaceKHR(instance, surface, pAllocator);
}

static VkResult VKAPI_CALL Hook_vkCreateSwapchainKHR(
    VkDevice device, const VkSwapchainCreateInfoKHR* pCreateInfo,
    const void* pAllocator, VkSwapchainKHR* pSwapchain)
{
    DeviceInfo* dev = FindDevice(device);
    if (!dev || !dev->nextCreateSwapchainKHR) return VK_ERROR_INITIALIZATION_FAILED;
    if (!g_isTarget || !pCreateInfo) {
        return dev->nextCreateSwapchainKHR(device, pCreateInfo, pAllocator, pSwapchain);
    }

    VkSwapchainCreateInfoKHR modCi = *pCreateInfo;
    bool supportsSrc = false;
    if (dev->inst && dev->inst->nextGetPhysicalDeviceSurfaceCapabilitiesKHR) {
        VkSurfaceCapabilitiesKHR caps = {};
        if (dev->inst->nextGetPhysicalDeviceSurfaceCapabilitiesKHR(dev->physicalDevice, pCreateInfo->surface, &caps) == VK_SUCCESS) {
            if ((caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0) {
                supportsSrc = true;
                modCi.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
            }
        }
    }

    VkResult res = dev->nextCreateSwapchainKHR(device, &modCi, pAllocator, pSwapchain);
    if (res != VK_SUCCESS || !pSwapchain || !*pSwapchain) return res;

    DXGI_FORMAT dxgiFmt = VkSwapchainFormatToDxgi(pCreateInfo->imageFormat);
    uint32_t dxgiCs = VkColorSpaceToDxgi(pCreateInfo->imageColorSpace);
    HWND hwnd = FindSurfaceHwnd(pCreateInfo->surface);

    auto* entry = new SwapchainEntry();
    entry->swapchain = *pSwapchain;
    entry->dev = dev;
    entry->hwnd = hwnd;
    entry->width = pCreateInfo->imageExtent.width;
    entry->height = pCreateInfo->imageExtent.height;
    entry->vkFormat = pCreateInfo->imageFormat;
    entry->dxgiFormat = dxgiFmt;
    entry->dxgiColorSpace = dxgiCs;
    entry->supportsTransferSrc = supportsSrc;

    if (dev->nextGetSwapchainImagesKHR) {
        uint32_t imgCount = 0;
        if (dev->nextGetSwapchainImagesKHR(device, *pSwapchain, &imgCount, nullptr) == VK_SUCCESS && imgCount > 0) {
            entry->images.resize(imgCount);
            if (dev->nextGetSwapchainImagesKHR(device, *pSwapchain, &imgCount, entry->images.data()) != VK_SUCCESS)
                imgCount = 0;
            entry->images.resize(imgCount);
            entry->presentReady.resize(imgCount);
            VkSemaphoreCreateInfo sci{};
            sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
            for (auto& semaphore : entry->presentReady) {
                VkSemaphore created{};
                if (!dev->nextCreateSemaphore ||
                    dev->nextCreateSemaphore(device, &sci, nullptr, &created) != VK_SUCCESS) {
                    entry->supportsTransferSrc = false;
                    break;
                }
                semaphore = created;
            }
        }
    }

    EnterCriticalSection(&g_vkMapCs);
    g_swapchains.push_back(entry);
    LeaveCriticalSection(&g_vkMapCs);

    if (entry->supportsTransferSrc && !entry->images.empty() && entry->width >= 1280 && entry->height >= 720 && dxgiFmt != DXGI_FORMAT_UNKNOWN) {
        if (!g_ready) {
            InitSharedTransport(dev, *pSwapchain, hwnd, entry->width, entry->height, dxgiFmt, dxgiCs);
        } else if (dev == g_activeDev) {
            FlushSubmittedCapsAndMarkReset();
            g_activeSwapchain = *pSwapchain;
            g_width = entry->width;
            g_height = entry->height;
            g_format = dxgiFmt;
            if (hwnd) g_gameHwnd = hwnd;
            if (g_shm) {
                if (hwnd) g_shm->gameHwnd = (uint64_t)(uintptr_t)hwnd;
                g_shm->gameWidth = entry->width;
                g_shm->gameHeight = entry->height;
                g_shm->gameFormat = (uint32_t)dxgiFmt;
                g_shm->gameColorSpace = dxgiCs;
                InterlockedIncrement(&g_shm->generation);
                Log("vkSwapchainRecreated: %ux%u vkFmt=%u dxgiFmt=%u cs=%u gen=%u imgs=%zu",
                    entry->width, entry->height, (unsigned)entry->vkFormat, (unsigned)dxgiFmt,
                    dxgiCs, (unsigned)g_shm->generation, entry->images.size());
            }
        }
    } else {
        Log("vkCreateSwapchainKHR ignored: %ux%u vkFmt=%u dxgiFmt=%u transferSrc=%d",
            entry->width, entry->height, (unsigned)entry->vkFormat, (unsigned)dxgiFmt, supportsSrc ? 1 : 0);
    }
    return res;
}

static void VKAPI_CALL Hook_vkDestroySwapchainKHR(
    VkDevice device, VkSwapchainKHR swapchain, const void* pAllocator)
{
    DeviceInfo* dev = FindDevice(device);
    if (!dev) return;
    if (dev == g_activeDev && swapchain != VK_NULL_HANDLE && swapchain == g_activeSwapchain) {
        g_activeSwapchain = VK_NULL_HANDLE;
    }
    SwapchainEntry* toDel = nullptr;
    EnterCriticalSection(&g_vkMapCs);
    for (auto it = g_swapchains.begin(); it != g_swapchains.end(); ++it) {
        if ((*it)->swapchain == swapchain) {
            toDel = *it;
            g_swapchains.erase(it);
            break;
        }
    }
    LeaveCriticalSection(&g_vkMapCs);
    if (toDel && dev->nextDestroySemaphore) {
        for (auto sem : toDel->presentReady)
            if (sem) dev->nextDestroySemaphore(device, sem, nullptr);
    }
    delete toDel;
    if (dev->nextDestroySwapchainKHR) dev->nextDestroySwapchainKHR(device, swapchain, pAllocator);
}

static void OnQueueSubmittedCmdBuffers(
    DeviceInfo* dev, VkQueue queue, uint32_t cmdBufCount, const VkCommandBuffer* cmdBufs)
{
    if (!cmdBufCount || !cmdBufs) return;
    // Called only after a successful submit (legacy, core 2 or KHR 2).
    // Longshot may initialize the images before the first present.
    if (dev->longshot) {
        ScopedLock mapLock(g_vkMapCs);
        for (uint32_t i = 0; i < cmdBufCount; ++i) {
            auto cmd = dev->transitions.find(cmdBufs[i]);
            if (cmd == dev->transitions.end()) continue;
            for (const auto& entry : cmd->second) {
                auto image = dev->images.find(entry.first);
                if (image == dev->images.end()) continue;
                auto& info = image->second;
                const auto& t = entry.second;
                if (info.persistentCandidate && info.serial == t.serial && t.layout == VK_IMAGE_LAYOUT_GENERAL &&
                    !t.range.baseMipLevel && !t.range.baseArrayLayer && t.range.levelCount && t.range.layerCount)
                    info.submittedGeneral = true;
            }
        }
    }
    if (dev != g_activeDev || !g_ready) return;

    ScopedLock lock(g_capCs);
    PendingVkNgxCapture* hits[kCapSlots]{};
    uint32_t count = 0;
    for (auto& e : g_capRing) {
        if (e.valid && !e.submitted &&
            std::find(cmdBufs, cmdBufs + cmdBufCount, e.recordCmdBuf) != cmdBufs + cmdBufCount)
            hits[count++] = &e;
    }
    if (!count) return;

    // One marker covers all matching command buffers. Chain markers across
    // queues so a faster queue cannot advance the timeline past unfinished work.
    const uint64_t previous = g_capDoneSeq;
    const uint64_t value = previous + 1;
    VkFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkTimelineSemaphoreSubmitInfo timeline{};
    timeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    timeline.waitSemaphoreValueCount = previous ? 1 : 0;
    timeline.pWaitSemaphoreValues = &previous;
    timeline.signalSemaphoreValueCount = 1;
    timeline.pSignalSemaphoreValues = &value;
    VkSubmitInfo marker{};
    marker.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    marker.pNext = &timeline;
    marker.waitSemaphoreCount = timeline.waitSemaphoreValueCount;
    marker.pWaitSemaphores = &g_vkCapReadySem;
    marker.pWaitDstStageMask = &stage;
    marker.signalSemaphoreCount = 1;
    marker.pSignalSemaphores = &g_vkCapReadySem;
    g_inLayerSubmit = true;
    VkResult r = dev->nextQueueSubmit(queue, 1, &marker, VK_NULL_HANDLE);
    g_inLayerSubmit = false;
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    if (r == VK_SUCCESS) g_capDoneSeq = value;
    else Log("vkQueueSubmit capture marker failed (%d), retiring %u slot(s)", (int)r, count);
    for (uint32_t i = 0; i < count; ++i) {
        auto& e = *hits[i];
        // If signalling failed, the game submission still owns the buffer.
        // Quarantine until teardown instead of publishing an unsignalled wait.
        e.gpuDoneVal = r == VK_SUCCESS ? value : UINT64_MAX;
        e.submitted = true;
        e.valid = r == VK_SUCCESS && g_shm && g_shm->bridgeActive;
        e.submitQpc = now.QuadPart;
    }
}

static VkResult VKAPI_CALL Hook_vkQueueSubmit(
    VkQueue queue, uint32_t submitCount, const VkSubmitInfo* pSubmits, VkFence fence)
{
    QueueEntry qe = FindQueue(queue);
    DeviceInfo* dev = qe.dev;
    if (!dev || !dev->nextQueueSubmit) return VK_ERROR_DEVICE_LOST;

    if (g_inLayerSubmit || !g_isTarget || (!g_ready && !dev->longshot)) {
        return dev->nextQueueSubmit(queue, submitCount, pSubmits, fence);
    }

    VkResult res = dev->nextQueueSubmit(queue, submitCount, pSubmits, fence);
    if (res == VK_SUCCESS && submitCount > 0 && pSubmits) {
        for (uint32_t i = 0; i < submitCount; ++i) {
            if (pSubmits[i].commandBufferCount > 0 && pSubmits[i].pCommandBuffers) {
                OnQueueSubmittedCmdBuffers(dev, queue, pSubmits[i].commandBufferCount, pSubmits[i].pCommandBuffers);
            }
        }
    }
    return res;
}

static VkResult HandleQueueSubmit2Common(
    PFN_vkQueueSubmit2 nextSubmit2, DeviceInfo* dev, VkQueue queue,
    uint32_t submitCount, const VkSubmitInfo2* pSubmits, VkFence fence)
{
    if (g_inLayerSubmit || !g_isTarget || (!g_ready && !dev->longshot)) {
        return nextSubmit2(queue, submitCount, pSubmits, fence);
    }
    VkResult res = nextSubmit2(queue, submitCount, pSubmits, fence);
    if (res == VK_SUCCESS && submitCount > 0 && pSubmits) {
        std::vector<VkCommandBuffer> cbs;
        for (uint32_t i = 0; i < submitCount; ++i) {
            if (pSubmits[i].commandBufferInfoCount > 0 && pSubmits[i].pCommandBufferInfos) {
                cbs.clear();
                cbs.reserve(pSubmits[i].commandBufferInfoCount);
                for (uint32_t j = 0; j < pSubmits[i].commandBufferInfoCount; ++j) {
                    cbs.push_back(pSubmits[i].pCommandBufferInfos[j].commandBuffer);
                }
                OnQueueSubmittedCmdBuffers(dev, queue, (uint32_t)cbs.size(), cbs.data());
            }
        }
    }
    return res;
}

static VkResult VKAPI_CALL Hook_vkQueueSubmit2(
    VkQueue queue, uint32_t submitCount, const VkSubmitInfo2* pSubmits, VkFence fence)
{
    QueueEntry qe = FindQueue(queue);
    DeviceInfo* dev = qe.dev;
    if (!dev || !dev->nextQueueSubmit2) return VK_ERROR_DEVICE_LOST;
    return HandleQueueSubmit2Common(dev->nextQueueSubmit2, dev, queue, submitCount, pSubmits, fence);
}

static VkResult VKAPI_CALL Hook_vkQueueSubmit2KHR(
    VkQueue queue, uint32_t submitCount, const VkSubmitInfo2* pSubmits, VkFence fence)
{
    QueueEntry qe = FindQueue(queue);
    DeviceInfo* dev = qe.dev;
    if (!dev || !dev->nextQueueSubmit2KHR) return VK_ERROR_DEVICE_LOST;
    return HandleQueueSubmit2Common(dev->nextQueueSubmit2KHR, dev, queue, submitCount, pSubmits, fence);
}

static VkResult VKAPI_CALL Hook_vkQueuePresentKHR(
    VkQueue queue, const VkPresentInfoKHR* pPresentInfo)
{
    QueueEntry qe = FindQueue(queue);
    DeviceInfo* dev = qe.dev;
    if (!dev || !dev->nextQueuePresentKHR) return VK_ERROR_DEVICE_LOST;

    if (g_inPresent || !g_isTarget || !g_ready || dev != g_activeDev || !pPresentInfo || pPresentInfo->swapchainCount == 0 || !g_shm) {
        return dev->nextQueuePresentKHR(queue, pPresentInfo);
    }

    // Match the active swapchain among pSwapchains
    uint32_t scMatchIdx = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < pPresentInfo->swapchainCount; ++i) {
        if (pPresentInfo->pSwapchains[i] == g_activeSwapchain) {
            scMatchIdx = i;
            break;
        }
    }
    if (scMatchIdx == 0xFFFFFFFFu) {
        return dev->nextQueuePresentKHR(queue, pPresentInfo);
    }

    ScopedLock presentLock(g_cs);
    g_inPresent = true;
    if (!g_ngxHookInstalled) TryInstallVkNgxHook();
    InterlockedIncrement(&g_shm->presentCount);

    SwapchainEntry* scEntry = FindSwapchain(g_activeSwapchain);
    uint32_t imgIdx = pPresentInfo->pImageIndices[scMatchIdx];

    if (!g_shm->bridgeActive || !scEntry || imgIdx >= scEntry->images.size() || !scEntry->supportsTransferSrc) {
        if (!g_shm->bridgeActive && g_wasBridgeActive) {
            g_wasBridgeActive = false;
            FlushSubmittedCapsAndMarkReset();
        }
        VkResult hr = dev->nextQueuePresentKHR(queue, pPresentInfo);
        g_inPresent = false;
        return hr;
    }
    g_wasBridgeActive = true;

    const uint64_t fid = g_frameCounter + 1;
    uint32_t slotIdx = (uint32_t)(fid % kRingSlots);
    uint64_t slotBase = (uint64_t)slotIdx * kSlotStride;

    bool slotBusy = false;
    if (g_slotVkVal[slotIdx] > 0 && !WaitFenceTimeoutMs(g_vkColorReadyFence, g_slotVkVal[slotIdx], g_vkColorReadyEv, 100)) {
        slotBusy = true;
    }
    if (!slotBusy && g_slotDmaVal[slotIdx] > 0 && !WaitFenceTimeoutMs(g_dmaDoneFence, g_slotDmaVal[slotIdx], g_dmaDoneEv, 100)) {
        slotBusy = true;
    }
    if (!slotBusy && fid > kRingSlots && g_shm->consumedFrameId > 0 &&
        g_shm->consumedFrameId + kRingSlots <= fid && g_qpcFreq.QuadPart > 0) {
        LARGE_INTEGER waitStart, waitNow;
        QueryPerformanceCounter(&waitStart);
        const LONGLONG maxWaitTicks = (LONGLONG)(2.0 * (double)g_qpcFreq.QuadPart / 1000.0);
        while (g_shm->bridgeActive && (g_shm->consumedFrameId + kRingSlots <= fid)) {
            QueryPerformanceCounter(&waitNow);
            if (waitNow.QuadPart - waitStart.QuadPart >= maxWaitTicks) break;
            SwitchToThread();
        }
        if (g_shm->bridgeActive && (g_shm->consumedFrameId + kRingSlots <= fid)) {
            slotBusy = true;
        }
    }

    uint32_t w = scEntry->width;
    uint32_t h = scEntry->height;
    DXGI_FORMAT copyFmt = scEntry->dxgiFormat;
    uint32_t bpp = BytesPerPixel(copyFmt);
    uint32_t pitch = (bpp > 0) ? AlignUp(w * bpp, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT) : 0;

    bool vkCopySubmitted = false;
    LARGE_INTEGER pubQpc = {};

    if (!slotBusy && bpp > 0 && (uint64_t)pitch * h <= kMaxPlaneBytes &&
        EnsureLinearStagingSlot(dev, g_stgColor[slotIdx], w, h, copyFmt) &&
        EnsurePerSlotVkCmd(dev, slotIdx, qe.queueFamilyIndex))
    {
        QueryPerformanceCounter(&pubQpc);
        VkCommandBuffer cb = g_vkCmdBuf[slotIdx];
        VkImage scImg = scEntry->images[imgIdx];

        dev->nextResetCommandBuffer(cb, 0);
        VkCommandBufferBeginInfo cbbi = {};
        cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (dev->nextBeginCommandBuffer(cb, &cbbi) == VK_SUCCESS) {
            VkImageMemoryBarrier pre = {};
            pre.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            pre.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT;
            pre.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            pre.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            pre.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            pre.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            pre.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            pre.image = scImg;
            pre.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            dev->nextCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                        0, 0, nullptr, 0, nullptr, 1, &pre);

            VkBufferImageCopy region = {};
            region.bufferOffset = 0;
            region.bufferRowLength = pitch / bpp;
            region.bufferImageHeight = h;
            region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            region.imageOffset = { 0, 0, 0 };
            region.imageExtent = { w, h, 1 };
            dev->nextCmdCopyImageToBuffer(cb, scImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                          g_stgColor[slotIdx].vkBuf, 1, &region);

            VkImageMemoryBarrier post = {};
            post.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            post.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            post.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
            post.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            post.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            post.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            post.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            post.image = scImg;
            post.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            dev->nextCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                                        0, 0, nullptr, 0, nullptr, 1, &post);

            if (dev->nextEndCommandBuffer(cb) == VK_SUCCESS) {
                std::vector<VkFlags> waitStages(pPresentInfo->waitSemaphoreCount, VK_PIPELINE_STAGE_TRANSFER_BIT);
                std::vector<uint64_t> waitVals(pPresentInfo->waitSemaphoreCount, 0ULL);
                // Multiple present queues can complete out of order. Serialize
                // only the capture copies on the existing color timeline.
                std::vector<VkSemaphore> waits;
                if (pPresentInfo->waitSemaphoreCount)
                    waits.assign(pPresentInfo->pWaitSemaphores,
                                 pPresentInfo->pWaitSemaphores + pPresentInfo->waitSemaphoreCount);
                if (fid > 1) {
                    waits.push_back(g_vkColorReadySem);
                    waitStages.push_back(VK_PIPELINE_STAGE_TRANSFER_BIT);
                    waitVals.push_back(fid - 1);
                }
                VkSemaphore sigSems[2] = { scEntry->presentReady[imgIdx], g_vkColorReadySem };
                uint64_t    sigVals[2] = { 0, fid };

                VkTimelineSemaphoreSubmitInfo tsi = {};
                tsi.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
                tsi.waitSemaphoreValueCount = (uint32_t)waits.size();
                tsi.pWaitSemaphoreValues = waitVals.empty() ? nullptr : waitVals.data();
                tsi.signalSemaphoreValueCount = 2;
                tsi.pSignalSemaphoreValues = sigVals;

                VkSubmitInfo si = {};
                si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
                si.pNext = &tsi;
                si.waitSemaphoreCount = (uint32_t)waits.size();
                si.pWaitSemaphores = waits.data();
                si.pWaitDstStageMask = waitStages.empty() ? nullptr : waitStages.data();
                si.commandBufferCount = 1;
                si.pCommandBuffers = &cb;
                si.signalSemaphoreCount = 2;
                si.pSignalSemaphores = sigSems;

                g_inLayerSubmit = true;
                VkResult sres = dev->nextQueueSubmit(queue, 1, &si, VK_NULL_HANDLE);
                g_inLayerSubmit = false;
                if (sres == VK_SUCCESS) {
                    vkCopySubmitted = true;
                    g_slotVkVal[slotIdx] = fid;
                    g_frameCounter = fid;
                }
            }
        }
    }

    VkResult presRes = VK_SUCCESS;
    if (vkCopySubmitted) {
        VkPresentInfoKHR modPres = *pPresentInfo;
        modPres.waitSemaphoreCount = 1;
        modPres.pWaitSemaphores = &scEntry->presentReady[imgIdx];
        presRes = dev->nextQueuePresentKHR(queue, &modPres);

        PendingVkNgxCapture cap = {};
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
                if (bestIdx < 0 || g_capRing[i].gpuDoneVal > g_capRing[bestIdx].gpuDoneVal ||
                    (g_capRing[i].gpuDoneVal == g_capRing[bestIdx].gpuDoneVal && g_capRing[i].seq > bestSeq)) {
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
        // Reserve before unlocking. A parallel NGX recording must not recycle
        // the selected buffers during command recording or queue submission.
        if (hasValidCap) g_capSlotDmaVal[cap.capSlot] = UINT64_MAX;
        LeaveCriticalSection(&g_capCs);

        auto stopTransport = [&]() {
            Log("Vulkan DMA submission failed. Disabling transport until device teardown.");
            g_ready = false;
            g_shm->shutdownFlag = 1;
            g_inPresent = false;
            return presRes;
        };
        if (FAILED(g_dmaAlloc[slotIdx]->Reset()) || FAILED(g_dmaCl->Reset(g_dmaAlloc[slotIdx], nullptr)))
            return stopTransport();

        g_dmaCl->CopyBufferRegion(g_sharedBuf, slotBase + kColorOff,
                                  g_stgColor[slotIdx].d3dBuf, 0, g_stgColor[slotIdx].byteSize);

        if (hasValidCap && (cap.hasDepth || cap.hasMVec)) g_totalAuxCapCount++;
        if (hasValidCap && cap.hasDepth && cap.capSlot < kCapSlots && g_stgDepth[cap.capSlot].d3dBuf &&
            cap.depthW == g_stgDepth[cap.capSlot].width && cap.depthH == g_stgDepth[cap.capSlot].height &&
            g_stgDepth[cap.capSlot].byteSize <= kMaxDepthBytes) {
            g_dmaCl->CopyBufferRegion(g_sharedBuf, slotBase + kDepthOff,
                                      g_stgDepth[cap.capSlot].d3dBuf, 0, g_stgDepth[cap.capSlot].byteSize);
        }
        if (hasValidCap && cap.hasMVec && cap.capSlot < kCapSlots && g_stgMVec[cap.capSlot].d3dBuf &&
            cap.mvW == g_stgMVec[cap.capSlot].width && cap.mvH == g_stgMVec[cap.capSlot].height &&
            g_stgMVec[cap.capSlot].byteSize <= kMaxPlaneBytes) {
            g_dmaCl->CopyBufferRegion(g_sharedBuf, slotBase + kMVecOff,
                                      g_stgMVec[cap.capSlot].d3dBuf, 0, g_stgMVec[cap.capSlot].byteSize);
        }
        if (FAILED(g_dmaCl->Close())) return stopTransport();

        XProcSlotMeta& m = g_shm->slots[slotIdx];
        m.colorWidth = w;
        m.colorHeight = h;
        m.colorFormat = (uint32_t)copyFmt;
        m.colorRowPitch = pitch;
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

        if (FAILED(g_copyQueue->Wait(g_vkColorReadyFence, fid))) return stopTransport();
        if (hasValidCap && cap.gpuDoneVal > 0 && g_vkCapReadyFence) {
            if (FAILED(g_copyQueue->Wait(g_vkCapReadyFence, cap.gpuDoneVal))) return stopTransport();
        }
        ID3D12CommandList* dmaLists[] = { g_dmaCl };
        g_copyQueue->ExecuteCommandLists(1, dmaLists);
        if (FAILED(g_copyQueue->Signal(g_dmaDoneFence, fid))) return stopTransport();
        g_slotDmaVal[slotIdx] = fid;
        if (FAILED(g_copyQueue->Signal(g_sharedFence, fid))) return stopTransport();
        if (hasValidCap && cap.capSlot < kCapSlots) {
            EnterCriticalSection(&g_capCs);
            g_capSlotDmaVal[cap.capSlot] = fid;
            LeaveCriticalSection(&g_capCs);
        }
        g_shm->latestFrameId = fid;

        {
            uint64_t vkDone = g_vkColorReadyFence ? g_vkColorReadyFence->GetCompletedValue() : fid;
            uint64_t dmaDone = g_sharedFence ? g_sharedFence->GetCompletedValue() : fid;
            uint64_t vkLag = (fid > vkDone) ? (fid - vkDone) : 0;
            uint64_t dmaLag = (fid > dmaDone) ? (fid - dmaDone) : 0;
            uint64_t capLag = 0;
            if (hasValidCap && cap.gpuDoneVal > 0 && g_vkCapReadyFence) {
                uint64_t capDone = g_vkCapReadyFence->GetCompletedValue();
                capLag = (cap.gpuDoneVal > capDone) ? (cap.gpuDoneVal - capDone) : 0;
            }
            g_vkLagSum += vkLag;
            g_capLagSum += capLag;
            g_dmaLagSum += dmaLag;
            g_lagSamples++;
        }

        if (!g_loggedFirstPresent) {
            g_loggedFirstPresent = true;
            Log("FIRST VK FRAME PUBLISHED (AsyncDMA): fid=%llu color=%ux%u(fmt=%u) hasDepth=%u hasMVec=%u hasJitter=%u",
                (unsigned long long)fid, w, h, (unsigned)copyFmt, m.hasDepth, m.hasMVec, m.hasJitter);
        }

        ReflexLowLatencyWait();
        PaceProducerAfterPresent();
    } else {
        FlushSubmittedCapsAndMarkReset();
        g_dropBusyCount++;
        presRes = dev->nextQueuePresentKHR(queue, pPresentInfo);
    }

    g_inPresent = false;
    return presRes;
}

// ============================================================================
// Standard Khronos Vulkan Layer Exports
// ============================================================================
extern "C" {

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char* pName) {
    if (!pName) return nullptr;
    if (strcmp(pName, "vkGetDeviceProcAddr") == 0) return (PFN_vkVoidFunction)vkGetDeviceProcAddr;

    DeviceInfo* dev = FindDevice(device);
    if (!dev || !dev->nextGDPA) return nullptr;

    if (!g_isTarget) {
        if (strcmp(pName, "vkDestroyDevice") == 0 && dev->nextGDPA(device, pName) != nullptr) {
            return (PFN_vkVoidFunction)Hook_vkDestroyDevice;
        }
        return dev->nextGDPA(device, pName);
    }

    auto checkAndReturn = [&](const char* fnName, PFN_vkVoidFunction hookFn) -> PFN_vkVoidFunction {
        if (strcmp(pName, fnName) != 0) return nullptr;
        return (dev->nextGDPA(device, pName) != nullptr) ? hookFn : nullptr;
    };

    if (PFN_vkVoidFunction f = checkAndReturn("vkDestroyDevice",       (PFN_vkVoidFunction)Hook_vkDestroyDevice)) return f;
    if (PFN_vkVoidFunction f = checkAndReturn("vkCreateImage", (PFN_vkVoidFunction)Hook_vkCreateImage)) return f;
    if (PFN_vkVoidFunction f = checkAndReturn("vkDestroyImage", (PFN_vkVoidFunction)Hook_vkDestroyImage)) return f;
    if (PFN_vkVoidFunction f = checkAndReturn("vkBeginCommandBuffer", (PFN_vkVoidFunction)Hook_vkBeginCommandBuffer)) return f;
    if (PFN_vkVoidFunction f = checkAndReturn("vkFreeCommandBuffers", (PFN_vkVoidFunction)Hook_vkFreeCommandBuffers)) return f;
    if (PFN_vkVoidFunction f = checkAndReturn("vkCmdPipelineBarrier", (PFN_vkVoidFunction)Hook_vkCmdPipelineBarrier)) return f;
    if (PFN_vkVoidFunction f = checkAndReturn("vkCmdPipelineBarrier2", (PFN_vkVoidFunction)Barrier2<false>)) return f;
    if (PFN_vkVoidFunction f = checkAndReturn("vkCmdPipelineBarrier2KHR", (PFN_vkVoidFunction)Barrier2<true>)) return f;
    if (PFN_vkVoidFunction f = checkAndReturn("vkGetDeviceQueue",      (PFN_vkVoidFunction)Hook_vkGetDeviceQueue)) return f;
    if (PFN_vkVoidFunction f = checkAndReturn("vkGetDeviceQueue2",     (PFN_vkVoidFunction)Hook_vkGetDeviceQueue2)) return f;
    if (PFN_vkVoidFunction f = checkAndReturn("vkCreateSwapchainKHR",  (PFN_vkVoidFunction)Hook_vkCreateSwapchainKHR)) return f;
    if (PFN_vkVoidFunction f = checkAndReturn("vkDestroySwapchainKHR", (PFN_vkVoidFunction)Hook_vkDestroySwapchainKHR)) return f;
    if (PFN_vkVoidFunction f = checkAndReturn("vkQueueSubmit",         (PFN_vkVoidFunction)Hook_vkQueueSubmit)) return f;
    if (PFN_vkVoidFunction f = checkAndReturn("vkQueueSubmit2",        (PFN_vkVoidFunction)Hook_vkQueueSubmit2)) return f;
    if (PFN_vkVoidFunction f = checkAndReturn("vkQueueSubmit2KHR",     (PFN_vkVoidFunction)Hook_vkQueueSubmit2KHR)) return f;
    if (PFN_vkVoidFunction f = checkAndReturn("vkQueuePresentKHR",     (PFN_vkVoidFunction)Hook_vkQueuePresentKHR)) return f;

    return dev->nextGDPA(device, pName);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char* pName) {
    if (!pName) return nullptr;
    if (strcmp(pName, "vkGetInstanceProcAddr") == 0)      return (PFN_vkVoidFunction)vkGetInstanceProcAddr;
    if (strcmp(pName, "vkCreateInstance") == 0)           return (PFN_vkVoidFunction)Hook_vkCreateInstance;
    if (strcmp(pName, "vkDestroyInstance") == 0)          return (PFN_vkVoidFunction)Hook_vkDestroyInstance;
    if (strcmp(pName, "vkCreateDevice") == 0)             return (PFN_vkVoidFunction)Hook_vkCreateDevice;

    InstanceInfo* inst = FindInstance(instance);
    if (!inst || !inst->nextGIPA) return nullptr;

    if (strcmp(pName, "vkGetDeviceProcAddr") == 0) return (PFN_vkVoidFunction)vkGetDeviceProcAddr;

    if (!g_isTarget) {
        if (strcmp(pName, "vkDestroyDevice") == 0 && inst->nextGIPA(instance, pName) != nullptr) {
            return (PFN_vkVoidFunction)Hook_vkDestroyDevice;
        }
        return inst->nextGIPA(instance, pName);
    }

    if (strcmp(pName, "vkEnumeratePhysicalDevices") == 0) return (PFN_vkVoidFunction)Hook_vkEnumeratePhysicalDevices;
    if (strcmp(pName, "vkCreateWin32SurfaceKHR") == 0)    return (PFN_vkVoidFunction)Hook_vkCreateWin32SurfaceKHR;
    if (strcmp(pName, "vkDestroySurfaceKHR") == 0)        return (PFN_vkVoidFunction)Hook_vkDestroySurfaceKHR;
    if (strcmp(pName, "vkEnumeratePhysicalDeviceGroups") == 0 && inst->nextEnumeratePhysicalDeviceGroups) {
        return (PFN_vkVoidFunction)Hook_vkEnumeratePhysicalDeviceGroups;
    }
    if (strcmp(pName, "vkEnumeratePhysicalDeviceGroupsKHR") == 0 && inst->nextEnumeratePhysicalDeviceGroupsKHR) {
        return (PFN_vkVoidFunction)Hook_vkEnumeratePhysicalDeviceGroupsKHR;
    }

    auto checkDevFn = [&](const char* fnName, PFN_vkVoidFunction hookFn) -> PFN_vkVoidFunction {
        if (strcmp(pName, fnName) != 0) return nullptr;
        return (inst->nextGIPA(instance, pName) != nullptr) ? hookFn : nullptr;
    };
    if (PFN_vkVoidFunction f = checkDevFn("vkDestroyDevice",       (PFN_vkVoidFunction)Hook_vkDestroyDevice)) return f;
    if (PFN_vkVoidFunction f = checkDevFn("vkCreateImage", (PFN_vkVoidFunction)Hook_vkCreateImage)) return f;
    if (PFN_vkVoidFunction f = checkDevFn("vkDestroyImage", (PFN_vkVoidFunction)Hook_vkDestroyImage)) return f;
    if (PFN_vkVoidFunction f = checkDevFn("vkBeginCommandBuffer", (PFN_vkVoidFunction)Hook_vkBeginCommandBuffer)) return f;
    if (PFN_vkVoidFunction f = checkDevFn("vkFreeCommandBuffers", (PFN_vkVoidFunction)Hook_vkFreeCommandBuffers)) return f;
    if (PFN_vkVoidFunction f = checkDevFn("vkCmdPipelineBarrier", (PFN_vkVoidFunction)Hook_vkCmdPipelineBarrier)) return f;
    if (PFN_vkVoidFunction f = checkDevFn("vkCmdPipelineBarrier2", (PFN_vkVoidFunction)Barrier2<false>)) return f;
    if (PFN_vkVoidFunction f = checkDevFn("vkCmdPipelineBarrier2KHR", (PFN_vkVoidFunction)Barrier2<true>)) return f;
    if (PFN_vkVoidFunction f = checkDevFn("vkGetDeviceQueue",      (PFN_vkVoidFunction)Hook_vkGetDeviceQueue)) return f;
    if (PFN_vkVoidFunction f = checkDevFn("vkGetDeviceQueue2",     (PFN_vkVoidFunction)Hook_vkGetDeviceQueue2)) return f;
    if (PFN_vkVoidFunction f = checkDevFn("vkCreateSwapchainKHR",  (PFN_vkVoidFunction)Hook_vkCreateSwapchainKHR)) return f;
    if (PFN_vkVoidFunction f = checkDevFn("vkDestroySwapchainKHR", (PFN_vkVoidFunction)Hook_vkDestroySwapchainKHR)) return f;
    if (PFN_vkVoidFunction f = checkDevFn("vkQueueSubmit",         (PFN_vkVoidFunction)Hook_vkQueueSubmit)) return f;
    if (PFN_vkVoidFunction f = checkDevFn("vkQueueSubmit2",        (PFN_vkVoidFunction)Hook_vkQueueSubmit2)) return f;
    if (PFN_vkVoidFunction f = checkDevFn("vkQueueSubmit2KHR",     (PFN_vkVoidFunction)Hook_vkQueueSubmit2KHR)) return f;
    if (PFN_vkVoidFunction f = checkDevFn("vkQueuePresentKHR",     (PFN_vkVoidFunction)Hook_vkQueuePresentKHR)) return f;

    return inst->nextGIPA(instance, pName);
}

VKAPI_ATTR VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* pVersionStruct) {
    if (!pVersionStruct || pVersionStruct->sType != LAYER_NEGOTIATE_INTERFACE_STRUCT) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (pVersionStruct->loaderLayerInterfaceVersion < 2) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    pVersionStruct->loaderLayerInterfaceVersion = 2;
    pVersionStruct->pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
    pVersionStruct->pfnGetDeviceProcAddr = vkGetDeviceProcAddr;
    pVersionStruct->pfnGetPhysicalDeviceProcAddr = nullptr;
    return VK_SUCCESS;
}

} // extern "C"

// ============================================================================
// DLL Entry & Zero-Side-Effect Target Gating
// ============================================================================
static uint32_t ReadIniHexOrInt(const wchar_t* key, uint32_t def, const wchar_t* iniPath) {
    wchar_t buf[64] = {};
    GetPrivateProfileStringW(L"XPROC", key, L"", buf, 64, iniPath);
    if (!buf[0]) return def;
    return (uint32_t)wcstoul(buf, nullptr, 0);
}

static void NormalizeDirPathW(const wchar_t* dir, wchar_t out[MAX_PATH]) {
    out[0] = L'\0';
    if (!dir || !dir[0]) return;

    HANDLE hDir = CreateFileW(
        dir, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (hDir != INVALID_HANDLE_VALUE) {
        wchar_t finalBuf[MAX_PATH] = {};
        DWORD n = GetFinalPathNameByHandleW(hDir, finalBuf, MAX_PATH, VOLUME_NAME_DOS);
        CloseHandle(hDir);
        if (n > 0 && n < MAX_PATH) {
            const wchar_t* src = finalBuf;
            if (wcsncmp(src, L"\\\\?\\UNC\\", 8) == 0) {
                out[0] = L'\\';
                out[1] = L'\\';
                wcscpy_s(out + 2, MAX_PATH - 2, src + 8);
            } else if (wcsncmp(src, L"\\\\?\\", 4) == 0) {
                wcscpy_s(out, MAX_PATH, src + 4);
            } else {
                wcscpy_s(out, MAX_PATH, src);
            }
        }
    }
    if (!out[0]) {
        wcscpy_s(out, MAX_PATH, dir);
    }
    size_t len = wcslen(out);
    if (len > 0 && len + 1 < MAX_PATH && out[len - 1] != L'\\' && out[len - 1] != L'/') {
        out[len] = L'\\';
        out[len + 1] = L'\0';
    }
}

static bool IsSameOrParentDir(const wchar_t* exeDir, const wchar_t* xprocDir) {
    if (!exeDir || !exeDir[0] || !xprocDir || !xprocDir[0]) return false;
    wchar_t normExe[MAX_PATH] = {};
    wchar_t normXproc[MAX_PATH] = {};
    NormalizeDirPathW(exeDir, normExe);
    NormalizeDirPathW(xprocDir, normXproc);
    if (!normExe[0] || !normXproc[0]) return false;
    if (_wcsicmp(normExe, normXproc) == 0) return true;

    wchar_t parent[MAX_PATH] = {};
    wcscpy_s(parent, normXproc);
    size_t len = wcslen(parent);
    if (len > 0 && parent[len - 1] == L'\\') parent[--len] = L'\0';
    wchar_t* lastSlash = wcsrchr(parent, L'\\');
    if (lastSlash) {
        *(lastSlash + 1) = L'\0';
        if (_wcsicmp(normExe, parent) == 0) return true;
    }
    return false;
}

static void ResolveLayerDirs(HINSTANCE hinst) {
    wchar_t modPath[MAX_PATH] = {};
    if (GetModuleFileNameW(hinst, modPath, MAX_PATH) == 0) return;
    wchar_t* slash = wcsrchr(modPath, L'\\');
    if (!slash) return;
    *(slash + 1) = L'\0';
    wcscpy_s(g_dllDir, modPath);

    wchar_t candidateSame[MAX_PATH] = {};
    swprintf_s(candidateSame, L"%sxproc_mgpu.ini", g_dllDir);
    if (GetFileAttributesW(candidateSame) != INVALID_FILE_ATTRIBUTES) {
        wcscpy_s(g_xprocDir, g_dllDir);
        return;
    }
    wchar_t candidateSub[MAX_PATH] = {};
    swprintf_s(candidateSub, L"%sxproc\\xproc_mgpu.ini", g_dllDir);
    if (GetFileAttributesW(candidateSub) != INVALID_FILE_ATTRIBUTES) {
        swprintf_s(g_xprocDir, L"%sxproc\\", g_dllDir);
        return;
    }
    wcscpy_s(g_xprocDir, g_dllDir);
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID lpReserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinst);
        InitializeCriticalSection(&g_cs);
        g_csInit = true;
        InitializeCriticalSection(&g_capCs);
        InitializeCriticalSection(&g_vkMapCs);
        g_vkMapCsInit = true;
        InitializeCriticalSection(&g_logRing.cs);
        g_logRing.csInit = true;
        g_logRing.inDllMain = true;

        ResolveLayerDirs(hinst);

        wchar_t exePath[MAX_PATH] = {};
        wchar_t exeDir[MAX_PATH] = {};
        if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0) {
            const wchar_t* base = wcsrchr(exePath, L'\\');
            if (base) {
                size_t dirLen = (size_t)(base - exePath + 1);
                if (dirLen < MAX_PATH) {
                    wcsncpy_s(exeDir, exePath, dirLen);
                }
                wcsncpy_s(g_exeBase, base + 1, _TRUNCATE);
            } else {
                wcsncpy_s(g_exeBase, exePath, _TRUNCATE);
            }
        }

        wchar_t iniPath[MAX_PATH] = {};
        swprintf_s(iniPath, L"%sxproc_mgpu.ini", g_xprocDir);
        wchar_t cfgTarget[128] = {};
        GetPrivateProfileStringW(L"XPROC", L"TargetExe", L"", cfgTarget, 128, iniPath);
        g_blockInGameDlssG = (int)GetPrivateProfileIntW(L"XPROC", L"BlockInGameDlssG", 1, iniPath);
        g_workerGpuLuidLow = ReadIniHexOrInt(L"WorkerGpuLuidLow", 0, iniPath);
        g_lowLatencyMode = (int)GetPrivateProfileIntW(L"XPROC", L"LowLatencyMode", 1, iniPath);
        if (g_lowLatencyMode < 0 || g_lowLatencyMode > 2) g_lowLatencyMode = 1;

        if (cfgTarget[0] != 0) {
            if (wcscmp(cfgTarget, L"*") == 0) {
                g_isTarget = true;
            } else if (_wcsicmp(cfgTarget, g_exeBase) == 0 && IsSameOrParentDir(exeDir, g_xprocDir)) {
                g_isTarget = true;
            }
        }

        g_logRing.inDllMain = false;
    } else if (reason == DLL_PROCESS_DETACH) {
        if (g_shm) g_shm->shutdownFlag = 1;
        if (g_workerProcess) { CloseHandle(g_workerProcess); g_workerProcess = nullptr; }
        g_logRing.shuttingDown = true;
        if (g_logRing.ev) SetEvent(g_logRing.ev);
        if (g_logRing.thread) { CloseHandle(g_logRing.thread); g_logRing.thread = nullptr; }
        if (g_logRing.ev) { CloseHandle(g_logRing.ev); g_logRing.ev = nullptr; }
        if (g_hiResTimer) { CloseHandle(g_hiResTimer); g_hiResTimer = nullptr; }
        if (g_dmaDoneEv) { CloseHandle(g_dmaDoneEv); g_dmaDoneEv = nullptr; }
        if (g_vkColorReadyEv) { CloseHandle(g_vkColorReadyEv); g_vkColorReadyEv = nullptr; }
        if (g_vkCapWaitEv) { CloseHandle(g_vkCapWaitEv); g_vkCapWaitEv = nullptr; }
        if (g_reflexEv) { CloseHandle(g_reflexEv); g_reflexEv = nullptr; }
        if (g_hVkColorReadyFence) { CloseHandle(g_hVkColorReadyFence); g_hVkColorReadyFence = nullptr; }
        if (g_hVkCapReadyFence) { CloseHandle(g_hVkCapReadyFence); g_hVkCapReadyFence = nullptr; }
        if (g_hSharedFence) { CloseHandle(g_hSharedFence); g_hSharedFence = nullptr; }
        if (g_hSharedHeap) { CloseHandle(g_hSharedHeap); g_hSharedHeap = nullptr; }
        if (g_timerBoosted) timeEndPeriod(1);
    }
    return TRUE;
}
