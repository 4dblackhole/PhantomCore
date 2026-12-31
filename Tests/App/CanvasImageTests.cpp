#include "CanvasImageTests.h"
#include "PhantomCore.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <format>
#include <future>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

using namespace PhantomCore;

namespace
{
    constexpr std::uint32_t Extent = 128;

    EngineConfig HiddenConfig(const unsigned frames)
    {
        EngineConfig config;
        config.showWindow = false;
        config.windowWidth = Extent;
        config.windowHeight = Extent;
        config.autoExitAfterRenderedFrames = frames;
        config.audio.preferredBackend = AudioOutputBackend::NoSound;
        config.clearColor = {0.2F, 0.4F, 0.6F, 1};
        return config;
    }

    // A graph in small: opaque and see-through rectangles over each other, round ones, and nothing between them.
    class PartsVisual final : public Visual2DComponent
    {
    public:
        void AppendDrawPackets(std::vector<DrawPacket> &output) const override
        {
            auto parts = std::make_shared<std::vector<RectanglePrimitive>>();
            parts->push_back({{8, 8, 48, 48}, {1, 0, 0, 1}, 0});
            parts->push_back({{32, 32, 48, 48}, {0, 1, 0, 0.5F}, 0});
            parts->push_back({{40, 16, 60, 24}, {1, 1, 1, 0.25F}, 0});
            for (int dot = 0; dot < 12; ++dot)
                parts->push_back({{8.0F + static_cast<float>(dot) * 9.0F, 90, 6, 6}, {1, 0.8F, 0, 1}, 3});
            DrawPacket packet;
            packet.content = RectangleBatchPacket{std::move(parts)};
            output.push_back(std::move(packet));
        }
    };

    // The same parts drawn as they are, through an image, and through an image at half opacity.
    using Pictures = std::array<std::shared_future<RgbaImage>, 3>;
    class SamePictureClient final : public IGameClient
    {
    public:
        SamePictureClient(std::vector<std::string> &failures, Pictures &pictures) : failures_(failures), pictures_(pictures) {}
        EngineConfig GetEngineConfig() const override { return HiddenConfig(9); }
        void Initialize(const EngineServices &services) override
        {
            auto &rendering = *services.visual2DRendering;
            // The Canvas that is drawn into the image is gone before the first frame.
            Visual2DCanvas parts{{Extent, Extent}};
            parts.SetViewportSize({Extent, Extent});
            parts.CreateNode(Anchor::BottomLeft, "Parts").AddComponent<PartsVisual>();
            const auto refused = [&](const std::uint32_t width, const std::uint32_t height) {
                return std::holds_alternative<std::string>(rendering.CreateCanvasImage(parts, width, height));
            };
            if (!refused(0, 1) || !refused(1, 0) || !refused(16385, 1) || !refused(1, 16385))
                failures_.push_back("canvas images: a size no texture has gives the reason");
            const auto image = std::get<ImageHandle>(rendering.CreateCanvasImage(parts, Extent, Extent));
            const auto size = rendering.GetImageSize(image);
            if (!size || size->width != Extent || size->height != Extent)
                failures_.push_back("canvas images: the image has the size it was made with");
            sprite_ = CreateSprite(image_.CreateNode(Anchor::BottomLeft, "Image"), {0, 0, Extent, Extent}, image)
                          .GetComponent<SpriteVisualComponent>();
            sprite_->SetTint({1, 1, 1, 1});
            directParts_.CreateNode(Anchor::BottomLeft, "Parts").AddComponent<PartsVisual>();
        }
        bool Update(const UpdateContext &) override { return true; }
        void Render(const RenderContext &context) override
        {
            ++frame_;
            const std::size_t part = std::min<std::size_t>((frame_ - 1) / 3, pictures_.size() - 1);
            if (part == 2)
                sprite_->SetTint({1, 1, 1, 0.5F});
            Visual2DCanvas &canvas = part == 0 ? directParts_ : image_;
            canvas.SetViewportSize({static_cast<float>(context.width), static_cast<float>(context.height)});
            context.visual2DRendering->SubmitScreen(canvas, context, {}, 0);
            if (frame_ % 3 == 1)
                pictures_[part] = context.ReadImage();
        }
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override {}

    private:
        std::vector<std::string> &failures_;
        Pictures &pictures_;
        Visual2DCanvas directParts_{{Extent, Extent}}, image_{{Extent, Extent}};
        SpriteVisualComponent *sprite_{};
        unsigned frame_{};
    };

