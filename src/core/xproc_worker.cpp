#include "../common/xproc_shared.h"
#include "../common/gpu_stage_time.h"
#include "../common/frame_flow.h"
#include <dxgi1_6.h>
#include <mmsystem.h>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <cwchar>
#include <cmath>
#include <algorithm>
#include <atomic>
#include <intrin.h>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "winmm.lib")

typedef NVSDK_NGX_Result (__cdecl *PFN_Init_Ext)(unsigned long long, const wchar_t*, ID3D12Device*, int, const NVSDK_NGX_FeatureCommonInfo*);
typedef NVSDK_NGX_Result (__cdecl *PFN_GetCaps)(NVSDK_NGX_Parameter**);
typedef NVSDK_NGX_Result (__cdecl *PFN_Populate)(NVSDK_NGX_Parameter*);
typedef NVSDK_NGX_Result (__cdecl *PFN_CreateFeature)(ID3D12GraphicsCommandList*, int, NVSDK_NGX_Parameter*, void**);
typedef NVSDK_NGX_Result (__cdecl *PFN_ReleaseFeature)(void*);
typedef NVSDK_NGX_Result (__cdecl *PFN_EvaluateFeature)(ID3D12GraphicsCommandList*, void*, NVSDK_NGX_Parameter*, void*);

static constexpr uint32_t kFgSets   = 3;
static constexpr uint32_t kMaxGen   = 3; // up to 4x MFG (3 generated + 1 real)
static constexpr uint32_t kScBufs   = 4; // 4 swapchain backbuffers for smooth 3x/4x

struct WorkerConfig {
    uint32_t workerGpuSubsys = 0;          // 0 = auto pick display-attached NVIDIA GPU != game GPU
    int      workerGpuBus    = -1;         // -1 = auto (distinguishes identical cards by PCI bus)
    uint32_t workerGpuLuidLow = 0;         // 0 = auto (exact DXGI LUID match for current boot)
    int      preset = 1;                   // 1 = Full-FP8, 2 = Light-FP8
    int      nrPasses = 1;                 // 1 = single-pass DLSS 5, 2 = two-pass chained DLSS 5
    int      nrPass2Preset = 2;            // 1 = Full-FP8, 2 = Light-FP8
    float    nrPass2Intensity = 0.50f;
    float    intensity = 1.20f;
    float    toneStrength = 0.60f;
    float    structureStrength = 1.00f;
    float    skinStrength = 1.00f;
    float    style = 0.00f;
    int      useAutoMask = 1;
    int      depthInverted = 1;
    float    mvecSignX = 1.0f;
    float    mvecSignY = 1.0f;
    int      fgMulti = 2;                  // 1=Off, 2=2x, 3=3x, 4=4x
    int      fgInvertMv = 0;               // 0=normal, 1=invert MV sign for DLSS-G
    float    fgFovDeg = 90.0f;
    float    refreshLimitHz = 140.0f;      // Auto-tuned to display Hz - 4
    int      autoArm = 1;
    int      vsync = 0;
    int      producerPacing = 1;
    int      pauseWhenUnfocused = 1;
    int      headlessTest = 0;
    wchar_t  snippetPath[MAX_PATH]   = L"";
    wchar_t  dlssgPath[MAX_PATH]     = L"";
};

static WorkerConfig g_cfg;
static wchar_t g_workDir[MAX_PATH] = {};
static wchar_t g_iniPath[MAX_PATH] = {};
static wchar_t g_logPath[MAX_PATH] = {};

static std::atomic<bool> g_armed{false};
static std::atomic<bool> g_overlayVisible{true};
static std::atomic<int>  g_viewMode{0}; // 0=DLSS5(+FG), 1=Split, 2=Input
static std::atomic<int>  g_fgMultiLive{2};
static std::atomic<int>  g_fgInvertLive{0};
static std::atomic<int>  g_vsyncLive{0};
static std::atomic<float> g_refreshLimitHzLive{140.0f};
static std::atomic<int>  g_headlessTestLive{0};
static std::atomic<bool> g_needRebuildFeature{false};
static std::atomic<bool> g_forceResetNext{true};
static std::atomic<bool> g_forceSyncNow{true};
static std::atomic<bool> g_quit{false};

static CRITICAL_SECTION      g_toastCs;
static bool                  g_toastCsInit = false;
static LARGE_INTEGER         g_toastQpcFreq = {};
static wchar_t               g_toastText[128] = {};
static uint32_t              g_toastAccentRgb = 0x38BDF8;
static std::atomic<uint32_t> g_toastSeq{0};
static std::atomic<int64_t>  g_toastExpireQpc{0};

static void TriggerToast(const wchar_t* text, uint32_t accentRgb = 0x38BDF8) {
    if (!text || !g_toastCsInit || g_toastQpcFreq.QuadPart == 0) return;
    LARGE_INTEGER now = {};
    QueryPerformanceCounter(&now);
    EnterCriticalSection(&g_toastCs);
    wcsncpy_s(g_toastText, text, _TRUNCATE);
    g_toastAccentRgb = accentRgb;
    g_toastSeq.fetch_add(1, std::memory_order_relaxed);
    g_toastExpireQpc.store(now.QuadPart + (LONGLONG)(2.2 * (double)g_toastQpcFreq.QuadPart), std::memory_order_release);
    LeaveCriticalSection(&g_toastCs);
}

static inline float SrgbToLinear(uint8_t c) {
    float s = (float)c / 255.0f;
    return (s <= 0.04045f) ? (s / 12.92f) : powf((s + 0.055f) / 1.055f, 2.4f);
}

static inline uint32_t LinearToPq10(float nitsDiv10000) {
    float v = std::max(0.0f, std::min(1.0f, nitsDiv10000));
    constexpr float m1 = 0.1593017578125f;
    constexpr float m2 = 78.84375f;
    constexpr float c1 = 0.8359375f;
    constexpr float c2 = 18.8515625f;
    constexpr float c3 = 18.6875f;
    float ym = powf(v, m1);
    float pq = powf((c1 + c2 * ym) / (1.0f + c3 * ym), m2);
    uint32_t q = (uint32_t)(pq * 1023.0f + 0.5f);
    return (q > 1023u) ? 1023u : q;
}

static uint16_t FloatToHalf(float f) {
    uint32_t x;
    memcpy(&x, &f, sizeof(x));
    uint32_t sign = (x >> 16) & 0x8000u;
    int32_t exp = (int32_t)((x >> 23) & 0xFFu) - 127 + 15;
    uint32_t mant = x & 0x007FFFFFu;
    if (exp <= 0) {
        if (exp < -10) return (uint16_t)sign;
        mant = (mant | 0x00800000u) >> (1 - exp);
        return (uint16_t)(sign | (mant >> 13));
    }
    if (exp >= 31) return (uint16_t)(sign | 0x7C00u);
    return (uint16_t)(sign | ((uint32_t)exp << 10) | (mant >> 13));
}

static constexpr uint32_t kWorkerLogCap = 64;
static constexpr uint32_t kWorkerLogMax = 768;
struct WorkerAsyncLogRing {
    CRITICAL_SECTION cs;
    HANDLE           ev;
    HANDLE           thread;
    bool             csInit;
    volatile bool    threadStarted;
    volatile bool    shuttingDown;
    uint32_t         head;
    uint32_t         tail;
    uint32_t         count;
    char             lines[kWorkerLogCap][kWorkerLogMax];
};
static WorkerAsyncLogRing g_logRing = {};

static void WriteWorkerLogLineSync(const char* line) {
    if (!g_logPath[0] || !line || !line[0]) return;
    FILE* f = nullptr;
    if (_wfopen_s(&f, g_logPath, L"a") == 0 && f) {
        fputs(line, f);
        fputc('\n', f);
        fclose(f);
    }
}

