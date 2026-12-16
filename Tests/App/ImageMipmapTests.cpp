#include "ImageMipmapTests.h"
#include "PhantomCore.h"
#include "TestPng.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

using namespace PhantomCore;

namespace
{
    constexpr std::uint32_t Extent = 64;
    // Columns: stripes and edge drawn 32x32; the large edge read at 1/8 directly and through preparation, each drawn
    // 64x64 (one screen pixel per texel); stripes and an alpha-bled edge drawn 40x40 on half pixels; then the 6x6
    // squares of odd and swapped files.
    constexpr std::uint32_t CanvasWidth = 344;
    constexpr float Aligned = 32.0F;
    constexpr float Unaligned = 40.0F;
    constexpr float UnalignedStripesX = 196.5F;
    constexpr float UnalignedEdgeX = 240.5F;
    constexpr float SquareSide = 6.0F;
    constexpr float SquaresX = 284.0F;
    constexpr float SquareStep = 8.0F;
    constexpr std::uint32_t Source = 256;
    // A 512x512 file red left of column 260 and transparent right of it, read at the 64 step: 1/8, so texel 32 mixes
    // four red and four transparent pixels.
    constexpr std::uint32_t LargeEdge = 512;
    constexpr std::uint32_t LargeEdgeRed = 260;
    constexpr ImageFit EighthFit{Extent, Extent};
    // A 1024x512 file read at each size step from 64 to 2048.
    constexpr std::array<std::uint32_t, 6> FitSteps{64, 128, 256, 512, 1024, 2048};
    constexpr unsigned PreparationCancels = 10;
    // A jacket smaller than the step its larger windows ask for (512 and 1024 read it at its size), and an editor
    // background; no other file of the test has their sizes or colours, so a slot another file refilled shows.
    constexpr std::uint32_t JacketSide = 300;
    constexpr TestPng::Rgba JacketColour{90, 30, 200, 255};
    constexpr std::uint32_t BackgroundWidth = 1000;
    constexpr std::uint32_t BackgroundHeight = 500;
    constexpr TestPng::Rgba BackgroundColour{30, 160, 90, 255};
    using Rgba = TestPng::Rgba;
    // Solid files of odd sizes, each drawn as a 6x6 square, and the file swapped into a slot Initialize released and
    // then a 256x256 one swapped back into the 1x1 slot.
    struct SolidFile
    {
        const char *name;
        std::uint32_t width;
        std::uint32_t height;
        Rgba colour;
    };
    constexpr std::array<SolidFile, 4> OddFiles{{{"odd-1x1.png", 1, 1, {10, 200, 30, 255}},
                                                 {"odd-1x300.png", 1, 300, {200, 30, 10, 255}},
                                                 {"odd-300x1.png", 300, 1, {30, 10, 200, 255}},
                                                 {"odd-257x129.png", 257, 129, {120, 130, 140, 255}}}};
    constexpr SolidFile SwapSmall{"swap-1x1.png", 1, 1, {250, 250, 0, 255}};
    // The file swapped back is a checkerboard of red and blue pixels: level 0 is red or blue, every smaller level
    // purple, so a slot that kept the 1x1 file's single level would draw it red or blue.
    constexpr SolidFile SwapLarge{"swap-256.png", 256, 256, {128, 0, 128, 255}};
    constexpr Rgba CheckerRed{255, 0, 0, 255};
    constexpr Rgba CheckerBlue{0, 0, 255, 255};
    constexpr int ColourTolerance = 3;
    // The rows the column checks look at (inside every sprite), and the grey the stripes average to.
    constexpr std::uint32_t CheckTop = 20;
    constexpr std::uint32_t CheckBottom = 44;
    constexpr int GreyLow = 100;
    constexpr int GreyHigh = 156;
    // Frames: the 1x1 file fills a slot released in Initialize (past the frame ring), the first capture, its release,
    // the 256x256 file filling that slot, the second capture, then the stress.
    constexpr unsigned SwapSmallFrame = 4;
    constexpr unsigned CaptureFrame = 6;
    constexpr unsigned SwapReleaseFrame = 7;
    constexpr unsigned SwapLargeFrame = 11;
    constexpr unsigned SwapCaptureFrame = 13;
    // Images registered and released each stress round, the rounds, and frames between them (past the frame ring).
    constexpr std::size_t StressImages = 300;
    constexpr unsigned StressRounds = 20;
    constexpr unsigned RoundFrames = 5;
    constexpr unsigned StressStart = SwapCaptureFrame + 2;
    // The last round's release has passed the frame ring at CheckFrame; its capture completes before the run ends.
    constexpr unsigned CheckFrame = StressStart + StressRounds * RoundFrames + RoundFrames - 1;
    constexpr unsigned Frames = CheckFrame + 3;

