#pragma once

// Renderer feature: D3D12 device, frame resources, and presentation.

#include "Diagnostics/EngineDiagnostics.h"
#include "Diagnostics/NullEngineDiagnosticSink.h"
#include "Renderer/RenderFrameContext.h"
#include "Renderer/FenceWait.h"
#include "Renderer/FrameFence.h"
#include "System/UniqueHandle.h"
#include "Renderer/FrameResources.h"
#include "Renderer/FrameDrawRecord.h"
#include "Renderer/GpuCrashDumps.h"
#include "Renderer/GpuHangTest.h"
#include "Renderer/GraphicsValidation.h"
#include "Rendering/OffscreenRendering.h"
#include "Rendering/ReleasedImageCache.h"
#include "Renderer/FrameTarget.h"
#include "Texture/TextureManager.h"

#include <Windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>


namespace PhantomCore
{
class MeshRenderSystem;
class TextRenderSystem;
class Visual2DRenderSystem;
class FrameImageReadbackQueue;

// Internal D3D12 frame lifecycle, device, and presentation service.
// Off-screen frames (IOffscreenRenderer) share the frame ring, the passes and the
// image readback; they only draw into a target of their own and present nothing.
// Initialize creates the persistent device/swap-chain objects.  Each
// BeginFrame/EndFrame pair records and submits one back-buffer frame;
// Frame-ring allocators and fences prevent reuse while the GPU owns them.
class D3D12Renderer final : public IOffscreenRenderer
{
public:
    D3D12Renderer();
    ~D3D12Renderer() override;

    D3D12Renderer(const D3D12Renderer&) = delete;
    D3D12Renderer& operator=(const D3D12Renderer&) = delete;

    // diagnostics decides what must be known before the device exists: DRED
    // breadcrumbs, validation, the adapter and the swap-chain shape. Its sink
    // receives validation messages while the renderer lives. releasedImages is
    // how much Visual2D keeps of file images nobody uses (none by default).
    void Initialize(
        HWND window,
        std::uint32_t width,
        std::uint32_t height,
        const EngineDiagnosticsConfig& diagnostics = {},
        ReleasedImageLimits releasedImages = {});
    void Resize(std::uint32_t width, std::uint32_t height);

    // Opens a command list, transitions/clears the current back buffer,
    // and returns the recording context for Client rendering.
    [[nodiscard]] RenderContext BeginFrame(const ClearColor& clearColor);
    // Closes/submits that list, presents without VSync, and marks the
    // current frame resource with the fence value that protects it.
    void EndFrame();
    [[nodiscard]] std::shared_future<FrameImage> RenderImage(
        WindowResolution size, const ClearColor& clearColor,
        const std::function<void(const RenderContext&)>& draw) override;
    void Finish() override;
    [[nodiscard]] OffscreenImageBuffers ImageBuffers() const noexcept override;
    void WaitForGpu();
    // What a frame does for the images still being read (their uploads), while no frame is drawn: a minimized window
    // records none, and a loading screen behind it must still end.
    void AdvanceImageLoads();
    // Draw calls recorded by the most recently completed BeginFrame/EndFrame.
    [[nodiscard]] std::uint32_t LastFrameDrawCalls() const noexcept { return lastFrameDrawCalls_; }
    // SetDescriptorHeaps calls of that frame. Every pass shares one shader-visible heap, so this is one
    // when anything sampled a texture or glyph, and zero otherwise.
    [[nodiscard]] std::uint32_t LastFrameDescriptorHeapBinds() const noexcept { return lastFrameDescriptorHeapBinds_; }

    // Diagnostics. StartupRecord describes the adapter, its driver and the
    // swap chain, one fact per line. DeviceLossReport is empty while the
    // device works; operation and resultCode name the call that failed, when
    // one is known (operation is empty when none is). With validation on it first sends the validation messages
    // still queued, and with GPU crash dumps on it waits for the driver's dump.
    // RemoveDeviceForDiagnosticsTest loses the device on purpose;
    // HangDeviceForDiagnosticsTest makes the next frame one the GPU never
    // finishes, so that Windows resets the driver.
    [[nodiscard]] std::vector<std::string> StartupRecord() const;
    [[nodiscard]] std::optional<GraphicsMemoryInfo> MemoryInfo() const noexcept;
    [[nodiscard]] TextureDescriptorUsage DescriptorUsage() const noexcept;
    [[nodiscard]] std::optional<GraphicsDeviceLossReport> DeviceLossReport(
        std::string_view operation,
        std::uint32_t resultCode);
    void RemoveDeviceForDiagnosticsTest();
    void HangDeviceForDiagnosticsTest() noexcept;

    [[nodiscard]] ID3D12Device* Device() const noexcept;
    [[nodiscard]] MeshRenderSystem& MeshRendering() const noexcept;
    [[nodiscard]] TextRenderSystem& TextRendering() const noexcept;
    [[nodiscard]] Visual2DRenderSystem& Visual2DRendering() const noexcept;
    [[nodiscard]] DXGI_FORMAT RenderTargetFormat() const noexcept;
    [[nodiscard]] DXGI_FORMAT DepthStencilFormat() const noexcept;
    [[nodiscard]] bool SupportsTearing() const noexcept;

private:
    // The swap chain may hold more back buffers than the frame ring has slots.
    // Rendering into a back buffer is safe once the frame that used it last
    // has completed, and BeginFrame waits for the frame FrameCount back.
    static constexpr std::uint32_t MaximumSwapChainBuffers = 3;

