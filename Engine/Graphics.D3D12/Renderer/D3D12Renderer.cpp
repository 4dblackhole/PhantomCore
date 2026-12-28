#include "Renderer/D3D12Renderer.h"
#include "Mesh/D3D12MeshRendering.h"
#include "Text/D3D12TextRendering.h"
#include "Texture/D3D12TextureRendering.h"
#include "Renderer/FrameImageReadbackQueue.h"
#include "Renderer/D3D12Error.h"
#include "Contract/ContractFailure.h"
#include "Renderer/CommandAllocator.h"
#include "Renderer/FenceWait.h"
#include "Renderer/FrameDrawRecord.h"
#include "Renderer/D3D12ResourceDescriptions.h"
#include "Renderer/GraphicsDeviceDiagnostics.h"

#include "Mesh/MeshRendering.h"
#include "Text/TextRendering.h"
#include "Visual2D/D3D12Visual2DRenderer.h"

#include <d3d12sdklayers.h>

#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>


namespace PhantomCore
{
namespace
{
    using D3D12Detail::ThrowIfFailed;

    D3D12_CPU_DESCRIPTOR_HANDLE OffsetDescriptor(
        const D3D12_CPU_DESCRIPTOR_HANDLE start,
        const std::uint32_t index,
        const std::uint32_t descriptorSize) noexcept
    {
        D3D12_CPU_DESCRIPTOR_HANDLE result = start;
        result.ptr +=
            static_cast<SIZE_T>(index) *
            static_cast<SIZE_T>(descriptorSize);
        return result;
    }

    [[nodiscard]] bool CanCreateDevice(IDXGIAdapter1& adapter) noexcept
    {
        return SUCCEEDED(D3D12CreateDevice(&adapter, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), nullptr));
    }

    [[nodiscard]] Microsoft::WRL::ComPtr<IDXGIAdapter1> SoftwareAdapter(IDXGIFactory6& factory)
    {
        Microsoft::WRL::ComPtr<IDXGIAdapter> warpAdapter;
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        ThrowIfFailed(
            factory.EnumWarpAdapter(
                IID_PPV_ARGS(warpAdapter.ReleaseAndGetAddressOf())),
            "IDXGIFactory6::EnumWarpAdapter");
        ThrowIfFailed(
            warpAdapter.As(&adapter),
            "Query WARP IDXGIAdapter1");
        return adapter;
    }

    // ASCII letters compared without case; adapter names are ASCII in practice.
    [[nodiscard]] bool NameContains(const wchar_t* name, const std::string& part)
    {
        std::string folded;
        for (; *name != 0; ++name)
        {
            const bool ascii = *name < 128;
            folded.push_back(ascii ? static_cast<char>(std::tolower(static_cast<int>(*name))) : '?');
        }
        std::string wanted;
        for (const char character : part)
            wanted.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
        return !wanted.empty() && folded.find(wanted) != std::string::npos;
    }

    [[nodiscard]] Microsoft::WRL::ComPtr<IDXGIAdapter1> NamedAdapter(IDXGIFactory6& factory, const std::string& name)
    {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        for (UINT index = 0; factory.EnumAdapters1(index, adapter.ReleaseAndGetAddressOf()) != DXGI_ERROR_NOT_FOUND; ++index)
        {
            DXGI_ADAPTER_DESC1 description{};
            if (SUCCEEDED(adapter->GetDesc1(&description)) && NameContains(description.Description, name))
                return adapter;
        }
        return nullptr;
    }

    // Visits a variant with one lambda per alternative.
    template <class... Visitors>
    struct Overloaded : Visitors...
    {
        using Visitors::operator()...;
    };

    // The adapter a request names, or null for the default request and for one that names none.
    [[nodiscard]] Microsoft::WRL::ComPtr<IDXGIAdapter1> RequestedAdapter(
        IDXGIFactory6& factory,
        const GraphicsAdapterRequest& request)
    {
        using Adapter = Microsoft::WRL::ComPtr<IDXGIAdapter1>;
        return std::visit(
            Overloaded{
                [](const DefaultAdapter&) -> Adapter { return nullptr; },
                [&factory](const WarpAdapter&) -> Adapter { return SoftwareAdapter(factory); },
                [&factory](const AdapterIndex& wanted) -> Adapter {
                    Adapter adapter;
                    if (FAILED(factory.EnumAdapters1(wanted.index, adapter.GetAddressOf())))
                        return nullptr;
                    return adapter;
                },
                [&factory](const AdapterName& wanted) -> Adapter { return NamedAdapter(factory, wanted.part); },
            },
            request);
    }

    [[nodiscard]] std::string DescribeRequest(const GraphicsAdapterRequest& request)
    {
        return std::visit(
            Overloaded{
                [](const DefaultAdapter&) -> std::string { return "default"; },
                [](const WarpAdapter&) -> std::string { return "WARP"; },
                [](const AdapterIndex& wanted) { return "index " + std::to_string(wanted.index); },
                [](const AdapterName& wanted) { return "name \"" + wanted.part + "\""; },
            },
            request);
    }

