#include "TextureLifetimeTests.h"
#include "ContractCases.h"
#include "PhantomCore.h"
#include "../TestRenderTarget.h"
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <future>
#include <vector>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <variant>

using namespace PhantomCore;

namespace
{
    void Require(bool value, const char *message)
    {
        if (!value)
            throw std::runtime_error(message);
    }
    // The fixture image exists; a reason means the test is broken.
    TextureSetHandle RequireTextures(std::variant<TextureSetHandle, std::string> loaded)
    {
        if (std::string *const failure = std::get_if<std::string>(&loaded))
            throw std::runtime_error(*failure);
        return std::get<TextureSetHandle>(std::move(loaded));
    }
    struct Report
    {
        unsigned frames{};
        bool shutdown{};
        TextureSetHandle retained;
        std::vector<std::shared_future<RgbaImage>> captures;
    };
    // Keeps 1x1 render targets alive until the texture descriptor heap refuses one. The heap size, and the blocks
    // the renderer itself holds (glyph atlases), are the engine's choice, so the test counts instead of assuming.
    std::vector<RenderTargetTextureHandle> FillDescriptorHeap(TextureManager &textures, bool &refused)
    {
        constexpr std::size_t MostBlocks = 1024;
        std::vector<RenderTargetTextureHandle> live;
        refused = false;
        while (!refused && live.size() < MostBlocks)
        {
            auto made = textures.CreateRenderTargetTexture(1, 1);
            if (auto *const target = std::get_if<RenderTargetTextureHandle>(&made))
                live.push_back(std::move(*target));
            else
                refused = true;
        }
        return live;
    }

    // A 1x1 white BMP in the temporary folder, under a name no other run uses; the caller removes it.
    std::filesystem::path WriteWhiteBitmap(const std::string &prefix)
    {
        const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto path = std::filesystem::temp_directory_path() / (prefix + std::to_string(nonce) + ".bmp");
        constexpr std::array<unsigned char, 58> image{0x42, 0x4d, 58, 0, 0, 0, 0, 0, 0, 0,    54,   0,    0, 0,  40,
                                                      0,    0,    0,  1, 0, 0, 0, 1, 0, 0,    0,    1,    0, 24, 0,
                                                      0,    0,    0,  0, 4, 0, 0, 0, 0, 0,    0,    0,    0, 0,  0,
                                                      0,    0,    0,  0, 0, 0, 0, 0, 0, 0xff, 0xff, 0xff, 0};
        std::ofstream file(path, std::ios::binary);
        file.exceptions(std::ios::badbit | std::ios::failbit);
        file.write(reinterpret_cast<const char *>(image.data()), image.size());
        return path;
    }

