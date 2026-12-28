#pragma once
#include "xproc_shared.h"
#include <cwchar>

// Optional D3D12 fast path. No new fields in the v2 mapping. Older peers and
// Vulkan keep their existing single-fence protocol. Names are per producer.
struct FrameFlowNames {
    wchar_t published[80], planes[80], released[80];
    explicit FrameFlowNames(DWORD pid) {
        swprintf_s(published, L"Local\\DGNB_Frame_%lu", pid);
        swprintf_s(planes, L"Local\\DGNB_Planes_%lu", pid);
        swprintf_s(released, L"Local\\DGNB_Release_%lu", pid);
    }
};

inline ID3D12Fence* CreateFlowFence(ID3D12Device* device, const wchar_t* name, HANDLE& handle) {
    ID3D12Fence* fence = nullptr;
    if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_SHARED | D3D12_FENCE_FLAG_SHARED_CROSS_ADAPTER,
                                   IID_PPV_ARGS(&fence)))) return nullptr;
    if (FAILED(device->CreateSharedHandle(fence, nullptr, GENERIC_ALL, name, &handle))) {
        fence->Release();
        return nullptr;
    }
    return fence;
}

inline ID3D12Fence* OpenFlowFence(ID3D12Device* device, const wchar_t* name) {
    HANDLE handle = nullptr;
    if (FAILED(device->OpenSharedHandleByName(name, GENERIC_ALL, &handle))) return nullptr;
    ID3D12Fence* fence = nullptr;
    HRESULT hr = device->OpenSharedHandle(handle, IID_PPV_ARGS(&fence));
    CloseHandle(handle);
    return SUCCEEDED(hr) ? fence : nullptr;
}

// Value 1 acknowledges the worker connection, then N+1 releases frame N.
// GPU signals are strictly ordered on one COPY queue, including skipped IDs.
inline bool FrameSlotReleased(uint64_t fid, uint64_t completed, uint64_t consumed) {
    if (fid <= kRingSlots) return true;
    if (completed == UINT64_MAX) return false; // device removed
    if (completed) return completed - 1 >= fid - kRingSlots;
    return consumed >= fid - kRingSlots;
}
