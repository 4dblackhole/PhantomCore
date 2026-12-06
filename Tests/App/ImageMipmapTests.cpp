#include "ImageMipmapTests.h"
#include "PhantomCore.h"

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
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

using namespace PhantomCore;

namespace
{
    constexpr std::uint32_t Extent = 64;
    constexpr std::uint32_t Source = 256;
    // The window: the 32x32 pair, the 40x40 pair at half-pixel offsets, then the 6x6 squares of odd and swapped files.
    constexpr std::uint32_t CanvasWidth = 192;
    constexpr float Aligned = 32.0F;
    constexpr float Unaligned = 40.0F;
    constexpr float UnalignedStripesX = 64.5F;
    constexpr float UnalignedEdgeX = 108.5F;
    constexpr float SquareSide = 6.0F;
    constexpr float SquaresX = 150.0F;
    constexpr float SquareStep = 8.0F;
    // Solid files of odd sizes, each drawn as a 6x6 square, and the file swapped into a released 4096x4096 slot and
    // then a 256x256 one swapped back into the 1x1 slot.
    struct SolidFile
    {
        const char *name;
        std::uint32_t width;
        std::uint32_t height;
        std::array<std::uint8_t, 4> colour;
    };
    constexpr std::array<SolidFile, 4> OddFiles{{{"odd-1x1.png", 1, 1, {10, 200, 30, 255}},
                                                 {"odd-1x300.png", 1, 300, {200, 30, 10, 255}},
                                                 {"odd-300x1.png", 300, 1, {30, 10, 200, 255}},
                                                 {"odd-257x129.png", 257, 129, {120, 130, 140, 255}}}};
    constexpr SolidFile SwapSmall{"swap-1x1.png", 1, 1, {250, 250, 0, 255}};
    // The file swapped back is a checkerboard of red and blue pixels: level 0 is red or blue, every smaller level
    // purple, so a slot that kept the 1x1 file's single level would draw it red or blue.
    constexpr SolidFile SwapLarge{"swap-256.png", 256, 256, {128, 0, 128, 255}};
    constexpr std::array<std::uint8_t, 4> CheckerRed{255, 0, 0, 255};
    constexpr std::array<std::uint8_t, 4> CheckerBlue{0, 0, 255, 255};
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
    constexpr unsigned Frames = StressStart + StressRounds * RoundFrames + RoundFrames;

    // The x of the index-th 6x6 square from the canvas's left edge.
    constexpr float SquareX(const std::size_t index)
    {
        return SquaresX + SquareStep * static_cast<float>(index);
    }

    using Rgba = std::array<std::uint8_t, 4>;

    std::uint32_t Crc(const std::vector<std::uint8_t> &bytes, const std::size_t begin)
    {
        std::uint32_t crc = 0xFFFFFFFFU;
        for (std::size_t index = begin; index < bytes.size(); ++index)
        {
            crc ^= bytes[index];
            for (int bit = 0; bit < 8; ++bit)
                crc = (crc >> 1) ^ (0xEDB88320U & (0U - (crc & 1U)));
        }
        return ~crc;
    }

    void PutBig32(std::vector<std::uint8_t> &bytes, const std::uint32_t value)
    {
        for (int shift = 24; shift >= 0; shift -= 8)
            bytes.push_back(static_cast<std::uint8_t>(value >> shift));
    }

    void Chunk(std::vector<std::uint8_t> &file, const char *type, const std::vector<std::uint8_t> &data)
    {
        PutBig32(file, static_cast<std::uint32_t>(data.size()));
        const std::size_t start = file.size();
        file.insert(file.end(), type, type + 4);
        file.insert(file.end(), data.begin(), data.end());
        PutBig32(file, Crc(file, start));
    }

