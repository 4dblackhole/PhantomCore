#pragma once

#include "Contract/ContractFailure.h"
#include "System/Borrowed.h"

#include <d3d12.h>

#include <array>
#include <cstdint>

namespace PhantomCore::D3D12Detail
{
// The graphics state recorded into the frame's open command list. Mesh, Visual2D and text say what a draw
// needs; a call reaches the command list only when the value changes. On a GTX 1060 at two frames per
// display refresh, small draws that each bound their state again hung the GPU, so every pass that records
// into the frame shares one of these, and every pass uses the one shader-visible heap of TextureManager.
class GraphicsBindings final
{
public:
    // Borrowed: the renderer creates these bindings after it resets its list and drops them when it closes it.
    explicit GraphicsBindings(ID3D12GraphicsCommandList& commands) noexcept : commands_(&commands) {}

    [[nodiscard]] ID3D12GraphicsCommandList& Commands() const noexcept { return *commands_; }

    // Tables bound before a heap change point into the old heap, so they are forgotten too.
    void DescriptorHeap(ID3D12DescriptorHeap& heap)
    {
        if (heap_ == &heap)
            return;
        ID3D12DescriptorHeap* heaps[]{&heap};
        commands_->SetDescriptorHeaps(1, heaps);
        heap_ = &heap;
        tables_.fill(0);
        ++heapBinds_;
    }

    // A new root signature leaves every root argument undefined, so the tables bound under the old one are
    // forgotten. Root constants and root views are set by each draw and are not tracked.
    void RootSignature(ID3D12RootSignature& signature)
    {
        if (rootSignature_ == &signature)
            return;
        commands_->SetGraphicsRootSignature(&signature);
        rootSignature_ = &signature;
        tables_.fill(0);
    }

    void Pipeline(ID3D12PipelineState& pipeline)
    {
        if (pipeline_ == &pipeline)
            return;
        commands_->SetPipelineState(&pipeline);
        pipeline_ = &pipeline;
    }

    void Topology(const D3D12_PRIMITIVE_TOPOLOGY topology)
    {
        if (topology_ == topology)
            return;
        commands_->IASetPrimitiveTopology(topology);
        topology_ = topology;
    }

    void Table(const std::uint32_t parameter, const D3D12_GPU_DESCRIPTOR_HANDLE start)
    {
        if (parameter >= tables_.size())
            FailContract("A tracked descriptor table uses a root parameter past the tracked range.");
        if (tables_[parameter] == start.ptr)
            return;
        commands_->SetGraphicsRootDescriptorTable(parameter, start);
        tables_[parameter] = start.ptr;
    }

    // Code that sets pipeline state on the list without these bindings calls this afterwards.
    void Forget() noexcept
    {
        heap_ = nullptr;
        rootSignature_ = nullptr;
        pipeline_ = nullptr;
        topology_ = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
        tables_.fill(0);
    }

    // SetDescriptorHeaps calls that reached the list.
    [[nodiscard]] std::uint32_t HeapBinds() const noexcept { return heapBinds_; }
    // The renderer lends these bindings to its frame context for the passes that draw during the frame.
    [[nodiscard]] const BorrowAnchor& Borrows() const noexcept { return borrows_; }

private:
    // Borrowed (a COM object, so not Borrowed<T>): the renderer's frame command list, which outlives these bindings.
    ID3D12GraphicsCommandList* commands_;
    // What the list has bound, only compared to skip a repeated call; their owners keep the objects alive.
    ID3D12DescriptorHeap* heap_{};
    ID3D12RootSignature* rootSignature_{}; // Compared only, as heap_.
    ID3D12PipelineState* pipeline_{};      // Compared only, as heap_.
    D3D12_PRIMITIVE_TOPOLOGY topology_{D3D_PRIMITIVE_TOPOLOGY_UNDEFINED};
    // Bound table start for each root parameter; zero is no table.
    std::array<UINT64, 4> tables_{};
    std::uint32_t heapBinds_{};
    [[msvc::no_unique_address]] BorrowAnchor borrows_;
};

} // namespace PhantomCore::D3D12Detail