    // clientSink: the Client's diagnostic sink (it outlives Run), or null. With one, a validation relay sends it the
    // messages; without one they stay in the device's queue for whoever reads it.
    void CreateDeviceAndFactory(IEngineDiagnosticSink* clientSink);
    void EnableLossDiagnostics();
    void RecordHangIfRequested();
    void CreateCommandObjects();
    void CreateSwapChain(HWND window);
    void CreateDescriptorHeaps();
    void CreateRenderTargets();
    void CreateDepthStencil();
    // The steps of a frame. The window's frame transitions and presents its back buffer in between; an off-screen
    // one goes through them as they are.
    void OpenFrame();
    [[nodiscard]] RenderContext BeginDrawing(const D3D12Detail::FrameTarget& target, const ClearColor& clearColor);
    void RecordSubmissions(const D3D12Detail::FrameTarget& target);
    void SubmitCommands();
    void CloseFrame();
    void TransitionTarget(
        const D3D12Detail::FrameTarget& target, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after);
    void WaitForFrame(std::uint32_t frameIndex);
    void WaitForSwapChain() const noexcept;
    [[nodiscard]] UINT SwapChainFlags() const noexcept;
    [[nodiscard]] std::string DescribeSwapChain() const;
    // Validation: everything but the device goes first, so the device's
    // live-object report shows only what something else still holds.
    void ReleaseAllButDevice() noexcept;

    std::uint32_t width_{};
    std::uint32_t height_{};
    // Slot of the frame ring (allocators, arenas, fences). Off-screen frames use the ring too, so it is not the
    // swap chain's back buffer index.
    std::uint32_t frameIndex_{};
    std::uint64_t nextRenderIndex_{1};
    std::uint32_t rtvDescriptorSize_{};
    bool tearingSupported_{};
    bool deviceRemovedData_{};
    bool deviceRemovedDataRequested_{};
    bool gpuCrashDumpsRequested_{};
    bool hangRequested_{};
    // The target of the frame being recorded; empty while no frame is open.
    std::optional<D3D12Detail::FrameTarget> openFrame_;
    std::uint32_t lastFrameDrawCalls_{};
    std::uint32_t lastFrameDescriptorHeapBinds_{};
    GraphicsDeviceDiagnosticsConfig graphics_;
    std::uint32_t swapChainBuffers_{D3D12Detail::FrameCount};
    D3D12Detail::ValidationState validation_;
    // Lent to frameDraws_ (declared below, so these outlive it), through which the passes mark the GPU.
    D3D12Detail::GpuCrashDumps gpuCrashDumps_;
    D3D12Detail::GpuHangObjects gpuHang_;
    // "default", "WARP", "index 1 (not found, default used)", ...
    std::string adapterRequest_;
    // Lent to Visual2D when the Client gives no sink; declared before visual2DRenderSystem_, so it outlives it.
    NullEngineDiagnosticSink noDiagnostics_;
    // DeviceLossReport sends what the queue still holds before the report, since the failed frame never reached
    // EndFrame's forwarding. Empty without a Client sink or without validation.
    std::optional<D3D12Detail::ValidationMessageRelay> validationMessages_;
    UniqueHandle frameLatencyWait_;

    DXGI_FORMAT renderTargetFormat_{DXGI_FORMAT_R8G8B8A8_UNORM};
    DXGI_FORMAT depthStencilFormat_{DXGI_FORMAT_D32_FLOAT};

    Microsoft::WRL::ComPtr<IDXGIFactory6> factory_;
    // Kept for the diagnostics: its description and the memory queries.
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter_;
    Microsoft::WRL::ComPtr<ID3D12Device> device_;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> commandQueue_;
    Microsoft::WRL::ComPtr<IDXGISwapChain4> swapChain_;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> rtvHeap_;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> dsvHeap_;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, MaximumSwapChainBuffers>
        renderTargets_{};
    Microsoft::WRL::ComPtr<ID3D12Resource> depthStencil_;
    // Made by the first off-screen frame of a size and kept until Finish.
    std::optional<D3D12Detail::OffscreenTarget> offscreen_;
    std::array<Microsoft::WRL::ComPtr<ID3D12CommandAllocator>, D3D12Detail::FrameCount>
        commandAllocators_{};
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> commandList_;
    // What commandList_ has been given since BeginFrame reset it; empty while no frame is open.
    std::optional<D3D12Detail::GraphicsBindings> frameBindings_;
    // Signalled by every submitted frame and by nothing else. Declared before the render features it is lent to, so
    // it outlives them.
    D3D12Detail::FrameFence frameFence_;
    // The frame fence value each ring slot's last frame signalled; 0 for a slot nothing waits for.
    std::array<std::uint64_t, D3D12Detail::FrameCount> frameFenceValues_{};
    // Signalled only by WaitForGpu.
    Microsoft::WRL::ComPtr<ID3D12Fence> idleFence_;
    std::uint64_t nextIdleValue_{1};
    // For the waits on both fences, which never overlap.
    UniqueHandle fenceEvent_;
    // What the last frames drew, for a lost device's report, and this frame's draw count and GPU draw markers.
    // Declared before the render features it is lent to, so it outlives them.
    D3D12Detail::FrameDrawRecorder frameDraws_;
    std::unique_ptr<MeshRenderSystem> meshRenderSystem_;
    std::unique_ptr<TextRenderSystem> textRenderSystem_;
    // Declared after its dependencies so it is destroyed before them.
    std::unique_ptr<Visual2DRenderSystem> visual2DRenderSystem_;
    std::unique_ptr<FrameImageReadbackQueue> imageReadbacks_;
    // Borrows frameBindings_ and imageReadbacks_ during a frame; declared after them so it is destroyed first.
    RenderFrameContext frameContext_;
};

} // namespace PhantomCore