    Microsoft::WRL::ComPtr<IDXGIAdapter1> SelectAdapter(
        IDXGIFactory6& factory)
    {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        for (UINT index = 0;
             factory.EnumAdapterByGpuPreference(
                 index,
                 DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                 IID_PPV_ARGS(adapter.ReleaseAndGetAddressOf())) !=
             DXGI_ERROR_NOT_FOUND;
             ++index)
        {
            DXGI_ADAPTER_DESC1 description{};
            adapter->GetDesc1(&description);
            if ((description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0)
            {
                continue;
            }

            if (CanCreateDevice(*adapter.Get()))
            {
                return adapter;
            }
        }

        return SoftwareAdapter(factory);
    }

    void Name(ID3D12Object& object, const std::wstring& name) noexcept
    {
        D3D12Detail::SetDebugName(object, name.c_str());
    }
}

namespace
{
    // The frame image requests of the open frame context belongs to.
    [[nodiscard]] FrameImageReadbackQueue& ActiveImageReadbacks(const RenderContext& context)
    {
        const auto* frame = RenderFrameContext::Find(context);
        if (frame == nullptr || frame->imageReadbacks == nullptr)
            FailContract("A frame image request requires an active engine RenderContext.");
        return *frame->imageReadbacks;
    }
} // namespace

std::shared_future<RgbaImage> RenderContext::ReadImage() const
{
    return ActiveImageReadbacks(*this).Request(renderIndex);
}

std::shared_ptr<const ImageFileSave> RenderContext::SaveImageFile(std::filesystem::path path) const
{
    return ActiveImageReadbacks(*this).RequestFile(renderIndex, std::move(path));
}

D3D12Renderer::D3D12Renderer() = default;

D3D12Renderer::~D3D12Renderer()
{
    if (device_ != nullptr && commandQueue_ != nullptr && idleFence_ != nullptr)
    {
        try
        {
            WaitForGpu();
        }
        catch (...) // style-allow(catch): a destructor must not throw; a lost device only skips the wait.
        {
        }
    }

    const bool relaying = validationMessages_.has_value() && validationMessages_->Active();
    if (relaying && device_ != nullptr)
    {
        ReleaseAllButDevice();
        validationMessages_->Finish(*device_.Get());
    }

    frameLatencyWait_.Reset();
    fenceEvent_.Reset();
}

void D3D12Renderer::Initialize(
    const HWND window,
    const std::uint32_t width,
    const std::uint32_t height,
    const EngineDiagnosticsConfig& diagnostics,
    const ReleasedImageLimits releasedImages)
{
    width_ = width;
    height_ = height;
    graphics_ = diagnostics.graphics;
    swapChainBuffers_ = std::clamp<std::uint32_t>(graphics_.swapChainBuffers, D3D12Detail::FrameCount, MaximumSwapChainBuffers);
    deviceRemovedDataRequested_ = diagnostics.graphicsDeviceRemovedData;
    gpuCrashDumpsRequested_ = diagnostics.gpuCrashDumps;
    // The record of what each frame drew belongs to the same question as the driver's dump.
    frameDraws_.Enable(gpuCrashDumpsRequested_);
    // The draw sites mark the GPU through the recorder. gpuCrashDumps_ is declared before frameDraws_, so it
    // outlives the borrow.
    frameDraws_.AttachCrashDumps(&gpuCrashDumps_);

    // The creation order follows D3D12 dependencies: device first,
    // command queue/fences next, then a swap chain that uses that queue.
    CreateDeviceAndFactory(diagnostics.sink);
    CreateCommandObjects();
    CreateSwapChain(window);
    CreateDescriptorHeaps();
    CreateRenderTargets();
    CreateDepthStencil();

    meshRenderSystem_ = std::make_unique<MeshRenderSystem>();
    MeshRenderingBackend::Initialize(
        *meshRenderSystem_,
        *device_.Get(),
        *commandQueue_.Get(),
        renderTargetFormat_,
        depthStencilFormat_,
        &frameDraws_);

    textRenderSystem_ = std::make_unique<TextRenderSystem>();
    TextRenderingBackend::Initialize(
        *textRenderSystem_,
        *device_.Get(),
        meshRenderSystem_->Textures(),
        &frameDraws_,
        renderTargetFormat_,
        depthStencilFormat_);

    // Visual2D is one engine-owned service. Scenes share its pipelines,
    // texture pages, font atlases, and frame upload arenas.
    IEngineDiagnosticSink& sink = diagnostics.sink != nullptr ? *diagnostics.sink : noDiagnostics_;
    auto visual2DBackend =
        std::make_unique<D3D12Visual2DRenderer>(sink);
    visual2DBackend->Initialize(
        *meshRenderSystem_,
        *textRenderSystem_,
        depthStencilFormat_,
        &frameDraws_,
        frameFence_,
        releasedImages);
    visual2DRenderSystem_ = std::move(visual2DBackend);
    imageReadbacks_ = std::make_unique<FrameImageReadbackQueue>(*device_.Get(), D3D12Detail::FrameCount);
}

void D3D12Renderer::Resize(
    const std::uint32_t width,
    const std::uint32_t height)
{
    const bool unchanged = width == width_ && height == height_;
    if (width == 0 || height == 0 || unchanged)
    {
        return;
    }

    // Resize replaces the swap-chain buffers, so no old buffer may still
    // be referenced by queued GPU commands.
    WaitForGpu();

    for (auto& target : renderTargets_)
    {
        target.Reset();
    }
    depthStencil_.Reset();

    // The flags must match the ones the swap chain was created with.
    ThrowIfFailed(
        swapChain_->ResizeBuffers(
            swapChainBuffers_,
            width,
            height,
            renderTargetFormat_,
            SwapChainFlags()),
        "IDXGISwapChain4::ResizeBuffers");

    width_ = width;
    height_ = height;
    frameFenceValues_.fill(0);
    D3D12Detail::RecordFrameNote(&frameDraws_, "back buffers resized (width, height)", width, height);
    CreateRenderTargets();
    CreateDepthStencil();
}

// Waits until this ring slot's last frame is done and opens the frame's command list.
void D3D12Renderer::OpenFrame()
{
    if (openFrame_)
        FailContract("A D3D12 frame is already open.");

    // This is the normal per-frame synchronization point.  It waits only
    // when the allocator selected for reuse is still in use; it never
    // waits for the entire GPU after every render.
    WaitForFrame(frameIndex_);
    imageReadbacks_->CompleteFrame(frameIndex_);
    ThrowIfFailed(
        commandAllocators_[frameIndex_]->Reset(),
        "ID3D12CommandAllocator::Reset");
    ThrowIfFailed(
        commandList_->Reset(commandAllocators_[frameIndex_].Get(), nullptr),
        "ID3D12GraphicsCommandList::Reset");
    // The list is open: what is recorded or released from here belongs to this frame. Had one of the calls above
    // thrown, no frame would have begun.
    frameFence_.FrameBegun();
    frameBindings_.emplace(*commandList_.Get());
    gpuCrashDumps_.Mark(D3D12Detail::GpuCrashMarker::FrameClear);
}

RenderContext D3D12Renderer::BeginFrame(const ClearColor& clearColor)
{
    WaitForSwapChain();
    OpenFrame();
    const std::uint32_t backBuffer = swapChain_->GetCurrentBackBufferIndex();
    const D3D12Detail::FrameTarget target{
        renderTargets_[backBuffer].Get(),
        OffsetDescriptor(rtvHeap_->GetCPUDescriptorHandleForHeapStart(), backBuffer, rtvDescriptorSize_),
        dsvHeap_->GetCPUDescriptorHandleForHeapStart(),
        width_,
        height_,
        backBuffer};
    TransitionTarget(target, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    return BeginDrawing(target, clearColor);
}

void D3D12Renderer::TransitionTarget(
    const D3D12Detail::FrameTarget& target, const D3D12_RESOURCE_STATES before, const D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = target.color;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    commandList_->ResourceBarrier(1, &barrier);
}

// Clears the target and lends the frame to the render features and the Client.
RenderContext D3D12Renderer::BeginDrawing(const D3D12Detail::FrameTarget& target, const ClearColor& clearColor)
{
    // The frame start has three steps; a dump says which one the GPU had reached.
    gpuCrashDumps_.Mark(D3D12Detail::GpuCrashMarker::ClearColor);
    const D3D12_VIEWPORT viewport{
        0.0F, 0.0F, static_cast<float>(target.width), static_cast<float>(target.height), 0.0F, 1.0F};
    const D3D12_RECT scissorRectangle{0, 0, static_cast<LONG>(target.width), static_cast<LONG>(target.height)};
    commandList_->RSSetViewports(1, &viewport);
    commandList_->RSSetScissorRects(1, &scissorRectangle);
    commandList_->OMSetRenderTargets(
        1,
        &target.renderTargetView,
        FALSE,
        &target.depthStencilView);

    const float color[]{
        clearColor.red,
        clearColor.green,
        clearColor.blue,
        clearColor.alpha};
    commandList_->ClearRenderTargetView(
        target.renderTargetView,
        color,
        0,
        nullptr);
    gpuCrashDumps_.Mark(D3D12Detail::GpuCrashMarker::ClearDepth);
    commandList_->ClearDepthStencilView(
        target.depthStencilView,
        D3D12_CLEAR_FLAG_DEPTH,
        1.0F,
        0,
        0,
        nullptr);

    gpuCrashDumps_.Mark(D3D12Detail::GpuCrashMarker::ClientDraws);
    const std::uint64_t renderIndex = nextRenderIndex_++;
    frameDraws_.BeginFrame(frameIndex_, renderIndex);
    frameDraws_.DescribeTarget(target.backBuffer, target.width, target.height, frameFence_.CompletedValue());
    MeshRenderingBackend::BeginFrame(*meshRenderSystem_, frameIndex_);
    TextRenderingBackend::BeginFrame(*textRenderSystem_, frameIndex_, renderIndex);
    static_cast<D3D12Visual2DRenderer&>(*visual2DRenderSystem_).BeginScreenFrame(renderIndex, frameIndex_);
    imageReadbacks_->BeginFrame(frameIndex_, renderIndex, *target.color);
    openFrame_ = target;
    RenderContext context;
    frameContext_.commandList = commandList_.Get();
    frameContext_.bindings = *frameBindings_;
    frameContext_.viewport = viewport;
    frameContext_.scissorRectangle = scissorRectangle;
    context.width = target.width;
    context.height = target.height;
    context.frameIndex = frameIndex_;
    context.renderIndex = renderIndex;
    frameContext_.renderTargetView = target.renderTargetView;
    frameContext_.depthStencilView = target.depthStencilView;
    context.meshRendering = meshRenderSystem_.get();
    context.textRendering = textRenderSystem_.get();
    context.visual2DRendering = visual2DRenderSystem_.get();
    frameContext_.renderIndex = renderIndex;
    frameContext_.imageReadbacks = *imageReadbacks_;
    frameContext_.Attach(context);
    return context;
}

// Records what the Client submitted and then the copies of the finished picture.
void D3D12Renderer::RecordSubmissions(const D3D12Detail::FrameTarget& target)
{
    // Client scenes only submit high-level MeshInstances.  The renderer
    // resolves material pipelines, batches instances, and records draws
    // before the frame's target is read or presented.
    gpuCrashDumps_.Mark(D3D12Detail::GpuCrashMarker::Meshes);
    MeshRenderingBackend::Flush(*meshRenderSystem_, *frameBindings_);
    gpuCrashDumps_.Mark(D3D12Detail::GpuCrashMarker::Visual2D);
    static_cast<D3D12Visual2DRenderer&>(*visual2DRenderSystem_).DrawScreen(
        *frameBindings_, frameIndex_, target.width, target.height);
    gpuCrashDumps_.Mark(D3D12Detail::GpuCrashMarker::Text);
    TextRenderingBackend::Flush(
        *textRenderSystem_,
        *frameBindings_,
        target.width,
        target.height);
    imageReadbacks_->RecordCopy(*commandList_.Get());
}

void D3D12Renderer::SubmitCommands()
{
    RequireSucceeded(
        commandList_->Close(),
        "ID3D12GraphicsCommandList::Close");
    // Images loaded since the last frame, before the draws that read them.
    TextureRenderingBackend::SubmitUploads(meshRenderSystem_->Textures());
    ID3D12CommandList* commandLists[]{commandList_.Get()};
    commandQueue_->ExecuteCommandLists(1, commandLists);
    imageReadbacks_->MarkSubmitted();
}

// Signals the frame's fence value and moves to the next ring slot.
void D3D12Renderer::CloseFrame()
{
    // Remember which GPU completion value makes this frame resource safe
    // to reuse on a future frame.
    const std::uint64_t signalValue = frameFence_.FrameValue();
    ThrowIfFailed(
        commandQueue_->Signal(frameFence_.Get(), signalValue),
        "ID3D12CommandQueue::Signal");
    frameFence_.FrameSubmitted();
    frameFenceValues_[frameIndex_] = signalValue;
    frameDraws_.EndFrame(signalValue);
    frameIndex_ = (frameIndex_ + 1) % D3D12Detail::FrameCount;
    openFrame_.reset();
    frameContext_.EndBorrows();
    frameBindings_.reset();
    if (validationMessages_.has_value())
        validationMessages_->Forward();
}

void D3D12Renderer::EndFrame()
{
    if (!openFrame_)
        FailContract("No D3D12 frame is open.");

    RecordSubmissions(*openFrame_);
    lastFrameDrawCalls_ = frameDraws_.DrawCalls();
    lastFrameDescriptorHeapBinds_ = frameBindings_->HeapBinds();
    RecordHangIfRequested();
    gpuCrashDumps_.Mark(D3D12Detail::GpuCrashMarker::FrameEnd);
    TransitionTarget(*openFrame_, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
    SubmitCommands();

    // Present interval zero keeps presentation from becoming the update
    // limiter.  Tearing is requested only when DXGI reports support and the
    // diagnostics configuration did not turn it off.
    const UINT presentFlags = (SwapChainFlags() & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) != 0
        ? DXGI_PRESENT_ALLOW_TEARING
        : 0;
    ThrowIfFailed(
        swapChain_->Present(0, presentFlags),
        "IDXGISwapChain4::Present");
    CloseFrame();
}

std::shared_future<FrameImage> D3D12Renderer::RenderImage(const WindowResolution size, const ClearColor& clearColor,
    const std::function<void(const RenderContext&)>& draw)
{
    const bool empty = size.width == 0 || size.height == 0;
    if (empty || std::max(size.width, size.height) > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION)
        FailContract("An off-screen frame needs a size that a texture can have.");
    if (openFrame_)
        FailContract("An off-screen frame cannot be drawn while another frame is open.");
    if (!offscreen_ || offscreen_->Extent() != size)
    {
        // The GPU may still draw into the target that goes.
        if (offscreen_)
            WaitForGpu();
        offscreen_.reset();
        offscreen_.emplace(*device_.Get(), renderTargetFormat_, depthStencilFormat_, size, clearColor);
    }
    OpenFrame();
    const RenderContext context = BeginDrawing(offscreen_->Target(), clearColor);
    std::shared_future<FrameImage> image = imageReadbacks_->RequestFrameImage(context.renderIndex);
    draw(context);
    RecordSubmissions(*openFrame_);
    gpuCrashDumps_.Mark(D3D12Detail::GpuCrashMarker::FrameEnd);
    SubmitCommands();
    CloseFrame();
    return image;
}

void D3D12Renderer::AdvanceImageLoads()
{
    if (openFrame_)
        FailContract("Image loads advance on their own while a frame is open.");
    static_cast<D3D12Visual2DRenderer&>(*visual2DRenderSystem_).AdvanceImageLoads();
}

void D3D12Renderer::Finish()
{
    if (openFrame_)
        FailContract("Off-screen frames cannot finish while a frame is open.");
    WaitForGpu();
    offscreen_.reset();
    imageReadbacks_->ReleaseIdleFrameImageBuffers();
}

OffscreenImageBuffers D3D12Renderer::ImageBuffers() const noexcept
{
    return imageReadbacks_ ? imageReadbacks_->FrameImageBuffers() : OffscreenImageBuffers{};
}

// The diagnostics test hook: one draw the GPU never finishes, into the back
// buffer of this frame. The frame is then submitted and presented as usual.
void D3D12Renderer::RecordHangIfRequested()
{
    if (!hangRequested_)
        return;
    hangRequested_ = false;
    gpuCrashDumps_.Mark(D3D12Detail::GpuCrashMarker::HangTest);
    commandList_->RSSetViewports(1, &frameContext_.viewport);
    commandList_->RSSetScissorRects(1, &frameContext_.scissorRectangle);
    commandList_->OMSetRenderTargets(
        1,
        &frameContext_.renderTargetView,
        FALSE,
        &frameContext_.depthStencilView);
    gpuHang_ = D3D12Detail::RecordGpuHang(
        *device_.Get(),
        *commandList_.Get(),
        renderTargetFormat_,
        depthStencilFormat_);
    // The hang draw set its pipeline state directly.
    frameBindings_->Forget();
}

void D3D12Renderer::WaitForGpu()
{
    if (commandQueue_ == nullptr || idleFence_ == nullptr)
    {
        return;
    }

    // Full-queue waits are reserved for resize/shutdown, when resource
    // destruction or swap-chain replacement must be globally safe. The
    // frames' own fence stays theirs: a frame being recorded now is not
    // over when this wait is.
    const std::uint64_t signalValue = nextIdleValue_++;
    ThrowIfFailed(
        commandQueue_->Signal(idleFence_.Get(), signalValue),
        "ID3D12CommandQueue::Signal");

    // A lost device ends the wait and is reported like any failed call (FenceWait.h).
    ThrowIfFailed(
        D3D12Detail::WaitForFenceValue(*device_.Get(), *idleFence_.Get(), fenceEvent_.Get(), signalValue),
        "Wait for the GPU");
    if (imageReadbacks_)
        imageReadbacks_->CompleteAll();
}

std::vector<std::string> D3D12Renderer::StartupRecord() const
{
    std::vector<std::string> lines;
    if (adapter_ == nullptr)
        return lines;
    lines.push_back("graphics adapter: " + D3D12Detail::DescribeAdapter(*adapter_.Get()));
    lines.push_back("swap chain: " + DescribeSwapChain());
    lines.push_back(std::string("device removed data: ") + (deviceRemovedData_ ? "on" : "off"));
    if (gpuCrashDumpsRequested_)
        lines.push_back("gpu crash dumps: " + gpuCrashDumps_.State());
    lines.push_back(
        "graphics options: validation " + D3D12Detail::DescribeValidation(validation_) + ", adapter " + adapterRequest_);
    return lines;
}

// "1280x720, 2 buffers, tearing allowed" and, when asked for, ", waitable (latency 1)".
std::string D3D12Renderer::DescribeSwapChain() const
{
    const char* tearing = "not supported";
    if (tearingSupported_)
        tearing = graphics_.allowTearing ? "allowed" : "off by setting";
    std::string line = std::to_string(width_) + "x" + std::to_string(height_) + ", " +
        std::to_string(swapChainBuffers_) + " buffers, tearing " + tearing;
    if (frameLatencyWait_)
        line += ", waitable (latency 1)";
    return line;
}

UINT D3D12Renderer::SwapChainFlags() const noexcept
{
    UINT flags = 0;
    if (tearingSupported_ && graphics_.allowTearing)
        flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    if (graphics_.waitableSwapChain)
        flags |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    return flags;
}

// A waitable swap chain signals when it can take another frame. The wait is
// bounded so a stuck presentation cannot hold the main loop forever.
void D3D12Renderer::WaitForSwapChain() const noexcept
{
    constexpr DWORD MaximumWaitMilliseconds = 1000;
    if (frameLatencyWait_)
        static_cast<void>(WaitForSingleObjectEx(frameLatencyWait_.Get(), MaximumWaitMilliseconds, TRUE));
}

void D3D12Renderer::ReleaseAllButDevice() noexcept
{
    // The same order the members would be destroyed in.
    frameContext_.EndBorrows();
    imageReadbacks_.reset();
    visual2DRenderSystem_.reset();
    textRenderSystem_.reset();
    meshRenderSystem_.reset();
    idleFence_.Reset();
    frameFence_.Reset();
    commandList_.Reset();
    for (auto& allocator : commandAllocators_)
        allocator.Reset();
    offscreen_.reset();
    depthStencil_.Reset();
    for (auto& target : renderTargets_)
        target.Reset();
    dsvHeap_.Reset();
    rtvHeap_.Reset();
    swapChain_.Reset();
    commandQueue_.Reset();
}

TextureDescriptorUsage D3D12Renderer::DescriptorUsage() const noexcept
{
    return meshRenderSystem_ ? meshRenderSystem_->Textures().DescriptorUsage() : TextureDescriptorUsage{};
}

std::optional<GraphicsMemoryInfo> D3D12Renderer::MemoryInfo() const noexcept
{
    Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter;
    if (adapter_ == nullptr || FAILED(adapter_.As(&adapter)))
        return std::nullopt;
    return D3D12Detail::QueryGraphicsMemory(*adapter.Get());
}

std::optional<GraphicsDeviceLossReport> D3D12Renderer::DeviceLossReport(
    const std::string_view operation,
    const std::uint32_t resultCode)
{
    if (device_ == nullptr)
        return std::nullopt;
    // The messages of the frame that failed come before the loss report.
    if (validationMessages_.has_value())
        validationMessages_->Forward();
    const HRESULT reason = device_->GetDeviceRemovedReason();
    // A failed call that named the loss is reported even if the device gives no reason.
    if (reason == S_OK && operation.empty())
        return std::nullopt;

    GraphicsDeviceLossReport report;
    if (!operation.empty())
        report.failedCall = FailedCall{std::string(operation), resultCode};
    report.removedReason = static_cast<std::uint32_t>(reason);
    report.removedReasonName = D3D12Detail::DeviceRemovedReasonName(reason);
    report.renderIndex = nextRenderIndex_ - 1;
    report.width = width_;
    report.height = height_;
    report.lastFrameDrawCalls = lastFrameDrawCalls_;
    report.memory = MemoryInfo();
    if (deviceRemovedData_)
        report.extendedData = D3D12Detail::ReadDeviceRemovedExtendedData(*device_.Get());
    if (gpuCrashDumpsRequested_)
    {
        D3D12Detail::GpuCrashDumpResult dump = gpuCrashDumps_.Collect();
        report.gpuCrashDumpStatus = std::move(dump.status);
        report.gpuCrashDump = std::move(dump.dump);
        report.gpuCrashDumpJson = std::move(dump.json);
    }
    frameDraws_.Describe(report.frameDraws, report.frameDrawData);
    return report;
}

void D3D12Renderer::RemoveDeviceForDiagnosticsTest()
{
    Microsoft::WRL::ComPtr<ID3D12Device5> device;
    if (device_ == nullptr || FAILED(device_.As(&device)))
        // style-allow(throw): a real error (2-A): the PC cannot run this diagnostics test; Engine::Run reports it.
        throw std::runtime_error("This Windows version cannot remove the D3D12 device on request.");
    device->RemoveDevice();
}

void D3D12Renderer::HangDeviceForDiagnosticsTest() noexcept
{
    hangRequested_ = true;
}

ID3D12Device* D3D12Renderer::Device() const noexcept
{
    return device_.Get();
}

MeshRenderSystem& D3D12Renderer::MeshRendering() const noexcept
{
    return *meshRenderSystem_;
}

TextRenderSystem& D3D12Renderer::TextRendering() const noexcept
{
    return *textRenderSystem_;
}

Visual2DRenderSystem& D3D12Renderer::Visual2DRendering() const noexcept
{
    return *visual2DRenderSystem_;
}

DXGI_FORMAT D3D12Renderer::RenderTargetFormat() const noexcept
{
    return renderTargetFormat_;
}

DXGI_FORMAT D3D12Renderer::DepthStencilFormat() const noexcept
{
    return depthStencilFormat_;
}

bool D3D12Renderer::SupportsTearing() const noexcept
{
    return tearingSupported_;
}

void D3D12Renderer::CreateDeviceAndFactory(IEngineDiagnosticSink* const clientSink)
{
    // Validation must be on before the device exists. Debug builds keep the
    // debug layer they always had.
    validation_ = D3D12Detail::EnableValidation(graphics_.validation);
    const UINT factoryFlags = validation_.debugLayer ? DXGI_CREATE_FACTORY_DEBUG : 0;
    HRESULT factoryCreated = CreateDXGIFactory2(factoryFlags, IID_PPV_ARGS(factory_.ReleaseAndGetAddressOf()));
    // The DXGI debug part may be missing even where the D3D12 layer exists.
    if (FAILED(factoryCreated) && factoryFlags != 0)
        factoryCreated = CreateDXGIFactory2(0, IID_PPV_ARGS(factory_.ReleaseAndGetAddressOf()));
    ThrowIfFailed(factoryCreated, "CreateDXGIFactory2");

    BOOL allowTearing = FALSE;
    if (SUCCEEDED(factory_->CheckFeatureSupport(
            DXGI_FEATURE_PRESENT_ALLOW_TEARING,
            &allowTearing,
            sizeof(allowTearing))))
    {
        tearingSupported_ = allowTearing == TRUE;
    }

    // A requested adapter that is missing or cannot make a device falls back
    // to the normal choice, and the start record says so.
    adapterRequest_ = DescribeRequest(graphics_.adapter);
    adapter_ = RequestedAdapter(*factory_.Get(), graphics_.adapter);
    const bool requested = !std::holds_alternative<DefaultAdapter>(graphics_.adapter);
    if (adapter_ != nullptr && !CanCreateDevice(*adapter_.Get()))
    {
        adapter_.Reset();
        adapterRequest_ += " (no device, default used)";
    }
    else if (adapter_ == nullptr && requested)
    {
        adapterRequest_ += " (not found, default used)";
    }
    if (adapter_ == nullptr)
        adapter_ = SelectAdapter(*factory_.Get());
    EnableLossDiagnostics();
    ThrowIfFailed(
        D3D12CreateDevice(
            adapter_.Get(),
            D3D_FEATURE_LEVEL_11_0,
            IID_PPV_ARGS(device_.ReleaseAndGetAddressOf())),
        "D3D12CreateDevice");
    gpuCrashDumps_.AttachDevice(*device_.Get());

    // Only a Client that asked for validation and gave a sink gets its messages as records.
    const bool validated = graphics_.validation != GraphicsValidation::Off && validation_.debugLayer;
    if (validated && clientSink != nullptr)
        validationMessages_.emplace(*device_.Get(), *clientSink, graphics_.validationMessageLimit);
}

// Both only watch devices created after they were switched on. The driver's
// crash dumps and DRED are not used together: where the dumps are on, DRED
// stays off even if it was asked for.
void D3D12Renderer::EnableLossDiagnostics()
{
    if (gpuCrashDumpsRequested_)
    {
        DXGI_ADAPTER_DESC1 description{};
        const bool described = adapter_ != nullptr && SUCCEEDED(adapter_->GetDesc1(&description));
        gpuCrashDumps_.Enable(described ? description.VendorId : 0);
    }
    if (deviceRemovedDataRequested_ && !gpuCrashDumps_.Active())
        deviceRemovedData_ = D3D12Detail::EnableDeviceRemovedExtendedData();
}

void D3D12Renderer::CreateCommandObjects()
{
    D3D12_COMMAND_QUEUE_DESC queueDescription{};
    queueDescription.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    queueDescription.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
    queueDescription.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;

    ThrowIfFailed(
        device_->CreateCommandQueue(
            &queueDescription,
            IID_PPV_ARGS(commandQueue_.ReleaseAndGetAddressOf())),
        "ID3D12Device::CreateCommandQueue");
    // The names appear in the device-removed data and in graphics debuggers.
    static_cast<void>(commandQueue_->SetName(L"Main queue"));

    for (std::uint32_t slot = 0; slot < D3D12Detail::FrameCount; ++slot)
    {
        auto& allocator = commandAllocators_[slot];
        allocator = D3D12Detail::CreateCommandAllocator(*device_.Get(), "ID3D12Device::CreateCommandAllocator");
        Name(*allocator.Get(), L"Frame allocator " + std::to_wstring(slot));
    }

    ThrowIfFailed(
        device_->CreateCommandList(
            0,
            D3D12_COMMAND_LIST_TYPE_DIRECT,
            commandAllocators_[0].Get(),
            nullptr,
            IID_PPV_ARGS(commandList_.ReleaseAndGetAddressOf())),
        "ID3D12Device::CreateCommandList");
    // The list is recording here, which the marker context needs.
    gpuCrashDumps_.AttachCommandList(*commandList_.Get());
    RequireSucceeded(
        commandList_->Close(),
        "ID3D12GraphicsCommandList::Close");
    static_cast<void>(commandList_->SetName(L"Frame"));

    const auto createFence = [this](const wchar_t* const name)
    {
        Microsoft::WRL::ComPtr<ID3D12Fence> fence;
        ThrowIfFailed(
            device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(fence.ReleaseAndGetAddressOf())),
            "ID3D12Device::CreateFence");
        Name(*fence.Get(), name);
        return fence;
    };
    frameFence_.Attach(createFence(L"Frame fence"));
    idleFence_ = createFence(L"Queue idle fence");

    fenceEvent_.Reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    if (!fenceEvent_)
        // style-allow(throw): a real error (2-A): Windows has no event left at start; Engine::Run reports it.
        throw std::runtime_error("CreateEventW failed for the D3D12 fence.");
}

void D3D12Renderer::CreateSwapChain(const HWND window)
{
    DXGI_SWAP_CHAIN_DESC1 description{};
    description.Width = width_;
    description.Height = height_;
    description.Format = renderTargetFormat_;
    description.Stereo = FALSE;
    description.SampleDesc.Count = 1;
    description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    description.BufferCount = swapChainBuffers_;
    description.Scaling = DXGI_SCALING_STRETCH;
    description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    description.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
    description.Flags = SwapChainFlags();

    Microsoft::WRL::ComPtr<IDXGISwapChain1> swapChain;
    ThrowIfFailed(
        factory_->CreateSwapChainForHwnd(
            commandQueue_.Get(),
            window,
            &description,
            nullptr,
            nullptr,
            swapChain.ReleaseAndGetAddressOf()),
        "IDXGIFactory6::CreateSwapChainForHwnd");
    RequireSucceeded(
        factory_->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER),
        "IDXGIFactory6::MakeWindowAssociation");
    ThrowIfFailed(
        swapChain.As(&swapChain_),
        "Query IDXGISwapChain4");

    if (graphics_.waitableSwapChain)
    {
        RequireSucceeded(
            swapChain_->SetMaximumFrameLatency(1),
            "IDXGISwapChain4::SetMaximumFrameLatency");
        frameLatencyWait_.Reset(swapChain_->GetFrameLatencyWaitableObject());
    }
}

void D3D12Renderer::CreateDescriptorHeaps()
{
    D3D12_DESCRIPTOR_HEAP_DESC rtvDescription{};
    rtvDescription.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtvDescription.NumDescriptors = swapChainBuffers_;
    ThrowIfFailed(
        device_->CreateDescriptorHeap(
            &rtvDescription,
            IID_PPV_ARGS(rtvHeap_.ReleaseAndGetAddressOf())),
        "Create RTV descriptor heap");
    Name(*rtvHeap_.Get(), L"Back buffer views");
    rtvDescriptorSize_ = device_->GetDescriptorHandleIncrementSize(
        D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    D3D12_DESCRIPTOR_HEAP_DESC dsvDescription{};
    dsvDescription.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    dsvDescription.NumDescriptors = 1;
    ThrowIfFailed(
        device_->CreateDescriptorHeap(
            &dsvDescription,
            IID_PPV_ARGS(dsvHeap_.ReleaseAndGetAddressOf())),
        "Create DSV descriptor heap");
    Name(*dsvHeap_.Get(), L"Depth stencil view");
}

void D3D12Renderer::CreateRenderTargets()
{
    const D3D12_CPU_DESCRIPTOR_HANDLE start =
        rtvHeap_->GetCPUDescriptorHandleForHeapStart();

    for (std::uint32_t index = 0; index < swapChainBuffers_; ++index)
    {
        ThrowIfFailed(
            swapChain_->GetBuffer(
                index,
                IID_PPV_ARGS(renderTargets_[index].ReleaseAndGetAddressOf())),
            "IDXGISwapChain4::GetBuffer");
        Name(*renderTargets_[index].Get(), L"Back buffer " + std::to_wstring(index));
        const D3D12_CPU_DESCRIPTOR_HANDLE handle =
            OffsetDescriptor(start, index, rtvDescriptorSize_);
        device_->CreateRenderTargetView(
            renderTargets_[index].Get(),
            nullptr,
            handle);
    }
}

void D3D12Renderer::CreateDepthStencil()
{
    depthStencil_ = D3D12Detail::CreateDepthTexture(*device_.Get(), depthStencilFormat_, {width_, height_},
        dsvHeap_->GetCPUDescriptorHandleForHeapStart());
    Name(*depthStencil_.Get(), L"Depth stencil");
}

void D3D12Renderer::WaitForFrame(const std::uint32_t frameIndex)
{
    const std::uint64_t fenceValue = frameFenceValues_[frameIndex];
    if (fenceValue == 0 || frameFence_.CompletedValue() >= fenceValue)
    {
        return;
    }

    ThrowIfFailed(
        D3D12Detail::WaitForFenceValue(*device_.Get(), *frameFence_.Get(), fenceEvent_.Get(), fenceValue),
        "Wait for a frame");
}

} // namespace PhantomCore
