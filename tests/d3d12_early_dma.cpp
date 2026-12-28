// From an x64 MSVC prompt:
// cl /nologo /EHsc /MT tests\d3d12_early_dma.cpp /Fo:obj\early.obj /Fe:obj\early.exe d3d12.lib dxgi.lib
// Uses real queues and a local readback buffer. No game, DLL deployment or NGX required.
#include "../src/core/xproc_producer.cpp"
#include <cassert>
#include <cstdlib>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;

static void check(HRESULT result) {
    if (FAILED(result)) { printf("HRESULT %08x\n", (unsigned)result); std::abort(); }
}

int main() {
    InitializeCriticalSection(&g_cs);
    InitializeCriticalSection(&g_capCs);
    XProcSharedMemory shm{};
    g_shm = &shm;
    shm.bridgeActive = 1;
    g_frameCounter = kRingSlots - 1; // predict output slot zero
    g_earlyAuxDma = 1;
    g_ready = true;

    ComPtr<ID3D12Device> dev;
    check(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev)));
    D3D12_COMMAND_QUEUE_DESC q{};
    check(dev->CreateCommandQueue(&q, IID_PPV_ARGS(&g_queue)));
    ComPtr<ID3D12CommandQueue> slow;
    q.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
    check(dev->CreateCommandQueue(&q, IID_PPV_ARGS(&slow)));
    q.Type = D3D12_COMMAND_LIST_TYPE_COPY;
    check(dev->CreateCommandQueue(&q, IID_PPV_ARGS(&g_copyQueue)));
    g_hasAsyncCopy = true;
    check(dev->CreateCommandAllocator(q.Type, IID_PPV_ARGS(&g_auxDmaAlloc[0])));
    check(dev->CreateCommandList(0, q.Type, g_auxDmaAlloc[0], nullptr, IID_PPV_ARGS(&g_auxDmaCl)));
    check(g_auxDmaCl->Close());
    for (auto& f : g_capDoneFence) check(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&f)));
    check(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_auxDmaDoneFence)));
    ComPtr<ID3D12Fence> gate;
    check(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)));

    D3D12_HEAP_PROPERTIES heap{};
    heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Height = desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Width = kMVecOff + 512;
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    check(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
        nullptr, IID_PPV_ARGS(&g_sharedBuf)));
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    desc.Width = 1024;
    ComPtr<ID3D12Resource> upload;
    check(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ,
        nullptr, IID_PPV_ARGS(&upload)));
    void* bytes = nullptr;
    check(upload->Map(0, nullptr, &bytes));
    memset(bytes, 0x31, 512);
    memset(static_cast<char*>(bytes) + 512, 0x54, 512);
    upload->Unmap(0, nullptr);

    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> cl;
    check(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE, IID_PPV_ARGS(&alloc)));
    check(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COMPUTE, alloc.Get(), nullptr, IID_PPV_ARGS(&cl)));
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    desc.Width = 64;
    desc.Height = 2;
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    auto plane = [&](ID3D12Resource*& tex, DXGI_FORMAT fmt, UINT64 offset) {
        desc.Format = fmt;
        check(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
            nullptr, IID_PPV_ARGS(&tex)));
        D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
        src.pResource = upload.Get();
        src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint = {offset, {fmt, 64, 2, 1, 256}};
        dst.pResource = tex;
        dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        cl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        D3D12_RESOURCE_BARRIER b{};
        b.Transition = {tex, 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON};
        cl->ResourceBarrier(1, &b);
    };
    plane(g_stgDepth[0], DXGI_FORMAT_R32_FLOAT, 0);
    plane(g_stgMVec[0], DXGI_FORMAT_R16G16_FLOAT, 512);
    check(cl->Close());
    auto& cap = g_capRing[0];
    cap.valid = cap.hasDepth = cap.hasMVec = 1;
    cap.recordCl = cl.Get();
    cap.seq = 1;
    cap.depthFmt = DXGI_FORMAT_R32_FLOAT;
    cap.mvFmt = DXGI_FORMAT_R16G16_FLOAT;
    cap.depthW = cap.mvW = g_stgDepthW = g_stgMvW = 64;
    cap.depthH = cap.mvH = g_stgDepthH = g_stgMvH = 2;
    cap.depthPitch = cap.mvPitch = 256;
    ID3D12CommandList* list = cl.Get();
    check(slow->Wait(gate.Get(), 1));
    slow->ExecuteCommandLists(1, &list);
    OnQueueExecuteCommandLists(slow.Get(), 1, &list);
    assert(cap.auxDmaDispatched && !cap.sameQueue && g_auxSeq == 1 && g_capSlotAuxVal[0] == 1);

    // A later signal from another queue must not let the early copy run.
    ComPtr<ID3D12CommandAllocator> fastAlloc;
    ComPtr<ID3D12GraphicsCommandList> fast;
    check(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&fastAlloc)));
    check(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, fastAlloc.Get(), nullptr, IID_PPV_ARGS(&fast)));
    check(fast->Close());
    auto& other = g_capRing[1];
    other.valid = true; other.seq = 2; other.capSlot = 1; other.recordCl = fast.Get();
    list = fast.Get();
    g_queue->ExecuteCommandLists(1, &list);
    OnQueueExecuteCommandLists(g_queue, 1, &list);
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    check(g_capDoneFence[1]->SetEventOnCompletion(1, ev));
    assert(WaitForSingleObject(ev, 1000) == WAIT_OBJECT_0);
    assert(!other.auxDmaDispatched && g_capDoneFence[0]->GetCompletedValue() == 0);
    check(g_auxDmaDoneFence->SetEventOnCompletion(1, ev));
    assert(WaitForSingleObject(ev, 10) == WAIT_TIMEOUT);
    check(gate->Signal(1));
    assert(WaitForSingleObject(ev, 2000) == WAIT_OBJECT_0);

    check(g_sharedBuf->Map(0, nullptr, &bytes));
    auto* out = static_cast<unsigned char*>(bytes);
    for (int i = 0; i < 512; ++i) {
        assert(out[kDepthOff+i] == 0x31);
        assert(out[kMVecOff+i] == 0x54);
    }
    g_sharedBuf->Unmap(0, nullptr);
    CloseHandle(ev);
    puts("PASS: delayed compute, out-of-order direct signal, depth and motion readback");
}