    void CheckSamePicture(std::vector<std::string> &failures, const Pictures &pictures)
    {
        if (!std::ranges::all_of(pictures, [](const auto &picture) { return picture.valid(); }))
        {
            failures.push_back("canvas images: no pictures");
            return;
        }
        const RgbaImage &direct = pictures[0].get(), &through = pictures[1].get(), &half = pictures[2].get();
        constexpr std::array<int, 3> Clear{51, 102, 153};
        std::size_t different = 0, halfDifferent = 0, drawn = 0;
        for (std::size_t at = 0; at < direct.pixels.size(); ++at)
        {
            const std::size_t channel = at % 4;
            if (channel == 3)
                continue;
            const int expected = direct.pixels[at], clear = Clear[channel];
            drawn += expected != clear;
            different += std::abs(through.pixels[at] - expected) > 1;
            halfDifferent += std::abs(half.pixels[at] - (expected + clear) / 2) > 2;
        }
        if (drawn < 5000)
            failures.push_back(std::format("canvas images: the parts were not drawn ({} channels)", drawn));
        if (different != 0)
            failures.push_back(std::format("canvas images: {} channels differ from the parts drawn directly", different));
        if (halfDifferent != 0)
            failures.push_back(std::format("canvas images: {} channels differ at half opacity", halfDifferent));
    }

    // Images replaced every frame, then more at once than there are render target places, all released: their textures
    // and descriptors come back, and an image that shows another is drawn after it.
    class ChurnClient final : public IGameClient
    {
    public:
        static constexpr unsigned Rounds = 400, AfterRelease = 6;
        static constexpr std::size_t AtOnce = 300;
        ChurnClient(std::vector<std::string> &failures, std::shared_future<RgbaImage> &nested)
            : failures_(failures), nested_(nested) {}
        EngineConfig GetEngineConfig() const override { return HiddenConfig(Rounds + AfterRelease * 2); }
        void Initialize(const EngineServices &services) override
        {
            rendering_ = services.visual2DRendering.Get();
            textures_ = &services.meshRendering->Textures();
            before_ = textures_->DescriptorUsage();
            sprite_ = CreateSprite(canvas_.CreateNode(Anchor::BottomLeft, "Image"), {0, 0, Extent, Extent}, {})
                          .GetComponent<SpriteVisualComponent>();
            sprite_->SetTint({1, 1, 1, 1});
        }
        bool Update(const UpdateContext &) override
        {
            // Once a frame: many updates run between two frames.
            if (frame_ == updatedFrame_)
                return true;
            updatedFrame_ = frame_;
            if (frame_ < Rounds)
                Replace();
            most_ = std::max(most_, textures_->DescriptorUsage().renderTargetDescriptorsInUse);
            if (frame_ == Rounds)
            {
                if (most_ > before_.renderTargetDescriptorsInUse + 8)
                    failures_.push_back(std::format("canvas images: {} descriptors held while replacing one image", most_));
                rendering_->ReleaseImage(std::exchange(shown_, {}));
                rendering_->ReleaseImage(std::exchange(inner_, {}));
                Fill();
            }
            if (frame_ == Rounds + AfterRelease)
                for (const ImageHandle image : std::exchange(many_, {}))
                    rendering_->ReleaseImage(image);
            return true;
        }
        void Render(const RenderContext &context) override
        {
            canvas_.SetViewportSize({static_cast<float>(context.width), static_cast<float>(context.height)});
            context.visual2DRendering->SubmitScreen(canvas_, context, {}, 0);
            if (++frame_ == Rounds)
                nested_ = context.ReadImage();
        }
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override
        {
            const TextureDescriptorUsage after = textures_->DescriptorUsage();
            const bool targets = after.renderTargetDescriptorsInUse == before_.renderTargetDescriptorsInUse;
            if (!targets || after.blocksInUse != before_.blocksInUse)
                failures_.push_back(std::format("canvas images: {} targets and {} blocks left, {} and {} at first",
                                                after.renderTargetDescriptorsInUse, after.blocksInUse,
                                                before_.renderTargetDescriptorsInUse, before_.blocksInUse));
        }