    class TextureLifetimeClient final : public IGameClient
    {
      public:
        explicit TextureLifetimeClient(Report &report) : report_(report)
        {
        }
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.windowWidth = 128;
            config.windowHeight = 64;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            return config;
        }
        void Initialize(const EngineServices &services) override
        {
            textures_ = &services.meshRendering->Textures();
            rendering_ = services.visual2DRendering.Get();
            mesh_ = services.meshRendering->CreateMesh<VertexPositionUvColor>(RectangleShape{});
            camera_.SetOrthographic(4, 2, .1F, 10);
            CreateSprite(redCanvas_.Root(), {-8, -8, 16, 16})
                .GetComponent<SpriteVisualComponent>()->SetTint({1, 0, 0, 1});
            CreateSprite(blueCanvas_.Root(), {-8, -8, 16, 16})
                .GetComponent<SpriteVisualComponent>()->SetTint({0, 0, 1, 1});
            for (int i = 0; i < 200; ++i)
                static_cast<void>(RequireRenderTarget(textures_->CreateRenderTargetTexture(1, 1)));
            bool refused = false;
            auto live = FillDescriptorHeap(*textures_, refused);
            Require(refused && !live.empty(), "Live texture sets must never share a descriptor block.");
            live.clear();
            static_cast<void>(RequireRenderTarget(textures_->CreateRenderTargetTexture(1, 1)));
            imagePath_ = WriteWhiteBitmap("phantomcore-texture-lifetime-");
            const std::array paths{imagePath_};
            auto upload = RequireTextures(textures_->TryLoadTextureSet(paths));
            firstUpload_ = upload;
            upload.reset();
            Require(!firstUpload_.expired(), "A submitted upload must retain its descriptor lease until its fence.");
            RequireBlocksReturnWithoutFrames(paths);
            report_.retained = RequireTextures(textures_->TryLoadTextureSet(paths));
            const auto originalSize = report_.retained->Size();
            const auto missing = textures_->TryAppendTexture(report_.retained, imagePath_.parent_path() / L"missing.png");
            Require(std::holds_alternative<std::string>(missing) && report_.retained->Size() == originalSize,
                "A missing image file must be returned as a reason and leave the set unchanged.");
        }
        // No frame is drawn here, as behind a minimized window. More sets than the heap has blocks are made and released,
        // so each one's upload has to reach the GPU without a frame for its block to come back.
        void RequireBlocksReturnWithoutFrames(const std::array<std::filesystem::path, 1> &paths)
        {
            constexpr int MoreThanEveryBlock = 200;
            constexpr std::chrono::seconds Patience{5};
            for (int made = 0; made < MoreThanEveryBlock; ++made)
            {
                const auto deadline = std::chrono::steady_clock::now() + Patience;
                while (std::holds_alternative<std::string>(textures_->TryLoadTextureSet(paths)))
                {
                    Require(std::chrono::steady_clock::now() < deadline,
                            "The blocks of released sets must come back while no frame is drawn.");
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            }
        }
        bool Update(const UpdateContext &context) override
        {
            Require(context.totalSeconds < 15, "Texture lifetime regression timed out.");
            return report_.frames < 64;
        }
        void Render(const RenderContext &context) override
        {
            if (context.frameIndex >= targets_.size())
                throw std::runtime_error("Unexpected frame-ring size.");
            const auto previous = targets_[context.frameIndex];
            auto target = RequireRenderTarget(textures_->CreateRenderTargetTexture(16, 16));
            rendering_->RenderToTexture(redCanvas_, target, context);
            const auto originalHandle = target->Textures();
            const std::pair original{originalHandle->Info(0).width, originalHandle->Info(0).height};
            const auto appended = RequireTextures(textures_->TryAppendTexture(originalHandle, imagePath_));
            Require(appended == originalHandle && appended->Size() == 2 &&
                original == std::pair{appended->Info(0).width, appended->Info(0).height},
                "Appending must keep the same handle and preserve prior slots.");
            Require(previous.expired(), "A reused frame slot must release its completed target.");
            targets_[context.frameIndex] = target;
            SubmitTarget(context, target->Textures(), -1);
            target.reset();
            Require(!targets_[context.frameIndex].expired(), "Recorded GPU work must retain its target.");
            auto another = RequireRenderTarget(textures_->CreateRenderTargetTexture(16, 16));
            rendering_->RenderToTexture(blueCanvas_, another, context);
            SubmitTarget(context, another->Textures(), 1);
            another.reset();
            report_.captures.push_back(context.ReadImage());
            ++report_.frames;
            if (report_.frames >= 4)
                Require(firstUpload_.expired(), "Completed upload leases must become reusable.");
            const std::array paths{imagePath_};
            static_cast<void>(RequireTextures(textures_->TryLoadTextureSet(paths)));
        }
        void OnResize(std::uint32_t, std::uint32_t) override
        {
        }
        void Shutdown() noexcept override
        {
            std::error_code ignored;
            std::filesystem::remove(imagePath_, ignored);
            report_.shutdown = true;
        }

      private:
        void SubmitTarget(const RenderContext& context, const TextureSetHandle& textures,
                          const float x)
        {
            auto material = context.meshRendering->CreateMaterial(
                BuiltInMaterial::UnlitVertexColorTextureArrayAlphaBlend);
            material->SetTextureSet(textures);
            Float4x4 world, viewProjection;
            world = TranslationMatrix(x, 0, 1);
            viewProjection = camera_.ViewProjectionMatrix();
            MeshSubmission mesh{mesh_, material, world, viewProjection};
            mesh.textureIndex = 0;
            context.meshRendering->Submit(std::move(mesh));
        }

        Report &report_;
        TextureManager *textures_{};
        Visual2DRenderSystem *rendering_{};
        Visual2DCanvas redCanvas_{{16, 16}, CanvasScaleMode::Fixed};
        Visual2DCanvas blueCanvas_{{16, 16}, CanvasScaleMode::Fixed};
        GpuMeshHandle mesh_;
        Camera camera_;
        std::filesystem::path imagePath_;
        std::weak_ptr<const TextureSet> firstUpload_;
        std::array<std::weak_ptr<RenderTargetTexture>, 16> targets_;
    };
    class NextGenerationClient final : public IGameClient
    {
    public:
        explicit NextGenerationClient(TextureSetHandle& old) : old_(old) {}
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            return config;
        }
        void Initialize(const EngineServices& services) override
        {
            auto& textures = services.meshRendering->Textures();
            bool filled = false;
            auto live = FillDescriptorHeap(textures, filled);
            Require(filled && !live.empty(), "The new heap must fill with live targets.");
            old_.reset();
            const bool refused = std::holds_alternative<std::string>(textures.CreateRenderTargetTexture(1, 1));
            Require(refused, "Releasing an old generation must not free a live slot in the new heap.");
            live.pop_back();
            static_cast<void>(RequireRenderTarget(textures.CreateRenderTargetTexture(1, 1)));
        }
        bool Update(const UpdateContext&) override { return false; }
        void Render(const RenderContext&) override {}
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override {}
    private:
        TextureSetHandle& old_;
    };

    // Takes every descriptor block with pixel sets. While the heap is full, every way to a new set returns a reason
    // (TextureManager pixels and files, Visual2D pixel and file images) and the run goes on; once one set is released
    // and its upload has finished, a new set is made again.
    struct FullHeapReport
    {
        bool refusedEveryWay{};
        bool madeAgain{};
        int frames{};
    };
    class FullHeapClient final : public IGameClient
    {
    public:
        static constexpr int MostFramesToReuse = 120;
        explicit FullHeapClient(FullHeapReport& report) : report_(report) {}

        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            return config;
        }
        void Initialize(const EngineServices& services) override
        {
            textures_ = &services.meshRendering->Textures();
            imagePath_ = WriteWhiteBitmap("phantomcore-full-heap-");
            while (textures_->DescriptorUsage().blocksInUse < textures_->DescriptorUsage().blockCapacity)
                sets_.push_back(RequireTextures(textures_->TryCreateTextureSet(1, 1, Pixel)));
            const std::uint32_t full = textures_->DescriptorUsage().blocksInUse;
            const std::array paths{imagePath_};
            bool refused = IsReason(textures_->TryCreateTextureSet(1, 1, Pixel));
            refused = refused && IsReason(textures_->TryLoadTextureSet(paths));
            refused = refused && IsReason(services.visual2DRendering->CreatePixelImage(1, 1, Pixel));
            report_.refusedEveryWay = refused && IsReason(services.visual2DRendering->LoadImageFile(imagePath_));
            Require(textures_->DescriptorUsage().blocksInUse == full, "A refused set must not take a block.");
            sets_.pop_back();
        }
        bool Update(const UpdateContext&) override
        {
            return !report_.madeAgain && report_.frames < MostFramesToReuse;
        }
        void Render(const RenderContext&) override
        {
            ++report_.frames;
            auto made = textures_->TryCreateTextureSet(1, 1, Pixel);
            if (std::holds_alternative<TextureSetHandle>(made))
            {
                sets_.push_back(std::get<TextureSetHandle>(std::move(made)));
                report_.madeAgain = true;
            }
        }
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override
        {
            sets_.clear();
            std::error_code ignored;
            std::filesystem::remove(imagePath_, ignored);
        }
    private:
        static constexpr std::array<std::uint8_t, 4> Pixel{255, 255, 255, 255};
        template <typename Value> [[nodiscard]] static bool IsReason(const std::variant<Value, std::string>& result)
        {
            return std::holds_alternative<std::string>(result);
        }
        FullHeapReport& report_;
        TextureManager* textures_{};
        std::filesystem::path imagePath_;
        std::vector<TextureSetHandle> sets_;
    };

    // A headless engine whose Initialize hands its texture manager to `initialize`; it ends after the first Update.
    class TextureContractClient final : public IGameClient
    {
    public:
        explicit TextureContractClient(std::function<void(TextureManager&)> initialize)
            : initialize_(std::move(initialize))
        {
        }
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            return config;
        }
        void Initialize(const EngineServices& services) override { initialize_(services.meshRendering->Textures()); }
        bool Update(const UpdateContext&) override { return false; }
        void Render(const RenderContext&) override {}
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override {}
    private:
        std::function<void(TextureManager&)> initialize_;
    };

    int RunOnFreshThread(std::unique_ptr<IGameClient> client, GraphicsDiagnostics& diagnostics)
    {
        int result = 1;
        std::jthread engine([&] { result = RunWithGraphicsDiagnostics(std::move(client), diagnostics); });
        engine.join();
        Require(diagnostics.status != GraphicsDiagnostics::Status::ReadFailed,
                "Graphics diagnostics must be readable when available.");
        for (const auto& message : diagnostics.messages) std::cerr << message.description << '\n';
        Require(diagnostics.messages.empty(), "Texture lifetime checks must not produce GPU errors or corruption.");
        std::cout << "Graphics diagnostics: " <<
            (diagnostics.status == GraphicsDiagnostics::Status::Collected ? "collected, no errors" : "unavailable") << '\n';
        return result;
    }
    std::array<std::uint8_t, 3> Sample(const RgbaImage& image, const std::uint32_t x)
    {
        const auto offset = (static_cast<std::size_t>(image.height / 2) * image.width + x) * 4;
        return {image.pixels.at(offset), image.pixels.at(offset + 1), image.pixels.at(offset + 2)};
    }
} // namespace
int TestTextureLifetime()
{
    Report report;
    GraphicsDiagnostics firstDiagnostics;
    const auto exitCode = RunOnFreshThread(std::make_unique<TextureLifetimeClient>(report), firstDiagnostics);
    const bool completed = report.frames == 64 && report.shutdown;
    if (exitCode || !completed || report.captures.size() != 64)
        return 1;
    for (const auto& capture : report.captures)
    {
        const auto& image = capture.get();
        const auto left = Sample(image, image.width / 4);
        const auto right = Sample(image, image.width * 3 / 4);
        Require(left == std::array<std::uint8_t, 3>{255, 0, 0} &&
                    right == std::array<std::uint8_t, 3>{0, 0, 255},
                "Red and blue targets must retain independent contents through presentation.");
    }
    FullHeapReport full;
    GraphicsDiagnostics fullDiagnostics;
    if (RunOnFreshThread(std::make_unique<FullHeapClient>(full), fullDiagnostics) != 0) return 1;
    Require(full.refusedEveryWay, "Every new texture set must return a reason while the descriptor heap is full.");
    Require(full.madeAgain, "A released set's block must be reused once its upload has finished.");
    std::cout << "Full descriptor heap: refused as reasons, reused after " << full.frames << " frames.\n";
    Require(BreaksContract("texture-foreign-thread"),
            "A texture call from a foreign thread must end the program before texture mutation.");
    Require(BreaksContract("texture-old-generation"),
            "An old-generation handle must end the program before its path is decoded.");
    GraphicsDiagnostics nextDiagnostics;
    if (RunOnFreshThread(std::make_unique<NextGenerationClient>(report.retained), nextDiagnostics) != 0) return 1;
    std::cout << "Owner-thread rejection, append slot preservation and renderer-generation isolation passed.\n";
    std::cout << "Descriptor reuse: 200 released targets, live-capacity limit "
                 "and 64 GPU frames with independent target colors passed.\n";
    return 0;
}