    // The squares after the odd files and the swapped one: the grown jacket and the thumbnail.
    constexpr std::size_t JacketSquare = 5;
    constexpr std::size_t ThumbnailSquare = 6;

    // The x of the index-th 6x6 square from the canvas's left edge.
    constexpr float SquareX(const std::size_t index)
    {
        return SquaresX + SquareStep * static_cast<float>(index);
    }

    struct Timings
    {
        double chain1080{};
        double chain4096{};
        double chainOdd1080{};
        double chainOdd4096{};
        double load1080{};
        double load4096{};
        double load4096Fit{};
    };

    // The captures: the first with the 1x1 file in a released slot, the second with the 256x256 file back in it, the
    // last after the stress with the jacket and thumbnail still drawn from their shared slots.
    struct Captures
    {
        std::shared_future<RgbaImage> first;
        std::shared_future<RgbaImage> swapped;
        std::shared_future<RgbaImage> last;
    };

    // 1. Level counts: a file texture has its whole chain, odd sizes too; pixel textures and render targets one level.
    // 2. A 256x256 file of one-pixel stripes and one of opaque red beside transparent black, each drawn 32x32 over
    //    white; the stripes and an alpha-bled red edge again at 40x40 on half pixels (a level between two).
    // 3. Solid files of odd sizes drawn small, and slot reuse across level counts (a larger file -> 1x1 -> 256x256).
    // 4. 300 small files and one file at six size steps registered and released, 20 times, frames apart: the blocks in
    //    use do not grow past the first round.
    // 5. Reading at a fit: the size read, which requests share an image, and the large edge read at 1/8 directly and
    //    through preparation (after cancelled preparations), drawn beside each other.
    class MipmapClient final : public IGameClient
    {
    public:
        MipmapClient(std::vector<std::string> &failures, std::filesystem::path directory,
                     Captures &captured, Timings &timings)
            : failures_(failures), directory_(std::move(directory)), captured_(captured), timings_(timings) {}
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.windowWidth = CanvasWidth;
            config.windowHeight = Extent;
            config.autoExitAfterRenderedFrames = Frames;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            config.clearColor = {1, 1, 1, 1};
            return config;
        }
        void Initialize(const EngineServices &services) override
        {
            rendering_ = &services.visual2DRendering;
            textures_ = &services.meshRendering.Textures();
            TestPng::Write(directory_ / "stripes.png", Source, Source,
                     [](std::uint32_t x, std::uint32_t) { return x % 2 == 0 ? Rgba{0, 0, 0, 255} : Rgba{255, 255, 255, 255}; });
            TestPng::Write(directory_ / "edge.png", Source, Source,
                     [](std::uint32_t x, std::uint32_t) { return x < Source / 2 ? Rgba{255, 0, 0, 255} : Rgba{0, 0, 0, 0}; });
            for (std::size_t index = 0; index < StressImages; ++index)
                TestPng::Write(directory_ / ("stress-" + std::to_string(index) + ".png"), 64, 32,
                         [index](std::uint32_t x, std::uint32_t) {
                             return Rgba{static_cast<std::uint8_t>(index), static_cast<std::uint8_t>(x * 4), 90, 255};
                         });
            TestPng::Write(directory_ / "wide.png", 1024, 512,
                     [](std::uint32_t x, std::uint32_t y) { return Rgba{static_cast<std::uint8_t>(x), static_cast<std::uint8_t>(y), 60, 255}; });
            // Alpha-bled like a skin image: the transparent half keeps the red colour.
            TestPng::Write(directory_ / "bled-edge.png", Source, Source,
                     [](std::uint32_t x, std::uint32_t) { return x < Source / 2 ? Rgba{255, 0, 0, 255} : Rgba{255, 0, 0, 0}; });
            for (const SolidFile &file : OddFiles)
                WriteSolid(file);
            WriteSolid(SwapSmall);
            TestPng::Write(directory_ / SwapLarge.name, SwapLarge.width, SwapLarge.height,
                           [](std::uint32_t x, std::uint32_t y) { return (x + y) % 2 == 0 ? CheckerRed : CheckerBlue; });
            for (const char *const name : {"edge-large.png", "edge-large-copy.png"})
                TestPng::Write(directory_ / name, LargeEdge, LargeEdge, [](std::uint32_t x, std::uint32_t) {
                    return x < LargeEdgeRed ? Rgba{255, 0, 0, 255} : Rgba{0, 0, 0, 0};
                });
            CheckLevelCounts();
            CheckFitSizes();
            CheckSharedSlots();
            CheckOneTexturePerFile();
            CheckBorrowedStep();
            CheckPathRelease();
            Time();
            const auto stripes = Load(directory_ / "stripes.png");
            const auto edge = Load(directory_ / "edge.png");
            const auto direct = Load(directory_ / "edge-large.png", EighthFit);
            const auto prepared = LoadPrepared(directory_ / "edge-large-copy.png");
            const auto bled = Load(directory_ / "bled-edge.png");
            Place(stripes, 0, Aligned);
            Place(edge, Aligned, Aligned);
            Place(direct, Extent, Extent);
            Place(prepared, 2 * Extent, Extent);
            Place(stripes, UnalignedStripesX, Unaligned);
            Place(bled, UnalignedEdgeX, Unaligned);
            for (std::size_t index = 0; index < OddFiles.size(); ++index)
                Place(Load(directory_ / OddFiles[index].name), SquareX(index), SquareSide);
            swapSprite_ = &Place({}, SquareX(OddFiles.size()), SquareSide);
            Place(grownJacket_, SquareX(JacketSquare), SquareSide);
            Place(thumbnail_, SquareX(ThumbnailSquare), SquareSide);
        }
        bool Update(const UpdateContext &) override { return true; }
        void Render(const RenderContext &context) override
        {
            ++frame_;
            SwapSlots();
            const unsigned stressFrame = frame_ - StressStart;
            if (frame_ >= StressStart && stressFrame < StressRounds * RoundFrames)
                Stress(stressFrame);
            // After the last round's release and the frame ring: as many blocks as after the first round.
            if (frame_ == CheckFrame)
            {
                const auto blocks = textures_->DescriptorUsage().blocksInUse;
                if (blocks != blocksAfterFirstRound_)
                    failures_.push_back("Register/release rounds leave " + std::to_string(blocks) +
                                        " descriptor blocks in use, " + std::to_string(blocksAfterFirstRound_) +
                                        " after the first.");
                // The stress filled every retired slot again: a slot still lent to a live handle was never retired.
                Expect(HasSize(grownJacket_, JacketSide, JacketSide),
                       "The jacket grown and released step by step lost its slot to another image.");
                Expect(HasSize(thumbnail_, BackgroundWidth, BackgroundHeight),
                       "The thumbnail lost its slot when the full-size view was released.");
            }
            canvas_.SetViewportSize({static_cast<float>(context.width), static_cast<float>(context.height)});
            context.visual2DRendering->SubmitScreen(canvas_, context, {}, 0);
            if (frame_ == CaptureFrame)
                captured_.first = context.ReadImage();
            if (frame_ == SwapCaptureFrame)
                captured_.swapped = context.ReadImage();
            if (frame_ == CheckFrame)
                captured_.last = context.ReadImage();
        }
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override {}

