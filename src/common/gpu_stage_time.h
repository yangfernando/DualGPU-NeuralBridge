#pragma once
#include <d3d12.h>
#include <cstdint>

// One instance per queue/list stream. The caller owns slot lifetime and only
// calls begin after the slot's previous submission has completed. No GPU wait
// is introduced for telemetry, and clocks from different queues are never mixed.
template<unsigned Slots, unsigned Marks = 2>
class GpuStageTime {
    static_assert(Marks >= 2 && Slots > 0);
    ID3D12QueryHeap* queries = nullptr;
    ID3D12Resource* readback = nullptr;
    UINT64 frequency = 0;
    bool pending[Slots]{};
    double sums[Marks - 1]{};
    unsigned samples = 0;
public:
    bool init(ID3D12Device* device, ID3D12CommandQueue* queue) {
        if (!queue || FAILED(queue->GetTimestampFrequency(&frequency)) || !frequency) return false;
        const bool copy = queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_COPY;
        if (copy) {
            D3D12_FEATURE_DATA_D3D12_OPTIONS3 caps{};
            if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS3, &caps, sizeof(caps))) ||
                !caps.CopyQueueTimestampQueriesSupported) return false;
        }
        D3D12_QUERY_HEAP_DESC q{};
        q.Type = copy ? D3D12_QUERY_HEAP_TYPE_COPY_QUEUE_TIMESTAMP : D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        q.Count = Slots * Marks;
        if (FAILED(device->CreateQueryHeap(&q, IID_PPV_ARGS(&queries)))) return false;
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_READBACK;
        heap.CreationNodeMask = heap.VisibleNodeMask = 1;
        D3D12_RESOURCE_DESC b{};
        b.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        b.Width = sizeof(UINT64) * q.Count;
        b.Height = b.DepthOrArraySize = b.MipLevels = b.SampleDesc.Count = 1;
        b.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &b,
                D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)))) {
            release();
            return false;
        }
        return true;
    }

    void mark(ID3D12GraphicsCommandList* list, unsigned slot, unsigned index) {
        if (queries) list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, slot * Marks + index);
    }

    void begin(ID3D12GraphicsCommandList* list, unsigned slot) {
        if (!queries) return;
        if (pending[slot]) {
            const SIZE_T offset = slot * Marks * sizeof(UINT64);
            const D3D12_RANGE range{offset, offset + Marks * sizeof(UINT64)};
            void* ptr = nullptr;
            if (SUCCEEDED(readback->Map(0, &range, &ptr))) {
                auto* t = static_cast<const UINT64*>(ptr) + slot * Marks;
                bool valid = true;
                for (unsigned i = 1; i < Marks; ++i) valid &= t[i] >= t[i-1];
                if (valid) {
                    for (unsigned i = 1; i < Marks; ++i)
                        sums[i-1] += double(t[i] - t[i-1]) * 1000.0 / double(frequency);
                    ++samples;
                }
                const D3D12_RANGE noWrites{};
                readback->Unmap(0, &noWrites);
            }
            pending[slot] = false;
        }
        mark(list, slot, 0);
    }
    void end(ID3D12GraphicsCommandList* list, unsigned slot) {
        if (!queries) return;
        mark(list, slot, Marks - 1);
        list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, slot * Marks, Marks,
                               readback, slot * Marks * sizeof(UINT64));
    }
    void submitted(unsigned slot) { pending[slot] = queries != nullptr; }
    double ms(unsigned stage = 0) const { return samples ? sums[stage] / samples : -1.0; }
    unsigned count() const { return samples; }
    void resetStats() { for (double& sum : sums) sum = 0; samples = 0; }
    void release() {
        if (queries) { queries->Release(); queries = nullptr; }
        if (readback) { readback->Release(); readback = nullptr; }
    }
};