namespace
{
int BreakTextureContract(const std::string_view kind)
{
    constexpr std::array<std::uint8_t, 4> White{255, 255, 255, 255};
    TextureSetHandle kept;
    const auto make = [&kept, &White](TextureManager& textures) {
        kept = RequireTextures(textures.TryCreateTextureSet(1, 1, White));
    };
    if (kind == "texture-foreign-thread")
        return Run(std::make_unique<TextureContractClient>([&](TextureManager& textures) {
            make(textures);
            std::async(std::launch::async, [&] { static_cast<void>(textures.TryAppendTexture(kept, "x.png")); }).get();
        }));
    if (kind == "texture-old-generation")
    {
        // The set of an engine that ended, offered to the next one.
        static_cast<void>(Run(std::make_unique<TextureContractClient>(make)));
        return Run(std::make_unique<TextureContractClient>([&](TextureManager& textures) {
            static_cast<void>(textures.TryAppendTexture(kept, "missing-texture-generation.bmp"));
        }));
    }
    return 0;
}
} // namespace

std::span<const ContractCase> TextureContractCases()
{
    static const std::array<ContractCase, 2> cases{{
        {"texture-foreign-thread", "Texture operations require the renderer owner thread.",
         [] { return BreakTextureContract("texture-foreign-thread"); }},
        {"texture-old-generation", "The texture set does not belong to this texture manager generation.",
         [] { return BreakTextureContract("texture-old-generation"); }},
    }};
    return cases;
}