    private:
        ImageHandle Load(const std::filesystem::path &path, const ImageFit fit = {})
        {
            auto loaded = rendering_->LoadImageFile(path, fit);
            if (const auto *const image = std::get_if<ImageHandle>(&loaded))
                return *image;
            failures_.push_back("load " + path.filename().string() + ": " + std::get<std::string>(loaded));
            return {};
        }

        // A sprite of side at x pixels from the canvas's left edge, vertically centred, drawn untinted.
        Visual2DNode &Place(const ImageHandle image, const float x, const float side)
        {
            auto &sprite = CreateSprite(canvas_.Root(), {x - CanvasWidth / 2.0F, -side / 2, side, side}, image);
            sprite.GetComponent<SpriteVisualComponent>()->SetTint({1, 1, 1, 1});
            return sprite;
        }

        void WriteSolid(const SolidFile &file)
        {
            TestPng::Write(directory_ / file.name, file.width, file.height, [&file](std::uint32_t, std::uint32_t) { return file.colour; });
        }

        // The 1x1 file fills a slot Initialize released (the last released, read for a fit of a 4096x4096 file), then,
        // once released, a 256x256 file fills the 1x1 slot: replacing a slot changes its level count both ways.
        void SwapSlots()
        {
            if (frame_ == SwapSmallFrame)
                ShowSwapped(Load(directory_ / SwapSmall.name), SwapSmall);
            if (frame_ == SwapReleaseFrame)
            {
                swapSprite_->GetComponent<SpriteVisualComponent>()->SetImage({});
                rendering_->ReleaseImage(swapped_);
            }
            if (frame_ == SwapLargeFrame)
                ShowSwapped(Load(directory_ / SwapLarge.name), SwapLarge);
        }