    // An RGBA8 PNG of pixel(x, y), stored without compression (zlib stored blocks), so it keeps exact alpha.
    template <typename Pixel>
    void WritePng(const std::filesystem::path &path, const std::uint32_t width, const std::uint32_t height, Pixel pixel)
    {
        std::vector<std::uint8_t> raw;
        for (std::uint32_t y = 0; y < height; ++y)
        {
            raw.push_back(0);
            for (std::uint32_t x = 0; x < width; ++x)
            {
                const Rgba value = pixel(x, y);
                raw.insert(raw.end(), value.begin(), value.end());
            }
        }
        std::vector<std::uint8_t> zlib{0x78, 0x01};
        constexpr std::size_t BlockLimit = 65535;
        for (std::size_t at = 0; at < raw.size(); at += BlockLimit)
        {
            const auto length = static_cast<std::uint16_t>(std::min(BlockLimit, raw.size() - at));
            zlib.push_back(at + length >= raw.size() ? 1 : 0);
            zlib.push_back(static_cast<std::uint8_t>(length));
            zlib.push_back(static_cast<std::uint8_t>(length >> 8));
            zlib.push_back(static_cast<std::uint8_t>(~length));
            zlib.push_back(static_cast<std::uint8_t>(~length >> 8));
            zlib.insert(zlib.end(), raw.begin() + static_cast<std::ptrdiff_t>(at),
                        raw.begin() + static_cast<std::ptrdiff_t>(at + length));
        }
        std::uint32_t a = 1, b = 0;
        for (const std::uint8_t byte : raw)
        {
            a = (a + byte) % 65521;
            b = (b + a) % 65521;
        }
        PutBig32(zlib, (b << 16) | a);
        std::vector<std::uint8_t> header;
        PutBig32(header, width);
        PutBig32(header, height);
        header.insert(header.end(), {8, 6, 0, 0, 0});
        std::vector<std::uint8_t> file{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
        Chunk(file, "IHDR", header);
        Chunk(file, "IDAT", zlib);
        Chunk(file, "IEND", {});
        std::ofstream out(path, std::ios::binary);
        out.exceptions(std::ios::badbit | std::ios::failbit);
        out.write(reinterpret_cast<const char *>(file.data()), static_cast<std::streamsize>(file.size()));
    }

    struct Timings
    {
        double chain1080{};
        double chain4096{};
        double chainOdd1080{};
        double chainOdd4096{};
        double load1080{};
        double load4096{};
    };

    // The two captures: the first with the 1x1 file in a large slot, the second with the 256x256 file back in it.
    struct Captures
    {
        std::shared_future<RgbaImage> first;
        std::shared_future<RgbaImage> swapped;
    };

    // 1. Level counts: a file texture has its whole chain, odd sizes too; pixel textures and render targets one level.
    // 2. A 256x256 file of one-pixel stripes and one of opaque red beside transparent black, each drawn 32x32 over
    //    white; the stripes and an alpha-bled red edge again at 40x40 on half pixels (a level between two).
    // 3. Solid files of odd sizes drawn small, and slot reuse across level counts (4096x4096 -> 1x1 -> 256x256).
    // 4. 300 small files registered and released, 20 times, frames apart: the blocks in use do not grow past the first
    //    round.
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
            WritePng(directory_ / "stripes.png", Source, Source,
                     [](std::uint32_t x, std::uint32_t) { return x % 2 == 0 ? Rgba{0, 0, 0, 255} : Rgba{255, 255, 255, 255}; });
            WritePng(directory_ / "edge.png", Source, Source,
                     [](std::uint32_t x, std::uint32_t) { return x < Source / 2 ? Rgba{255, 0, 0, 255} : Rgba{0, 0, 0, 0}; });
            // Alpha-bled like a skin image: the transparent half keeps the red colour.
            WritePng(directory_ / "bled-edge.png", Source, Source,
                     [](std::uint32_t x, std::uint32_t) { return x < Source / 2 ? Rgba{255, 0, 0, 255} : Rgba{255, 0, 0, 0}; });
            for (const SolidFile &file : OddFiles)
                WriteSolid(file);
            WriteSolid(SwapSmall);
            WritePng(directory_ / SwapLarge.name, SwapLarge.width, SwapLarge.height,
                     [](std::uint32_t x, std::uint32_t y) { return (x + y) % 2 == 0 ? CheckerRed : CheckerBlue; });
            for (std::size_t index = 0; index < StressImages; ++index)
                WritePng(directory_ / ("stress-" + std::to_string(index) + ".png"), 64, 32,
                         [index](std::uint32_t x, std::uint32_t) {
                             return Rgba{static_cast<std::uint8_t>(index), static_cast<std::uint8_t>(x * 4), 90, 255};
                         });
            CheckLevelCounts();
            Time();
            const auto stripes = Load(directory_ / "stripes.png");
            const auto edge = Load(directory_ / "edge.png");
            const auto bled = Load(directory_ / "bled-edge.png");
            Place(stripes, 0, Aligned);
            Place(edge, Aligned, Aligned);
            Place(stripes, UnalignedStripesX, Unaligned);
            Place(bled, UnalignedEdgeX, Unaligned);
            for (std::size_t index = 0; index < OddFiles.size(); ++index)
                Place(Load(directory_ / OddFiles[index].name), SquareX(index), SquareSide);
            swapSprite_ = &Place({}, SquareX(OddFiles.size()), SquareSide);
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
            if (frame_ == Frames - 1)
            {
                const auto blocks = textures_->DescriptorUsage().blocksInUse;
                if (blocks != blocksAfterFirstRound_)
                    failures_.push_back("Register/release rounds leave " + std::to_string(blocks) +
                                        " descriptor blocks in use, " + std::to_string(blocksAfterFirstRound_) +
                                        " after the first.");
            }
            canvas_.SetViewportSize({static_cast<float>(context.width), static_cast<float>(context.height)});
            context.visual2DRendering->SubmitScreen(canvas_, context, {}, 0);
            if (frame_ == CaptureFrame)
                captured_.first = context.ReadImage();
            if (frame_ == SwapCaptureFrame)
                captured_.swapped = context.ReadImage();
        }
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override {}