static DWORD WINAPI WorkerLogThreadProc(LPVOID) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    char batch[kWorkerLogCap][kWorkerLogMax];
    for (;;) {
        WaitForSingleObject(g_logRing.ev, 250);
        uint32_t n = 0;
        bool done = false;
        EnterCriticalSection(&g_logRing.cs);
        while (g_logRing.count > 0 && n < kWorkerLogCap) {
            strncpy_s(batch[n], g_logRing.lines[g_logRing.head], _TRUNCATE);
            g_logRing.head = (g_logRing.head + 1) % kWorkerLogCap;
            g_logRing.count--;
            n++;
        }
        done = (g_logRing.shuttingDown && g_logRing.count == 0);
        LeaveCriticalSection(&g_logRing.cs);

        if (n > 0 && g_logPath[0]) {
            FILE* f = nullptr;
            if (_wfopen_s(&f, g_logPath, L"a") == 0 && f) {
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

static void InitWorkerAsyncLog() {
    if (g_logRing.csInit) return;
    InitializeCriticalSection(&g_logRing.cs);
    g_logRing.csInit = true;
    g_logRing.ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (g_logRing.ev) {
        HANDLE h = CreateThread(nullptr, 0, WorkerLogThreadProc, nullptr, 0, nullptr);
        if (h) {
            g_logRing.thread = h;
            g_logRing.threadStarted = true;
        }
    }
}

static void StopWorkerAsyncLog() {
    if (!g_logRing.csInit) return;
    EnterCriticalSection(&g_logRing.cs);
    g_logRing.shuttingDown = true;
    LeaveCriticalSection(&g_logRing.cs);
    if (g_logRing.ev) SetEvent(g_logRing.ev);
    if (g_logRing.thread) {
        WaitForSingleObject(g_logRing.thread, 1500);
        CloseHandle(g_logRing.thread);
        g_logRing.thread = nullptr;
    }
    g_logRing.threadStarted = false;
    if (g_logRing.ev) { CloseHandle(g_logRing.ev); g_logRing.ev = nullptr; }
    DeleteCriticalSection(&g_logRing.cs);
    g_logRing.csInit = false;
}

static void Log(const char* fmt, ...) {
    if (!g_logPath[0]) return;
    char msg[kWorkerLogMax] = {};
    SYSTEMTIME st; GetLocalTime(&st);
    int prefixLen = _snprintf_s(msg, sizeof(msg), _TRUNCATE,
        "%02u:%02u:%02u.%03u [W:%lu] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, GetCurrentProcessId());
    if (prefixLen < 0) prefixLen = 0;
    if ((size_t)prefixLen < sizeof(msg) - 1) {
        va_list ap; va_start(ap, fmt);
        _vsnprintf_s(msg + prefixLen, sizeof(msg) - (size_t)prefixLen, _TRUNCATE, fmt, ap);
        va_end(ap);
    }

    if (!g_logRing.csInit || !g_logRing.threadStarted || g_logRing.shuttingDown) {
        WriteWorkerLogLineSync(msg);
        return;
    }

    EnterCriticalSection(&g_logRing.cs);
    if (g_logRing.shuttingDown) {
        LeaveCriticalSection(&g_logRing.cs);
        WriteWorkerLogLineSync(msg);
        return;
    }
    if (g_logRing.count >= kWorkerLogCap) {
        g_logRing.head = (g_logRing.head + 1) % kWorkerLogCap;
        g_logRing.count--;
    }
    strncpy_s(g_logRing.lines[g_logRing.tail], msg, _TRUNCATE);
    g_logRing.tail = (g_logRing.tail + 1) % kWorkerLogCap;
    g_logRing.count++;
    LeaveCriticalSection(&g_logRing.cs);
    if (g_logRing.ev) SetEvent(g_logRing.ev);
}

static float ReadIniFloat(const wchar_t* key, float def) {
    wchar_t buf[64] = {};
    GetPrivateProfileStringW(L"XPROC", key, L"", buf, 64, g_iniPath);
    if (!buf[0]) return def;
    return (float)_wtof(buf);
}

static uint32_t ReadIniHexOrInt(const wchar_t* key, uint32_t def) {
    wchar_t buf[64] = {};
    GetPrivateProfileStringW(L"XPROC", key, L"", buf, 64, g_iniPath);
    if (!buf[0]) return def;
    return (uint32_t)wcstoul(buf, nullptr, 0);
}

static void ResolveFallbackDll(wchar_t* out, size_t cap, const wchar_t* filename) {
    if (out[0] && GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES) return;
    const wchar_t* rels[] = { L"%s%s", L"%s..\\%s", L"%s..\\mgpu\\%s", L"%s..\\dlss\\%s", L"%s..\\streamline\\%s", L"%s..\\home\\nvidia-sdk\\Streamline\\bin\\x64\\%s" };
    for (const wchar_t* fmt : rels) {
        wchar_t cand[MAX_PATH] = {};
        swprintf_s(cand, fmt, g_workDir, filename);
        if (GetFileAttributesW(cand) != INVALID_FILE_ATTRIBUTES) {
            wcscpy_s(out, cap, cand);
            return;
        }
    }
}

static void LoadConfig() {
    g_cfg.workerGpuSubsys     = ReadIniHexOrInt(L"WorkerGpuSubsys", 0);
    g_cfg.workerGpuBus        = (int)GetPrivateProfileIntW(L"XPROC", L"WorkerGpuBus", -1, g_iniPath);
    g_cfg.workerGpuLuidLow    = ReadIniHexOrInt(L"WorkerGpuLuidLow", 0);
    g_cfg.preset              = (int)GetPrivateProfileIntW(L"XPROC", L"Preset", 1, g_iniPath);
    g_cfg.nrPasses            = (int)GetPrivateProfileIntW(L"XPROC", L"NRPasses", 1, g_iniPath);
    if (g_cfg.nrPasses < 1) g_cfg.nrPasses = 1;
    if (g_cfg.nrPasses > 2) g_cfg.nrPasses = 2;
    g_cfg.nrPass2Preset       = (int)GetPrivateProfileIntW(L"XPROC", L"NRPass2Preset", 2, g_iniPath);
    if (g_cfg.nrPass2Preset < 1) g_cfg.nrPass2Preset = 1;
    if (g_cfg.nrPass2Preset > 2) g_cfg.nrPass2Preset = 2;
    g_cfg.nrPass2Intensity    = ReadIniFloat(L"NRPass2Intensity", 0.50f);
    if (g_cfg.nrPass2Intensity < 0.0f) g_cfg.nrPass2Intensity = 0.0f;
    if (g_cfg.nrPass2Intensity > 2.0f) g_cfg.nrPass2Intensity = 2.0f;
    g_cfg.intensity           = ReadIniFloat(L"Intensity", 1.20f);
    g_cfg.toneStrength        = ReadIniFloat(L"ToneStrength", 0.60f);
    g_cfg.structureStrength   = ReadIniFloat(L"StructureStrength", 1.00f);
    g_cfg.skinStrength        = ReadIniFloat(L"SkinStrength", 1.00f);
    g_cfg.style               = ReadIniFloat(L"Style", 0.00f);
    g_cfg.useAutoMask         = (int)GetPrivateProfileIntW(L"XPROC", L"UseAutoMask", 1, g_iniPath);
    g_cfg.depthInverted       = (int)GetPrivateProfileIntW(L"XPROC", L"DepthInverted", 1, g_iniPath);
    g_cfg.mvecSignX           = ReadIniFloat(L"MVecSignX", 1.0f);
    g_cfg.mvecSignY           = ReadIniFloat(L"MVecSignY", 1.0f);
    g_cfg.fgMulti             = (int)GetPrivateProfileIntW(L"XPROC", L"FGMulti", 2, g_iniPath);
    if (g_cfg.fgMulti < 1) g_cfg.fgMulti = 1;
    if (g_cfg.fgMulti > 4) g_cfg.fgMulti = 4;
    g_cfg.fgInvertMv          = (int)GetPrivateProfileIntW(L"XPROC", L"FGInvertMV", 0, g_iniPath);
    g_cfg.fgFovDeg            = ReadIniFloat(L"FGFovDeg", 90.0f);
    g_cfg.refreshLimitHz      = ReadIniFloat(L"RefreshLimitHz", 140.0f);
    g_cfg.autoArm             = (int)GetPrivateProfileIntW(L"XPROC", L"AutoArm", 1, g_iniPath);
    g_cfg.vsync               = (int)GetPrivateProfileIntW(L"XPROC", L"Vsync", 0, g_iniPath);
    g_cfg.producerPacing      = (int)GetPrivateProfileIntW(L"XPROC", L"ProducerPacing", 1, g_iniPath);
    g_cfg.pauseWhenUnfocused  = (int)GetPrivateProfileIntW(L"XPROC", L"PauseWhenUnfocused", 1, g_iniPath);
    g_cfg.headlessTest        = (int)GetPrivateProfileIntW(L"XPROC", L"HeadlessTest", 0, g_iniPath);
    GetPrivateProfileStringW(L"XPROC", L"SnippetPath", L"", g_cfg.snippetPath, MAX_PATH, g_iniPath);
    GetPrivateProfileStringW(L"XPROC", L"DlssgPath",   L"", g_cfg.dlssgPath,   MAX_PATH, g_iniPath);
    ResolveFallbackDll(g_cfg.snippetPath, MAX_PATH, L"nvngx_dlssnr.dll");
    ResolveFallbackDll(g_cfg.dlssgPath,   MAX_PATH, L"nvngx_dlssg.dll");
    g_fgMultiLive.store(g_cfg.fgMulti);
    g_fgInvertLive.store(g_cfg.fgInvertMv);
    g_vsyncLive.store(g_cfg.vsync, std::memory_order_release);
    g_refreshLimitHzLive.store(g_cfg.refreshLimitHz, std::memory_order_release);
    g_headlessTestLive.store(g_cfg.headlessTest, std::memory_order_release);
    Log("Config v2.3: subsys=0x%08X bus=%d luid=0x%08X preset=%d nrPasses=%d p2Preset=%d p2Int=%.2f int=%.2f tone=%.2f FGMulti=%dx refreshLimit=%.1fHz vsync=%d pacing=%d pauseUnfocused=%d autoArm=%d",
        g_cfg.workerGpuSubsys, g_cfg.workerGpuBus, g_cfg.workerGpuLuidLow,
        g_cfg.preset, g_cfg.nrPasses, g_cfg.nrPass2Preset, g_cfg.nrPass2Intensity,
        g_cfg.intensity, g_cfg.toneStrength, g_cfg.fgMulti,
        g_cfg.refreshLimitHz, g_cfg.vsync, g_cfg.producerPacing, g_cfg.pauseWhenUnfocused,
        g_cfg.autoArm);
}

static void __stdcall NgxLogCb(const char* msg, int lvl, int comp) {
    if (!msg) return;
    if (lvl == 0 || strstr(msg, "error") || strstr(msg, "Error") || strstr(msg, "FAIL") || strstr(msg, "fail") || strstr(msg, "invalid") || strstr(msg, "Invalid")) {
        static std::atomic<int> s_ngxErrLogs{0};
        if (s_ngxErrLogs.fetch_add(1, std::memory_order_relaxed) < 20) {
            Log("[NGX:%d:%d] %s", lvl, comp, msg);
        }
    }
}

static HMODULE LoadCoreNgx() {
    HKEY hKey = nullptr;
    wchar_t path[MAX_PATH] = {};
    DWORD sz = sizeof(path);
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\nvlddmkm\\NGXCore", 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        RegQueryValueExW(hKey, L"NGXPath", nullptr, nullptr, (LPBYTE)path, &sz);
        RegCloseKey(hKey);
    }
    wchar_t full[MAX_PATH] = {};
    swprintf_s(full, L"%s\\_nvngx.dll", path);
    HMODULE h = LoadLibraryW(full);
    Log("Loaded _nvngx.dll from %ls -> %p", full, h);
    return h;
}

static bool IsDisplayHdrActive(IDXGIAdapter1* ad, IDXGISwapChain3* sc) {
    IDXGIOutput* out = nullptr;
    if (sc && SUCCEEDED(sc->GetContainingOutput(&out)) && out) {
        // Use the display output currently containing the swapchain
    } else if (ad && SUCCEEDED(ad->EnumOutputs(0, &out)) && out) {
        // Fallback to primary output on Worker GPU
    }
    if (!out) return false;
    bool hdr = false;
    IDXGIOutput6* out6 = nullptr;
    if (SUCCEEDED(out->QueryInterface(IID_PPV_ARGS(&out6))) && out6) {
        DXGI_OUTPUT_DESC1 od1 = {};
        if (SUCCEEDED(out6->GetDesc1(&od1))) {
            hdr = (od1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
        }
        out6->Release();
    }
    out->Release();
    return hdr;
}

static DXGI_COLOR_SPACE_TYPE ResolveOutputColorSpace(
    DXGI_FORMAT outFmt, uint32_t gameCs, bool dispHdr, bool& outIsHdr)
{
    if (!dispHdr) {
        outIsHdr = false;
        return DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    }
    if (gameCs != 0xFFFFFFFFu) {
        if (gameCs == (uint32_t)DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) {
            outIsHdr = true;
            return DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
        }
        if (gameCs == (uint32_t)DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709) {
            outIsHdr = true;
            return DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
        }
        outIsHdr = false;
        return DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    }
    if (outFmt == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        outIsHdr = true;
        return DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
    }
    outIsHdr = false;
    return DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
}

static IDXGIAdapter1* PickWorkerAdapter(IDXGIFactory6* fac, uint32_t gameLuidLow) {
    IDXGIAdapter1* byExactLuid  = nullptr;
    IDXGIAdapter1* bySubsysDiff = nullptr;
    IDXGIAdapter1* byOutputDiff = nullptr;
    IDXGIAdapter1* byAnyDiff    = nullptr;
    IDXGIAdapter1* bySubsysAny  = nullptr;
    IDXGIAdapter1* byOutputAny  = nullptr;

    for (UINT i = 0; ; ++i) {
        IDXGIAdapter1* ad = nullptr;
        if (fac->EnumAdapters1(i, &ad) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 d = {};
        ad->GetDesc1(&d);
        if ((d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0 && d.VendorId == 0x10DE) {
            bool isDiff = (gameLuidLow == 0 || d.AdapterLuid.LowPart != gameLuidLow);
            bool hasOut = false;
            IDXGIOutput* out = nullptr;
            if (SUCCEEDED(ad->EnumOutputs(0, &out)) && out) { hasOut = true; out->Release(); }

            if (!byExactLuid && g_cfg.workerGpuLuidLow != 0 && d.AdapterLuid.LowPart == g_cfg.workerGpuLuidLow && isDiff) {
                byExactLuid = ad; byExactLuid->AddRef();
            }
            if (!bySubsysDiff && g_cfg.workerGpuSubsys != 0 && d.SubSysId == g_cfg.workerGpuSubsys && isDiff) {
                bySubsysDiff = ad; bySubsysDiff->AddRef();
            }
            if (!byOutputDiff && hasOut && isDiff) {
                byOutputDiff = ad; byOutputDiff->AddRef();
            }
            if (!byAnyDiff && isDiff) {
                byAnyDiff = ad; byAnyDiff->AddRef();
            }
            if (!bySubsysAny && g_cfg.workerGpuSubsys != 0 && d.SubSysId == g_cfg.workerGpuSubsys) {
                bySubsysAny = ad; bySubsysAny->AddRef();
            }
            if (!byOutputAny && hasOut) {
                byOutputAny = ad; byOutputAny->AddRef();
            }
        }
        ad->Release();
    }
    IDXGIAdapter1* picks[] = { byExactLuid, bySubsysDiff, byOutputDiff, byAnyDiff, bySubsysAny, byOutputAny };
    IDXGIAdapter1* chosen = nullptr;
    for (IDXGIAdapter1* p : picks) {
        if (p && !chosen) chosen = p;
        else if (p) p->Release();
    }
    return chosen;
}

static bool IsBridgeDashboardPid(DWORD pid) {
    if (pid == 0) return false;
    static DWORD s_lastFgPid = 0;
    static bool s_lastIsDash = false;
    if (pid == s_lastFgPid) return s_lastIsDash;

    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    bool match = false;
    if (hProc) {
        wchar_t img[MAX_PATH] = {};
        DWORD cap = MAX_PATH;
        if (QueryFullProcessImageNameW(hProc, 0, img, &cap) && cap > 0) {
            const wchar_t* base = wcsrchr(img, L'\\');
            base = base ? (base + 1) : img;
            match = (_wcsicmp(base, L"DualGPU-Bridge.exe") == 0);
        }
        CloseHandle(hProc);
    }
    s_lastFgPid = pid;
    s_lastIsDash = match;
    return match;
}

static LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_NCHITTEST:
            return HTTRANSPARENT;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_HOTKEY:
            switch (wp) {
                case 1: // Ctrl+Alt+F10: Arm / Disarm
                    g_armed = !g_armed.load();
                    g_forceResetNext = true;
                    g_forceSyncNow = true;
                    if (g_armed.load()) TriggerToast(L"Bridge: ARMED", 0x76E000);
                    Log("Hotkey Ctrl+Alt+F10 -> armed=%d", g_armed.load() ? 1 : 0);
                    break;
                case 2: // Ctrl+Alt+F6: Hide / Show overlay
                    g_overlayVisible = !g_overlayVisible.load();
                    g_forceSyncNow = true;
                    if (g_overlayVisible.load()) TriggerToast(L"Overlay: VISIBLE", 0x38BDF8);
                    Log("Hotkey Ctrl+Alt+F6 -> visible=%d", g_overlayVisible.load() ? 1 : 0);
                    break;
                case 3: // Ctrl+Alt+F7: Cycle View Mode (auto-arms straight into Split if disarmed)
                    if (!g_armed.load()) {
                        g_armed = true;
                        g_viewMode = 1;
                        g_forceResetNext = true;
                    } else {
                        g_viewMode = (g_viewMode.load() + 1) % 3;
                    }
                    g_forceSyncNow = true;
                    {
                        int vm = g_viewMode.load();
                        TriggerToast(vm == 0 ? L"View: DLSS 5 + FG" : (vm == 1 ? L"View: SPLIT COMPARE" : L"View: RAW INPUT"),
                            vm == 0 ? 0x76E000 : (vm == 1 ? 0x38BDF8 : 0xFBBF24));
                    }
                    Log("Hotkey Ctrl+Alt+F7 -> armed=%d viewMode=%d (0=DLSS5+FG,1=Split,2=Input)", g_armed.load() ? 1 : 0, g_viewMode.load());
                    break;
                case 4: // Ctrl+Alt+F8: Toggle Full-FP8 / Light-FP8
                    g_cfg.preset = (g_cfg.preset == 1) ? 2 : 1;
                    g_needRebuildFeature = true;
                    TriggerToast(g_cfg.preset == 1 ? L"DLSS 5: Full-FP8" : L"DLSS 5: Light-FP8", 0x76E000);
                    Log("Hotkey Ctrl+Alt+F8 -> preset=%d (1=Full-FP8,2=Light-FP8)", g_cfg.preset);
                    break;
                case 5: // Ctrl+Alt+F9: Intensity down
                    g_cfg.intensity = std::max(0.0f, g_cfg.intensity - 0.05f);
                    { wchar_t tb[64]; swprintf_s(tb, L"DLSS 5 Intensity: %.2f", g_cfg.intensity); TriggerToast(tb, 0x38BDF8); }
                    Log("Hotkey Ctrl+Alt+F9 -> intensity=%.2f", g_cfg.intensity);
                    break;
                case 6: // Ctrl+Alt+F11: Intensity up
                    g_cfg.intensity = std::min(2.0f, g_cfg.intensity + 0.05f);
                    { wchar_t tb[64]; swprintf_s(tb, L"DLSS 5 Intensity: %.2f", g_cfg.intensity); TriggerToast(tb, 0x38BDF8); }
                    Log("Hotkey Ctrl+Alt+F11 -> intensity=%.2f", g_cfg.intensity);
                    break;
                case 7: // Ctrl+Alt+F12: Reload INI
                    {
                        int oldPreset = g_cfg.preset;
                        int oldNrPasses = g_cfg.nrPasses;
                        int oldNrPass2Preset = g_cfg.nrPass2Preset;
                        LoadConfig();
                        if (g_cfg.preset != oldPreset ||
                            g_cfg.nrPasses != oldNrPasses ||
                            (g_cfg.nrPasses >= 2 && g_cfg.nrPass2Preset != oldNrPass2Preset)) {
                            g_needRebuildFeature = true;
                            g_forceResetNext = true;
                        }
                        g_forceSyncNow = true;
                        TriggerToast(L"Config Reloaded (INI)", 0x38BDF8);
                        Log("Hotkey Ctrl+Alt+F12 -> INI reloaded");
                    }
                    break;
                case 8: // Ctrl+Alt+F5: Cycle FG 1x(Off) -> 2x -> 3x -> 4x
                    {
                        int cur = g_fgMultiLive.load();
                        int nxt = (cur >= 4) ? 1 : (cur + 1);
                        g_fgMultiLive.store(nxt);
                        g_forceResetNext = true;
                        g_forceSyncNow = true;
                        const wchar_t* msg = (nxt == 1) ? L"MFG: OFF (1x)" : ((nxt == 2) ? L"MFG: 2x" : ((nxt == 3) ? L"MFG: 3x" : L"MFG: 4x"));
                        TriggerToast(msg, (nxt == 1) ? 0x94A3B8 : 0x76E000);
                        Log("Hotkey Ctrl+Alt+F5 -> FGMulti=%dx (1=Off,2=2x,3=3x,4=4x)", nxt);
                    }
                    break;
                case 9: // Ctrl+Alt+F4: Flip FGInvertMV live
                    {
                        int nxt = g_fgInvertLive.load() ? 0 : 1;
                        g_fgInvertLive.store(nxt);
                        g_forceResetNext = true;
                        TriggerToast(nxt ? L"FG Invert MV: ON" : L"FG Invert MV: OFF", 0x38BDF8);
                        Log("Hotkey Ctrl+Alt+F4 -> FGInvertMV=%d", nxt);
                    }
                    break;
            }
            return 0;
        case WM_DESTROY:
            g_quit = true;
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static ID3D12Resource* CreateLocalTex2D(ID3D12Device* dev, uint32_t w, uint32_t h, DXGI_FORMAT fmt, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES initState) {
    D3D12_HEAP_PROPERTIES hp = {};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd = {};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = w;
    rd.Height = h;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = fmt;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    rd.Flags = flags;
    ID3D12Resource* res = nullptr;
    HRESULT hr = dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, initState, nullptr, IID_PPV_ARGS(&res));
    if (FAILED(hr) && (flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS)) {
        rd.Flags = flags & ~D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
        hr = dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, initState, nullptr, IID_PPV_ARGS(&res));
    }
    if (FAILED(hr)) {
        Log("ERROR: CreateCommittedResource %ux%u fmt=%u flags=0x%X hr=0x%08X", w, h, (unsigned)fmt, (unsigned)flags, (unsigned)hr);
        return nullptr;
    }
    return res;
}

// ---- Official RTSS Shared Memory v2 OSD Interface (RTSSSharedMemoryV2) ----
// Matches RTSS SDK Include/RTSSSharedMemory.h byte-for-byte.
struct RtssOsdEntry {
    char szOSD[256];
    char szOSDOwner[256];
    char szOSDEx[4096];
    BYTE buffer[262144];
    char szOSDEx2[32768];
};

struct RtssSharedMemHeader {
    DWORD dwSignature;     // 'RTSS'
    DWORD dwVersion;       // >= 0x00020000
    DWORD dwAppEntrySize;
    DWORD dwAppArrOffset;
    DWORD dwAppArrSize;
    DWORD dwOSDEntrySize;
    DWORD dwOSDArrOffset;
    DWORD dwOSDArrSize;
    DWORD dwOSDFrame;
    LONG  dwBusy;          // valid for v2.14+
};

static const char* kRtssOsdOwner = "DualGpuNeuralBridge";
static HANDLE g_hRtssMap = nullptr;
static RtssSharedMemHeader* g_pRtssMem = nullptr;
static char g_lastRtssText[1024] = {};

static bool RtssUpdateOsd(const char* text) {
    // Skip completely if text is identical -> ZERO unnecessary RTSS re-rasterization inside Present()!
    if (strcmp(g_lastRtssText, text) == 0) return true;

    if (!g_pRtssMem) {
        g_hRtssMap = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, "RTSSSharedMemoryV2");
        if (!g_hRtssMap) return false;
        g_pRtssMem = (RtssSharedMemHeader*)MapViewOfFile(g_hRtssMap, FILE_MAP_ALL_ACCESS, 0, 0, 0);
        if (!g_pRtssMem) { CloseHandle(g_hRtssMap); g_hRtssMap = nullptr; return false; }
    }

    RtssSharedMemHeader* pMem = g_pRtssMem;
    bool ok = false;
    if (pMem->dwSignature == 'RTSS' && pMem->dwVersion >= 0x00020000) {
        for (DWORD pass = 0; pass < 2 && !ok; ++pass) {
            for (DWORD i = 1; i < pMem->dwOSDArrSize; ++i) {
                auto* entry = (RtssOsdEntry*)((BYTE*)pMem + pMem->dwOSDArrOffset + i * pMem->dwOSDEntrySize);
                if (pass == 1 && entry->szOSDOwner[0] == '\0') {
                    strcpy_s(entry->szOSDOwner, sizeof(entry->szOSDOwner), kRtssOsdOwner);
                }
                if (strcmp(entry->szOSDOwner, kRtssOsdOwner) == 0) {
                    if (pMem->dwVersion >= 0x0002000e) {
                        // Non-blocking try-lock: NEVER stall the worker loop for RTSS!
                        if (_interlockedbittestandset(&pMem->dwBusy, 0) != 0) return false;
                        if (pMem->dwVersion >= 0x00020014) {
                            strncpy_s(entry->szOSDEx2, sizeof(entry->szOSDEx2), text, _TRUNCATE);
                        } else {
                            strncpy_s(entry->szOSDEx, sizeof(entry->szOSDEx), text, _TRUNCATE);
                        }
                        pMem->dwBusy = 0;
                    } else if (pMem->dwVersion >= 0x00020007) {
                        strncpy_s(entry->szOSDEx, sizeof(entry->szOSDEx), text, _TRUNCATE);
                    } else {
                        strncpy_s(entry->szOSD, sizeof(entry->szOSD), text, _TRUNCATE);
                    }
                    pMem->dwOSDFrame++;
                    strncpy_s(g_lastRtssText, sizeof(g_lastRtssText), text, _TRUNCATE);
                    ok = true;
                    break;
                }
            }
        }
    }
    return ok;
}

static void RtssReleaseOsd() {
    g_lastRtssText[0] = '\0';
    if (!g_pRtssMem) {
        g_hRtssMap = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, "RTSSSharedMemoryV2");
        if (g_hRtssMap) g_pRtssMem = (RtssSharedMemHeader*)MapViewOfFile(g_hRtssMap, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    }
    if (g_pRtssMem) {
        RtssSharedMemHeader* pMem = g_pRtssMem;
        if (pMem->dwSignature == 'RTSS' && pMem->dwVersion >= 0x00020000) {
            for (DWORD i = 1; i < pMem->dwOSDArrSize; ++i) {
                auto* entry = (RtssOsdEntry*)((BYTE*)pMem + pMem->dwOSDArrOffset + i * pMem->dwOSDEntrySize);
                if (strcmp(entry->szOSDOwner, kRtssOsdOwner) == 0) {
                    if (pMem->dwVersion >= 0x0002000e) {
                        DWORD t0 = GetTickCount();
                        while (_interlockedbittestandset(&pMem->dwBusy, 0)) {
                            if (GetTickCount() - t0 > 50) break;
                            Sleep(0);
                        }
                        entry->szOSD[0] = '\0';
                        entry->szOSDEx[0] = '\0';
                        if (pMem->dwVersion >= 0x00020014) entry->szOSDEx2[0] = '\0';
                        entry->szOSDOwner[0] = '\0';
                        pMem->dwBusy = 0;
                    } else {
                        entry->szOSD[0] = '\0';
                        if (pMem->dwVersion >= 0x00020007) entry->szOSDEx[0] = '\0';
                        entry->szOSDOwner[0] = '\0';
                    }
                    pMem->dwOSDFrame++;
                    break;
                }
            }
        }
        UnmapViewOfFile(g_pRtssMem);
        g_pRtssMem = nullptr;
    }
    if (g_hRtssMap) { CloseHandle(g_hRtssMap); g_hRtssMap = nullptr; }
}

static const char* InferDlssQualityLabel(uint32_t inW, uint32_t outW) {
    if (inW == 0 || outW == 0) return "Idle";
    float ratio = (float)inW / (float)outW;
    if (ratio >= 0.96f) return "DLAA";
    if (ratio >= 0.63f) return "Quality";
    if (ratio >= 0.54f) return "Balanced";
    if (ratio >= 0.45f) return "Perf";
    return "UltraPerf";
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
        if (r == WAIT_TIMEOUT && remMs <= 15) return false;
    }
}

static void WaitGpuQueue(ID3D12CommandQueue* q, CRITICAL_SECTION* qCs, ID3D12Fence* f, HANDLE ev, uint64_t& val) {
    val++;
    if (qCs) EnterCriticalSection(qCs);
    q->Signal(f, val);
    if (qCs) LeaveCriticalSection(qCs);
    WaitFenceTimeoutMs(f, val, ev, 2000);
}

static bool WaitFenceSafe(ID3D12Device* dev, ID3D12Fence* fence, uint64_t val, HANDLE ev, bool checkQuit = true) {
    if (!fence || val == 0 || fence->GetCompletedValue() >= val) return true;
    if (!ev) return false;
    ResetEvent(ev);
    if (FAILED(fence->SetEventOnCompletion(val, ev))) {
        return (fence->GetCompletedValue() >= val);
    }
    for (;;) {
        if (fence->GetCompletedValue() >= val) return true;
        if (checkQuit && g_quit.load()) return false;
        if (dev && FAILED(dev->GetDeviceRemovedReason())) return false;
        DWORD r = WaitForSingleObject(ev, 50);
        if (fence->GetCompletedValue() >= val) return true;
        if (r == WAIT_OBJECT_0) {
            ResetEvent(ev);
            if (FAILED(fence->SetEventOnCompletion(val, ev))) {
                return (fence->GetCompletedValue() >= val);
            }
        }
    }
}

// ---- Dedicated Precision Presenter Thread (Zero lock contention with DLSS 5 + DLSS-G!) ----
struct PresentJob {
    uint32_t setIdx;
    uint32_t genCount;     // 0=no FG, 1=2x, 2=3x, 3=4x
    uint64_t readyFence;
    double   intervalMs;
    int      viewMode;     // 0=DLSS5(+FG), 1=Split, 2=Input
    int64_t  publishQpc;   // Process A Present() entry QPC for true bridge added-latency measurement
    uint64_t frameId;      // Shared ring frameId for consumedFrameId backpressure
    bool     valid;
};

static std::atomic<int> g_bridgeLatMsX10{0};    // Smoothed total bridge added latency (ms * 10)
static std::atomic<int> g_bridgeGpuMsX10{0};    // Smoothed DMA + DLSS5 + MFG GPU latency (ms * 10)

struct PresenterState {
    ID3D12Device*         dev = nullptr;
    ID3D12CommandQueue*   presentQueue = nullptr; // Dedicated high-priority queue ONLY for SwapChain + 0.1ms copies!
    IDXGISwapChain3*      swapChain = nullptr;
    HANDLE                waitableSc = nullptr;
    BOOL                  allowTearing = FALSE;
    uint32_t              outW = 0, outH = 0;
    DXGI_FORMAT           outFmt = DXGI_FORMAT_R8G8B8A8_UNORM;
    bool                  isHdr = false;

    ID3D12Fence*          fgReadyFence = nullptr;
    ID3D12Resource*       texReal[kFgSets] = {};
    ID3D12Resource*       texColorSnap[kFgSets] = {};
    ID3D12Resource*       texGen[kFgSets][kMaxGen] = {};
    ID3D12Resource*       texSeam = nullptr;
    std::atomic<int>      setInUse[kFgSets];
    uint64_t              reuseAfter[kFgSets]{}; // published before setInUse goes to zero
    bool                  stageStats = false;
    bool                  lowDelay = false;
    bool                  eventDriven = false;

    CRITICAL_SECTION      jobCs;
    HANDLE                jobEv = nullptr;
    XProcSharedMemory*    shm = nullptr;
    PresentJob            fifo[2] = {};
    int                   fifoHead = 0;
    int                   fifoCount = 0;
    std::atomic<bool>     pauseReq{false};
    std::atomic<bool>     pausedAck{false};
    ID3D12Fence*          presFence = nullptr;
    HANDLE                presEv = nullptr;
    uint64_t              presFenceVal = 0;
};

static PresenterState g_pres;

static void SleepUntilQpc(LARGE_INTEGER target, LARGE_INTEGER freq, HANDLE hiResTimer) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    double remMs = (double)(target.QuadPart - now.QuadPart) * 1000.0 / (double)freq.QuadPart;
    if (remMs <= 0.0) return;

    if (hiResTimer) {
        if (remMs > 0.55) {
            double timerMs = remMs - 0.35;
            LARGE_INTEGER due;
            due.QuadPart = -(LONGLONG)(timerMs * 10000.0);
            if (due.QuadPart < 0 && SetWaitableTimer(hiResTimer, &due, 0, nullptr, nullptr, FALSE)) {
                WaitForSingleObject(hiResTimer, (DWORD)(timerMs + 50.0));
            }
        }
        for (;;) {
            QueryPerformanceCounter(&now);
            if (now.QuadPart >= target.QuadPart) break;
            YieldProcessor();
        }
    } else {
        for (;;) {
            QueryPerformanceCounter(&now);
            if (now.QuadPart >= target.QuadPart) break;
            double r = (double)(target.QuadPart - now.QuadPart) * 1000.0 / (double)freq.QuadPart;
            if (r > 2.5) {
                Sleep(1);
            } else {
                YieldProcessor();
            }
        }
    }
}

static inline void AdvanceMonotonicU64(volatile uint64_t* target, uint64_t val) {
    LONG64 cur = (LONG64)*target;
    while ((uint64_t)cur < val) {
        LONG64 prev = InterlockedCompareExchange64((volatile LONG64*)target, (LONG64)val, cur);
        if (prev == cur) break;
        cur = prev;
    }
}

static DWORD WINAPI PresenterThreadProc(LPVOID) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    timeBeginPeriod(1);

    ID3D12CommandAllocator* pAllocs[kScBufs] = {};
    for (uint32_t i = 0; i < kScBufs; ++i) {
        g_pres.dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&pAllocs[i]));
    }
    ID3D12GraphicsCommandList* pCl = nullptr;
    g_pres.dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, pAllocs[0], nullptr, IID_PPV_ARGS(&pCl));
    pCl->Close();

    ID3D12Fence* pFence = nullptr;
    g_pres.dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&pFence));
    HANDLE pFenceEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE readyEv  = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE hiResTimer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    uint64_t pFenceVal = 0;
    GpuStageTime<kScBufs> presentTime;
    if (g_pres.stageStats) presentTime.init(g_pres.dev, g_pres.presentQueue);
    uint64_t pAllocVal[kScBufs] = {};
    uint32_t pCursor = 0;

    LARGE_INTEGER freq = {}, lastStatTick = {}, lastPresentTick = {}, nextDeadline = {};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&lastStatTick);

    uint64_t statPresents = 0, statGen = 0, statReal = 0;
    double p2pSum = 0.0, p2pSqSum = 0.0, p2pMax = 0.0;
    double g2rSum = 0.0, r2gSum = 0.0;
    uint64_t g2rCount = 0, r2gCount = 0;
    bool lastPresentWasGen = false, hasLastPresent = false;
    uint64_t latCount = 0;
    double latTotalSum = 0.0, latGpuSum = 0.0, latTotalMax = 0.0;
    double latTotalEma = 0.0, latGpuEma = 0.0;
    double popSum = 0.0, fgWaitSum = 0.0, fifoQSum = 0.0;
    uint64_t popCount = 0;
    double scWaitSum = 0.0;
    uint64_t scWaitCount = 0;

    // On-demand GDI->UploadBuffer Toast state (0 overhead when inactive!)
    constexpr uint32_t kMaxToastW = 440, kMaxToastH = 52;
    ID3D12Resource* toastUpload = nullptr;
    uint32_t toastBakedSeq = 0;
    uint32_t toastBakedW = 0, toastBakedH = 0, toastBakedPitch = 0;
    DXGI_FORMAT toastBakedFmt = DXGI_FORMAT_UNKNOWN;
    bool toastBakedHdr = false;
    bool toastReady = false;

    auto ensureToastBaked = [&](LARGE_INTEGER nowQpc) -> bool {
        if (g_headlessTestLive.load(std::memory_order_acquire)) return false;
        int64_t expQpc = g_toastExpireQpc.load(std::memory_order_acquire);
        if (expQpc == 0 || nowQpc.QuadPart >= expQpc) return false;

        uint32_t curSeq = g_toastSeq.load(std::memory_order_relaxed);
        uint32_t curW = g_pres.outW, curH = g_pres.outH;
        DXGI_FORMAT curFmt = g_pres.outFmt;
        bool curHdr = g_pres.isHdr;
        uint32_t tw = (curW >= 2560) ? 440u : 340u;
        uint32_t th = (curW >= 2560) ? 52u : 42u;
        if (curW < tw + 48 || curH < th + 48) return false;

        if (!toastReady || curSeq != toastBakedSeq || tw != toastBakedW || th != toastBakedH ||
            curFmt != toastBakedFmt || curHdr != toastBakedHdr) {
            if (!toastUpload) {
                uint32_t maxPitch = AlignUp(kMaxToastW * 8u, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
                D3D12_HEAP_PROPERTIES uhp = {}; uhp.Type = D3D12_HEAP_TYPE_UPLOAD;
                D3D12_RESOURCE_DESC urd = {}; urd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
                urd.Width = (uint64_t)maxPitch * kMaxToastH; urd.Height = 1; urd.DepthOrArraySize = 1;
                urd.MipLevels = 1; urd.SampleDesc.Count = 1; urd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
                if (FAILED(g_pres.dev->CreateCommittedResource(&uhp, D3D12_HEAP_FLAG_NONE, &urd,
                        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&toastUpload))) || !toastUpload) {
                    return false;
                }
            }
            if (!WaitFenceSafe(g_pres.dev, pFence, pFenceVal, pFenceEv)) {
                return false;
            }

            wchar_t textBuf[128] = {};
            uint32_t accent = 0x38BDF8;
            EnterCriticalSection(&g_toastCs);
            wcsncpy_s(textBuf, g_toastText, _TRUNCATE);
            accent = g_toastAccentRgb;
            curSeq = g_toastSeq.load(std::memory_order_relaxed);
            LeaveCriticalSection(&g_toastCs);

            BITMAPINFO bmi = {};
            bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bmi.bmiHeader.biWidth = (LONG)tw;
            bmi.bmiHeader.biHeight = -(LONG)th;
            bmi.bmiHeader.biPlanes = 1;
            bmi.bmiHeader.biBitCount = 32;
            bmi.bmiHeader.biCompression = BI_RGB;
            void* dibBits = nullptr;
            HDC hdc = CreateCompatibleDC(nullptr);
            HBITMAP hbm = hdc ? CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0) : nullptr;
            if (!hbm || !dibBits) {
                if (hbm) DeleteObject(hbm);
                if (hdc) DeleteDC(hdc);
                return false;
            }
            HGDIOBJ oldBm = SelectObject(hdc, hbm);
            RECT fullR = { 0, 0, (LONG)tw, (LONG)th };
            HBRUSH bgBr = CreateSolidBrush(RGB(15, 23, 42));
            FillRect(hdc, &fullR, bgBr);
            DeleteObject(bgBr);
            HBRUSH brdBr = CreateSolidBrush(RGB(51, 65, 85));
            FrameRect(hdc, &fullR, brdBr);
            DeleteObject(brdBr);
            RECT accR = { 1, 1, 6, (LONG)th - 1 };
            HBRUSH accBr = CreateSolidBrush(RGB((accent >> 16) & 0xFF, (accent >> 8) & 0xFF, accent & 0xFF));
            FillRect(hdc, &accR, accBr);
            DeleteObject(accBr);

            int fontPx = (curW >= 2560) ? 22 : 18;
            HFONT hFont = CreateFontW(-fontPx, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            HGDIOBJ oldFont = SelectObject(hdc, hFont);
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, RGB(248, 250, 252));
            RECT txtR = { 18, 0, (LONG)tw - 12, (LONG)th };
            DrawTextW(hdc, textBuf, -1, &txtR, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            GdiFlush();

            uint32_t bpp = BytesPerPixel(curFmt);
            if (bpp == 0) bpp = 4;
            uint32_t tPitch = AlignUp(tw * bpp, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
            uint8_t* mapped = nullptr;
            if (SUCCEEDED(toastUpload->Map(0, nullptr, (void**)&mapped)) && mapped) {
                const uint8_t* srcRow = (const uint8_t*)dibBits;
                for (uint32_t y = 0; y < th; ++y) {
                    const uint8_t* sp = srcRow + (size_t)y * tw * 4;
                    uint8_t* dp = mapped + (size_t)y * tPitch;
                    if (curFmt == DXGI_FORMAT_R16G16B16A16_FLOAT) {
                        float scale = curHdr ? 2.5f : 1.0f; // 200 nit in scRGB (80 * 2.5)
                        uint16_t* d16 = (uint16_t*)dp;
                        for (uint32_t x = 0; x < tw; ++x) {
                            float b = SrgbToLinear(sp[x * 4 + 0]) * scale;
                            float g = SrgbToLinear(sp[x * 4 + 1]) * scale;
                            float r = SrgbToLinear(sp[x * 4 + 2]) * scale;
                            d16[x * 4 + 0] = FloatToHalf(r);
                            d16[x * 4 + 1] = FloatToHalf(g);
                            d16[x * 4 + 2] = FloatToHalf(b);
                            d16[x * 4 + 3] = 0x3C00; // 1.0
                        }
                    } else if (curFmt == DXGI_FORMAT_R10G10B10A2_UNORM) {
                        uint32_t* d32 = (uint32_t*)dp;
                        for (uint32_t x = 0; x < tw; ++x) {
                            uint8_t b8 = sp[x * 4 + 0], g8 = sp[x * 4 + 1], r8 = sp[x * 4 + 2];
                            uint32_t r10, g10, b10;
                            if (curHdr) {
                                float rL = SrgbToLinear(r8), gL = SrgbToLinear(g8), bL = SrgbToLinear(b8);
                                float r20 = 0.627404f * rL + 0.329283f * gL + 0.043313f * bL;
                                float g20 = 0.069097f * rL + 0.919540f * gL + 0.011362f * bL;
                                float b20 = 0.016391f * rL + 0.088013f * gL + 0.895595f * bL;
                                r10 = LinearToPq10(r20 * 0.02f); // 200 nit / 10000
                                g10 = LinearToPq10(g20 * 0.02f);
                                b10 = LinearToPq10(b20 * 0.02f);
                            } else {
                                r10 = ((uint32_t)r8 * 1023u + 127u) / 255u;
                                g10 = ((uint32_t)g8 * 1023u + 127u) / 255u;
                                b10 = ((uint32_t)b8 * 1023u + 127u) / 255u;
                            }
                            d32[x] = (3u << 30) | (b10 << 20) | (g10 << 10) | r10;
                        }
                    } else {
                        for (uint32_t x = 0; x < tw; ++x) {
                            dp[x * 4 + 0] = sp[x * 4 + 2];
                            dp[x * 4 + 1] = sp[x * 4 + 1];
                            dp[x * 4 + 2] = sp[x * 4 + 0];
                            dp[x * 4 + 3] = 255;
                        }
                    }
                }
                toastUpload->Unmap(0, nullptr);
                toastBakedSeq = curSeq;
                toastBakedW = tw; toastBakedH = th; toastBakedPitch = tPitch;
                toastBakedFmt = curFmt; toastBakedHdr = curHdr;
                toastReady = true;
            }
            SelectObject(hdc, oldFont); DeleteObject(hFont);
            SelectObject(hdc, oldBm);   DeleteObject(hbm);
            DeleteDC(hdc);
        }
        return toastReady;
    };

    auto presentOneTexture = [&](ID3D12Resource* srcTex, ID3D12Resource* splitLeftTex, bool isSplit, bool isGen, int curVsync, int64_t jobPubQpc, double jobGpuMs, double jobPopMs, double jobFgWaitMs, int jobQBefore) {
        uint32_t aIdx = pCursor % kScBufs;
        pCursor++;
        if (!WaitFenceSafe(g_pres.dev, pFence, pAllocVal[aIdx], pFenceEv)) return;

        UINT bbIdx = g_pres.swapChain->GetCurrentBackBufferIndex();
        ID3D12Resource* bb = nullptr;
        if (FAILED(g_pres.swapChain->GetBuffer(bbIdx, IID_PPV_ARGS(&bb))) || !bb) return;

        pAllocs[aIdx]->Reset();
        pCl->Reset(pAllocs[aIdx], nullptr);
        presentTime.begin(pCl, aIdx);

        D3D12_RESOURCE_BARRIER b1 = {};
        b1.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b1.Transition.pResource = bb;
        b1.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b1.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        b1.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_DEST;
        pCl->ResourceBarrier(1, &b1);

        if (isSplit && splitLeftTex) {
            uint32_t halfW = g_pres.outW / 2;
            D3D12_TEXTURE_COPY_LOCATION dst  = { bb, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
            D3D12_TEXTURE_COPY_LOCATION srcL = { splitLeftTex, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
            D3D12_TEXTURE_COPY_LOCATION srcR = { srcTex, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
            D3D12_BOX boxL = { 0, 0, 0, halfW, g_pres.outH, 1 };
            D3D12_BOX boxR = { halfW, 0, 0, g_pres.outW, g_pres.outH, 1 };
            pCl->CopyTextureRegion(&dst, 0, 0, 0, &srcL, &boxL);
            pCl->CopyTextureRegion(&dst, halfW, 0, 0, &srcR, &boxR);
            if (g_pres.texSeam) {
                D3D12_TEXTURE_COPY_LOCATION srcS = { g_pres.texSeam, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
                pCl->CopyTextureRegion(&dst, halfW - 2, 0, 0, &srcS, nullptr);
            }
        } else {
            pCl->CopyResource(bb, srcTex);
        }

        LARGE_INTEGER toastNow = {};
        QueryPerformanceCounter(&toastNow);
        if (ensureToastBaked(toastNow)) {
            uint32_t toastX = (g_pres.outW > toastBakedW + 32u) ? (g_pres.outW - toastBakedW - 32u) : 0u;
            uint32_t toastY = 32u;
            if (toastX + toastBakedW <= g_pres.outW && toastY + toastBakedH <= g_pres.outH) {
                D3D12_TEXTURE_COPY_LOCATION tDst = { bb, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
                D3D12_TEXTURE_COPY_LOCATION tSrc = {};
                tSrc.pResource = toastUpload;
                tSrc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                tSrc.PlacedFootprint.Offset = 0;
                tSrc.PlacedFootprint.Footprint = { toastBakedFmt, toastBakedW, toastBakedH, 1, toastBakedPitch };
                D3D12_BOX tBox = { 0, 0, 0, toastBakedW, toastBakedH, 1 };
                pCl->CopyTextureRegion(&tDst, toastX, toastY, 0, &tSrc, &tBox);
            }
        }

        D3D12_RESOURCE_BARRIER b2 = b1;
        b2.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        b2.Transition.StateAfter  = D3D12_RESOURCE_STATE_PRESENT;
        pCl->ResourceBarrier(1, &b2);

        presentTime.end(pCl, aIdx);
        pCl->Close();
        ID3D12CommandList* lists[] = { pCl };

        UINT syncInt = curVsync ? 1 : 0;
        UINT pFlags  = (!curVsync && g_pres.allowTearing) ? DXGI_PRESENT_ALLOW_TEARING : 0;

        g_pres.presentQueue->ExecuteCommandLists(1, lists);
        presentTime.submitted(aIdx);
        g_pres.swapChain->Present(syncInt, pFlags);
        pFenceVal++;
        g_pres.presentQueue->Signal(pFence, pFenceVal);

        pAllocVal[aIdx] = pFenceVal;
        bb->Release();

        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        if (lastPresentTick.QuadPart > 0) {
            double dt = (double)(now.QuadPart - lastPresentTick.QuadPart) * 1000.0 / (double)freq.QuadPart;
            if (dt < 200.0) {
                p2pSum += dt;
                p2pSqSum += dt * dt;
                if (dt > p2pMax) p2pMax = dt;
                if (hasLastPresent) {
                    if (lastPresentWasGen && !isGen) { g2rSum += dt; g2rCount++; }
                    else if (!lastPresentWasGen && isGen) { r2gSum += dt; r2gCount++; }
                }
            }
        }
        lastPresentWasGen = isGen;
        hasLastPresent = true;
        lastPresentTick = now;
        statPresents++;
        if (isGen) {
            statGen++;
        } else {
            statReal++;
            if (jobPopMs >= 0.0 && jobPopMs < 500.0) {
                popSum += jobPopMs;
                fgWaitSum += jobFgWaitMs;
                fifoQSum += (double)jobQBefore;
                popCount++;
            }
            if (jobPubQpc > 0 && now.QuadPart > jobPubQpc) {
                double totMs = (double)(now.QuadPart - jobPubQpc) * 1000.0 / (double)freq.QuadPart;
                if (totMs >= 0.0 && totMs < 500.0) {
                    latTotalSum += totMs;
                    if (jobGpuMs >= 0.0 && jobGpuMs < 500.0) latGpuSum += jobGpuMs;
                    if (totMs > latTotalMax) latTotalMax = totMs;
                    latCount++;
                    latTotalEma = (latTotalEma <= 0.0) ? totMs : (latTotalEma * 0.90 + totMs * 0.10);
                    if (jobGpuMs >= 0.0 && jobGpuMs < 500.0)
                        latGpuEma = (latGpuEma <= 0.0) ? jobGpuMs : (latGpuEma * 0.90 + jobGpuMs * 0.10);
                    g_bridgeLatMsX10.store((int)(latTotalEma * 10.0 + 0.5));
                    g_bridgeGpuMsX10.store((int)(latGpuEma * 10.0 + 0.5));
                }
            }
        }

        double sec = (double)(now.QuadPart - lastStatTick.QuadPart) / (double)freq.QuadPart;
        if (sec >= 5.0 && statPresents > 0) {
            double fps = (double)statPresents / sec;
            double mean = p2pSum / (double)statPresents;
            double var = std::max(0.0, (p2pSqSum / (double)statPresents) - mean * mean);
            double sd = sqrt(var);
            double avgLat = latCount ? (latTotalSum / (double)latCount) : 0.0;
            double avgGpu = latCount ? (latGpuSum / (double)latCount) : 0.0;
            double avgG2r = g2rCount ? (g2rSum / (double)g2rCount) : 0.0;
            double avgR2g = r2gCount ? (r2gSum / (double)r2gCount) : 0.0;
            double avgPop = popCount ? (popSum / (double)popCount) : 0.0;
            double avgFgW = popCount ? (fgWaitSum / (double)popCount) : 0.0;
            double avgScW = scWaitCount ? (scWaitSum / (double)scWaitCount) : 0.0;
            double avgQ   = popCount ? (fifoQSum / (double)popCount) : 0.0;
            Log("PRESENT: %.1f fps | p2p=%.2f ms (sd=%.2f max=%.2f) | bridgeLat=+%.1fms (gpu=%.1fms max=%.1fms) | gen=%llu real=%llu | FG=%dx vsync=%d | g2r=%.2f/r2g=%.2f | pop=%.1f fgW=%.1f scW=%.2f q=%.2f",
                fps, mean, sd, p2pMax, avgLat, avgGpu, latTotalMax,
                (unsigned long long)statGen, (unsigned long long)statReal,
                g_fgMultiLive.load(), curVsync,
                avgG2r, avgR2g, avgPop, avgFgW, avgScW, avgQ);
            if (g_pres.shm) {
                g_pres.shm->live.presentFps  = (float)fps;
                g_pres.shm->live.bridgeLatMs = (float)avgLat;
                g_pres.shm->live.gpuLatMs    = (float)avgGpu;
            }
            if (g_pres.stageStats) {
                Log("GPU-STAGE ms: presentCopy=%.3f samples=%u", presentTime.ms(), presentTime.count());
                presentTime.resetStats();
            }
            statPresents = statGen = statReal = 0;
            p2pSum = p2pSqSum = p2pMax = 0.0;
            g2rSum = r2gSum = 0.0; g2rCount = r2gCount = 0;
            latCount = 0; latTotalSum = latGpuSum = latTotalMax = 0.0;
            popSum = fgWaitSum = fifoQSum = 0.0; popCount = 0;
            scWaitSum = 0.0; scWaitCount = 0;
            lastStatTick = now;
        }
    };

    while (!g_quit.load()) {
        if (g_pres.pauseReq.load()) {
            g_pres.pausedAck.store(true);
            Sleep(1);
            continue;
        }
        g_pres.pausedAck.store(false);

        PresentJob job = {};
        int backlog = 0;
        int qBefore = 0;
        EnterCriticalSection(&g_pres.jobCs);
        if (g_pres.fifoCount > 0) {
            qBefore = g_pres.fifoCount;
            job = g_pres.fifo[g_pres.fifoHead];
            g_pres.fifo[g_pres.fifoHead].valid = false;
            g_pres.fifoHead = (g_pres.fifoHead + 1) % 2;
            g_pres.fifoCount--;
            backlog = g_pres.fifoCount;
        }
        LeaveCriticalSection(&g_pres.jobCs);

        if (!job.valid) {
            WaitForSingleObject(g_pres.jobEv, 8);
            continue;
        }

        LARGE_INTEGER popTick = {};
        QueryPerformanceCounter(&popTick);
        if (!WaitFenceSafe(g_pres.dev, g_pres.fgReadyFence, job.readyFence, readyEv)) {
            g_pres.setInUse[job.setIdx].store(0);
            break;
        }
        if (g_pres.shm && job.frameId > 0) {
            AdvanceMonotonicU64(&g_pres.shm->consumedFrameId, job.frameId);
        }
        LARGE_INTEGER gpuDoneTick = {};
        QueryPerformanceCounter(&gpuDoneTick);
        double jobGpuMs = (job.publishQpc > 0 && gpuDoneTick.QuadPart > job.publishQpc)
            ? ((double)(gpuDoneTick.QuadPart - job.publishQpc) * 1000.0 / (double)freq.QuadPart) : -1.0;
        double jobPopMs = (job.publishQpc > 0 && popTick.QuadPart > job.publishQpc)
            ? ((double)(popTick.QuadPart - job.publishQpc) * 1000.0 / (double)freq.QuadPart) : -1.0;
        double jobFgWaitMs = (gpuDoneTick.QuadPart >= popTick.QuadPart)
            ? ((double)(gpuDoneTick.QuadPart - popTick.QuadPart) * 1000.0 / (double)freq.QuadPart) : 0.0;

        const int curVsync = g_vsyncLive.load(std::memory_order_acquire);
        const float curRefreshHz = g_refreshLimitHzLive.load(std::memory_order_acquire);

        uint32_t s = job.setIdx;
        uint32_t totalN = 1 + job.genCount;
        double stepMs = 0.0;
        if (job.genCount == 0) {
            if (curRefreshHz > 0.0f) {
                double effLimit = (curRefreshHz > 10.0f) ? (double)curRefreshHz : 10.0;
                stepMs = 1000.0 / effLimit;
            }
        } else {
            double baseStepMs = job.intervalMs / (double)totalN;
            stepMs = baseStepMs;
            if (curRefreshHz > 0.0f) {
                double effLimit = (curRefreshHz > 10.0f) ? (double)curRefreshHz : 10.0;
                double minStepMs = 1000.0 / effLimit;
                stepMs = std::max(minStepMs, baseStepMs);
                if (backlog > 0 && baseStepMs > minStepMs) {
                    stepMs = std::max(minStepMs, baseStepMs * 0.88);
                }
            } else if (backlog > 0) {
                // Unlimited mode: still pace generated frames evenly, drain backlog without bursting
                stepMs = baseStepMs * 0.88;
            }
        }
        // Uncapped 2x only: recover a fraction of a late deadline, instead of
        // carrying the entire delay to both the real and next generated frame.
        const bool catchUp = g_pres.lowDelay && !curVsync && curRefreshHz <= 0.0f &&
            job.genCount == 1 && job.viewMode == 0;
        if (catchUp && g_pres.eventDriven) {
            // An almost-complete job at dequeue means the presenter has
            // already used up its overlap with inference. Recover before
            // the next result is ready and the three texture sets fill.
            const bool late = jobFgWaitMs < job.intervalMs * 0.18;
            if (late) stepMs = job.intervalMs * 0.41;
            else if (backlog) stepMs = job.intervalMs * 0.455;
        }
        LONGLONG stepTicks = (LONGLONG)(stepMs * (double)freq.QuadPart / 1000.0);

        if (stepTicks > 0) {
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            if (nextDeadline.QuadPart == 0 ||
                now.QuadPart - nextDeadline.QuadPart > stepTicks * 2 ||
                nextDeadline.QuadPart - now.QuadPart > stepTicks * 2 ||
                (!catchUp && now.QuadPart > nextDeadline.QuadPart)) {
                nextDeadline = now;
            }
        }

        for (uint32_t k = 0; k < totalN; ++k) {
            if (g_quit.load() || g_pres.pauseReq.load()) break;
            if (g_pres.waitableSc) {
                LARGE_INTEGER scT0 = {}, scT1 = {};
                QueryPerformanceCounter(&scT0);
                WaitForSingleObject(g_pres.waitableSc, 50);
                QueryPerformanceCounter(&scT1);
                scWaitSum += (double)(scT1.QuadPart - scT0.QuadPart) * 1000.0 / (double)freq.QuadPart;
                scWaitCount++;
            }
            if (!curVsync && (job.genCount > 0 || curRefreshHz > 0.0f)) {
                LARGE_INTEGER preSleepNow;
                QueryPerformanceCounter(&preSleepNow);
                const LONGLONG recovery = catchUp && !backlog ?
                    stepTicks / (g_pres.eventDriven ? 12 : 8) : 0;
                if (preSleepNow.QuadPart - nextDeadline.QuadPart > recovery)
                    nextDeadline.QuadPart = preSleepNow.QuadPart - recovery;
                SleepUntilQpc(nextDeadline, freq, hiResTimer);
                LARGE_INTEGER afterSleep;
                QueryPerformanceCounter(&afterSleep);
                nextDeadline.QuadPart += stepTicks;
                if (afterSleep.QuadPart - nextDeadline.QuadPart > 0) {
                    // Only re-anchor if we actually fell more than a full step behind
                    nextDeadline.QuadPart = afterSleep.QuadPart + stepTicks;
                }
            } else {
                nextDeadline.QuadPart = 0;
            }
            if (k < job.genCount) {
                presentOneTexture(g_pres.texGen[s][k], nullptr, false, true, curVsync, job.publishQpc, jobGpuMs, jobPopMs, jobFgWaitMs, qBefore);
            } else {
                if (job.viewMode == 2) {
                    presentOneTexture(g_pres.texColorSnap[s], nullptr, false, false, curVsync, job.publishQpc, jobGpuMs, jobPopMs, jobFgWaitMs, qBefore);
                } else {
                    presentOneTexture(g_pres.texReal[s], g_pres.texColorSnap[s], (job.viewMode == 1), false, curVsync, job.publishQpc, jobGpuMs, jobPopMs, jobFgWaitMs, qBefore);
                }
            }
        }

        // Retire this set on the GPU. The worker can choose a different free
        // set while the presenter starts waiting for the next FG result.
        if (catchUp && g_pres.presFence &&
            SUCCEEDED(g_pres.presentQueue->Signal(g_pres.presFence, g_pres.presFenceVal + 1))) {
            g_pres.reuseAfter[s] = ++g_pres.presFenceVal;
        } else {
            if (!WaitFenceSafe(g_pres.dev, pFence, pFenceVal, pFenceEv)) break;
            g_pres.reuseAfter[s] = 0;
        }
        g_pres.setInUse[s].store(0);
    }

    if (WaitFenceTimeoutMs(pFence, pFenceVal, pFenceEv, 1000)) presentTime.release();
    if (toastUpload) { toastUpload->Release(); toastUpload = nullptr; }
    if (hiResTimer) { CloseHandle(hiResTimer); hiResTimer = nullptr; }
    CloseHandle(pFenceEv);
    CloseHandle(readyEv);
    if (pFence) pFence->Release();
    if (pCl) pCl->Release();
    for (uint32_t i = 0; i < kScBufs; ++i) if (pAllocs[i]) pAllocs[i]->Release();
    timeEndPeriod(1);
    return 0;
}

// ============================================================================
// Dynamic NVML Dual-GPU Telemetry (zero SDK dependency, 5s heartbeat only)
// Logs real-time Power (W), VRAM (MiB), GPU Util (%), and Temp (C) for BOTH
// Game GPU and Worker GPU (DLSS 5 + MFG).
// ============================================================================
struct NvmlMonitor {
    struct PciInfo {
        char     busIdLegacy[16];
        uint32_t domain;
        uint32_t bus;
        uint32_t device;
        uint32_t pciDeviceId;
        uint32_t pciSubSystemId;
        char     busId[32];
        uint8_t  pad[64];
    };
    struct MemInfo {
        uint64_t total;
        uint64_t free;
        uint64_t used;
    };
    struct UtilRates {
        uint32_t gpu;
        uint32_t memory;
    };
    using FnInit       = int (*)(void);
    using FnShutdown   = int (*)(void);
    using FnGetCount   = int (*)(uint32_t*);
    using FnGetHandle  = int (*)(uint32_t, void**);
    using FnGetName    = int (*)(void*, char*, uint32_t);
    using FnGetPci     = int (*)(void*, PciInfo*);
    using FnGetPower   = int (*)(void*, uint32_t*);
    using FnGetMem     = int (*)(void*, MemInfo*);
    using FnGetUtil    = int (*)(void*, UtilRates*);
    using FnGetTemp    = int (*)(void*, uint32_t, uint32_t*);

    HMODULE     dll          = nullptr;
    bool        inited       = false;
    FnShutdown  pShutdown    = nullptr;
    FnGetPower  pGetPower    = nullptr;
    FnGetMem    pGetMem      = nullptr;
    FnGetUtil   pGetUtil     = nullptr;
    FnGetTemp   pGetTemp     = nullptr;
    void*       gameDev      = nullptr;
    void*       dlssDev      = nullptr;
    uint32_t    gameSubsys   = 0;
    uint32_t    dlssSubsys   = 0;
    uint32_t    gameBus      = 0;
    uint32_t    dlssBus      = 0;
    char        gameName[96] = {};
    char        dlssName[96] = {};

    bool Init(uint32_t workerSubsys, int workerBus = -1) {
        dll = LoadLibraryW(L"nvml.dll");
        if (!dll) dll = LoadLibraryW(L"C:\\Windows\\System32\\nvml.dll");
        if (!dll) return false;
        auto pInit      = (FnInit)GetProcAddress(dll, "nvmlInit_v2");
        pShutdown       = (FnShutdown)GetProcAddress(dll, "nvmlShutdown");
        auto pGetCount  = (FnGetCount)GetProcAddress(dll, "nvmlDeviceGetCount_v2");
        auto pGetHandle = (FnGetHandle)GetProcAddress(dll, "nvmlDeviceGetHandleByIndex_v2");
        auto pGetName   = (FnGetName)GetProcAddress(dll, "nvmlDeviceGetName");
        auto pGetPci    = (FnGetPci)GetProcAddress(dll, "nvmlDeviceGetPciInfo_v3");
        if (!pGetPci) pGetPci = (FnGetPci)GetProcAddress(dll, "nvmlDeviceGetPciInfo_v2");
        pGetPower       = (FnGetPower)GetProcAddress(dll, "nvmlDeviceGetPowerUsage");
        pGetMem         = (FnGetMem)GetProcAddress(dll, "nvmlDeviceGetMemoryInfo");
        pGetUtil        = (FnGetUtil)GetProcAddress(dll, "nvmlDeviceGetUtilizationRates");
        pGetTemp        = (FnGetTemp)GetProcAddress(dll, "nvmlDeviceGetTemperature");
        if (!pInit || !pGetCount || !pGetHandle || !pGetPci || !pGetPower || !pGetMem) return false;
        if (pInit() != 0) return false;
        inited = true;

        uint32_t count = 0;
        if (pGetCount(&count) != 0 || count == 0) return false;
        for (uint32_t i = 0; i < count; ++i) {
            void* dev = nullptr;
            if (pGetHandle(i, &dev) != 0 || !dev) continue;
            PciInfo pci = {};
            if (pGetPci(dev, &pci) != 0) continue;
            char name[96] = "NVIDIA GPU";
            if (pGetName) pGetName(dev, name, (uint32_t)sizeof(name));
            bool matchWorker = (workerBus >= 0) ? ((int)pci.bus == workerBus)
                             : (workerSubsys != 0 && pci.pciSubSystemId == workerSubsys);
            if (matchWorker && !dlssDev) {
                dlssDev = dev; dlssSubsys = pci.pciSubSystemId; dlssBus = pci.bus;
                strncpy_s(dlssName, name, _TRUNCATE);
            } else if (!gameDev) {
                gameDev = dev; gameSubsys = pci.pciSubSystemId; gameBus = pci.bus;
                strncpy_s(gameName, name, _TRUNCATE);
            } else if (!dlssDev) {
                dlssDev = dev; dlssSubsys = pci.pciSubSystemId; dlssBus = pci.bus;
                strncpy_s(dlssName, name, _TRUNCATE);
            }
        }
        return (gameDev != nullptr || dlssDev != nullptr);
    }

    bool FormatTelemetry(char* out, size_t outCap) const {
        if (!inited || (!gameDev && !dlssDev)) return false;
        auto sampleOne = [&](void* dev, double& pwrW, uint64_t& usedMb, uint64_t& totMb, uint32_t& util, uint32_t& temp) {
            pwrW = 0.0; usedMb = totMb = 0; util = temp = 0;
            if (!dev) return;
            uint32_t mw = 0;
            if (pGetPower && pGetPower(dev, &mw) == 0) pwrW = (double)mw / 1000.0;
            MemInfo mi = {};
            if (pGetMem && pGetMem(dev, &mi) == 0) { usedMb = mi.used >> 20; totMb = mi.total >> 20; }
            UtilRates ur = {};
            if (pGetUtil && pGetUtil(dev, &ur) == 0) util = ur.gpu;
            uint32_t tc = 0;
            if (pGetTemp && pGetTemp(dev, 0, &tc) == 0) temp = tc;
        };
        double gPwr = 0, dPwr = 0;
        uint64_t gUsed = 0, gTot = 0, dUsed = 0, dTot = 0;
        uint32_t gUtil = 0, gTemp = 0, dUtil = 0, dTemp = 0;
        sampleOne(gameDev, gPwr, gUsed, gTot, gUtil, gTemp);
        sampleOne(dlssDev, dPwr, dUsed, dTot, dUtil, dTemp);
        _snprintf_s(out, outCap, _TRUNCATE,
            "TELEM: GAME(bus=%u,subsys=0x%08X) pwr=%.1fW vram=%llu/%lluMiB util=%u%% temp=%uC | DLSS(bus=%u,subsys=0x%08X) pwr=%.1fW vram=%llu/%lluMiB util=%u%% temp=%uC",
            gameBus, gameSubsys, gPwr, (unsigned long long)gUsed, (unsigned long long)gTot, gUtil, gTemp,
            dlssBus, dlssSubsys, dPwr, (unsigned long long)dUsed, (unsigned long long)dTot, dUtil, dTemp);
        return true;
    }

    void Shutdown() {
        if (inited && pShutdown) pShutdown();
        inited = false;
        if (dll) { FreeLibrary(dll); dll = nullptr; }
    }
};
static NvmlMonitor g_nvml;

struct NvmlAsyncTelem {
    CRITICAL_SECTION cs;
    bool             csInit = false;
    HANDLE           stopEv = nullptr;
    HANDLE           thread = nullptr;
    bool             valid  = false;
    char             cached[512] = {};
};
static NvmlAsyncTelem g_nvmlAsync;

static DWORD WINAPI NvmlTelemThreadProc(LPVOID) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;) {
        char buf[512] = {};
        bool ok = g_nvml.FormatTelemetry(buf, sizeof(buf));
        EnterCriticalSection(&g_nvmlAsync.cs);
        if (ok) {
            strncpy_s(g_nvmlAsync.cached, buf, _TRUNCATE);
            g_nvmlAsync.valid = true;
        }
        LeaveCriticalSection(&g_nvmlAsync.cs);
        if (g_quit.load()) break;
        if (WaitForSingleObject(g_nvmlAsync.stopEv, 5000) == WAIT_OBJECT_0) break;
    }
    return 0;
}

static void StartNvmlTelemThread() {
    if (g_nvmlAsync.csInit) return;
    InitializeCriticalSection(&g_nvmlAsync.cs);
    g_nvmlAsync.csInit = true;
    g_nvmlAsync.stopEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (g_nvmlAsync.stopEv) {
        g_nvmlAsync.thread = CreateThread(nullptr, 0, NvmlTelemThreadProc, nullptr, 0, nullptr);
    }
}

static void StopNvmlTelemThread() {
    if (!g_nvmlAsync.csInit) return;
    if (g_nvmlAsync.stopEv) SetEvent(g_nvmlAsync.stopEv);
    if (g_nvmlAsync.thread) {
        WaitForSingleObject(g_nvmlAsync.thread, 2000);
        CloseHandle(g_nvmlAsync.thread);
        g_nvmlAsync.thread = nullptr;
    }
    if (g_nvmlAsync.stopEv) { CloseHandle(g_nvmlAsync.stopEv); g_nvmlAsync.stopEv = nullptr; }
    DeleteCriticalSection(&g_nvmlAsync.cs);
    g_nvmlAsync.csInit = false;
}

static bool SafeCallDlssgInit(
    PFN_Init_Ext pFgInit, PFN_Populate pFgPop,
    unsigned long long appId, const wchar_t* workDir, ID3D12Device* dev,
    const NVSDK_NGX_FeatureCommonInfo* info, NVSDK_NGX_Parameter* params,
    NVSDK_NGX_Result* outInitRes, NVSDK_NGX_Result* outPopRes, DWORD* outExcCode)
{
    *outInitRes = (NVSDK_NGX_Result)0;
    *outPopRes  = (NVSDK_NGX_Result)0;
    *outExcCode = 0;
    __try {
        *outInitRes = pFgInit(appId, workDir, dev, 0x0000015, info);
        *outPopRes  = pFgPop(params);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *outExcCode = GetExceptionCode();
        return false;
    }
}

static void BuildNgxSearchPaths(
    wchar_t (&snipDir)[MAX_PATH], wchar_t (&dlssgDir)[MAX_PATH],
    const wchar_t* paths[2], unsigned int* outCount)
{
    snipDir[0] = L'\0';
    dlssgDir[0] = L'\0';
    wcscpy_s(snipDir, g_cfg.snippetPath);
    if (wchar_t* s2 = wcsrchr(snipDir, L'\\')) *s2 = L'\0';
    wcscpy_s(dlssgDir, g_cfg.dlssgPath);
    if (wchar_t* s3 = wcsrchr(dlssgDir, L'\\')) *s3 = L'\0';

    if (dlssgDir[0] && _wcsicmp(snipDir, dlssgDir) != 0) {
        wchar_t probeNr[MAX_PATH] = {};
        swprintf_s(probeNr, L"%s\\nvngx_dlssnr.dll", dlssgDir);
        bool dlssgDirHasNr = (GetFileAttributesW(probeNr) != INVALID_FILE_ATTRIBUTES);
        if (!dlssgDirHasNr) {
            paths[0] = dlssgDir;
            paths[1] = snipDir;
        } else {
            paths[0] = snipDir;
            paths[1] = dlssgDir;
        }
        *outCount = 2u;
    } else {
        paths[0] = snipDir;
        paths[1] = L"";
        *outCount = 1u;
    }
}

static NVSDK_NGX_Result TryCreateDlssgFeature(
    PFN_CreateFeature pFgCreate, ID3D12CommandQueue* queue, CRITICAL_SECTION* queueCs,
    ID3D12Fence* fence, HANDLE ev, uint64_t& fenceVal,
    ID3D12CommandAllocator* alloc, ID3D12GraphicsCommandList* cl,
    NVSDK_NGX_Parameter* params,
    uint32_t outW, uint32_t outH, DXGI_FORMAT fmtArg,
    uint32_t intW, uint32_t intH, int hdrFlag, int depthInverted, int dynRes,
    void** outHandle)
{
    *outHandle = nullptr;
    alloc->Reset();
    cl->Reset(alloc, nullptr);
    params->Set("DLSSG.Width", outW);
    params->Set("DLSSG.Height", outH);
    params->Set("DLSSG.BackbufferFormat", (unsigned int)fmtArg);
    params->Set("DLSSG.InternalWidth", intW);
    params->Set("DLSSG.InternalHeight", intH);
    params->Set("DLSSG.ColorBuffersHDR", hdrFlag);
    params->Set("DLSSG.DepthInverted", depthInverted);
    params->Set("DLSSG.MvecJittered", 0);
    params->Set("DLSSG.MvecDilated", 0);
    params->Set("DLSSG.DynamicResolution", dynRes);
    params->Set("DLSSG.MenuDetectionEnabled", 0);
    params->Set("CreationNodeMask", 1u);
    params->Set("VisibilityNodeMask", 1u);
    NVSDK_NGX_Result cr = pFgCreate(cl, 11, params, outHandle);
    cl->Close();
    ID3D12CommandList* lists[] = { cl };
    if (queueCs) EnterCriticalSection(queueCs);
    queue->ExecuteCommandLists(1, lists);
    if (queueCs) LeaveCriticalSection(queueCs);
    WaitGpuQueue(queue, queueCs, fence, ev, fenceVal);
    return cr;
}

static int RunNgxTest(const wchar_t* cmdLine) {
    const wchar_t* p = wcsstr(cmdLine, L"--ngx-test") + 10;
    while (*p == L' ' || *p == L'\t') ++p;
    if (*p) {
        wchar_t customIni[MAX_PATH] = {};
        size_t n = 0;
        if (*p == L'"') { ++p; while (p[n] && p[n] != L'"') ++n; }
        else { while (p[n] && p[n] != L' ' && p[n] != L'\t') ++n; }
        wcsncpy_s(customIni, p, std::min(n, (size_t)(MAX_PATH - 1)));
        if (customIni[0]) wcscpy_s(g_iniPath, customIni);
    }
    LoadConfig();
    IDXGIFactory6* fac = nullptr; CreateDXGIFactory2(0, IID_PPV_ARGS(&fac));
    IDXGIAdapter1* ad = fac ? PickWorkerAdapter(fac, 0) : nullptr;
    ID3D12Device* dev = nullptr;
    if (ad) D3D12CreateDevice(ad, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&dev));
    ID3D12CommandQueue* queue = nullptr; ID3D12CommandAllocator* alloc = nullptr;
    ID3D12GraphicsCommandList* cl = nullptr; ID3D12Fence* fence = nullptr;
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    CRITICAL_SECTION qcs; InitializeCriticalSection(&qcs);
    uint64_t fval = 0;
    if (dev) {
        D3D12_COMMAND_QUEUE_DESC qd = {}; qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue));
        dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc));
        if (alloc) { dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, nullptr, IID_PPV_ARGS(&cl)); if (cl) cl->Close(); }
        dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    }
    HMODULE hCore = LoadCoreNgx(), hSnip = LoadLibraryW(g_cfg.snippetPath);
    wchar_t snipDir[MAX_PATH] = {}, dlssgDir[MAX_PATH] = {}, loadedDlssg[MAX_PATH] = L"(none)";
    const wchar_t* paths[2] = {}; unsigned int pathCount = 1;
    BuildNgxSearchPaths(snipDir, dlssgDir, paths, &pathCount);
    NVSDK_NGX_FeatureCommonInfo info = {};
    info.PathListInfo.Path = paths; info.PathListInfo.Length = pathCount;
    info.LoggingInfo.LoggingCallback = NgxLogCb; info.LoggingInfo.MinimumLoggingLevel = 1; info.LoggingInfo.DisableOtherLoggingSinks = true;
    NVSDK_NGX_Result rCore = (NVSDK_NGX_Result)0, rCaps = (NVSDK_NGX_Result)0, rSnip = (NVSDK_NGX_Result)0, rPop = (NVSDK_NGX_Result)0, rNr = (NVSDK_NGX_Result)0;
    NVSDK_NGX_Result rFgInit = (NVSDK_NGX_Result)0, rFgPop = (NVSDK_NGX_Result)0;
    NVSDK_NGX_Result rFgCrHdr0 = (NVSDK_NGX_Result)0, rFgCrHdr1 = (NVSDK_NGX_Result)0;
    NVSDK_NGX_Result rFgCrDyn0 = (NVSDK_NGX_Result)0, rFgCrDyn1 = (NVSDK_NGX_Result)0;
    NVSDK_NGX_Result rFgCrHdr1Dyn1 = (NVSDK_NGX_Result)0;
    void* nrHandle = nullptr; NVSDK_NGX_Parameter* params = nullptr;
    int fgAvail = 0, mfMax = 0; DWORD fgExc = 0; bool fgSehOk = false;
    bool fgCreateAnyOk = false;
    if (dev && queue && cl && hCore && hSnip) {
        auto pCoreInit = (PFN_Init_Ext)GetProcAddress(hCore, "NVSDK_NGX_D3D12_Init_Ext");
        auto pCaps     = (PFN_GetCaps)GetProcAddress(hCore, "NVSDK_NGX_D3D12_GetCapabilityParameters");
        auto pSnipInit = (PFN_Init_Ext)GetProcAddress(hSnip, "NVSDK_NGX_D3D12_Init_Ext");
        auto pPop      = (PFN_Populate)GetProcAddress(hSnip, "NVSDK_NGX_D3D12_PopulateParameters_Impl");
        auto pCreate   = (PFN_CreateFeature)GetProcAddress(hSnip, "NVSDK_NGX_D3D12_CreateFeature");
        auto pRelease  = (PFN_ReleaseFeature)GetProcAddress(hSnip, "NVSDK_NGX_D3D12_ReleaseFeature");
        if (pCoreInit && pCaps && pSnipInit && pPop && pCreate) {
            rCore = pCoreInit(0x4D475055, g_workDir, dev, 0x0000015, &info);
            rCaps = pCaps(&params);
            rSnip = pSnipInit(0x4D475055, g_workDir, dev, 0x0000015, &info);
            if (params) rPop = pPop(params);
            if (params) {
                alloc->Reset(); cl->Reset(alloc, nullptr);
                params->Set("DLSSNR.Width", 1920u); params->Set("DLSSNR.Height", 1080u);
                params->Set("DLSSNR.Hint.Render.Preset", g_cfg.preset);
                params->Set("CreationNodeMask", 1u); params->Set("VisibilityNodeMask", 1u);
                rNr = pCreate(cl, 18, params, &nrHandle); cl->Close();
                ID3D12CommandList* lists[] = { cl };
                EnterCriticalSection(&qcs); queue->ExecuteCommandLists(1, lists); LeaveCriticalSection(&qcs);
                WaitGpuQueue(queue, &qcs, fence, ev, fval);
            }
            HMODULE hDlssg = GetModuleHandleW(L"nvngx_dlssg.dll");
            if (!hDlssg && g_cfg.dlssgPath[0]) hDlssg = LoadLibraryW(g_cfg.dlssgPath);
            if (hDlssg) GetModuleFileNameW(hDlssg, loadedDlssg, MAX_PATH);
            auto pFgInit   = hDlssg ? (PFN_Init_Ext)GetProcAddress(hDlssg, "NVSDK_NGX_D3D12_Init_Ext") : nullptr;
            auto pFgPop    = hDlssg ? (PFN_Populate)GetProcAddress(hDlssg, "NVSDK_NGX_D3D12_PopulateParameters_Impl") : nullptr;
            auto pFgCreate = hDlssg ? (PFN_CreateFeature)GetProcAddress(hDlssg, "NVSDK_NGX_D3D12_CreateFeature") : nullptr;
            auto pFgRel    = hDlssg ? (PFN_ReleaseFeature)GetProcAddress(hDlssg, "NVSDK_NGX_D3D12_ReleaseFeature") : nullptr;
            if (pFgInit && pFgPop && params) {
                fgSehOk = SafeCallDlssgInit(pFgInit, pFgPop, 0x4D475055, g_workDir, dev, &info, params, &rFgInit, &rFgPop, &fgExc);
                if (fgSehOk) { params->Get("FrameGeneration.Available", &fgAvail); params->Get("DLSSG.MultiFrameCountMax", &mfMax); }
                if (fgSehOk && rFgInit == NVSDK_NGX_Result_Success && fgAvail != 0 && pFgCreate) {
                    auto probeCreate = [&](uint32_t iw, uint32_t ih, int hdrFlag, int dynRes) -> NVSDK_NGX_Result {
                        void* tmpH = nullptr;
                        NVSDK_NGX_Result cr = TryCreateDlssgFeature(
                            pFgCreate, queue, &qcs, fence, ev, fval, alloc, cl, params,
                            3840u, 2160u, DXGI_FORMAT_R10G10B10A2_UNORM, iw, ih, hdrFlag, g_cfg.depthInverted, dynRes, &tmpH);
                        if (cr == NVSDK_NGX_Result_Success && tmpH != nullptr) fgCreateAnyOk = true;
                        if (tmpH && pFgRel) pFgRel(tmpH);
                        return cr;
                    };
                    rFgCrHdr0     = probeCreate(2564u, 1444u, 0, 0);
                    rFgCrHdr1     = probeCreate(2564u, 1444u, 1, 0);
                    rFgCrDyn0     = probeCreate(3840u, 2160u, 0, 0);
                    rFgCrDyn1     = probeCreate(3840u, 2160u, 0, 1);
                    rFgCrHdr1Dyn1 = probeCreate(3840u, 2160u, 1, 1);
                }
            }
            if (nrHandle && pRelease) pRelease(nrHandle);
        }
    }
    bool nrOk = (rNr == NVSDK_NGX_Result_Success && nrHandle != nullptr);
    bool fgInitOk = (fgSehOk && rFgInit == NVSDK_NGX_Result_Success && fgAvail != 0);
    wchar_t testPath[MAX_PATH] = {}; swprintf_s(testPath, L"%sngx_test.txt", g_workDir);
    FILE* f = nullptr; _wfopen_s(&f, testPath, L"w");
    if (f) {
        fprintf(f, "INI=%ls\npaths(%u): [0]=%ls [1]=%ls\ncore=%p snip=%p dlssgLoaded=%ls\n"
                   "DLSS_NR: core=0x%08X caps=0x%08X snip=0x%08X pop=0x%08X create18=0x%08X handle=%p ok=%d\n"
                   "DLSS_G: sehOk=%d exc=0x%08X init=0x%08X pop=0x%08X avail=%d mfMax=%d\n"
                   "DLSS_G_CREATE: fmt24_hdr0=0x%08X fmt24_hdr1=0x%08X fmt24_dyn0=0x%08X fmt24_dyn1=0x%08X fmt24_hdr1_dyn1=0x%08X\n",
            g_iniPath, pathCount, paths[0], (pathCount > 1 ? paths[1] : L""), hCore, hSnip, loadedDlssg,
            rCore, rCaps, rSnip, rPop, rNr, nrHandle, nrOk ? 1 : 0, fgSehOk ? 1 : 0, (unsigned)fgExc, rFgInit, rFgPop, fgAvail, mfMax,
            rFgCrHdr0, rFgCrHdr1, rFgCrDyn0, rFgCrDyn1, rFgCrHdr1Dyn1);
        fclose(f);
    }
    if (cl) cl->Release(); if (alloc) alloc->Release(); if (fence) fence->Release();
    if (queue) queue->Release(); if (dev) dev->Release(); if (ad) ad->Release(); if (fac) fac->Release();
    if (ev) CloseHandle(ev); DeleteCriticalSection(&qcs);
    return (nrOk && fgInitOk && fgCreateAnyOk) ? 0 : 1;
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR lpCmdLine, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    InitializeCriticalSection(&g_toastCs);
    g_toastCsInit = true;
    QueryPerformanceFrequency(&g_toastQpcFreq);

    wchar_t exePath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    wchar_t* slash = wcsrchr(exePath, L'\\');
    if (slash) wcsncpy_s(g_workDir, exePath, (size_t)(slash - exePath + 1));
    swprintf_s(g_iniPath, L"%sxproc_mgpu.ini", g_workDir);
    swprintf_s(g_logPath, L"%sworker.log", g_workDir);

    if (lpCmdLine && wcsstr(lpCmdLine, L"--nvml-test") != nullptr) {
        LoadConfig();
        bool ok = g_nvml.Init(g_cfg.workerGpuSubsys, g_cfg.workerGpuBus);
        wchar_t testPath[MAX_PATH] = {};
        swprintf_s(testPath, L"%snvml_test.txt", g_workDir);
        FILE* f = nullptr;
        _wfopen_s(&f, testPath, L"w");
        if (f) {
            fprintf(f, "NVML init=%d | GAME=%s (bus=%u subsys=0x%08X) | DLSS=%s (bus=%u subsys=0x%08X)\n",
                ok ? 1 : 0, g_nvml.gameName, g_nvml.gameBus, g_nvml.gameSubsys,
                g_nvml.dlssName, g_nvml.dlssBus, g_nvml.dlssSubsys);
            char buf[512] = {};
            if (g_nvml.FormatTelemetry(buf, sizeof(buf))) fprintf(f, "%s\n", buf);
            fclose(f);
        }
        g_nvml.Shutdown();
        return ok ? 0 : 1;
    }

    if (lpCmdLine && wcsstr(lpCmdLine, L"--ngx-test") != nullptr) {
        return RunNgxTest(lpCmdLine);
    }

    DeleteFileW(g_logPath);

    Log("Process B v2 (3-Queue Dual-DMA Async DLSS 5 + MFG 2x/3x/4x Worker) starting...");
    LoadConfig();
    InitWorkerAsyncLog();
    if (g_nvml.Init(g_cfg.workerGpuSubsys, g_cfg.workerGpuBus)) {
        StartNvmlTelemThread();
        Log("NVML telemetry ready: GAME=%s (bus=%u subsys=0x%08X) | DLSS=%s (bus=%u subsys=0x%08X)",
            g_nvml.gameName, g_nvml.gameBus, g_nvml.gameSubsys,
            g_nvml.dlssName, g_nvml.dlssBus, g_nvml.dlssSubsys);
    } else {
        Log("NVML telemetry unavailable (nvml.dll not loaded or no GPUs)");
    }
    if (g_cfg.autoArm) g_armed = true;

    // 1. Open Process A Shared Memory
    HANDLE hShm = nullptr;
    for (int tries = 0; tries < 200; ++tries) {
        hShm = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, kShmName);
        if (hShm) break;
        Sleep(50);
    }
    if (!hShm) { Log("ERROR: Could not open shared memory %ls", kShmName); return 1; }
    XProcSharedMemory* shm = (XProcSharedMemory*)MapViewOfFile(hShm, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(XProcSharedMemory));
    if (!shm || shm->magic != kXProcMagic || shm->version != kXProcVersion) {
        Log("ERROR: Invalid shm magic/version (got v%u, expected v%u)", shm ? shm->version : 0, kXProcVersion);
        return 1;
    }
    shm->workerPid = GetCurrentProcessId();

    HANDLE hProducerProc = OpenProcess(SYNCHRONIZE, FALSE, shm->producerPid);
    HWND gameHwnd = (HWND)(uintptr_t)shm->gameHwnd;
    uint32_t outW = shm->gameWidth;
    uint32_t outH = shm->gameHeight;
    DXGI_FORMAT rawGameFmt = ResolveCopyableFormat((DXGI_FORMAT)shm->gameFormat);
    DXGI_FORMAT outFmt = (rawGameFmt == DXGI_FORMAT_R10G10B10A2_UNORM || rawGameFmt == DXGI_FORMAT_R16G16B16A16_FLOAT)
        ? rawGameFmt : DXGI_FORMAT_R8G8B8A8_UNORM;
    bool isHdr = false;
    Log("Connected to Process A pid=%u gameHwnd=%p size=%ux%u gameFmt=%u -> outFmt=%u",
        shm->producerPid, gameHwnd, outW, outH, shm->gameFormat, (unsigned)outFmt);

    // 2. Create D3D12 Device ONLY on Worker GPU + 3 Dedicated Hardware Queues!
    IDXGIFactory6* fac = nullptr;
    CreateDXGIFactory2(0, IID_PPV_ARGS(&fac));
    IDXGIAdapter1* ad = PickWorkerAdapter(fac, shm->live.gameGpuLuidLow);
    if (!ad) { Log("ERROR: Worker NVIDIA GPU not found"); return 2; }
    DXGI_ADAPTER_DESC1 adDesc = {}; ad->GetDesc1(&adDesc);
    shm->live.workerGpuLuidLow = adDesc.AdapterLuid.LowPart;
    ID3D12Device* dev = nullptr;
    HRESULT hr = D3D12CreateDevice(ad, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&dev));
    Log("Worker GPU: %ls subsys=0x%08X luid=0x%08X D3D12CreateDevice=0x%08X",
        adDesc.Description, adDesc.SubSysId, adDesc.AdapterLuid.LowPart, (unsigned)hr);
    if (FAILED(hr) || !dev) return 3;

    // Queue 1: DIRECT compute/tensor queue for DLSS 5 + DLSS-G
    ID3D12CommandQueue* queue = nullptr;
    D3D12_COMMAND_QUEUE_DESC qd = {}; qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue));

    // Queue 2: High-priority DIRECT queue ONLY for SwapChain + 0.1ms presenter copies
    ID3D12CommandQueue* presentQueue = nullptr;
    qd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_HIGH;
    if (FAILED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&presentQueue)))) {
        qd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
        dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&presentQueue));
    }

    // Queue 3 (v2): Dedicated hardware Async COPY DMA queue for SysMem -> Worker GPU VRAM downloads!
    ID3D12CommandQueue* copyQueue = nullptr;
    D3D12_COMMAND_QUEUE_DESC cqd = {}; cqd.Type = D3D12_COMMAND_LIST_TYPE_COPY;
    bool hasAsyncCopy = SUCCEEDED(dev->CreateCommandQueue(&cqd, IID_PPV_ARGS(&copyQueue))) && (copyQueue != nullptr);

    CRITICAL_SECTION queueCs;
    InitializeCriticalSection(&queueCs);

    // 3. Open Cross-Adapter Shared Heap & Fence
    HANDLE hSharedHeap = nullptr, hSharedFence = nullptr;
    ID3D12Heap* sharedHeap = nullptr;
    ID3D12Resource* sharedBuf = nullptr;
    ID3D12Fence* sharedFence = nullptr;
    HRESULT hrOH = dev->OpenSharedHandleByName(kHeapName, GENERIC_ALL, &hSharedHeap);
    HRESULT hrH  = SUCCEEDED(hrOH) ? dev->OpenSharedHandle(hSharedHeap, IID_PPV_ARGS(&sharedHeap)) : hrOH;
    HRESULT hrOF = dev->OpenSharedHandleByName(kFenceName, GENERIC_ALL, &hSharedFence);
    HRESULT hrF  = SUCCEEDED(hrOF) ? dev->OpenSharedHandle(hSharedFence, IID_PPV_ARGS(&sharedFence)) : hrOF;
    if (SUCCEEDED(hrH) && sharedHeap) {
        D3D12_RESOURCE_DESC bd = {};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
        bd.Width = kTotalHeapSize; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1;
        bd.Format = DXGI_FORMAT_UNKNOWN; bd.SampleDesc.Count = 1;
        bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        bd.Flags = D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER;
        hr = dev->CreatePlacedResource(sharedHeap, 0, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&sharedBuf));
    }
    Log("Opened cross-adapter IPC v2 (workerAsyncDMA=%d): heap=0x%08X buf=0x%08X fence=0x%08X",
        hasAsyncCopy ? 1 : 0, (unsigned)hrH, (unsigned)hr, (unsigned)hrF);
    if (FAILED(hrH) || FAILED(hr) || FAILED(hrF) || !sharedBuf || !sharedFence) return 4;

    // 4. Create Click-Through Topmost Overlay Window + 4-buffer SwapChain on Worker GPU
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc); wc.lpfnWndProc = OverlayWndProc;
    wc.hInstance = hInst; wc.lpszClassName = L"DualGpuNeuralBridgeOverlay";
    RegisterClassExW(&wc);

    DWORD exStyle = WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
    HWND overlayHwnd = CreateWindowExW(exStyle, wc.lpszClassName, L"DualGPU NeuralBridge Overlay", WS_POPUP,
        0, 0, (int)outW, (int)outH, nullptr, nullptr, hInst, nullptr);
    SetLayeredWindowAttributes(overlayHwnd, 0, 255, LWA_ALPHA);

    if (!g_cfg.headlessTest) {
        RegisterHotKey(overlayHwnd, 1, MOD_CONTROL | MOD_ALT, VK_F10);
        RegisterHotKey(overlayHwnd, 2, MOD_CONTROL | MOD_ALT, VK_F6);
        RegisterHotKey(overlayHwnd, 3, MOD_CONTROL | MOD_ALT, VK_F7);
        RegisterHotKey(overlayHwnd, 4, MOD_CONTROL | MOD_ALT, VK_F8);
        RegisterHotKey(overlayHwnd, 5, MOD_CONTROL | MOD_ALT, VK_F9);
        RegisterHotKey(overlayHwnd, 6, MOD_CONTROL | MOD_ALT, VK_F11);
        RegisterHotKey(overlayHwnd, 7, MOD_CONTROL | MOD_ALT, VK_F12);
        RegisterHotKey(overlayHwnd, 8, MOD_CONTROL | MOD_ALT, VK_F5);
        RegisterHotKey(overlayHwnd, 9, MOD_CONTROL | MOD_ALT, VK_F4);
    }

    BOOL allowTearing = FALSE;
    fac->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allowTearing, sizeof(allowTearing));
    DXGI_SWAP_CHAIN_DESC1 scd = {};
    scd.Width = outW; scd.Height = outH;
    scd.Format = outFmt;
    scd.SampleDesc.Count = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = kScBufs;
    scd.Scaling = DXGI_SCALING_STRETCH;
    scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scd.Flags = (allowTearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0) | DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    IDXGISwapChain1* sc1 = nullptr;
    IDXGISwapChain3* swapChain = nullptr;
    DXGI_COLOR_SPACE_TYPE curOutputCs = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    uint32_t lastGameCs = shm->gameColorSpace;
    hr = fac->CreateSwapChainForHwnd(presentQueue, overlayHwnd, &scd, nullptr, nullptr, &sc1);
    if (SUCCEEDED(hr) && sc1) {
        sc1->QueryInterface(IID_PPV_ARGS(&swapChain));
        sc1->Release();
        fac->MakeWindowAssociation(overlayHwnd, DXGI_MWA_NO_ALT_ENTER);
        if (swapChain) {
            bool dispHdr = IsDisplayHdrActive(ad, swapChain);
            curOutputCs = ResolveOutputColorSpace(outFmt, lastGameCs, dispHdr, isHdr);
            swapChain->SetColorSpace1(curOutputCs);
            shm->live.isHdr = isHdr ? 1u : 0u;
            g_pres.outFmt = outFmt;
            g_pres.isHdr = isHdr;
            Log("ColorSpace init: dispHdr=%d gameCs=%u -> cs=%u (HDR=%d)",
                dispHdr ? 1 : 0, lastGameCs, (unsigned)curOutputCs, isHdr ? 1 : 0);
        }
    }
    HANDLE waitableSc = nullptr;
    if (swapChain) {
        swapChain->SetMaximumFrameLatency(2);
        waitableSc = swapChain->GetFrameLatencyWaitableObject();
    }
    Log("Overlay window=%p swapChain=%p hr=0x%08X %ux%u bufs=%u tearing=%d headless=%d",
        overlayHwnd, swapChain, (unsigned)hr, outW, outH, kScBufs, (int)allowTearing, g_cfg.headlessTest);
    if (!swapChain) return 5;

    // 5. Worker DIRECT & COPY command lists & fences
    ID3D12CommandAllocator* allocs[kFgSets] = {};
    for (uint32_t i = 0; i < kFgSets; ++i) dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocs[i]));
    ID3D12GraphicsCommandList* cl = nullptr;
    dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocs[0], nullptr, IID_PPV_ARGS(&cl));
    cl->Close();

    ID3D12CommandAllocator* copyAllocs[kFgSets] = {};
    ID3D12GraphicsCommandList* copyCl = nullptr;
    if (hasAsyncCopy) {
        for (uint32_t i = 0; i < kFgSets; ++i) {
            if (FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COPY, IID_PPV_ARGS(&copyAllocs[i])))) hasAsyncCopy = false;
        }
        if (hasAsyncCopy) {
            if (FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COPY, copyAllocs[0], nullptr, IID_PPV_ARGS(&copyCl)))) hasAsyncCopy = false;
            else copyCl->Close();
        }
    }

    // Separate optional producer notifications from GPU completion. Receiving
    // an event does not grant read access; each copy still waits on its fence.
    const FrameFlowNames flowNames(shm->producerPid);
    HANDLE published = OpenEventW(SYNCHRONIZE, FALSE, flowNames.published);
    ID3D12Fence* planesReady = nullptr;
    ID3D12Fence* readerDone = nullptr;
    ID3D12GraphicsCommandList* planeCl = nullptr;
    if (published && hasAsyncCopy) {
        readerDone = OpenFlowFence(dev, flowNames.released);
        if (readerDone && FAILED(readerDone->Signal(1))) {
            readerDone->Release();
            readerDone = nullptr;
        }
        planesReady = OpenFlowFence(dev, flowNames.planes);
        if (planesReady && (FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COPY,
                copyAllocs[0], nullptr, IID_PPV_ARGS(&planeCl))) || FAILED(planeCl->Close()))) {
            if (planeCl) planeCl->Release();
            planeCl = nullptr;
            planesReady->Release();
            planesReady = nullptr;
        }
    }
    g_pres.eventDriven = published != nullptr;
    Log("FrameFlow: wake=%d planes=%d release=%d", !!published, !!planesReady, !!readerDone);

    ID3D12Fence* fgReadyFence = nullptr;
    ID3D12Fence* workerCopyFence = nullptr;
    dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fgReadyFence));
    dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&workerCopyFence));
    HANDLE localEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE copyEv  = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    uint64_t fgFenceVal = 0;
    uint64_t copyFenceVal = 0;
    uint64_t allocFenceVals[kFgSets] = {};
    uint64_t copyAllocVals[kFgSets] = {};
    uint64_t copySlotFid[kFgSets] = {};

    // 6. Initialize NGX Core + DLSS-NR (DLSS 5) + DLSS-G (Multi-Frame Generation 2x/3x/4x)
    HMODULE hCore = LoadCoreNgx();
    HMODULE hSnip = LoadLibraryW(g_cfg.snippetPath);
    if (!hCore || !hSnip) { Log("ERROR: Missing NGX core=%p or dlssnr=%p", hCore, hSnip); return 6; }

    auto pCoreInit = (PFN_Init_Ext)GetProcAddress(hCore, "NVSDK_NGX_D3D12_Init_Ext");
    auto pCaps     = (PFN_GetCaps)GetProcAddress(hCore, "NVSDK_NGX_D3D12_GetCapabilityParameters");
    auto pSnipInit = (PFN_Init_Ext)GetProcAddress(hSnip, "NVSDK_NGX_D3D12_Init_Ext");
    auto pPop      = (PFN_Populate)GetProcAddress(hSnip, "NVSDK_NGX_D3D12_PopulateParameters_Impl");
    auto pCreate   = (PFN_CreateFeature)GetProcAddress(hSnip, "NVSDK_NGX_D3D12_CreateFeature");
    auto pRelease  = (PFN_ReleaseFeature)GetProcAddress(hSnip, "NVSDK_NGX_D3D12_ReleaseFeature");
    auto pEval     = (PFN_EvaluateFeature)GetProcAddress(hSnip, "NVSDK_NGX_D3D12_EvaluateFeature");

    wchar_t snipDir[MAX_PATH] = {};
    wchar_t dlssgDir[MAX_PATH] = {};
    const wchar_t* paths[2] = {};
    unsigned int pathCount = 1u;
    BuildNgxSearchPaths(snipDir, dlssgDir, paths, &pathCount);

    NVSDK_NGX_FeatureCommonInfo info = {};
    info.PathListInfo.Path = paths; info.PathListInfo.Length = pathCount;
    info.LoggingInfo.LoggingCallback = NgxLogCb;
    info.LoggingInfo.MinimumLoggingLevel = 1;
    info.LoggingInfo.DisableOtherLoggingSinks = true;

    NVSDK_NGX_Result nr = pCoreInit(0x4D475055, g_workDir, dev, 0x0000015, &info);
    NVSDK_NGX_Parameter* params = nullptr;
    NVSDK_NGX_Result rCaps = pCaps(&params);
    NVSDK_NGX_Result rSnip = pSnipInit(0x4D475055, g_workDir, dev, 0x0000015, &info);
    NVSDK_NGX_Result rPop  = pPop(params);
    Log("DLSS-NR init: core=0x%08X caps=0x%08X snip=0x%08X pop=0x%08X", nr, rCaps, rSnip, rPop);

    // Reuse the nvngx_dlssg.dll module already bound by _nvngx.dll if present, to prevent dual-DLL collision!
    HMODULE hDlssg = GetModuleHandleW(L"nvngx_dlssg.dll");
    wchar_t loadedDlssgPath[MAX_PATH] = L"(none)";
    if (hDlssg) {
        GetModuleFileNameW(hDlssg, loadedDlssgPath, MAX_PATH);
    } else if (g_cfg.dlssgPath[0]) {
        hDlssg = LoadLibraryW(g_cfg.dlssgPath);
        if (hDlssg) GetModuleFileNameW(hDlssg, loadedDlssgPath, MAX_PATH);
    }
    Log("NGX search paths (%u): [0]=%ls [1]=%ls | hDlssg=%p (loaded=%ls, cfg=%ls)",
        pathCount, paths[0], (pathCount > 1 ? paths[1] : L""), hDlssg, loadedDlssgPath, g_cfg.dlssgPath);

    PFN_Init_Ext        pFgInit   = hDlssg ? (PFN_Init_Ext)GetProcAddress(hDlssg, "NVSDK_NGX_D3D12_Init_Ext") : nullptr;
    PFN_Populate        pFgPop    = hDlssg ? (PFN_Populate)GetProcAddress(hDlssg, "NVSDK_NGX_D3D12_PopulateParameters_Impl") : nullptr;
    PFN_CreateFeature   pFgCreate = hDlssg ? (PFN_CreateFeature)GetProcAddress(hDlssg, "NVSDK_NGX_D3D12_CreateFeature") : nullptr;
    PFN_ReleaseFeature  pFgRel    = hDlssg ? (PFN_ReleaseFeature)GetProcAddress(hDlssg, "NVSDK_NGX_D3D12_ReleaseFeature") : nullptr;
    PFN_EvaluateFeature pFgEval   = hDlssg ? (PFN_EvaluateFeature)GetProcAddress(hDlssg, "NVSDK_NGX_D3D12_EvaluateFeature") : nullptr;

    bool fgNeedsReset = true;
    bool nrNeedsReset = true;
    void* nrHandle = nullptr;
    void* nrHandle2 = nullptr;
    ID3D12Resource* texNrMid[kFgSets] = {};
    D3D12_RESOURCE_STATES stNrMid[kFgSets] = {};
    auto releasePass2Resources = [&]() {
        WaitGpuQueue(queue, &queueCs, fgReadyFence, localEv, fgFenceVal);
        if (nrHandle2 && pRelease) { pRelease(nrHandle2); nrHandle2 = nullptr; }
        for (uint32_t i = 0; i < kFgSets; ++i) {
            if (texNrMid[i]) { texNrMid[i]->Release(); texNrMid[i] = nullptr; }
            stNrMid[i] = D3D12_RESOURCE_STATE_COMMON;
        }
    };

    auto buildNrFeature = [&]() -> bool {
        WaitGpuQueue(queue, &queueCs, fgReadyFence, localEv, fgFenceVal);
        if (nrHandle && pRelease) { pRelease(nrHandle); nrHandle = nullptr; }
        allocs[0]->Reset(); cl->Reset(allocs[0], nullptr);
        params->Set("DLSSNR.Width", outW);
        params->Set("DLSSNR.Height", outH);
        params->Set("DLSSNR.Hint.Render.Preset", g_cfg.preset);
        params->Set("CreationNodeMask", 1u);
        params->Set("VisibilityNodeMask", 1u);
        NVSDK_NGX_Result cr = pCreate(cl, 18, params, &nrHandle);
        cl->Close();
        ID3D12CommandList* lists[] = { cl };
        EnterCriticalSection(&queueCs); queue->ExecuteCommandLists(1, lists); LeaveCriticalSection(&queueCs);
        WaitGpuQueue(queue, &queueCs, fgReadyFence, localEv, fgFenceVal);
        Log("CreateFeature(DLSS_NR=18, %ux%u, preset=%d) = 0x%08X handle=%p", outW, outH, g_cfg.preset, cr, nrHandle);
        g_forceResetNext = true;
        nrNeedsReset = true;
        if (cr != NVSDK_NGX_Result_Success || nrHandle == nullptr) {
            releasePass2Resources();
            return false;
        }

        if (g_cfg.nrPasses >= 2) {
            bool midOk = true;
            for (uint32_t i = 0; i < kFgSets; ++i) {
                if (!texNrMid[i]) {
                    texNrMid[i] = CreateLocalTex2D(dev, outW, outH, outFmt,
                        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
                    stNrMid[i] = D3D12_RESOURCE_STATE_COMMON;
                    if (!texNrMid[i]) midOk = false;
                }
            }
            if (nrHandle2 && pRelease) { pRelease(nrHandle2); nrHandle2 = nullptr; }
            NVSDK_NGX_Result cr2 = (NVSDK_NGX_Result)0;
            if (midOk) {
                allocs[0]->Reset(); cl->Reset(allocs[0], nullptr);
                params->Set("DLSSNR.Width", outW);
                params->Set("DLSSNR.Height", outH);
                params->Set("DLSSNR.Hint.Render.Preset", g_cfg.nrPass2Preset);
                params->Set("CreationNodeMask", 1u);
                params->Set("VisibilityNodeMask", 1u);
                cr2 = pCreate(cl, 18, params, &nrHandle2);
                cl->Close();
                ID3D12CommandList* lists2[] = { cl };
                EnterCriticalSection(&queueCs); queue->ExecuteCommandLists(1, lists2); LeaveCriticalSection(&queueCs);
                WaitGpuQueue(queue, &queueCs, fgReadyFence, localEv, fgFenceVal);
            }
            Log("CreateFeature(DLSS_NR_PASS2=18, %ux%u, preset=%d) = 0x%08X handle=%p",
                outW, outH, g_cfg.nrPass2Preset, cr2, nrHandle2);
            if (!midOk || cr2 != NVSDK_NGX_Result_Success || nrHandle2 == nullptr) {
                Log("WARNING: DLSS 5 Pass 2 init failed (midOk=%d cr=0x%08X), falling back to 1-Pass",
                    midOk ? 1 : 0, cr2);
                releasePass2Resources();
            }
        } else {
            releasePass2Resources();
        }
        return true;
    };
    if (!buildNrFeature()) return 7;

    void* fgHandle = nullptr;
    int fgMaxMult = 1;
    bool fgAvailable = false;
    bool fgHealthy = true;
    uint32_t fgCreatedIntW = 0, fgCreatedIntH = 0;

    if (pFgInit && pFgPop && pFgCreate && pFgEval) {
        NVSDK_NGX_Result rfi = (NVSDK_NGX_Result)0, rfp = (NVSDK_NGX_Result)0;
        DWORD excCode = 0;
        if (SafeCallDlssgInit(pFgInit, pFgPop, 0x4D475055, g_workDir, dev, &info, params, &rfi, &rfp, &excCode)) {
            int avail = 0, mfMax = 0;
            params->Get("FrameGeneration.Available", &avail);
            params->Get("DLSSG.MultiFrameCountMax", &mfMax);
            fgAvailable = (rfi == NVSDK_NGX_Result_Success && avail != 0);
            fgMaxMult = std::min((int)(kMaxGen + 1), mfMax + 1);
            Log("DLSS-G init: init=0x%08X pop=0x%08X avail=%d MultiFrameCountMax=%d (max %dx supported)",
                rfi, rfp, avail, mfMax, fgMaxMult);
        } else {
            fgAvailable = false;
            fgMaxMult = 1;
            Log("ERROR: DLSS-G init raised SEH exception 0x%08X (dlssg=%ls), falling back to 1x DLSS 5 without FG",
                (unsigned)excCode, g_cfg.dlssgPath);
        }
    } else {
        Log("WARNING: nvngx_dlssg.dll not loaded (%ls), FG disabled", g_cfg.dlssgPath);
    }

    auto ensureFgFeature = [&](uint32_t intW, uint32_t intH) {
        if (!fgAvailable || !pFgCreate) return;
        if (fgHandle && fgCreatedIntW == intW && fgCreatedIntH == intH) return;
        WaitGpuQueue(queue, &queueCs, fgReadyFence, localEv, fgFenceVal);
        if (fgHandle && pFgRel) { pFgRel(fgHandle); fgHandle = nullptr; }

        auto tryCreateFg = [&](DXGI_FORMAT fmtArg, int hdrFlag, uint32_t iw, uint32_t ih, int dynRes) -> NVSDK_NGX_Result {
            void* h = nullptr;
            NVSDK_NGX_Result cr = TryCreateDlssgFeature(
                pFgCreate, queue, &queueCs, fgReadyFence, localEv, fgFenceVal,
                allocs[0], cl, params, outW, outH, fmtArg, iw, ih, hdrFlag, g_cfg.depthInverted, dynRes, &h);
            if (cr == NVSDK_NGX_Result_Success && h != nullptr) {
                fgHandle = h;
                return cr;
            }
            if (h && pFgRel) pFgRel(h);
            fgHandle = nullptr;
            return (cr == NVSDK_NGX_Result_Success) ? (NVSDK_NGX_Result)0xBAD00001u : cr;
        };

        struct FgAttempt { DXGI_FORMAT fmt; int hdr; uint32_t iw; uint32_t ih; int dyn; };
        const int baseHdr = isHdr ? 1 : 0;
        const FgAttempt attempts[4] = {
            { outFmt, baseHdr,     intW, intH, 0 },
            { outFmt, 1 - baseHdr, intW, intH, 0 },
            { outFmt, baseHdr,     outW, outH, 1 },
            { outFmt, 1 - baseHdr, outW, outH, 1 }
        };
        NVSDK_NGX_Result lastCr = (NVSDK_NGX_Result)0;
        for (const auto& a : attempts) {
            lastCr = tryCreateFg(a.fmt, a.hdr, a.iw, a.ih, a.dyn);
            if (lastCr == NVSDK_NGX_Result_Success && fgHandle != nullptr) {
                fgCreatedIntW = intW;
                fgCreatedIntH = intH;
                fgHealthy = true;
                g_forceResetNext = true;
                fgNeedsReset = true;
                Log("CreateFeature(DLSSG=11, %ux%u, fmt=%u, internal=%ux%u, hdr=%d, dyn=%d) = 0x%08X handle=%p",
                    outW, outH, (unsigned)a.fmt, a.iw, a.ih, a.hdr, a.dyn, lastCr, fgHandle);
                return;
            }
        }
        fgHandle = nullptr;
        fgCreatedIntW = 0;
        fgCreatedIntH = 0;
        fgHealthy = false;
        g_forceSyncNow = true;
        Log("ERROR: CreateFeature(DLSSG=11, %ux%u, fmt=%u, internal=%ux%u, baseHdr=%d) failed after 4 fallbacks (last=0x%08X) -> FG ERR",
            outW, outH, (unsigned)outFmt, intW, intH, baseHdr, lastCr);
    };

    // 7. Allocate Ring of 3 Full Texture Sets (Color + Depth + MVec + Real + Gen) matching SDR/HDR10 outFmt!
    D3D12_RESOURCE_STATES stReal[kFgSets], stGen[kFgSets][kMaxGen];
    ID3D12Resource* texDepth[kFgSets] = {};
    ID3D12Resource* texMVec[kFgSets]  = {};
    uint32_t curDepthW = 0, curDepthH = 0, curDepthFmt = 0;
    uint32_t curMvW = 0, curMvH = 0, curMvFmt = 0;

    auto allocOutputTextures = [&]() {
        for (uint32_t s = 0; s < kFgSets; ++s) {
            g_pres.texReal[s]      = CreateLocalTex2D(dev, outW, outH, outFmt, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
            g_pres.texColorSnap[s] = CreateLocalTex2D(dev, outW, outH, outFmt, D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS, D3D12_RESOURCE_STATE_COMMON);
            stReal[s] = D3D12_RESOURCE_STATE_COMMON;
            g_pres.setInUse[s].store(0);
            for (uint32_t g = 0; g < kMaxGen; ++g) {
                g_pres.texGen[s][g] = CreateLocalTex2D(dev, outW, outH, outFmt, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
                stGen[s][g] = D3D12_RESOURCE_STATE_COMMON;
            }
        }
        // 4px white seam texture for Split mode (matching outFmt)
        g_pres.texSeam = CreateLocalTex2D(dev, 4, outH, outFmt, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
        uint32_t bppSeam = BytesPerPixel(outFmt);
        if (bppSeam == 0) bppSeam = 4;
        uint32_t seamPitch = AlignUp(4 * bppSeam, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
        uint64_t seamBytes = (uint64_t)seamPitch * outH;
        D3D12_HEAP_PROPERTIES uhp = {}; uhp.Type = D3D12_HEAP_TYPE_UPLOAD;
        D3D12_RESOURCE_DESC urd = {}; urd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; urd.Width = seamBytes;
        urd.Height = 1; urd.DepthOrArraySize = 1; urd.MipLevels = 1; urd.SampleDesc.Count = 1; urd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ID3D12Resource* up = nullptr;
        if (g_pres.texSeam && SUCCEEDED(dev->CreateCommittedResource(&uhp, D3D12_HEAP_FLAG_NONE, &urd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&up)))) {
            void* ptr = nullptr;
            if (SUCCEEDED(up->Map(0, nullptr, &ptr)) && ptr) {
                uint8_t* base = (uint8_t*)ptr;
                if (outFmt == DXGI_FORMAT_R16G16B16A16_FLOAT) {
                    uint16_t v = FloatToHalf(isHdr ? 2.5f : 1.0f);
                    uint16_t a = FloatToHalf(1.0f);
                    for (uint32_t y = 0; y < outH; ++y) {
                        uint16_t* row = (uint16_t*)(base + (size_t)y * seamPitch);
                        for (uint32_t x = 0; x < 4; ++x) {
                            row[x * 4 + 0] = v;
                            row[x * 4 + 1] = v;
                            row[x * 4 + 2] = v;
                            row[x * 4 + 3] = a;
                        }
                    }
                } else if (outFmt == DXGI_FORMAT_R10G10B10A2_UNORM) {
                    uint32_t c = isHdr ? LinearToPq10(0.025f) : 1023u;
                    uint32_t px = c | (c << 10) | (c << 20) | (3u << 30);
                    for (uint32_t y = 0; y < outH; ++y) {
                        uint32_t* row = (uint32_t*)(base + (size_t)y * seamPitch);
                        for (uint32_t x = 0; x < 4; ++x) {
                            row[x] = px;
                        }
                    }
                } else {
                    memset(ptr, 0xFF, (size_t)seamBytes);
                }
                up->Unmap(0, nullptr);
            }
            allocs[0]->Reset(); cl->Reset(allocs[0], nullptr);
            D3D12_TEXTURE_COPY_LOCATION dloc = { g_pres.texSeam, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
            D3D12_TEXTURE_COPY_LOCATION sloc = {}; sloc.pResource = up; sloc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            sloc.PlacedFootprint.Footprint = { outFmt, 4, outH, 1, seamPitch };
            cl->CopyTextureRegion(&dloc, 0, 0, 0, &sloc, nullptr);
            D3D12_RESOURCE_BARRIER sb = {}; sb.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            sb.Transition.pResource = g_pres.texSeam; sb.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            sb.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST; sb.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
            cl->ResourceBarrier(1, &sb);
            cl->Close();
            ID3D12CommandList* sl[] = { cl };
            EnterCriticalSection(&queueCs); queue->ExecuteCommandLists(1, sl); LeaveCriticalSection(&queueCs);
            WaitGpuQueue(queue, &queueCs, fgReadyFence, localEv, fgFenceVal);
            up->Release();
        }
    };
    allocOutputTextures();

    // 8. Start Dedicated Precision Presenter Thread (on its OWN high-priority presentQueue!)
    g_pres.dev = dev; g_pres.presentQueue = presentQueue;
    g_pres.swapChain = swapChain; g_pres.waitableSc = waitableSc; g_pres.allowTearing = allowTearing;
    g_pres.outW = outW; g_pres.outH = outH; g_pres.outFmt = outFmt; g_pres.isHdr = isHdr;
    g_pres.fgReadyFence = fgReadyFence; g_pres.shm = shm;
    const bool tequila = _stricmp(shm->live.activeExe, "tequila.exe") == 0;
    // Create DLSS-G before arming the producer. Lazy creation on the first
    // motion-vector frame can stall the reader for ~100 ms. Quality's 2/3
    // scale is only a prediction: the first actual MV allocation always
    // calls ensureFgFeature again, replacing the handle on any mismatch.
    if (tequila && published && fgAvailable && pFgRel && g_cfg.fgMulti == 2 &&
        !g_cfg.headlessTest && outW && outH && outW % 3 == 0 && outH % 3 == 0) {
        const ULONGLONG start = GetTickCount64();
        ensureFgFeature(outW / 3 * 2, outH / 3 * 2);
        if (!fgHandle) fgHealthy = true; // allow normal first-frame retry
        Log("DLSS-G warmup: ready=%d elapsed=%llums", !!fgHandle, GetTickCount64() - start);
    }
    g_pres.stageStats = GetPrivateProfileIntW(L"XPROC", L"GpuStageStats", tequila, g_iniPath) != 0;
    g_pres.lowDelay = GetPrivateProfileIntW(L"XPROC", L"LowDelayPresent", tequila, g_iniPath) != 0;
    GpuStageTime<kFgSets> downloadTime, planeTime;
    uint64_t splitReads = 0, wakeCount = 0;
    GpuStageTime<kFgSets, 3> inferenceTime;
    if (g_pres.stageStats) {
        if (hasAsyncCopy) downloadTime.init(dev, copyQueue);
        if (planeCl) planeTime.init(dev, copyQueue);
        inferenceTime.init(dev, queue);
    }
    Log("Presenter: lowDelay=%d gpuStageStats=%d", g_pres.lowDelay, g_pres.stageStats);
    g_pres.fifoHead = 0; g_pres.fifoCount = 0;
    dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_pres.presFence));
    g_pres.presEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    InitializeCriticalSection(&g_pres.jobCs);
    g_pres.jobEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE hPresThread = CreateThread(nullptr, 0, PresenterThreadProc, nullptr, 0, nullptr);

    // Camera matrices for DLSS-G
    float aspect = (float)outW / (float)outH;
    float fovRad = g_cfg.fgFovDeg * 3.14159265f / 180.0f;
    float focal = 1.0f / tanf(fovRad * 0.5f);
    float nearZ = 0.1f, farZ = 10000.0f;
    float viewToClip[16] = {
        focal / aspect, 0, 0, 0,
        0, focal, 0, 0,
        0, 0, nearZ / (nearZ - farZ), 1.0f,
        0, 0, (nearZ * farZ) / (farZ - nearZ), 0
    };
    float clipToView[16] = {
        aspect / focal, 0, 0, 0,
        0, 1.0f / focal, 0, 0,
        0, 0, 0, (farZ - nearZ) / (nearZ * farZ),
        0, 0, 1.0f, -1.0f / farZ
    };
    float identity[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };

    bool isShown = false;
    bool overlayShown = false;
    RECT lastRect = {};
    bool wasActive = false;
    bool lastFrameHad3D = false;
    int  no3dStreak = 0;
    bool loggedFirstFrame = false;
    uint64_t lastConsumedFid = 0;
    int64_t  lastPublishQpc = 0;
    uint32_t fgFrameId = 0;
    uint32_t setCursor = 0;
    uint64_t statNrOk = 0, statNrErr = 0, statFgOk = 0, statBypass = 0;
    uint64_t statFrames = 0, statWithDepth = 0, statWithMVec = 0, statWithJitter = 0, statSkipped = 0, statFgErrors = 0, statResets = 0;
    uint64_t statFifoDrop = 0, sLagSum = 0, fLagSum = 0, lagSamples = 0, rxSamples = 0;
    double   rxSumMs = 0.0;
    uint32_t lastReloadSeq = shm->live.reloadSeq;
    double emaIntervalMs = 21.4;
    bool hasFirstEmaInterval = false;
    LARGE_INTEGER freq = {}, lastStatTick = {}, lastSyncTick = {}, lastFrameTick = {}, lastOsdTick = {};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&lastStatTick);
    lastSyncTick.QuadPart = 0;
    lastOsdTick.QuadPart = 0;

    HANDLE sharedFenceEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    Log("Worker v2 ready! Hotkeys: Ctrl+Alt+F10=Arm, F5=FG(1x/2x/3x/4x), F4=FGInvertMV, F6=Hide, F7=Split, F8=Full/Light-FP8, F9/F11=Int, F12=Reload");

    // 9. Main GPU Worker Loop
    while (!g_quit.load()) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { g_quit = true; break; }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (g_quit.load()) break;

        if (shm->shutdownFlag) { Log("Producer shutdownFlag=1, exiting."); break; }
        if (hProducerProc && WaitForSingleObject(hProducerProc, 0) == WAIT_OBJECT_0) {
            Log("Producer process exited, exiting.");
            break;
        }

        if (g_needRebuildFeature.exchange(false)) {
            buildNrFeature();
        }

        // Sync overlay window rect, focus state, bridgeActive & targetProducerFps every ~50ms (or immediately on hotkey)
        LARGE_INTEGER now = {};
        QueryPerformanceCounter(&now);
        double sinceSyncMs = (lastSyncTick.QuadPart == 0) ? 999.0 : (double)(now.QuadPart - lastSyncTick.QuadPart) * 1000.0 / (double)freq.QuadPart;
        if (sinceSyncMs >= 50.0 || g_forceSyncNow.exchange(false)) {
            lastSyncTick = now;
            // Instant live hot-reload triggered by DualGPU-Bridge Dashboard!
            uint32_t curReloadSeq = shm->live.reloadSeq;
            if (curReloadSeq != lastReloadSeq) {
                lastReloadSeq = curReloadSeq;
                int   oldPreset         = g_cfg.preset;
                int   oldNrPasses       = g_cfg.nrPasses;
                int   oldNrPass2Preset  = g_cfg.nrPass2Preset;
                float oldNrPass2Int     = g_cfg.nrPass2Intensity;
                int   oldFgMulti        = g_fgMultiLive.load();
                float oldIntensity      = g_cfg.intensity;
                float oldTone           = g_cfg.toneStrength;
                float oldStructure      = g_cfg.structureStrength;
                float oldSkin           = g_cfg.skinStrength;
                float oldStyle          = g_cfg.style;
                int   oldAutoMask       = g_cfg.useAutoMask;
                int   oldDepthInv       = g_cfg.depthInverted;
                int   oldFgInvert       = g_fgInvertLive.load();
                float oldFov            = g_cfg.fgFovDeg;
                float oldRefresh        = g_cfg.refreshLimitHz;
                int   oldVsync          = g_cfg.vsync;
                int   oldPacing         = g_cfg.producerPacing;
                int   oldPauseUnfocused = g_cfg.pauseWhenUnfocused;

                LoadConfig();
                if (g_cfg.preset != oldPreset ||
                    g_cfg.nrPasses != oldNrPasses ||
                    (g_cfg.nrPasses >= 2 && g_cfg.nrPass2Preset != oldNrPass2Preset)) {
                    g_needRebuildFeature = true;
                }
                if (fabsf(g_cfg.fgFovDeg - oldFov) > 0.05f) {
                    fovRad = g_cfg.fgFovDeg * 3.14159265f / 180.0f;
                    focal = 1.0f / tanf(fovRad * 0.5f);
                    viewToClip[0] = focal / aspect;
                    viewToClip[5] = focal;
                    clipToView[0] = aspect / focal;
                    clipToView[5] = 1.0f / focal;
                }
                if (g_cfg.depthInverted != oldDepthInv && fgHandle && pFgRel) {
                    WaitGpuQueue(queue, &queueCs, fgReadyFence, localEv, fgFenceVal);
                    pFgRel(fgHandle);
                    fgHandle = nullptr;
                    fgCreatedIntW = 0;
                    fgCreatedIntH = 0;
                }
                if (g_cfg.preset != oldPreset ||
                    g_cfg.nrPasses != oldNrPasses ||
                    (g_cfg.nrPasses >= 2 && g_cfg.nrPass2Preset != oldNrPass2Preset) ||
                    g_cfg.fgMulti != oldFgMulti ||
                    g_cfg.useAutoMask != oldAutoMask ||
                    g_cfg.depthInverted != oldDepthInv ||
                    g_cfg.fgInvertMv != oldFgInvert ||
                    fabsf(g_cfg.fgFovDeg - oldFov) > 0.05f) {
                    g_forceResetNext = true;
                }

                int changes = 0;
                wchar_t toastMsg[128] = L"Live Config Reloaded";
                uint32_t toastCol = 0x76E000;
                if (g_cfg.preset != oldPreset) {
                    changes++;
                    wcscpy_s(toastMsg, g_cfg.preset == 1 ? L"Model: Full-FP8" : L"Model: Light-FP8");
                    toastCol = 0x38BDF8;
                }
                if (g_cfg.nrPasses != oldNrPasses) {
                    changes++;
                    if (g_cfg.nrPasses >= 2) {
                        swprintf_s(toastMsg, L"DLSS 5: 2-Pass (%s+%s)",
                            g_cfg.preset == 1 ? L"Full" : L"Light",
                            g_cfg.nrPass2Preset == 1 ? L"Full" : L"Light");
                    } else {
                        wcscpy_s(toastMsg, L"DLSS 5: 1-Pass");
                    }
                    toastCol = 0x76E000;
                }
                if (g_cfg.nrPass2Preset != oldNrPass2Preset) {
                    changes++;
                    wcscpy_s(toastMsg, g_cfg.nrPass2Preset == 1 ? L"Pass 2: Full-FP8" : L"Pass 2: Light-FP8");
                    toastCol = 0x38BDF8;
                }
                if (fabsf(g_cfg.nrPass2Intensity - oldNrPass2Int) > 0.004f) {
                    changes++; swprintf_s(toastMsg, L"Pass 2 Intensity: %.2f", g_cfg.nrPass2Intensity); toastCol = 0x38BDF8;
                }
                if (g_cfg.fgMulti != oldFgMulti) {
                    changes++;
                    wcscpy_s(toastMsg, g_cfg.fgMulti <= 1 ? L"FG: OFF (1x)"
                        : (g_cfg.fgMulti == 2 ? L"FG: 2x MFG"
                        : (g_cfg.fgMulti == 3 ? L"FG: 3x MFG" : L"FG: 4x MFG")));
                    toastCol = 0x76E000;
                }
                if (fabsf(g_cfg.intensity - oldIntensity) > 0.004f) {
                    changes++; swprintf_s(toastMsg, L"Intensity: %.2f", g_cfg.intensity); toastCol = 0x38BDF8;
                }
                if (fabsf(g_cfg.toneStrength - oldTone) > 0.004f) {
                    changes++; swprintf_s(toastMsg, L"Tone: %.2f", g_cfg.toneStrength); toastCol = 0x38BDF8;
                }
                if (fabsf(g_cfg.structureStrength - oldStructure) > 0.004f) {
                    changes++; swprintf_s(toastMsg, L"Structure: %.2f", g_cfg.structureStrength); toastCol = 0x38BDF8;
                }
                if (fabsf(g_cfg.skinStrength - oldSkin) > 0.004f) {
                    changes++; swprintf_s(toastMsg, L"Skin: %.2f", g_cfg.skinStrength); toastCol = 0x38BDF8;
                }
                if (fabsf(g_cfg.style - oldStyle) > 0.004f) {
                    changes++; swprintf_s(toastMsg, L"Style: %.2f", g_cfg.style); toastCol = 0x38BDF8;
                }
                if (g_cfg.useAutoMask != oldAutoMask) {
                    changes++; swprintf_s(toastMsg, L"AutoMask: %s", g_cfg.useAutoMask ? L"ON" : L"OFF"); toastCol = 0x76E000;
                }
                if (g_cfg.vsync != oldVsync) {
                    changes++; swprintf_s(toastMsg, L"Vsync: %s", g_cfg.vsync ? L"ON" : L"OFF"); toastCol = 0x38BDF8;
                }
                if (fabsf(g_cfg.refreshLimitHz - oldRefresh) > 0.004f) {
                    changes++;
                    if (g_cfg.refreshLimitHz <= 0.0f) wcscpy_s(toastMsg, L"Limit: Unlimited");
                    else swprintf_s(toastMsg, L"Limit: %.0f Hz", g_cfg.refreshLimitHz);
                    toastCol = 0x38BDF8;
                }
                if (g_cfg.producerPacing != oldPacing) {
                    changes++; swprintf_s(toastMsg, L"Pacing: %s", g_cfg.producerPacing ? L"ON" : L"OFF"); toastCol = 0x38BDF8;
                }
                if (g_cfg.fgInvertMv != oldFgInvert) {
                    changes++; swprintf_s(toastMsg, L"FG Invert MV: %s", g_cfg.fgInvertMv ? L"ON" : L"OFF"); toastCol = 0xFBBF24;
                }
                if (g_cfg.depthInverted != oldDepthInv || fabsf(g_cfg.fgFovDeg - oldFov) > 0.004f || g_cfg.pauseWhenUnfocused != oldPauseUnfocused) {
                    changes++; wcscpy_s(toastMsg, L"Live Config Reloaded"); toastCol = 0x76E000;
                }
                if (changes != 1) {
                    wcscpy_s(toastMsg, L"Live Config Reloaded");
                    toastCol = 0x76E000;
                }
                TriggerToast(toastMsg, toastCol);
                g_forceSyncNow = true;
                Log("Live hot-reload triggered from Dashboard (seq=%u, changes=%d)", curReloadSeq, changes);
            }
            HWND fg = GetForegroundWindow();
            DWORD fgPid = 0;
            if (fg) GetWindowThreadProcessId(fg, &fgPid);
            bool gameFg = (!g_cfg.pauseWhenUnfocused || !gameHwnd || !IsWindow(gameHwnd)) ? true
                : (fg == gameHwnd || fg == overlayHwnd || fgPid == shm->producerPid || fgPid == GetCurrentProcessId());
            if (!gameFg && g_cfg.pauseWhenUnfocused != 0 && gameHwnd && IsWindow(gameHwnd) && !IsIconic(gameHwnd) && fg && fgPid != 0) {
                HMONITOR monFg   = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
                HMONITOR monGame = MonitorFromWindow(gameHwnd, MONITOR_DEFAULTTONEAREST);
                if (monFg != nullptr && monGame != nullptr && monFg != monGame && IsBridgeDashboardPid(fgPid)) {
                    gameFg = true;
                }
            }

            bool wantActive = g_armed.load() && g_overlayVisible.load() && gameFg;
            shm->bridgeActive = wantActive ? 1u : 0u;

            // Compute exact producer pacing target (e.g. 140.0 / 3 = 46.667 fps) in 3D, or clean 60 fps in 2D Menu Bypass!
            int curView = g_viewMode.load();
            int wantMult = std::min(fgMaxMult, g_fgMultiLive.load());
            if (wantActive && g_cfg.producerPacing && fgHealthy && curView == 0 && wantMult >= 2 && lastFrameHad3D && g_cfg.refreshLimitHz > 10.0f) {
                shm->targetProducerFps = (g_cfg.refreshLimitHz / (float)wantMult) * 0.997f;
            } else if (wantActive && g_cfg.producerPacing && no3dStreak >= 3) {
                shm->targetProducerFps = 60.0f;
            } else {
                shm->targetProducerFps = 0.0f;
            }

            if (wantActive && !wasActive) {
                wasActive = true;
                lastFrameTick.QuadPart = 0;
                lastPublishQpc = 0;
                hasFirstEmaInterval = false;
                emaIntervalMs = (shm->targetProducerFps > 10.0f) ? (1000.0 / (double)shm->targetProducerFps) : 21.4;
                g_forceResetNext = true;
                Log("Bridge ACTIVE (armed=1 fg=%d pacing=%.2f fps)", gameFg ? 1 : 0, shm->targetProducerFps);
            } else if (!wantActive && wasActive) {
                wasActive = false;
                lastFrameTick.QuadPart = 0;
                lastPublishQpc = 0;
                hasFirstEmaInterval = false;
                g_forceResetNext = true;
                Log("Bridge PAUSED (zero GPU/PCIe burn: armed=%d vis=%d gameFg=%d)",
                    g_armed.load() ? 1 : 0, g_overlayVisible.load() ? 1 : 0, gameFg ? 1 : 0);
            }

            bool wantShow = wantActive && !g_cfg.headlessTest && (lastConsumedFid > 0);
            if (wantShow) {
                RECT targetRect = { 0, 0, (LONG)outW, (LONG)outH };
                if (gameHwnd && IsWindow(gameHwnd)) {
                    HMONITOR hMon = MonitorFromWindow(gameHwnd, MONITOR_DEFAULTTONEAREST);
                    MONITORINFO mi = { sizeof(mi) };
                    RECT wr = {};
                    GetWindowRect(gameHwnd, &wr);
                    if (hMon && GetMonitorInfoW(hMon, &mi)) {
                        LONG monW = mi.rcMonitor.right - mi.rcMonitor.left;
                        LONG monH = mi.rcMonitor.bottom - mi.rcMonitor.top;
                        LONG winW = wr.right - wr.left;
                        LONG winH = wr.bottom - wr.top;
                        if (winW >= monW - 16 && winH >= monH - 16) {
                            targetRect = mi.rcMonitor;
                        } else if (winW > 0 && winH > 0) {
                            RECT cr = {}; GetClientRect(gameHwnd, &cr);
                            POINT tl = { cr.left, cr.top }; ClientToScreen(gameHwnd, &tl);
                            targetRect = { tl.x, tl.y, tl.x + (cr.right - cr.left), tl.y + (cr.bottom - cr.top) };
                        } else {
                            targetRect = mi.rcMonitor;
                        }
                    }
                }
                bool rectChanged = !EqualRect(&targetRect, &lastRect);
                bool obscured = false;
                if (overlayShown) {
                    for (HWND prev = GetWindow(overlayHwnd, GW_HWNDPREV); prev != nullptr; prev = GetWindow(prev, GW_HWNDPREV)) {
                        if (!IsWindowVisible(prev)) continue;
                        RECT pr = {};
                        if (GetWindowRect(prev, &pr) && !IsRectEmpty(&pr)) {
                            RECT inter = {};
                            if (IntersectRect(&inter, &pr, &targetRect)) {
                                obscured = true;
                                break;
                            }
                        }
                    }
                }
                if (!overlayShown || rectChanged || obscured) {
                    if (!overlayShown) ShowWindow(overlayHwnd, SW_SHOWNOACTIVATE);
                    SetWindowPos(overlayHwnd, HWND_TOPMOST,
                        targetRect.left, targetRect.top,
                        targetRect.right - targetRect.left, targetRect.bottom - targetRect.top,
                        SWP_NOACTIVATE | SWP_SHOWWINDOW);
                    lastRect = targetRect;
                    if (!overlayShown) {
                        overlayShown = true;
                        isShown = true;
                        Log("Overlay SHOWN: rect=(%ld,%ld,%ldx%ld) fgPid=%lu",
                            targetRect.left, targetRect.top,
                            targetRect.right - targetRect.left, targetRect.bottom - targetRect.top, fgPid);
                    }
                }
            } else if (!wantShow && overlayShown) {
                ShowWindow(overlayHwnd, SW_HIDE);
                overlayShown = false;
                isShown = false;
                SetRectEmpty(&lastRect);
                Log("Overlay HIDDEN: armed=%d vis=%d gameFg=%d", g_armed.load() ? 1 : 0, g_overlayVisible.load() ? 1 : 0, gameFg ? 1 : 0);
            }

            // Publish live DLSS status badge to RTSS once per 1000ms (matching OverlayEditor, diff-checked, zero lock stall!)
            double sinceOsdMs = (lastOsdTick.QuadPart == 0) ? 9999.0 : (double)(now.QuadPart - lastOsdTick.QuadPart) * 1000.0 / (double)freq.QuadPart;
            if (!g_cfg.headlessTest && (sinceOsdMs >= 1000.0 || g_forceResetNext.load())) {
                lastOsdTick = now;
                char osdBuf[1024] = {};
                const char* hdrStr = isHdr ? "<C=FBBF24>HDR10<C>" : "<C=94A3B8>SDR<C>";
                if (!g_armed.load()) {
                    snprintf(osdBuf, sizeof(osdBuf),
                        "<P=-1,-9><C=64748B><B=3,15><C><P=-2,-9><S=78><C=94A3B8>BRIDGE STANDBY<C><P=-24,-9><C=64748B>Ctrl+Alt+F10<C><S>"
                        "<P=-1,-10><C=334155><B=3,15><C><P=-2,-10><S=78><C=64748B>Native Game GPU Only<C><S>");
                } else if (!wasActive) {
                    snprintf(osdBuf, sizeof(osdBuf),
                        "<P=-1,-9><C=64748B><B=3,15><C><P=-2,-9><S=78><C=94A3B8>BRIDGE PAUSED<C><P=-24,-9><C=64748B>Alt-Tab Idle<C><S>"
                        "<P=-1,-10><C=334155><B=3,15><C><P=-2,-10><S=78><C=64748B>Zero GPU / PCIe Burn<C><S>");
                } else {
                    const char* qLabel = InferDlssQualityLabel(curMvW, outW);
                    const char* qShort = (strcmp(qLabel, "Balanced") == 0) ? "Bal" : ((strcmp(qLabel, "Quality") == 0) ? "Qual" : qLabel);
                    const char* nrModel = (g_cfg.preset == 1) ? "Full-FP8" : "Light-FP8";
                    double baseFps = (emaIntervalMs > 1.0) ? (1000.0 / emaIntervalMs) : 0.0;
                    char fgPart[128] = {};
                    if (curView == 1) {
                        snprintf(fgPart, sizeof(fgPart), "<C=FBBF24>SPLIT VIEW<C>");
                    } else if (curView == 2) {
                        snprintf(fgPart, sizeof(fgPart), "<C=94A3B8>INPUT ONLY<C>");
                    } else if (wantMult <= 1) {
                        snprintf(fgPart, sizeof(fgPart), "<C=94A3B8>FG OFF<C>");
                    } else if (!lastFrameHad3D) {
                        snprintf(fgPart, sizeof(fgPart), "<C=94A3B8>FG %dx(2D)<C>", wantMult);
                    } else if (!fgHealthy) {
                        snprintf(fgPart, sizeof(fgPart), "<C=FB7185>FG ERR<C>");
                    } else {
                        snprintf(fgPart, sizeof(fgPart), "<C=4ADE80>FG %dx<C> <C=7DD3FC>(%.0f)<C>", wantMult, baseFps);
                    }
                    int latX10 = g_bridgeLatMsX10.load();
                    char latPart[64] = {};
                    if (latX10 > 0) {
                        int latInt = (latX10 + 5) / 10;
                        const char* latCol = (latInt <= 20) ? "4ADE80" : ((latInt <= 35) ? "38BDF8" : "FBBF24");
                        snprintf(latPart, sizeof(latPart), " <C=%s>+%dms<C>", latCol, latInt);
                    }
                    if (no3dStreak >= 3) {
                        snprintf(osdBuf, sizeof(osdBuf),
                            "<P=-1,-9><C=38BDF8><B=3,15><C><P=-2,-9><S=78><C=38BDF8>SR<C>  <C=94A3B8>Menu / 2D -> 4K<C><P=-24,-9>%s<S>"
                            "<P=-1,-10><C=64748B><B=3,15><C><P=-2,-10><S=78><C=64748B>NR5 MENU BYPASS<C><P=-24,-10><C=64748B>Low Power<C><S>",
                            hdrStr);
                    } else if (curMvW > 0 && curMvH > 0) {
                        snprintf(osdBuf, sizeof(osdBuf),
                            "<P=-1,-9><C=38BDF8><B=3,15><C><P=-2,-9><S=78><C=38BDF8>SR<C>  <C=E2E8F0>%ux%u<C> <C=94A3B8>%s->4K<C><P=-24,-9>%s%s<S>"
                            "<P=-1,-10><C=76E000><B=3,15><C><P=-2,-10><S=78><C=76E000>NR5<C> <C=E2E8F0>%s<C> <C=94A3B8>%.2f/%.2f<C><P=-24,-10>%s<S>",
                            curMvW, curMvH, qShort, hdrStr, latPart,
                            nrModel, g_cfg.intensity, g_cfg.toneStrength, fgPart);
                    } else {
                        snprintf(osdBuf, sizeof(osdBuf),
                            "<P=-1,-9><C=38BDF8><B=3,15><C><P=-2,-9><S=78><C=38BDF8>SR<C>  <C=94A3B8>2D / Load -> 4K<C><P=-24,-9>%s%s<S>"
                            "<P=-1,-10><C=76E000><B=3,15><C><P=-2,-10><S=78><C=76E000>NR5<C> <C=E2E8F0>%s<C> <C=94A3B8>%.2f/%.2f<C><P=-24,-10>%s<S>",
                            hdrStr, latPart, nrModel, g_cfg.intensity, g_cfg.toneStrength, fgPart);
                    }
                }
                RtssUpdateOsd(osdBuf);
                // Publish live status to Dashboard via shared memory every ~1s
                shm->live.fgMultiLive    = (uint32_t)g_fgMultiLive.load();
                shm->live.presetLive     = (uint32_t)g_cfg.preset;
                shm->live.viewModeLive   = (uint32_t)g_viewMode.load();
                shm->live.menuBypassLive = (no3dStreak >= 3) ? 1u : 0u;
                shm->live.mvWidth        = curMvW;
                shm->live.mvHeight       = curMvH;
                shm->live.baseFps        = (emaIntervalMs > 1.0) ? (float)(1000.0 / emaIntervalMs) : 0.0f;
                int latX10Live = g_bridgeLatMsX10.load();
                int gpuX10Live = g_bridgeGpuMsX10.load();
                if (latX10Live > 0) shm->live.bridgeLatMs = (float)latX10Live / 10.0f;
                if (gpuX10Live > 0) shm->live.gpuLatMs    = (float)gpuX10Live / 10.0f;
            }
        }

        // Completely idle (zero GPU work, zero PCIe traffic) when disarmed or Alt-Tab'd!
        if (!wasActive) {
            Sleep(16);
            continue;
        }

        // Advance shm->consumedFrameId immediately once Worker GPU async DMA finishes reading sharedBuf (~1.5ms),
        // releasing cross-adapter ring slots promptly while still guaranteeing zero slot-overwrite tearing!
        if (hasAsyncCopy) {
            uint64_t doneCopy = workerCopyFence->GetCompletedValue();
            uint64_t bestFid = 0;
            for (uint32_t i = 0; i < kFgSets; ++i) {
                if (copyAllocVals[i] > 0 && copyAllocVals[i] <= doneCopy && copySlotFid[i] > bestFid) {
                    bestFid = copySlotFid[i];
                }
            }
            if (bestFid > 0) AdvanceMonotonicU64(&shm->consumedFrameId, bestFid);
        }

        uint64_t latestFid = shm->latestFrameId;
        if (latestFid == 0 || latestFid <= lastConsumedFid) {
            if (published) {
                // Auto-reset event retains a wake between the id check and
                // the wait. A timeout only services controls or shutdown.
                if (WaitForSingleObject(published, 5) == WAIT_OBJECT_0) ++wakeCount;
                continue;
            }
            uint64_t nextTarget = lastConsumedFid + 1;
            if (sharedFence->GetCompletedValue() < nextTarget) {
                ResetEvent(sharedFenceEv);
                if (SUCCEEDED(sharedFence->SetEventOnCompletion(nextTarget, sharedFenceEv)) &&
                    sharedFence->GetCompletedValue() < nextTarget) {
                    WaitForSingleObject(sharedFenceEv, 4);
                }
            } else {
                Sleep(1);
            }
            continue;
        }

        // While connected the release fence protects every outstanding
        // slot. Drain a short burst in order instead of discarding a frame
        // when two CPU publications coalesce into one wake-up.
        if (readerDone && lastConsumedFid && latestFid > lastConsumedFid + 1 &&
            latestFid - lastConsumedFid <= kRingSlots &&
            shm->slots[(lastConsumedFid + 1) % kRingSlots].frameId == lastConsumedFid + 1)
            latestFid = lastConsumedFid + 1;

        uint32_t slotIdx = (uint32_t)(latestFid % kRingSlots);
        XProcSlotMeta meta = shm->slots[slotIdx];
        MemoryBarrier();
        if (meta.frameId != latestFid) {
            Sleep(1);
            continue;
        }

        bool curHas3D = (meta.hasDepth != 0 && meta.hasMVec != 0);
        if (curHas3D) {
            if (no3dStreak >= 3) g_forceResetNext = true; // Clean reset when leaving menu back into 3D
            no3dStreak = 0;
        } else {
            if (no3dStreak < 100) no3dStreak++;
        }
        bool menuBypass = (no3dStreak >= 3);
        if (curHas3D != lastFrameHad3D) {
            lastFrameHad3D = curHas3D;
            g_forceSyncNow = true; // Update producer pacing & OSD immediately when entering/leaving menus!
        }

        // Dynamic Output Resize & ColorSpace Sync (e.g. resolution change, SDR <-> HDR toggle, or SetColorSpace1)
        DXGI_FORMAT rawNewFmt = ResolveCopyableFormat((DXGI_FORMAT)meta.colorFormat);
        DXGI_FORMAT newOutFmt = (rawNewFmt == DXGI_FORMAT_R10G10B10A2_UNORM || rawNewFmt == DXGI_FORMAT_R16G16B16A16_FLOAT)
            ? rawNewFmt : DXGI_FORMAT_R8G8B8A8_UNORM;
        uint32_t curGameCs = shm->gameColorSpace;
        bool sizeChanged = (meta.colorWidth >= 640 && meta.colorHeight >= 360 && (meta.colorWidth != outW || meta.colorHeight != outH));
        bool fmtChanged  = (meta.colorFormat != 0 && newOutFmt != outFmt);
        bool csChanged   = (curGameCs != lastGameCs);
        if (sizeChanged || fmtChanged || csChanged) {
            bool dispHdr = IsDisplayHdrActive(ad, swapChain);
            bool newIsHdr = isHdr;
            DXGI_COLOR_SPACE_TYPE targetCs = ResolveOutputColorSpace(newOutFmt, curGameCs, dispHdr, newIsHdr);
            lastGameCs = curGameCs;

            if (sizeChanged || fmtChanged) {
                g_pres.pauseReq.store(true);
                SetEvent(g_pres.jobEv);
                for (int wMs = 0; wMs < 500 && !g_pres.pausedAck.load(); ++wMs) {
                    Sleep(1);
                }
                EnterCriticalSection(&g_pres.jobCs);
                for (int j = 0; j < 2; ++j) g_pres.fifo[j].valid = false;
                g_pres.fifoHead = 0;
                g_pres.fifoCount = 0;
                LeaveCriticalSection(&g_pres.jobCs);
                for (uint32_t i = 0; i < kFgSets; ++i) g_pres.setInUse[i].store(0);

                WaitGpuQueue(queue, &queueCs, fgReadyFence, localEv, fgFenceVal);
                if (hasAsyncCopy) {
                    WaitFenceTimeoutMs(workerCopyFence, copyFenceVal, copyEv, 2000);
                }
                if (g_pres.presFence && g_pres.presEv) {
                    WaitGpuQueue(presentQueue, nullptr, g_pres.presFence, g_pres.presEv, g_pres.presFenceVal);
                }

                if (fgHandle && pFgRel) { pFgRel(fgHandle); fgHandle = nullptr; }
                fgCreatedIntW = 0; fgCreatedIntH = 0;
                releasePass2Resources();
                if (nrHandle && pRelease) { pRelease(nrHandle); nrHandle = nullptr; }
                for (uint32_t i = 0; i < kFgSets; ++i) {
                    if (g_pres.texReal[i])      { g_pres.texReal[i]->Release();      g_pres.texReal[i] = nullptr; }
                    if (g_pres.texColorSnap[i]) { g_pres.texColorSnap[i]->Release(); g_pres.texColorSnap[i] = nullptr; }
                    for (uint32_t g = 0; g < kMaxGen; ++g) {
                        if (g_pres.texGen[i][g]) { g_pres.texGen[i][g]->Release(); g_pres.texGen[i][g] = nullptr; }
                    }
                    if (texDepth[i]) { texDepth[i]->Release(); texDepth[i] = nullptr; }
                    if (texMVec[i])  { texMVec[i]->Release();  texMVec[i] = nullptr; }
                }
                if (g_pres.texSeam) { g_pres.texSeam->Release(); g_pres.texSeam = nullptr; }
                curDepthW = curDepthH = curDepthFmt = 0;
                curMvW = curMvH = curMvFmt = 0;

                uint32_t oldW = outW, oldH = outH;
                DXGI_FORMAT oldFmt = outFmt;
                bool oldIsHdr = isHdr;
                DXGI_COLOR_SPACE_TYPE oldOutputCs = curOutputCs;

                uint32_t newW = (meta.colorWidth >= 640 && meta.colorHeight >= 360) ? meta.colorWidth : outW;
                uint32_t newH = (meta.colorWidth >= 640 && meta.colorHeight >= 360) ? meta.colorHeight : outH;
                UINT scFlags = (allowTearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0)
                             | DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
                HRESULT rhr = swapChain->ResizeBuffers(kScBufs, newW, newH, newOutFmt, scFlags);
                if (SUCCEEDED(rhr)) {
                    outW = newW;
                    outH = newH;
                    outFmt = newOutFmt;
                    isHdr = newIsHdr;
                    curOutputCs = targetCs;
                    swapChain->SetColorSpace1(curOutputCs);
                } else {
                    Log("ERROR: Dynamic Output ResizeBuffers failed (%ux%u fmt=%u -> %ux%u fmt=%u hr=0x%08X), rolling back",
                        oldW, oldH, (unsigned)oldFmt, newW, newH, (unsigned)newOutFmt, (unsigned)rhr);
                    outW = oldW;
                    outH = oldH;
                    outFmt = oldFmt;
                    isHdr = oldIsHdr;
                    curOutputCs = oldOutputCs;
                }
                shm->live.isHdr = isHdr ? 1u : 0u;
                g_pres.outW = outW;
                g_pres.outH = outH;
                g_pres.outFmt = outFmt;
                g_pres.isHdr = isHdr;

                allocOutputTextures();
                if (!buildNrFeature()) {
                    Log("ERROR: buildNrFeature failed during Dynamic Output Resize (%ux%u)", outW, outH);
                    g_pres.pauseReq.store(false);
                    g_quit.store(true);
                    break;
                }

                aspect = (float)outW / (float)outH;
                viewToClip[0] = focal / aspect;
                clipToView[0] = aspect / focal;
                g_forceResetNext = true;
                g_forceSyncNow = true;
                Log("Dynamic Output Resize: %ux%u -> %ux%u fmt=%u dispHdr=%d gameCs=%u -> cs=%u (HDR=%d, hr=0x%08X)",
                    oldW, oldH, outW, outH, (unsigned)outFmt, dispHdr ? 1 : 0, curGameCs, (unsigned)curOutputCs, isHdr ? 1 : 0, (unsigned)rhr);
                g_pres.pauseReq.store(false);
            } else if (targetCs != curOutputCs || newIsHdr != isHdr) {
                g_pres.pauseReq.store(true);
                SetEvent(g_pres.jobEv);
                for (int wMs = 0; wMs < 500 && !g_pres.pausedAck.load(); ++wMs) {
                    Sleep(1);
                }
                if (g_pres.presFence && g_pres.presEv) {
                    WaitGpuQueue(presentQueue, nullptr, g_pres.presFence, g_pres.presEv, g_pres.presFenceVal);
                }
                if (newIsHdr != isHdr && fgHandle && pFgRel) {
                    WaitGpuQueue(queue, &queueCs, fgReadyFence, localEv, fgFenceVal);
                    pFgRel(fgHandle);
                    fgHandle = nullptr;
                    fgCreatedIntW = 0; fgCreatedIntH = 0;
                }
                curOutputCs = targetCs;
                isHdr = newIsHdr;
                shm->live.isHdr = isHdr ? 1u : 0u;
                g_pres.isHdr = isHdr;
                swapChain->SetColorSpace1(curOutputCs);
                g_forceResetNext = true;
                g_forceSyncNow = true;
                Log("Dynamic ColorSpace: dispHdr=%d gameCs=%u -> cs=%u (HDR=%d)",
                    dispHdr ? 1 : 0, curGameCs, (unsigned)curOutputCs, isHdr ? 1 : 0);
                g_pres.pauseReq.store(false);
            }
        }

        // Allocate/resize per-set Depth & MVec rings + DLSS-G feature on render-size change
        if (meta.hasDepth && (meta.depthWidth != curDepthW || meta.depthHeight != curDepthH || meta.depthFormat != curDepthFmt)) {
            if (hasAsyncCopy) {
                WaitFenceTimeoutMs(workerCopyFence, copyFenceVal, copyEv, 2000);
            }
            WaitGpuQueue(queue, &queueCs, fgReadyFence, localEv, fgFenceVal);
            for (uint32_t i = 0; i < kFgSets; ++i) {
                if (texDepth[i]) { texDepth[i]->Release(); texDepth[i] = nullptr; }
                texDepth[i] = CreateLocalTex2D(dev, meta.depthWidth, meta.depthHeight, (DXGI_FORMAT)meta.depthFormat,
                    D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS, D3D12_RESOURCE_STATE_COMMON);
            }
            curDepthW = meta.depthWidth; curDepthH = meta.depthHeight; curDepthFmt = meta.depthFormat;
            Log("Allocated Worker GPU Depth ring (x%u): %ux%u fmt=%u", kFgSets, curDepthW, curDepthH, curDepthFmt);
        }
        if (meta.hasMVec && (meta.mvWidth != curMvW || meta.mvHeight != curMvH || meta.mvFormat != curMvFmt)) {
            if (hasAsyncCopy) {
                WaitFenceTimeoutMs(workerCopyFence, copyFenceVal, copyEv, 2000);
            }
            WaitGpuQueue(queue, &queueCs, fgReadyFence, localEv, fgFenceVal);
            for (uint32_t i = 0; i < kFgSets; ++i) {
                if (texMVec[i]) { texMVec[i]->Release(); texMVec[i] = nullptr; }
                texMVec[i] = CreateLocalTex2D(dev, meta.mvWidth, meta.mvHeight, (DXGI_FORMAT)meta.mvFormat,
                    D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS, D3D12_RESOURCE_STATE_COMMON);
            }
            curMvW = meta.mvWidth; curMvH = meta.mvHeight; curMvFmt = meta.mvFormat;
            Log("Allocated Worker GPU MVec ring (x%u): %ux%u fmt=%u", kFgSets, curMvW, curMvH, curMvFmt);
            ensureFgFeature(curMvW, curMvH);
        }
        if (meta.hasMVec && fgAvailable && fgHealthy && !fgHandle && curMvW > 0 && curMvH > 0) {
            ensureFgFeature(curMvW, curMvH);
        }

        // Find a free ring set not held by the presenter
        uint32_t s = setCursor % kFgSets;
        bool gotSet = false;
        for (int tries = 0; tries < (int)kFgSets; ++tries) {
            uint32_t cand = (setCursor + tries) % kFgSets;
            if (g_pres.setInUse[cand].load() != 0) continue;
            if (g_pres.reuseAfter[cand] && g_pres.presFence->GetCompletedValue() < g_pres.reuseAfter[cand]) continue;
            s = cand; gotSet = true; break;
        }
        if (!gotSet) {
            Sleep(1);
            continue;
        }
        setCursor = (s + 1) % kFgSets;

        if (lastConsumedFid > 0 && latestFid > lastConsumedFid + 1) {
            statSkipped += (latestFid - lastConsumedFid - 1);
        }

        if (hasAsyncCopy && !WaitFenceSafe(dev, workerCopyFence, copyAllocVals[s], copyEv)) break;
        if (!WaitFenceSafe(dev, fgReadyFence, allocFenceVals[s], localEv)) break;

        LARGE_INTEGER frameNow;
        QueryPerformanceCounter(&frameNow);
        // Measure emaIntervalMs from Process A's true publishQpc delta (decoupled from Worker/Presenter waits!)
        uint64_t fidDelta = (lastConsumedFid > 0 && latestFid > lastConsumedFid) ? (latestFid - lastConsumedFid) : 1;
        double dt = 0.0;
        bool hasDt = false;
        if (meta.publishQpc > 0 && lastPublishQpc > 0 && meta.publishQpc > lastPublishQpc) {
            dt = ((double)(meta.publishQpc - lastPublishQpc) * 1000.0 / (double)freq.QuadPart) / (double)fidDelta;
            hasDt = true;
        } else if (lastFrameTick.QuadPart > 0) {
            dt = (double)(frameNow.QuadPart - lastFrameTick.QuadPart) * 1000.0 / (double)freq.QuadPart;
            hasDt = true;
        }
        double curFrameDtMs = hasDt ? dt : 0.0;
        if (hasDt && fidDelta < 2 && dt >= 1.0 && dt <= 125.0) {
            if (!hasFirstEmaInterval) {
                emaIntervalMs = dt;
                hasFirstEmaInterval = true;
            } else {
                double clampedDt = std::max(emaIntervalMs * 0.65, std::min(emaIntervalMs * 1.45, dt));
                emaIntervalMs = emaIntervalMs * 0.88 + clampedDt * 0.12;
            }
        }
        if (meta.publishQpc > 0 && frameNow.QuadPart > meta.publishQpc) {
            double rxMs = (double)(frameNow.QuadPart - meta.publishQpc) * 1000.0 / (double)freq.QuadPart;
            if (rxMs < 500.0) {
                rxSumMs += rxMs;
                rxSamples++;
            }
        }
        lastPublishQpc = meta.publishQpc;
        lastFrameTick = frameNow;

        uint64_t slotBase = (uint64_t)slotIdx * kSlotStride;
        ID3D12Resource* texCol   = g_pres.texColorSnap[s];
        ID3D12Resource* texReal  = g_pres.texReal[s];
        ID3D12Resource* curDepth = texDepth[s];
        ID3D12Resource* curMVec  = texMVec[s];
        bool bindDepth = (meta.hasDepth && curDepth != nullptr);
        bool bindMVec  = (meta.hasMVec  && curMVec  != nullptr);

        {
            uint64_t sDone = sharedFence ? sharedFence->GetCompletedValue() : latestFid;
            uint64_t sLag = (latestFid > sDone) ? (latestFid - sDone) : 0;
            sLagSum += sLag;
            lagSamples++;
        }

        // ---- STEP 1 (v2): Async DMA Download (SysMem -> Worker GPU VRAM) on dedicated COPY queue! ----
        // Overlaps in hardware with Tensor Cores running DLSS 5 + DLSS-G on the previous set!
        if (hasAsyncCopy) {
            // The allocator is retired only by the final color submission's
            // workerCopyFence, which also covers any earlier plane submission.
            auto copyPlanes = [&](ID3D12GraphicsCommandList* list) {
                if (bindDepth) {
                    D3D12_TEXTURE_COPY_LOCATION dst = { curDepth, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
                    D3D12_TEXTURE_COPY_LOCATION src = {};
                    src.pResource = sharedBuf;
                    src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                    src.PlacedFootprint.Offset = slotBase + kDepthOff;
                    src.PlacedFootprint.Footprint = { (DXGI_FORMAT)meta.depthFormat, meta.depthWidth, meta.depthHeight, 1, meta.depthRowPitch };
                    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
                }
                if (bindMVec) {
                    D3D12_TEXTURE_COPY_LOCATION dst = { curMVec, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
                    D3D12_TEXTURE_COPY_LOCATION src = {};
                    src.pResource = sharedBuf;
                    src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                    src.PlacedFootprint.Offset = slotBase + kMVecOff;
                    src.PlacedFootprint.Footprint = { (DXGI_FORMAT)meta.mvFormat, meta.mvWidth, meta.mvHeight, 1, meta.mvRowPitch };
                    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
                }
            };
            const bool split = planeCl && (bindDepth || bindMVec);
            copyAllocs[s]->Reset();
            if (split) {
                if (FAILED(planeCl->Reset(copyAllocs[s], nullptr))) {
                    Log("ERROR: plane command list reset failed");
                    break;
                }
                planeTime.begin(planeCl, s);
                copyPlanes(planeCl);
                planeTime.end(planeCl, s);
                if (FAILED(planeCl->Close()) || FAILED(copyQueue->Wait(planesReady, latestFid))) {
                    Log("ERROR: plane copy submission failed");
                    break;
                }
                ID3D12CommandList* early[] = { planeCl };
                copyQueue->ExecuteCommandLists(1, early);
                planeTime.submitted(s);
                ++splitReads;
            }
            copyCl->Reset(copyAllocs[s], nullptr);
            downloadTime.begin(copyCl, s);

            // All 3 textures are in COMMON (auto-promote to COPY_DEST, auto-decay to COMMON on ExecuteCommandLists)
            {
                D3D12_TEXTURE_COPY_LOCATION dst = { texCol, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
                D3D12_TEXTURE_COPY_LOCATION src = {};
                src.pResource = sharedBuf;
                src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                src.PlacedFootprint.Offset = slotBase + kColorOff;
                src.PlacedFootprint.Footprint = { outFmt, std::min(meta.colorWidth, outW), std::min(meta.colorHeight, outH), 1, meta.colorRowPitch };
                copyCl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
            }
            if (!split) copyPlanes(copyCl);
            downloadTime.end(copyCl, s);
            copyCl->Close();

            copyQueue->Wait(sharedFence, latestFid);
            ID3D12CommandList* cLists[] = { copyCl };
            copyQueue->ExecuteCommandLists(1, cLists);
            copyFenceVal++;
            copyQueue->Signal(workerCopyFence, copyFenceVal);
            if (readerDone && FAILED(copyQueue->Signal(readerDone, latestFid + 1))) {
                Log("ERROR: failed to release shared slot on worker COPY queue");
                break;
            }
            downloadTime.submitted(s);
            copyAllocVals[s] = copyFenceVal;
            copySlotFid[s] = latestFid;

            // Tensor Core queue waits on Worker GPU's own DMA engine (NOT PCIe directly!)
            EnterCriticalSection(&queueCs);
            queue->Wait(workerCopyFence, copyFenceVal);
            LeaveCriticalSection(&queueCs);
        } else {
            EnterCriticalSection(&queueCs);
            queue->Wait(sharedFence, latestFid);
            LeaveCriticalSection(&queueCs);
        }

        // ---- STEP 2: Tensor Core DLSS 5 + 3x DLSS MFG on workerQueue ----
        allocs[s]->Reset();
        cl->Reset(allocs[s], nullptr);

        auto barrier = [&](ID3D12Resource* res, D3D12_RESOURCE_STATES& cur, D3D12_RESOURCE_STATES dst) {
            if (!res || cur == dst) return;
            D3D12_RESOURCE_BARRIER b = {};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition.pResource = res;
            b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            b.Transition.StateBefore = cur;
            b.Transition.StateAfter  = dst;
            cl->ResourceBarrier(1, &b);
            cur = dst;
        };

        D3D12_RESOURCE_STATES stCol   = D3D12_RESOURCE_STATE_COMMON;
        D3D12_RESOURCE_STATES stDepth = D3D12_RESOURCE_STATE_COMMON;
        D3D12_RESOURCE_STATES stMVec  = D3D12_RESOURCE_STATE_COMMON;

        if (!hasAsyncCopy) {
            barrier(texCol, stCol, D3D12_RESOURCE_STATE_COPY_DEST);
            D3D12_TEXTURE_COPY_LOCATION dst = { texCol, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
            D3D12_TEXTURE_COPY_LOCATION src = {};
            src.pResource = sharedBuf;
            src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            src.PlacedFootprint.Offset = slotBase + kColorOff;
            src.PlacedFootprint.Footprint = { outFmt, std::min(meta.colorWidth, outW), std::min(meta.colorHeight, outH), 1, meta.colorRowPitch };
            cl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
            if (bindDepth) {
                barrier(curDepth, stDepth, D3D12_RESOURCE_STATE_COPY_DEST);
                D3D12_TEXTURE_COPY_LOCATION d2 = { curDepth, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
                D3D12_TEXTURE_COPY_LOCATION s2 = {}; s2.pResource = sharedBuf; s2.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                s2.PlacedFootprint.Offset = slotBase + kDepthOff;
                s2.PlacedFootprint.Footprint = { (DXGI_FORMAT)meta.depthFormat, meta.depthWidth, meta.depthHeight, 1, meta.depthRowPitch };
                cl->CopyTextureRegion(&d2, 0, 0, 0, &s2, nullptr);
            }
            if (bindMVec) {
                barrier(curMVec, stMVec, D3D12_RESOURCE_STATE_COPY_DEST);
                D3D12_TEXTURE_COPY_LOCATION d3 = { curMVec, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, { 0 } };
                D3D12_TEXTURE_COPY_LOCATION s3 = {}; s3.pResource = sharedBuf; s3.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                s3.PlacedFootprint.Offset = slotBase + kMVecOff;
                s3.PlacedFootprint.Footprint = { (DXGI_FORMAT)meta.mvFormat, meta.mvWidth, meta.mvHeight, 1, meta.mvRowPitch };
                cl->CopyTextureRegion(&d3, 0, 0, 0, &s3, nullptr);
            }
        }

        int curView = g_viewMode.load();
        int effView = menuBypass ? 2 : curView;
        bool stutterSpike = (fidDelta >= 2) || (curFrameDtMs > 55.0) ||
                            (hasFirstEmaInterval && emaIntervalMs >= 5.0 &&
                             curFrameDtMs > std::max(34.0, emaIntervalMs * 2.1));
        int doReset = (g_forceResetNext.exchange(false) || meta.reset || !bindMVec || stutterSpike) ? 1 : 0;
        bool frameDidReset = (doReset != 0);

        const int wantMult = std::min(fgMaxMult, g_fgMultiLive.load());
        const bool runFg = effView == 0 && wantMult >= 2 && fgHandle && bindDepth && bindMVec;
        if (runFg) inferenceTime.begin(cl, s);
        // 2A. Run 4K DLSS 5 Neural Rendering -> texReal[s] (1-Pass or 2-Pass chained; bypassed in 2D menus)
        if (effView != 2) {
            int nrDoReset = (doReset || nrNeedsReset) ? 1 : 0;
            if (nrDoReset) frameDidReset = true;
            auto evalNrPass = [&](void* handle, ID3D12Resource* inColor, ID3D12Resource* outTex, float passIntensity) {
                params->Set("DLSSNR.Color", inColor);
                params->Set("DLSSNR.Output", outTex);
                params->Set("DLSSNR.ColorSubrectBaseX", 0u);   params->Set("DLSSNR.ColorSubrectBaseY", 0u);
                params->Set("DLSSNR.ColorSubrectWidth", outW); params->Set("DLSSNR.ColorSubrectHeight", outH);
                params->Set("DLSSNR.OutputSubrectBaseX", 0u);  params->Set("DLSSNR.OutputSubrectBaseY", 0u);
                params->Set("DLSSNR.OutputSubrectWidth", outW); params->Set("DLSSNR.OutputSubrectHeight", outH);

                if (bindDepth) {
                    params->Set("DLSSNR.Depth", curDepth);
                    params->Set("DLSSNR.DepthSubrectBaseX", 0u); params->Set("DLSSNR.DepthSubrectBaseY", 0u);
                    params->Set("DLSSNR.DepthSubrectWidth", curDepthW); params->Set("DLSSNR.DepthSubrectHeight", curDepthH);
                    params->Set("DLSSNR.DepthInverted", g_cfg.depthInverted);
                } else {
                    params->Set("DLSSNR.Depth", (ID3D12Resource*)nullptr);
                }

                if (bindMVec) {
                    float elapsedFactor = (lastConsumedFid > 0 && latestFid > lastConsumedFid)
                        ? (float)(latestFid - lastConsumedFid) : 1.0f;
                    if (elapsedFactor > 4.0f) elapsedFactor = 1.0f;
                    params->Set("DLSSNR.MVec", curMVec);
                    params->Set("DLSSNR.MVecSubrectBaseX", 0u); params->Set("DLSSNR.MVecSubrectBaseY", 0u);
                    params->Set("DLSSNR.MVecSubrectWidth", curMvW); params->Set("DLSSNR.MVecSubrectHeight", curMvH);
                    params->Set("DLSSNR.MVecScaleX", meta.mvScaleX * g_cfg.mvecSignX * elapsedFactor);
                    params->Set("DLSSNR.MVecScaleY", meta.mvScaleY * g_cfg.mvecSignY * elapsedFactor);
                    params->Set("DLSSNR.MVecOffsetX", 0.0f); params->Set("DLSSNR.MVecOffsetY", 0.0f);
                } else {
                    params->Set("DLSSNR.MVec", (ID3D12Resource*)nullptr);
                }

                params->Set("DLSSNR.Reset", nrDoReset);
                params->Set("DLSSNR.Intensity", passIntensity);
                params->Set("DLSSNR.LocalToneStrength", g_cfg.toneStrength);
                params->Set("DLSSNR.LocalStructureStrength", g_cfg.structureStrength);
                params->Set("DLSSNR.SkinStructureStrength", g_cfg.skinStrength);
                params->Set("DLSSNR.Style", g_cfg.style);
                params->Set("DLSSNR.UseAutoMask", g_cfg.useAutoMask);
                NVSDK_NGX_Result nrResult = pEval(cl, handle, params, nullptr);
                if (nrResult == NVSDK_NGX_Result_Success) ++statNrOk;
                else if (++statNrErr == 1) Log("WARNING: DLSS-NR eval err=0x%08X", nrResult);
            };

            barrier(texCol, stCol, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            if (bindDepth) barrier(curDepth, stDepth, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            if (bindMVec)  barrier(curMVec,  stMVec,  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

            bool runTwoPass = (g_cfg.nrPasses >= 2 && nrHandle2 != nullptr && texNrMid[s] != nullptr);
            if (!runTwoPass) {
                barrier(texReal, stReal[s], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                evalNrPass(nrHandle, texCol, texReal, g_cfg.intensity);
            } else {
                barrier(texNrMid[s], stNrMid[s], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                evalNrPass(nrHandle, texCol, texNrMid[s], g_cfg.intensity);
                barrier(texNrMid[s], stNrMid[s], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                barrier(texReal, stReal[s], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                evalNrPass(nrHandle2, texNrMid[s], texReal, g_cfg.nrPass2Intensity);
            }
            nrNeedsReset = false;
        } else {
            ++statBypass;
            nrNeedsReset = true;
        }

        if (runFg) inferenceTime.mark(cl, s, 1);
        // 2B. Run DLSS Multi-Frame Generation (2x / 3x / 4x) -> texGen[s][0..genCount-1]
        uint32_t genCount = 0;
        if (runFg) {
            uint32_t targetGen = (uint32_t)(wantMult - 1);
            int fgDoReset = (doReset || fgNeedsReset) ? 1 : 0;
            if (fgDoReset) frameDidReset = true;
            fgFrameId++;
            barrier(texReal, stReal[s], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            float invSign = g_fgInvertLive.load() ? -1.0f : 1.0f;
            float elapsedFactor = (lastConsumedFid > 0 && latestFid > lastConsumedFid)
                ? (float)(latestFid - lastConsumedFid) : 1.0f;
            if (elapsedFactor > 4.0f) elapsedFactor = 1.0f;
            float jx = meta.hasJitter ? meta.jitterX : 0.0f;
            float jy = meta.hasJitter ? meta.jitterY : 0.0f;

            bool allOk = true;
            for (uint32_t idx = 0; idx < targetGen; ++idx) {
                barrier(g_pres.texGen[s][idx], stGen[s][idx], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                params->Set("DLSSG.Backbuffer", texReal);
                params->Set("DLSSG.BackbufferFrameID", fgFrameId);
                params->Set("DLSSG.OutputInterpolated", g_pres.texGen[s][idx]);
                params->Set("DLSSG.OutputReal", (ID3D12Resource*)nullptr);
                params->Set("DLSSG.MVecs", curMVec);
                params->Set("DLSSG.MVecsSubrectBaseX", 0u);
                params->Set("DLSSG.MVecsSubrectBaseY", 0u);
                params->Set("DLSSG.MVecsSubrectWidth", curMvW);
                params->Set("DLSSG.MVecsSubrectHeight", curMvH);
                params->Set("DLSSG.MvecScaleX", meta.mvScaleX * g_cfg.mvecSignX * invSign * elapsedFactor);
                params->Set("DLSSG.MvecScaleY", meta.mvScaleY * g_cfg.mvecSignY * invSign * elapsedFactor);
                params->Set("DLSSG.Depth", curDepth);
                params->Set("DLSSG.DepthSubrectBaseX", 0u);
                params->Set("DLSSG.DepthSubrectBaseY", 0u);
                params->Set("DLSSG.DepthSubrectWidth", curDepthW);
                params->Set("DLSSG.DepthSubrectHeight", curDepthH);
                params->Set("DLSSG.JitterOffsetX", jx);
                params->Set("DLSSG.JitterOffsetY", jy);
                params->Set("DLSSG.Reset", fgDoReset);
                params->Set("DLSSG.MultiFrameCount", targetGen);
                params->Set("DLSSG.MultiFrameIndex", idx + 1u); // 1-indexed!
                params->Set("DLSSG.CameraFOV", fovRad);
                params->Set("DLSSG.CameraAspectRatio", aspect);
                params->Set("DLSSG.CameraNear", nearZ);
                params->Set("DLSSG.CameraFar", farZ);
                params->Set("DLSSG.CameraViewToClip", (void*)viewToClip);
                params->Set("DLSSG.ClipToCameraView", (void*)clipToView);
                params->Set("DLSSG.ClipToLensClip",   (void*)identity);
                params->Set("DLSSG.ClipToPrevClip",   (void*)identity);
                params->Set("DLSSG.PrevClipToClip",   (void*)identity);
                params->Set("DLSSG.CameraPosX", 0.0f); params->Set("DLSSG.CameraPosY", 0.0f); params->Set("DLSSG.CameraPosZ", 0.0f);
                params->Set("DLSSG.CameraFwdX", 0.0f); params->Set("DLSSG.CameraFwdY", 0.0f); params->Set("DLSSG.CameraFwdZ", 1.0f);
                params->Set("DLSSG.CameraUpX",  0.0f); params->Set("DLSSG.CameraUpY",  1.0f); params->Set("DLSSG.CameraUpZ",  0.0f);
                params->Set("DLSSG.CameraRightX", 1.0f); params->Set("DLSSG.CameraRightY", 0.0f); params->Set("DLSSG.CameraRightZ", 0.0f);
                params->Set("DLSSG.CameraMotionIncluded", 1);
                params->Set("DLSSG.OrthoProjection", 0);

                NVSDK_NGX_Result er = pFgEval(cl, fgHandle, params, nullptr);
                if (er != NVSDK_NGX_Result_Success) {
                    allOk = false;
                    statFgErrors++;
                    if (fgHealthy) { fgHealthy = false; g_forceSyncNow = true; }
                    if (statFgErrors <= 3) Log("WARNING: DLSS-G eval err=0x%08X idx=%u/%u", er, idx + 1, targetGen);
                    break;
                }
                ++statFgOk;
                barrier(g_pres.texGen[s][idx], stGen[s][idx], D3D12_RESOURCE_STATE_COPY_SOURCE);
            }
            if (allOk) {
                if (!fgHealthy) { fgHealthy = true; g_forceSyncNow = true; }
                fgNeedsReset = false;
                if (!fgDoReset && fgFrameId >= 2) genCount = targetGen;
            } else {
                fgNeedsReset = true;
            }
        } else {
            fgNeedsReset = true;
        }

        if (runFg) inferenceTime.end(cl, s);
        // Transition outputs for Presenter AND always return DMA-written textures cleanly back to COMMON!
        // (texColorSnap has ALLOW_SIMULTANEOUS_ACCESS: COMMON auto-promotes to COPY_SOURCE on presentQueue & COPY_DEST on copyQueue!)
        if (effView != 2) barrier(texReal, stReal[s], D3D12_RESOURCE_STATE_COPY_SOURCE);
        barrier(texCol, stCol, D3D12_RESOURCE_STATE_COMMON);
        if (bindDepth) barrier(curDepth, stDepth, D3D12_RESOURCE_STATE_COMMON);
        if (bindMVec)  barrier(curMVec,  stMVec,  D3D12_RESOURCE_STATE_COMMON);

        cl->Close();
        ID3D12CommandList* lists[] = { cl };
        EnterCriticalSection(&queueCs);
        queue->ExecuteCommandLists(1, lists);
        fgFenceVal++;
        queue->Signal(fgReadyFence, fgFenceVal);
        LeaveCriticalSection(&queueCs);
        allocFenceVals[s] = fgFenceVal;
        if (runFg) inferenceTime.submitted(s);
        {
            uint64_t fDone = fgReadyFence ? fgReadyFence->GetCompletedValue() : fgFenceVal;
            uint64_t fLag = (fgFenceVal > fDone) ? (fgFenceVal - fDone) : 0;
            fLagSum += fLag;
        }

        // Hand off set s into the 2-slot FIFO for the dedicated Presenter Thread
        g_pres.setInUse[s].store(1);
        EnterCriticalSection(&g_pres.jobCs);
        if (g_pres.fifoCount == 2) {
            const PresentJob& dropped = g_pres.fifo[g_pres.fifoHead];
            // Dropping a queued presentation does not mean DMA has finished.
            // The normal completed-fence scan will retire its shared slot.
            g_pres.setInUse[dropped.setIdx].store(0);
            g_pres.fifoHead = (g_pres.fifoHead + 1) % 2;
            g_pres.fifoCount--;
            statFifoDrop++;
        }
        int tail = (g_pres.fifoHead + g_pres.fifoCount) % 2;
        g_pres.fifo[tail] = { s, genCount, fgFenceVal, emaIntervalMs, effView, meta.publishQpc, latestFid, true };
        g_pres.fifoCount++;
        LeaveCriticalSection(&g_pres.jobCs);
        SetEvent(g_pres.jobEv);

        statFrames++;
        if (bindDepth)      statWithDepth++;
        if (bindMVec)       statWithMVec++;
        if (meta.hasJitter) statWithJitter++;
        if (frameDidReset)  statResets++;
        lastConsumedFid = latestFid;

        if (!loggedFirstFrame) {
            loggedFirstFrame = true;
            g_forceSyncNow = true;
            Log("FIRST worker frame (configured %dx) fid=%llu depth=%d(%ux%u) mvec=%d(%ux%u) jitter=%u(%.3f,%.3f)",
                wantMult, (unsigned long long)latestFid, bindDepth ? 1 : 0, curDepthW, curDepthH,
                bindMVec ? 1 : 0, curMvW, curMvH, meta.hasJitter, meta.jitterX, meta.jitterY);
        }

        double elapsedSec = (double)(frameNow.QuadPart - lastStatTick.QuadPart) / (double)freq.QuadPart;
        if (elapsedSec >= 5.0) {
            double fps = (double)statFrames / elapsedSec;
            double dPct = statFrames ? (100.0 * statWithDepth / statFrames) : 0.0;
            double mPct = statFrames ? (100.0 * statWithMVec / statFrames) : 0.0;
            double jPct = statFrames ? (100.0 * statWithJitter / statFrames) : 0.0;
            shm->live.baseFps      = (float)fps;
            shm->live.depthPct     = (float)dPct;
            shm->live.mvecPct      = (float)mPct;
            shm->live.jitPct       = (float)jPct;
            shm->live.skippedTotal += statSkipped;
            double avgRxMs = rxSamples ? (rxSumMs / (double)rxSamples) : 0.0;
            double avgSLag = lagSamples ? ((double)sLagSum / (double)lagSamples) : 0.0;
            double avgFLag = lagSamples ? ((double)fLagSum / (double)lagSamples) : 0.0;
            if (g_pres.stageStats) {
                double totalDownload = downloadTime.ms();
                if (planeTime.count() && totalDownload >= 0)
                    totalDownload += planeTime.ms() * planeTime.count() / downloadTime.count();
                if (published) Log("FLOW: splitReads=%llu wakes=%llu planesMs=%.3f finalMs=%.3f samples=%u/%u",
                    splitReads, wakeCount, planeTime.ms(), downloadTime.ms(), planeTime.count(), downloadTime.count());
                splitReads = wakeCount = 0;
                planeTime.resetStats();
                Log("GPU-STAGE ms: download=%.3f nr=%.3f fg=%.3f samples=%u/%u",
                    totalDownload, inferenceTime.ms(0), inferenceTime.ms(1),
                    downloadTime.count(), inferenceTime.count());
                downloadTime.resetStats(); inferenceTime.resetStats();
            }
            Log("EVAL: frames=%llu nrOK=%llu nrErr=%llu fgOK=%llu bypass=%llu",
                statFrames, statNrOk, statNrErr, statFgOk, statBypass);
            statNrOk = statNrErr = statFgOk = statBypass = 0;
            Log("WORKER: %.1f real fps (ema=%.2f ms, pace=%.1f) | skipped=%llu rst=%llu | depth=%.0f%% mvec=%.0f%% jit=%.0f%% | fgErr=%llu | preset=%d nrPass=%d FG=%dx | fifoDrop=%llu rx=%.1fms sLag=%.2f fLag=%.2f",
                fps, emaIntervalMs, shm->targetProducerFps, (unsigned long long)statSkipped,
                (unsigned long long)statResets, dPct, mPct, jPct,
                (unsigned long long)statFgErrors, g_cfg.preset,
                (g_cfg.nrPasses >= 2 && nrHandle2 != nullptr) ? 2 : 1, g_fgMultiLive.load(),
                (unsigned long long)statFifoDrop, avgRxMs, avgSLag, avgFLag);
            if (g_nvmlAsync.csInit) {
                char telemBuf[512] = {};
                bool hasTelem = false;
                EnterCriticalSection(&g_nvmlAsync.cs);
                if (g_nvmlAsync.valid && g_nvmlAsync.cached[0]) {
                    strncpy_s(telemBuf, g_nvmlAsync.cached, _TRUNCATE);
                    hasTelem = true;
                }
                LeaveCriticalSection(&g_nvmlAsync.cs);
                if (hasTelem) Log("%s", telemBuf);
            }
            statFrames = statWithDepth = statWithMVec = statWithJitter = statSkipped = statResets = 0;
            statFifoDrop = sLagSum = fLagSum = lagSamples = rxSamples = 0;
            rxSumMs = 0.0;
            lastStatTick = frameNow;
        }
    }

    RtssReleaseOsd();
    shm->bridgeActive = 0;
    shm->targetProducerFps = 0.0f;
    g_quit = true;
    StopNvmlTelemThread();
    g_nvml.Shutdown();
    SetEvent(g_pres.jobEv);
    if (hPresThread) { WaitForSingleObject(hPresThread, 3000); CloseHandle(hPresThread); }
    if (g_pres.presEv) { CloseHandle(g_pres.presEv); g_pres.presEv = nullptr; }
    if (g_pres.presFence) { g_pres.presFence->Release(); g_pres.presFence = nullptr; }
    if (hasAsyncCopy) {
        WaitFenceTimeoutMs(workerCopyFence, copyFenceVal, copyEv, 1000);
    }
    WaitGpuQueue(queue, &queueCs, fgReadyFence, localEv, fgFenceVal);
    if (published) CloseHandle(published);
    if (!hasAsyncCopy || workerCopyFence->GetCompletedValue() >= copyFenceVal) {
        downloadTime.release();
        planeTime.release();
        if (planeCl) planeCl->Release();
        if (planesReady) planesReady->Release();
        if (readerDone) readerDone->Release();
    }
    if (fgReadyFence->GetCompletedValue() >= fgFenceVal) inferenceTime.release();
    if (!g_cfg.headlessTest) {
        for (int id = 1; id <= 9; ++id) UnregisterHotKey(overlayHwnd, id);
    }
    if (fgHandle && pFgRel) pFgRel(fgHandle);
    releasePass2Resources();
    if (nrHandle && pRelease) pRelease(nrHandle);
    DestroyWindow(overlayHwnd);
    if (hProducerProc) CloseHandle(hProducerProc);
    if (g_toastCsInit) { DeleteCriticalSection(&g_toastCs); g_toastCsInit = false; }
    Log("Process B v2 exited cleanly.");
    StopWorkerAsyncLog();
    return 0;
}