        void ShowSwapped(const ImageHandle image, const SolidFile &file)
        {
            swapped_ = image;
            Expect(HasSize(image, static_cast<float>(file.width), static_cast<float>(file.height)),
                   std::string(file.name) + " in a reused slot has the wrong size.");
            swapSprite_->GetComponent<SpriteVisualComponent>()->SetImage(image);
        }

        void CheckLevelCounts()
        {
            const std::array paths{directory_ / "stripes.png"};
            auto loaded = textures_->TryLoadTextureSet(paths);
            const auto *const set = std::get_if<TextureSetHandle>(&loaded);
            if (set == nullptr)
            {
                failures_.push_back("The stripes file does not load as a texture set.");
                return;
            }
            const TextureInfo info = (*set)->Info(0);
            if (info.mipLevels != MipLevelsOf(Source, Source).size())
                failures_.push_back("A file texture keeps its whole chain (" + std::to_string(info.mipLevels) + " levels).");
            for (const SolidFile &file : OddFiles)
            {
                const std::array odd{directory_ / file.name};
                auto oddLoaded = textures_->TryLoadTextureSet(odd);
                const auto *const oddSet = std::get_if<TextureSetHandle>(&oddLoaded);
                if (oddSet == nullptr || (*oddSet)->Info(0).mipLevels != MipLevelsOf(file.width, file.height).size())
                    failures_.push_back(std::string(file.name) + " does not keep its whole chain.");
            }
            const std::vector<std::uint8_t> pixels(4 * 4 * 4, 128);
            const auto pixelSet = std::get<TextureSetHandle>(textures_->TryCreateTextureSet(4, 4, pixels));
            if (pixelSet->Info(0).mipLevels != 1)
                failures_.push_back("A pixel texture has one level.");
            if (!info.fileStamp || info.fileStamp != ReadImageFileStamp(paths.front()) || pixelSet->Info(0).fileStamp)
                failures_.push_back("A file texture, and only one, carries its file's stamp.");
            const auto target = textures_->CreateRenderTargetTexture(16, 16);
            if (target->Textures()->Info(0).mipLevels != 1)
                failures_.push_back("A render target has one level.");
        }

        void Expect(const bool condition, const std::string &failure)
        {
            if (!condition)
                failures_.push_back(failure);
        }

        bool HasSize(const ImageHandle image, const float width, const float height) const
        {
            const auto size = rendering_->GetImageSize(image);
            return size && size->width == width && size->height == height;
        }

        // The size a fit reads, and which requests share one image (ImageStepCovers). Each step has its own handle.
        void CheckFitSizes()
        {
            const auto wide = directory_ / "wide.png";
            const auto small = Load(wide, {100, 100});
            Expect(HasSize(small, 256, 128), "1024x512 asked to cover 100x100 is read at 256x128 (step 128).");
            Expect(Load(wide, {120, 90}).value == small.value, "120x90 is the same step as 100x100 and returns its handle.");
            const auto smaller = Load(wide, {60, 60});
            Expect(smaller.value != small.value && HasSize(smaller, 256, 128),
                   "A smaller step gets its own handle on the image read at 128.");
            const auto large = Load(wide, {300, 300});
            Expect(large.value != small.value && HasSize(large, 1024, 512), "Step 512 reads the file's size as its own image.");
            rendering_->ReleaseImage(small);
            Expect(HasSize(smaller, 256, 128) && HasSize(large, 1024, 512),
                   "Releasing the step that read an image keeps it for the step that shares it, and the other step.");
            rendering_->ReleaseImage(smaller);
            const auto again = Load(wide, {100, 100});
            Expect(HasSize(again, 1024, 512), "After its release, step 128 shares the file-size image.");
            const auto whole = Load(wide);
            Expect(HasSize(whole, 1024, 512), "No fit reads the file's size.");
            const auto beyond = Load(wide, {3000, 3000});
            Expect(beyond.value != whole.value && HasSize(beyond, 1024, 512),
                   "A fit beyond the file shares the file-size image under its own handle.");
            for (const ImageHandle image : {again, large, whole, beyond})
                rendering_->ReleaseImage(image);
            const auto edge = Load(directory_ / "edge-large.png", EighthFit);
            Expect(HasSize(edge, 64, 64), "512x512 asked to cover 64x64 is read at 64x64.");
            rendering_->ReleaseImage(edge);
        }

