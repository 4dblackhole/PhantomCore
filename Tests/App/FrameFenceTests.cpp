#include "FrameFenceTests.h"
#include "Renderer/FrameFence.h"

#include <cstdint>
#include <iostream>
#include <limits>
#include <string_view>

using namespace PhantomCore;

namespace
{
    int failureCount = 0;

    void Check(const bool condition, const std::string_view description)
    {
        if (!condition)
        {
            ++failureCount;
            std::cerr << "FAILED: " << description << '\n';
        }
    }

    // A fence without a device: it reads what the test set last. It lives on the test's stack, so references to it
    // are not counted.
    class HandFence final : public ID3D12Fence
    {
    public:
        std::uint64_t completed{};

        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void **object) override
        {
            *object = nullptr;
            return E_NOINTERFACE;
        }
        ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
        ULONG STDMETHODCALLTYPE Release() override { return 1; }
        HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT *, void *) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void *) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown *) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return S_OK; }
        HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void **device) override
        {
            *device = nullptr;
            return E_NOTIMPL;
        }
        UINT64 STDMETHODCALLTYPE GetCompletedValue() override { return completed; }
        HRESULT STDMETHODCALLTYPE SetEventOnCompletion(UINT64, HANDLE) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE Signal(const UINT64 value) override
        {
            completed = value;
            return S_OK;
        }
    };

    // Submits the frame being recorded, as the renderer does; returns the value it signals.
    std::uint64_t Submit(D3D12Detail::FrameFence &fence)
    {
        const std::uint64_t value = fence.FrameValue();
        fence.FrameSubmitted();
        return value;
    }

    [[nodiscard]] bool Free(const D3D12Detail::FrameFence &fence, const std::uint64_t lastUse)
    {
        return fence.CompletedValue() >= lastUse;
    }

    void TestFrames()
    {
        HandFence gpu;
        D3D12Detail::FrameFence fence;
        Check(fence.CompletedValue() == 0 && fence.Get() == nullptr, "Without a fence nothing is finished.");
        fence.Attach(&gpu);
        Check(Free(fence, fence.LastUseValue()), "An object released before any frame is free at once.");

        fence.FrameBegun();
        const std::uint64_t inFirst = fence.LastUseValue();
        Check(!Free(fence, inFirst), "Released while a frame is recorded, it waits for that frame.");
        const std::uint64_t first = Submit(fence);
        Check(first == inFirst && !Free(fence, inFirst), "Submitting is not finishing.");
        const std::uint64_t afterFirst = fence.LastUseValue();
        Check(afterFirst == inFirst, "Released between frames, it waits for the last submitted one.");

        fence.FrameBegun();
        const std::uint64_t inSecond = fence.LastUseValue();
        gpu.completed = first;
        Check(Free(fence, inFirst) && Free(fence, afterFirst), "The finished frame frees what it could read.");
        Check(inSecond > first && !Free(fence, inSecond), "But not what the next frame may read.");
        const std::uint64_t second = Submit(fence);
        gpu.completed = second;
        Check(Free(fence, inSecond) && Free(fence, fence.LastUseValue()), "Until that one is finished too.");
    }

    // Nothing but its own submission ends a recorded frame, whatever the fence reads.
    void TestRecordedFrameStaysOpen()
    {
        constexpr std::uint64_t Removed = std::numeric_limits<std::uint64_t>::max();
        HandFence gpu;
        D3D12Detail::FrameFence fence;
        fence.Attach(&gpu);
        fence.FrameBegun();
        gpu.completed = Submit(fence);

        fence.FrameBegun();
        const std::uint64_t recorded = fence.LastUseValue();
        // A wait for the whole queue while the frame is recorded: the queue is idle, and even a value signalled past
        // the frame's own must not end it.
        Check(!Free(fence, recorded), "An idle queue does not end the frame being recorded.");
        gpu.completed = fence.FrameValue();
        Check(!Free(fence, recorded), "Nor does its value, signalled by something else.");
        gpu.completed = fence.FrameValue() + 5;
        Check(!Free(fence, recorded) && !Free(fence, fence.LastUseValue()), "Nor a later value.");
        gpu.completed = Removed;
        Check(!Free(fence, recorded), "Nor a removed device, whose fences read the largest value.");
        Check(Free(fence, recorded - 1), "The frames submitted before it are finished then.");
        static_cast<void>(Submit(fence));
        Check(Free(fence, recorded), "Submitted to a removed device, it is finished as well.");
    }

    // A frame that was begun and given up: the next frame takes its value, so it is over with that one.
    void TestAbandonedFrame()
    {
        HandFence gpu;
        D3D12Detail::FrameFence fence;
        fence.Attach(&gpu);
        fence.FrameBegun();
        const std::uint64_t abandoned = fence.LastUseValue();
        fence.FrameBegun();
        Check(fence.LastUseValue() == abandoned && !Free(fence, abandoned), "The next frame goes on in its place.");
        gpu.completed = Submit(fence);
        Check(Free(fence, abandoned), "And frees its objects when it is finished.");
        fence.Reset();
        Check(fence.LastUseValue() == 0 && fence.CompletedValue() == 0, "A new device starts over.");
    }

    // Many frames with the GPU up to two behind: at every step exactly the objects of finished frames are free.
    void TestManyFrames()
    {
        HandFence gpu;
        D3D12Detail::FrameFence fence;
        fence.Attach(&gpu);
        bool exact = true;
        for (std::uint64_t frame = 1; frame <= 100'000; ++frame)
        {
            fence.FrameBegun();
            exact = exact && fence.LastUseValue() == frame && fence.FrameValue() == frame;
            static_cast<void>(Submit(fence));
            const std::uint64_t behind = frame % 3;
            gpu.completed = frame > behind ? frame - behind : 0;
            exact = exact && Free(fence, gpu.completed) && !Free(fence, gpu.completed + 1);
        }
        Check(exact, "Every frame frees its own objects, no sooner and no later.");
    }
} // namespace

int TestFrameFence()
{
    failureCount = 0;
    TestFrames();
    TestRecordedFrameStaysOpen();
    TestAbandonedFrame();
    TestManyFrames();
    std::cout << (failureCount == 0 ? "Frame fence tests passed.\n" : "Frame fence tests failed.\n");
    return failureCount;
}