    private:
        ImageHandle Load(const std::filesystem::path &path)
        {
            auto loaded = rendering_->LoadImageFile(path);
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
            WritePng(directory_ / file.name, file.width, file.height, [&file](std::uint32_t, std::uint32_t) { return file.colour; });
        }

        // The 1x1 file fills a slot a 4096x4096 file left (Time releases it in Initialize), then, once released, a
        // 256x256 file fills the 1x1 slot: replacing a slot changes its level count both ways.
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
            const auto size = rendering_->GetImageSize(image);
            if (!size || size->width != static_cast<float>(file.width) || size->height != static_cast<float>(file.height))
                failures_.push_back(std::string(file.name) + " in a reused slot has the wrong size.");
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
            const auto pixelSet = textures_->CreateTextureSet(4, 4, pixels);
            if (pixelSet->Info(0).mipLevels != 1)
                failures_.push_back("A pixel texture has one level.");
            const auto target = textures_->CreateRenderTargetTexture(16, 16);
            if (target->Textures()->Info(0).mipLevels != 1)
                failures_.push_back("A render target has one level.");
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
                if (!filled)
                    failures_.push_back("A chain buffer of MipChainBytes is too small.");
                return elapsed;
            };
            timings_.chain1080 = chain(1920, 1080);
            timings_.chain4096 = chain(4096, 4096);
            // Odd sides take the general (weighted) path at every level.
            timings_.chainOdd1080 = chain(1919, 1079);
            timings_.chainOdd4096 = chain(4095, 4095);
            const auto load = [&](const char *name, const std::uint32_t width, const std::uint32_t height) {
                WritePng(directory_ / name, width, height, [](std::uint32_t x, std::uint32_t y) {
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
    bool SquareIs(const RgbaImage &image, const std::size_t index, const std::array<std::uint8_t, 4> &colour)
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
            // Drawn 40x40 on half pixels, between two levels: the stripes stay grey in every channel, and the bled edge
            // stays red fading to white (red full, green and blue equal) with no darker texel at any level.
            const auto grey = [](const Rgba &pixel) {
                const auto inside = [](const int value) { return value >= GreyLow && value <= GreyHigh; };
                return inside(pixel[0]) && inside(pixel[1]) && inside(pixel[2]);
            };
            if (const auto failing = FirstFailing(image, 67, 102, grey))
                failures.push_back("Stripes drawn between two levels are not grey: " + *failing);
            const auto redFade = [](const Rgba &pixel) {
                return pixel[0] >= 245 && std::abs(pixel[1] - pixel[2]) <= ColourTolerance;
            };
            if (const auto failing = FirstFailing(image, 111, 146, redFade))
                failures.push_back("An alpha-bled edge drawn between two levels darkens: " + *failing);
            for (std::size_t index = 0; index < OddFiles.size(); ++index)
                if (!SquareIs(image, index, OddFiles[index].colour))
                    failures.push_back(std::string(OddFiles[index].name) + " drawn small is not its colour.");
            if (!SquareIs(image, OddFiles.size(), SwapSmall.colour))
                failures.push_back("The 1x1 file in a 4096x4096 slot is not its colour.");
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
        std::cout << "Mip chain build: 1920x1080 " << timings.chain1080 << " ms, 4096x4096 " << timings.chain4096
                  << " ms, 1919x1079 " << timings.chainOdd1080 << " ms, 4095x4095 " << timings.chainOdd4096
                  << " ms. Registration with the chain: 1920x1080 " << timings.load1080 << " ms, 4096x4096 "
                  << timings.load4096 << " ms.\n";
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