        // The Client's grow flow (design 3.4: register the larger step, then release the previous handle) and the
        // editor's (a small preview served by a full-size view that is then released). The handles left are held
        // through the stress, which refills every retired slot, and checked at the last frame.
        void CheckSharedSlots()
        {
            const auto jacket = directory_ / "jacket-300.png";
            TestPng::Write(jacket, JacketSide, JacketSide, [](std::uint32_t, std::uint32_t) { return JacketColour; });
            const auto at256 = Load(jacket, {160, 160});
            Expect(HasSize(at256, 256, 256), "300x300 asked to cover 160x160 is read at step 256.");
            const auto at512 = Load(jacket, {320, 320});
            rendering_->ReleaseImage(at256);
            Expect(HasSize(at512, JacketSide, JacketSide), "Step 512 of a 300x300 file reads its size and stays live.");
            const auto at1024 = Load(jacket, {640, 640});
            Expect(at1024.value != at512.value, "Step 1024 gets its own handle on the image step 512 read.");
            rendering_->ReleaseImage(at512);
            Expect(HasSize(at1024, JacketSide, JacketSide), "Releasing step 512 keeps the image of step 1024.");
            grownJacket_ = at1024;
            // Its own file: the stress loads wide.png at every step, and the same step would return this handle.
            const auto background = directory_ / "editor-background.png";
            TestPng::Write(background, BackgroundWidth, BackgroundHeight,
                           [](std::uint32_t, std::uint32_t) { return BackgroundColour; });
            const auto view = Load(background);
            thumbnail_ = Load(background, {128, 72});
            Expect(thumbnail_.value != view.value && HasSize(thumbnail_, BackgroundWidth, BackgroundHeight),
                   "A thumbnail asked while the full-size view is live shares its image under its own handle.");
            rendering_->ReleaseImage(view);
            Expect(HasSize(thumbnail_, BackgroundWidth, BackgroundHeight), "Releasing the full-size view keeps the thumbnail.");
        }

        // A file whose short side equals its step is read at its size, not reduced: larger steps and the file's
        // size share that one texture. The file is deleted after the first read, so a second read would fail.
        void CheckOneTexturePerFile()
        {
            const auto square = directory_ / "square-512.png";
            TestPng::Write(square, 512, 512, [](std::uint32_t x, std::uint32_t y) {
                return Rgba{static_cast<std::uint8_t>(x), static_cast<std::uint8_t>(y), 90, 255};
            });
            const auto blocks = textures_->DescriptorUsage().blocksInUse;
            const auto first = Load(square, {300, 300});
            std::filesystem::remove(square);
            const auto larger = Load(square, {600, 600});
            const auto whole = Load(square);
            Expect(HasSize(first, 512, 512) && HasSize(larger, 512, 512) && HasSize(whole, 512, 512),
                   "512x512 at steps 512, 1024 and its size is one texture, read once.");
            Expect(textures_->DescriptorUsage().blocksInUse == blocks, "Sharing one texture takes no descriptor block.");
            for (const ImageHandle image : {first, larger, whole})
                rendering_->ReleaseImage(image);
        }

        // A slot read at step 256 and lent to a step-128 request keeps serving step 256 after its reader is released:
        // covering is judged by the step the slot was read at, not the borrower's (song select: read for a large
        // window, shown again after shrinking, then grown). The file is deleted after the read, so a second read fails.
        void CheckBorrowedStep()
        {
            const auto path = directory_ / "borrowed-1200x600.png";
            TestPng::Write(path, 1200, 600, [](std::uint32_t, std::uint32_t) { return Rgba{70, 70, 140, 255}; });
            const auto reader = Load(path, {256, 256});
            const auto borrower = Load(path, {128, 128});
            std::filesystem::remove(path);
            rendering_->ReleaseImage(reader);
            auto again = rendering_->LoadImageFile(path, {256, 256});
            const auto *const image = std::get_if<ImageHandle>(&again);
            Expect(image != nullptr && HasSize(*image, 512, 256),
                   "Step 256 is served by the slot read at 256 that a step-128 handle still borrows.");
            if (image != nullptr)
                rendering_->ReleaseImage(*image);
            rendering_->ReleaseImage(borrower);
        }