    private:
        // Green, shown through a second image made right after it; both replace the last round's.
        void Replace()
        {
            Visual2DCanvas green{{8, 8}};
            green.SetViewportSize({8, 8});
            Paint(green, {0, 1, 0, 1});
            const ImageHandle inner = std::get<ImageHandle>(rendering_->CreateCanvasImage(green, 8, 8));
            Visual2DCanvas outer{{8, 8}};
            outer.SetViewportSize({8, 8});
            CreateSprite(outer.CreateNode(Anchor::BottomLeft, "Inner"), {0, 0, 8, 8}, inner)
                .GetComponent<SpriteVisualComponent>()->SetTint({1, 1, 1, 1});
            const ImageHandle shown = std::get<ImageHandle>(rendering_->CreateCanvasImage(outer, 64, 64));
            sprite_->SetImage(shown);
            rendering_->ReleaseImage(std::exchange(shown_, shown));
            rendering_->ReleaseImage(std::exchange(inner_, inner));
            // One that is released before any frame drew it.
            rendering_->ReleaseImage(std::get<ImageHandle>(rendering_->CreateCanvasImage(green, 16, 16)));
        }
        void Fill()
        {
            Visual2DCanvas red{{4, 4}};
            red.SetViewportSize({4, 4});
            Paint(red, {1, 0, 0, 1});
            for (std::size_t made = 0; made < AtOnce; ++made)
            {
                const auto image = rendering_->CreateCanvasImage(red, 4, 4);
                if (const auto *const handle = std::get_if<ImageHandle>(&image))
                    many_.push_back(*handle);
            }
            if (many_.size() < before_.renderTargetDescriptorCapacity - before_.renderTargetDescriptorsInUse - 8)
                failures_.push_back(std::format("canvas images: only {} at once", many_.size()));
        }
        static void Paint(Visual2DCanvas &canvas, const Color color)
        {
            auto &panel = CreatePanel(canvas.CreateNode(Anchor::BottomLeft, "Paint"), {0, 0, 8, 8}, "Panel");
            auto &visual = *panel.GetComponent<SpriteVisualComponent>();
            visual.SetTint(color);
            visual.SetCornerRadius(0);
        }
        std::vector<std::string> &failures_;
        std::shared_future<RgbaImage> &nested_;
        Visual2DRenderSystem *rendering_{};
        TextureManager *textures_{};
        TextureDescriptorUsage before_;
        std::uint32_t most_{};
        Visual2DCanvas canvas_{{Extent, Extent}};
        SpriteVisualComponent *sprite_{};
        ImageHandle shown_, inner_;
        std::vector<ImageHandle> many_;
        unsigned frame_{};
        std::optional<unsigned> updatedFrame_;
    };

    // Runs a client on a thread of its own and adds what went wrong, GPU messages included.
    void RunClient(std::unique_ptr<IGameClient> client, std::vector<std::string> &failures)
    {
        std::packaged_task<int()> run([&] {
            GraphicsDiagnostics diagnostics;
            const int result = RunWithGraphicsDiagnostics(std::move(client), diagnostics);
            for (const auto &message : diagnostics.messages)
                failures.push_back("GPU: " + message.description);
            return result != 0 || diagnostics.status == GraphicsDiagnostics::Status::ReadFailed ? 1 : 0;
        });
        auto exitCode = run.get_future();
        std::jthread(std::move(run)).join();
        if (exitCode.get() != 0)
            failures.push_back("The engine run failed.");
    }
} // namespace

int TestCanvasImages()
{
    try
    {
        std::vector<std::string> failures;
        Pictures pictures;
        RunClient(std::make_unique<SamePictureClient>(failures, pictures), failures);
        CheckSamePicture(failures, pictures);
        std::shared_future<RgbaImage> nested;
        RunClient(std::make_unique<ChurnClient>(failures, nested), failures);
        const std::size_t middle = (static_cast<std::size_t>(Extent) * Extent / 2 + Extent / 2) * 4;
        const bool green = nested.valid() && nested.get().pixels.at(middle) < 3 && nested.get().pixels.at(middle + 1) > 252;
        if (!green)
            failures.push_back("canvas images: an image shown inside another is in its picture");
        for (const std::string &failure : failures)
            std::cerr << failure << '\n';
        if (failures.empty())
            std::cout << "Canvas images: the parts' own pixels, " << ChurnClient::Rounds << " replacements and "
                      << ChurnClient::AtOnce << " at once released.\n";
        return failures.empty() ? 0 : 1;
    }
    catch (const std::exception &error)
    {
        std::cerr << "Canvas images: " << error.what() << '\n';
        return 1;
    }
}
