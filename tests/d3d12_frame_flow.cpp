// From an x64 MSVC prompt with two NVIDIA adapters:
// cl /nologo /EHsc /MT tests\d3d12_frame_flow.cpp /Fo:obj\flow.obj /Fe:obj\flow.exe d3d12.lib dxgi.lib
#include "../src/core/xproc_producer.cpp"
#include <cassert>
#include <cstdlib>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;

static void check(HRESULT hr) {
    if (FAILED(hr)) { printf("HRESULT %08x\n", (unsigned)hr); std::abort(); }
}

int main() {
    assert(FrameSlotReleased(3, 1, 0));
    assert(!FrameSlotReleased(4, 1, 4)); // stale CPU value cannot free a live slot
    assert(FrameSlotReleased(4, 2, 0));
    assert(!FrameSlotReleased(5, 2, 1));
    assert(FrameSlotReleased(7, 5, 1));
    assert(!FrameSlotReleased(7, UINT64_MAX, 10));
    assert(FrameSlotReleased(7, 0, 4)); // legacy path
    assert(!FrameSlotReleased(7, 0, 3));

    ComPtr<IDXGIFactory4> factory;
    check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    ComPtr<ID3D12Device> writer, reader;
    for (UINT i=0; !reader; ++i) {
        ComPtr<IDXGIAdapter1> ad;
        if (factory->EnumAdapters1(i, &ad) != S_OK) break;
        DXGI_ADAPTER_DESC1 desc{};
        check(ad->GetDesc1(&desc));
        if (desc.VendorId != 0x10de || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
        ComPtr<ID3D12Device> dev;
        check(D3D12CreateDevice(ad.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev)));
        if (!writer) writer = dev;
        else if (dev->GetAdapterLuid().LowPart != writer->GetAdapterLuid().LowPart) reader = dev;
    }
    if (!reader) { puts("SKIP: need two NVIDIA adapters"); return 77; }
    printf("writer %08X reader %08X\n", writer->GetAdapterLuid().LowPart, reader->GetAdapterLuid().LowPart);

    QueryPerformanceFrequency(&g_qpcFreq);
    XProcSharedMemory shm{};
    g_shm = &shm;
    shm.bridgeActive = 1;
    const FrameFlowNames names(GetCurrentProcessId());
    g_readerDone = CreateFlowFence(writer.Get(), names.released, g_releaseHandle);
    g_planesReady = CreateFlowFence(writer.Get(), names.planes, g_planeHandle);
    g_releaseEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    auto* ack = OpenFlowFence(reader.Get(), names.released);
    auto* planes = OpenFlowFence(reader.Get(), names.planes);
    assert(g_readerDone && g_planesReady && g_releaseEvent && ack && planes);
    check(ack->Signal(1));
    D3D12_COMMAND_QUEUE_DESC desc{};
    desc.Type = D3D12_COMMAND_LIST_TYPE_COPY;
    ComPtr<ID3D12CommandQueue> src, dst;
    check(writer->CreateCommandQueue(&desc, IID_PPV_ARGS(&src)));
    check(reader->CreateCommandQueue(&desc, IID_PPV_ARGS(&dst)));
    ComPtr<ID3D12Fence> colorGate;
    check(reader->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&colorGate)));
    // A plane upload does not free the slot. Block final color behind a gate.
    check(src->Signal(g_planesReady, 1));
    check(dst->Wait(planes, 1));
    check(dst->Wait(colorGate.Get(), 1));
    check(dst->Signal(ack, 2));
    assert(!WaitForReader(4));
    assert(g_readerDone->GetCompletedValue() == 1);
    check(colorGate->Signal(1));
    assert(WaitForReader(4));
    // Exercise repeated wraps, including a consumer delay over the old 2ms budget.
    for (UINT64 i=2; i<=180; ++i) {
        check(src->Signal(g_planesReady, i));
        check(dst->Wait(planes, i));
        if (i==90) check(dst->Wait(colorGate.Get(), 2));
        check(dst->Signal(ack, i+1));
        HANDLE thread = nullptr;
        if (i==90) {
            timeBeginPeriod(1);
            thread=CreateThread(nullptr, 0, [](LPVOID arg)->DWORD {
                Sleep(4);
                check(static_cast<ID3D12Fence*>(arg)->Signal(2));
                return 0;
            }, colorGate.Get(), 0, nullptr);
            assert(thread);
        }
        assert(WaitForReader(i+kRingSlots));
        if (thread) {
            WaitForSingleObject(thread, INFINITE);
            CloseHandle(thread);
            timeEndPeriod(1);
        }
        assert(g_readerDone->GetCompletedValue() >= i+1);
    }
    printf("PASS: blocked premature reuse, 180 cross-adapter handoffs, %.3f ms max including intentional timeout\n",g_slotMaxMs);
    CloseHandle(g_releaseEvent);
    CloseHandle(g_releaseHandle);
    CloseHandle(g_planeHandle);
    planes->Release();
    ack->Release();
    g_readerDone->Release();
    g_planesReady->Release();
}