        // Releasing prepared images by path drops every step of that file: a fit prepared and released by its path
        // leaves no pixels behind, so a load after the file is gone fails instead of taking them.
        void CheckPathRelease()
        {
            const auto path = directory_ / "prepared-by-path.png";
            TestPng::Write(path, 256, 256, [](std::uint32_t, std::uint32_t) { return Rgba{40, 80, 120, 255}; });
            const std::array requests{ImageRequest{path, {100, 100}}, ImageRequest{path, {120, 90}}};
            if (!WaitPrepared(requests))
                return;
            const std::array paths{path};
            rendering_->ReleasePreparedFiles(paths);
            std::filesystem::remove(path);
            const auto loaded = rendering_->LoadImageFile(path, {100, 100});
            Expect(std::holds_alternative<std::string>(loaded), "A fit released by its path keeps prepared pixels.");
            if (const auto *const image = std::get_if<ImageHandle>(&loaded))
                rendering_->ReleaseImage(*image);
        }

        // Polls the requests until they are prepared (true) or ten seconds pass.
        bool WaitPrepared(const std::span<const ImageRequest> requests)
        {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            ImagePreparationStatus status = rendering_->PrepareImages(requests);
            while (status == ImagePreparationStatus{ImagePreparation::Pending} && std::chrono::steady_clock::now() < deadline)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                status = rendering_->PrepareImages(requests);
            }
            const bool ready = status == ImagePreparationStatus{ImagePreparation::Ready};
            Expect(ready, "The fit requests do not become ready.");
            return ready;
        }

        // Cancelled preparations of the copy leave nothing behind; the last one is waited for and loaded.
        ImageHandle LoadPrepared(const std::filesystem::path &path)
        {
            const std::array requests{ImageRequest{path, EighthFit}};
            for (unsigned cancel = 0; cancel < PreparationCancels; ++cancel)
            {
                static_cast<void>(rendering_->PrepareImages(requests));
                rendering_->ReleasePreparedImages(requests);
            }
            static_cast<void>(WaitPrepared(requests));
            const auto image = Load(path, EighthFit);
            Expect(HasSize(image, 64, 64), "A prepared fit request loads at its step's size.");
            return image;
        }

        // Chain building alone (the added work), and a whole registration (decode, chain, upload) at two sizes.
        void Time()
        {
            const auto milliseconds = [](const auto from) {
                return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
            };
            const auto chain = [&](const std::uint32_t width, const std::uint32_t height) {
                const auto levels = MipLevelsOf(width, height);
                std::vector<std::byte> bytes(MipChainBytes(levels), std::byte{200});
                const auto from = std::chrono::steady_clock::now();
                const bool filled = FillMipChain(bytes, levels);
                const double elapsed = milliseconds(from);
                Expect(filled, "A chain buffer of MipChainBytes fills.");
                return elapsed;
            };
            timings_.chain1080 = chain(1920, 1080);
            timings_.chain4096 = chain(4096, 4096);
            // Odd sides take the general (weighted) path at every level.
            timings_.chainOdd1080 = chain(1919, 1079);
            timings_.chainOdd4096 = chain(4095, 4095);
            const auto load = [&](const char *name, const std::uint32_t width, const std::uint32_t height) {
                TestPng::Write(directory_ / name, width, height, [](std::uint32_t x, std::uint32_t y) {
                    return Rgba{static_cast<std::uint8_t>(x), static_cast<std::uint8_t>(y), 128, 255};
                });
                const auto from = std::chrono::steady_clock::now();
                const auto image = Load(directory_ / name);
                const double elapsed = milliseconds(from);
                rendering_->ReleaseImage(image);
                return elapsed;
            };
            timings_.load1080 = load("large-1080.png", 1920, 1080);
            timings_.load4096 = load("large-4096.png", 4096, 4096);
            const auto from = std::chrono::steady_clock::now();
            rendering_->ReleaseImage(Load(directory_ / "large-4096.png", {256, 256}));
            timings_.load4096Fit = milliseconds(from);
        }

        // Each round loads every stress file at its first frame and releases them two frames later; the blocks in use
        // just before the second round's loads are the measure the last frame compares with.
        void Stress(const unsigned stressFrame)
        {
            const unsigned step = stressFrame % RoundFrames;
            if (step == 0)
            {
                if (stressFrame == RoundFrames)
                    blocksAfterFirstRound_ = textures_->DescriptorUsage().blocksInUse;
                for (std::size_t index = 0; index < StressImages; ++index)
                    live_.push_back(Load(directory_ / ("stress-" + std::to_string(index) + ".png")));
                // Each step in turn, each with its own handle; 1024 and 2048 share the file-size image read for 512.
                for (const std::uint32_t fitStep : FitSteps)
                    live_.push_back(Load(directory_ / "wide.png", {fitStep, fitStep}));
                return;
            }
            if (step != 2)
                return;
            for (const auto image : live_)
                rendering_->ReleaseImage(image);
            live_.clear();
        }

        std::vector<std::string> &failures_;
        std::filesystem::path directory_;
        Captures &captured_;
        Timings &timings_;
        Visual2DRenderSystem *rendering_{};
        TextureManager *textures_{};
        Visual2DCanvas canvas_{{CanvasWidth, Extent}};
        Visual2DNode *swapSprite_{};
        ImageHandle swapped_;
        std::vector<ImageHandle> live_;
        // Held from CheckSharedSlots to the last frame.
        ImageHandle grownJacket_;
        ImageHandle thumbnail_;
        unsigned frame_{};
        std::uint32_t blocksAfterFirstRound_{};
    };

    Rgba Sample(const RgbaImage &image, const std::uint32_t x, const std::uint32_t y)
    {
        const std::size_t at = (static_cast<std::size_t>(y) * image.width + x) * 4;
        return {image.pixels.at(at), image.pixels.at(at + 1), image.pixels.at(at + 2), image.pixels.at(at + 3)};
    }

    // The first pixel of the columns [left, right) of the check rows where pass fails, as a failure; nothing when all pass.
    template <typename Pass>
    std::optional<std::string> FirstFailing(const RgbaImage &image, const std::uint32_t left, const std::uint32_t right,
                                            Pass pass)
    {
        for (std::uint32_t y = CheckTop; y < CheckBottom; ++y)
            for (std::uint32_t x = left; x < right; ++x)
            {
                const Rgba pixel = Sample(image, x, y);
                if (!pass(pixel))
                    return "(" + std::to_string(pixel[0]) + "," + std::to_string(pixel[1]) + "," + std::to_string(pixel[2]) +
                           ") at " + std::to_string(x) + "," + std::to_string(y);
            }
        return std::nullopt;
    }

    // Whether the centre of the index-th square is colour.
    bool SquareIs(const RgbaImage &image, const std::size_t index, const Rgba &colour)
    {
        const auto x = static_cast<std::uint32_t>(SquareX(index) + SquareSide / 2);
        const Rgba pixel = Sample(image, x, Extent / 2);
        for (std::size_t channel = 0; channel < 3; ++channel)
            if (std::abs(pixel[channel] - colour[channel]) > ColourTolerance)
                return false;
        return true;
    }

    // The first pixel of the rect whose red channel is outside [low, high], as a failure; nothing when all are inside.
    std::optional<std::string> RedOutside(const RgbaImage &image, const std::uint32_t left, const std::uint32_t right,
                                          const int low, const int high)
    {
        for (std::uint32_t y = CheckTop; y < CheckBottom; ++y)
            for (std::uint32_t x = left; x < right; ++x)
            {
                const int red = Sample(image, x, y)[0];
                if (red < low || red > high)
                    return "red " + std::to_string(red) + " at " + std::to_string(x) + "," + std::to_string(y);
            }
        return std::nullopt;
    }

    // The first pixel where the 64 columns from left differ from those from right, as a failure.
    std::optional<std::string> ColumnsDiffer(const RgbaImage &image, const std::uint32_t left, const std::uint32_t right)
    {
        for (std::uint32_t y = 0; y < image.height; ++y)
            for (std::uint32_t x = 0; x < Extent; ++x)
                if (Sample(image, left + x, y) != Sample(image, right + x, y))
                    return "column " + std::to_string(x) + " row " + std::to_string(y);
        return std::nullopt;
    }
} // namespace

int TestImageMipmaps()
{
    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto directory = std::filesystem::temp_directory_path() / ("phantomcore-image-mipmaps-" + std::to_string(nonce));
    std::vector<std::string> failures;
    try
    {
        std::filesystem::create_directories(directory);
        Captures captured;
        Timings timings;
        std::packaged_task<int()> run([&] {
            GraphicsDiagnostics diagnostics;
            const int result = RunWithGraphicsDiagnostics(
                std::make_unique<MipmapClient>(failures, directory, captured, timings), diagnostics);
            for (const auto &message : diagnostics.messages)
                failures.push_back("GPU: " + message.description);
            return result != 0 || diagnostics.status == GraphicsDiagnostics::Status::ReadFailed ? 1 : 0;
        });
        auto exitCode = run.get_future();
        std::jthread(std::move(run)).join();
        if (exitCode.get() != 0)
            failures.push_back("The engine run failed.");
        if (captured.first.valid())
        {
            const RgbaImage &image = captured.first.get();
            // The stripes (drawn 32x32 from 256x256) sample the level that averages them: mid grey.
            if (const auto outside = RedOutside(image, 4, 28, GreyLow, GreyHigh))
                failures.push_back("Stripes drawn 8 times smaller are not grey: " + *outside);
            // The edge over white: red, pink where it fades and white; never darker than red's 255.
            if (const auto outside = RedOutside(image, 32, 64, 245, 255))
                failures.push_back("A transparent edge drawn smaller has a dark rim: " + *outside);
            // The large edge read at 1/8: its mixed column is half-transparent red, not a darker red.
            if (const auto outside = RedOutside(image, 64, 128, 245, 255))
                failures.push_back("A transparent edge read smaller has a dark rim: " + *outside);
            if (const auto mismatch = ColumnsDiffer(image, 64, 128))
                failures.push_back("The prepared read differs from the direct one: " + *mismatch);
            // Drawn 40x40 on half pixels, between two levels: the stripes stay grey in every channel, and the bled edge
            // stays red fading to white (red full, green and blue equal) with no darker texel at any level.
            const auto grey = [](const Rgba &pixel) {
                const auto inside = [](const int value) { return value >= GreyLow && value <= GreyHigh; };
                return inside(pixel[0]) && inside(pixel[1]) && inside(pixel[2]);
            };
            if (const auto failing = FirstFailing(image, 199, 234, grey))
                failures.push_back("Stripes drawn between two levels are not grey: " + *failing);
            const auto redFade = [](const Rgba &pixel) {
                return pixel[0] >= 245 && std::abs(pixel[1] - pixel[2]) <= ColourTolerance;
            };
            if (const auto failing = FirstFailing(image, 243, 278, redFade))
                failures.push_back("An alpha-bled edge drawn between two levels darkens: " + *failing);
            for (std::size_t index = 0; index < OddFiles.size(); ++index)
                if (!SquareIs(image, index, OddFiles[index].colour))
                    failures.push_back(std::string(OddFiles[index].name) + " drawn small is not its colour.");
            if (!SquareIs(image, OddFiles.size(), SwapSmall.colour))
                failures.push_back("The 1x1 file in a released larger slot is not its colour.");
        }
        else
            failures.push_back("No capture was taken.");
        if (captured.swapped.valid())
        {
            if (!SquareIs(captured.swapped.get(), OddFiles.size(), SwapLarge.colour))
                failures.push_back("The 256x256 checkerboard in the 1x1 slot is not drawn from its smaller levels (purple).");
        }
        else
            failures.push_back("No capture was taken after the swap.");
        // A slot retired while a handle still used it was refilled by the stress (other sizes and colours).
        if (captured.last.valid())
        {
            if (!SquareIs(captured.last.get(), JacketSquare, JacketColour))
                failures.push_back("The grown jacket is drawn from another image after the stress.");
            if (!SquareIs(captured.last.get(), ThumbnailSquare, BackgroundColour))
                failures.push_back("The thumbnail is drawn from another image after the stress.");
        }
        else
            failures.push_back("No capture was taken after the stress.");
        std::cout << "Mip chain build: 1920x1080 " << timings.chain1080 << " ms, 4096x4096 " << timings.chain4096
                  << " ms, 1919x1079 " << timings.chainOdd1080 << " ms, 4095x4095 " << timings.chainOdd4096
                  << " ms. Registration with the chain: 1920x1080 " << timings.load1080 << " ms, 4096x4096 "
                  << timings.load4096 << " ms, 4096x4096 read for 256x256 " << timings.load4096Fit << " ms.\n";
    }
    catch (const std::exception &error)
    {
        failures.push_back(error.what());
    }
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
    for (const auto &failure : failures)
        std::cerr << "Image mipmap test: " << failure << '\n';
    std::cout << (failures.empty() ? "Image mipmap tests passed.\n" : "Image mipmap tests failed.\n");
    return failures.empty() ? 0 : 1;
}
