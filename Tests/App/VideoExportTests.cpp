#include "VideoExportTests.h"
#include "../Audio/AudioBackends.h"
#include "../Audio/TemporaryWave.h"
#include "ContractCases.h"
#include "PhantomCore.h"

#include <Windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <iterator>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")

using namespace PhantomCore;

namespace
{
    void Require(const bool condition, const std::string& message)
    {
        if (!condition)
            throw std::runtime_error(message);
    }

    template <class Test> int Report(const char* const name, const Test& test)
    {
        try
        {
            test();
            std::cout << name << " passed.\n";
            return 0;
        }
        catch (const std::exception& error)
        {
            std::cerr << name << " failed: " << error.what() << '\n';
            return 1;
        }
    }

    [[nodiscard]] bool Ready(const VideoPicture& picture)
    {
        return picture.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    }

    // ---- Frames drawn off screen ----

    constexpr WindowResolution WindowSize{203, 117}, OtherSize{640, 360};
    constexpr unsigned OffscreenFrames = 400;

    // The pixels of a frame image as tightly packed rows of the caller's own.
    [[nodiscard]] RgbaImage Copy(const FrameImage& image)
    {
        RgbaImage copy{image.Width(), image.Height(), {}};
        copy.pixels.reserve(static_cast<std::size_t>(image.Width()) * image.Height() * 4);
        for (std::uint32_t row = 0; row < image.Height(); ++row)
        {
            const std::span<const std::uint8_t> pixels = image.Row(row);
            copy.pixels.insert(copy.pixels.end(), pixels.begin(), pixels.end());
        }
        return copy;
    }

    struct OffscreenState
    {
        std::shared_future<RgbaImage> window;
        // Copies: the frame images go before the engine does.
        RgbaImage same;
        std::vector<RgbaImage> series;
        bool allCompletedByFinish{};
        // After Finish with every picture still held, and after they went.
        OffscreenImageBuffers held, released;
    };

    // Panels of two Canvases that overlap and text, so paint order, blending, clipping and glyphs all count.
    class Picture
    {
    public:
        void Initialize(Visual2DRenderSystem& rendering, const WindowResolution size)
        {
            screen_.Initialize(rendering, {static_cast<float>(size.width), static_cast<float>(size.height)});
            back_ = screen_.CreateOwnedCanvas({{320, 180}, CanvasScaleMode::FixedHeight, {}, 1, true});
            front_ = screen_.CreateOwnedCanvas({{320, 180}, CanvasScaleMode::FixedHeight, {}, 2, true});
            auto& blue = CreatePanel(back_.Get()->Root(), {-120, -60, 200, 120});
            blue.GetComponent<SpriteVisualComponent>()->SetTint({0.1F, 0.2F, 0.8F, 1});
            static_cast<void>(CreateLabel(back_.Get()->Root(), {-110, -20, 220, 40}, L"Off-screen 1234", "label"));
            moving_ = &CreatePanel(front_.Get()->Root(), {-20, -40, 100, 80});
            moving_->GetComponent<SpriteVisualComponent>()->SetTint({1, 0.6F, 0, 0.5F});
        }
        void Place(const float x) { static_cast<void>(moving_->SetPosition({x, 0})); }
        void Update() { screen_.Update(0.0); }
        void Render(const RenderContext& context) { screen_.Render(context); }
        void Shutdown() noexcept
        {
            moving_ = nullptr;
            front_.Reset();
            back_.Reset();
            screen_.Shutdown();
        }

    private:
        ScreenVisual2DManager screen_;
        ScreenCanvasHandle back_, front_;
        Visual2DNode* moving_{};
    };

    class OffscreenClient final : public IGameClient
    {
    public:
        explicit OffscreenClient(OffscreenState& state) : state_(state) {}
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.windowWidth = WindowSize.width;
            config.windowHeight = WindowSize.height;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            return config;
        }
        void Initialize(const EngineServices& services) override
        {
            offscreen_ = services.offscreen;
            clear_ = GetEngineConfig().clearColor;
            window_.Initialize(*services.visual2DRendering, WindowSize);
            same_.Initialize(*services.visual2DRendering, WindowSize);
            other_.Initialize(*services.visual2DRendering, OtherSize);
        }
        bool Update(const UpdateContext&) override
        {
            window_.Place(0);
            window_.Update();
            if (offscreen_ == nullptr || done_)
                return !done_;
            // Several off-screen frames between two of the window, each with its own picture.
            const auto draw = [](Picture& picture) { return [&picture](const RenderContext& context) { picture.Render(context); }; };
            same_.Place(0);
            same_.Update();
            sameImage_ = offscreen_->RenderImage(WindowSize, clear_, draw(same_));
            other_.Update();
            for (int count = 0; count < 4 && series_.size() < OffscreenFrames; ++count)
            {
                other_.Place(static_cast<float>(series_.size() % 50));
                series_.push_back(offscreen_->RenderImage(OtherSize, clear_, draw(other_)));
            }
            if (series_.size() < OffscreenFrames || !windowDrawn_)
                return true;
            offscreen_->Finish();
            state_.allCompletedByFinish = Ready(sameImage_) && std::ranges::all_of(series_, Ready);
            state_.held = offscreen_->ImageBuffers();
            if (state_.allCompletedByFinish)
            {
                state_.same = Copy(sameImage_.get());
                for (const VideoPicture& picture : series_)
                    state_.series.push_back(Copy(picture.get()));
            }
            sameImage_ = {};
            series_.clear();
            state_.released = offscreen_->ImageBuffers();
            done_ = true;
            return true;
        }
        void Render(const RenderContext& context) override
        {
            window_.Render(context);
            state_.window = context.ReadImage();
            windowDrawn_ = true;
        }
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override
        {
            sameImage_ = {};
            series_.clear();
            window_.Shutdown();
            same_.Shutdown();
            other_.Shutdown();
        }

    private:
        OffscreenState& state_;
        IOffscreenRenderer* offscreen_{};
        ClearColor clear_;
        Picture window_, same_, other_;
        VideoPicture sameImage_;
        std::vector<VideoPicture> series_;
        bool windowDrawn_{}, done_{};
    };

    void OffscreenFramesMatchTheWindow()
    {
        OffscreenState state;
        GraphicsDiagnostics diagnostics;
        Require(RunWithGraphicsDiagnostics(std::make_unique<OffscreenClient>(state), diagnostics) == 0,
                "The off-screen run failed.");
        if (!diagnostics.messages.empty())
            throw std::runtime_error("D3D12: " + diagnostics.messages.front().description);
        Require(state.allCompletedByFinish, "Finish must complete every image asked for.");
        Require(state.held.held == OffscreenFrames + 1 && state.held.idle == 0,
                "Every picture still held keeps its own buffer, not " + std::to_string(state.held.held) + " buffers.");
        Require(state.released.held == 0 && state.released.idle == 0, "Pictures let go after Finish must release their buffers.");
        const RgbaImage &window = state.window.get(), &same = state.same;
        Require(same.width == WindowSize.width && same.height == WindowSize.height, "The off-screen size is wrong.");
        const auto drawn = std::ranges::count_if(window.pixels, [&](const std::uint8_t value) { return value != window.pixels[0]; });
        Require(drawn > 10'000, "The compared picture must not be empty.");
        Require(window.pixels == same.pixels, "An off-screen frame must have the window's pixels.");
        for (std::size_t index = 0; index < state.series.size(); ++index)
        {
            const RgbaImage &image = state.series[index], &first = state.series[index % 50];
            Require(image.width == OtherSize.width && image.height == OtherSize.height, "A frame of a series has a wrong size.");
            Require(image.pixels == first.pixels, "The same picture must be drawn the same later in the series.");
        }
        Require(state.series[0].pixels != state.series[1].pixels, "Each frame must show its own picture.");
    }

    // ---- Sound mixed offline ----

    constexpr int Rate = 48'000;
    // A tenth of a 60 Hz frame, so frames start on blocks.
    constexpr std::uint32_t Block = Rate / 600;

    class MixRecord final : public IAudioMixObserver
    {
    public:
        void OnMixed(const std::span<const float> samples, const std::uint32_t channels) noexcept override
        {
            stereo &= channels == 2;
            mixed.insert(mixed.end(), samples.begin(), samples.end());
        }
        [[nodiscard]] std::size_t Frames() const noexcept { return mixed.size() / 2; }
        std::vector<float> mixed;
        bool stereo{true};
    };

    [[nodiscard]] AudioConfig OfflineConfig(MixRecord& record)
    {
        AudioConfig config;
        config.preferredBackend = AudioOutputBackend::Offline;
        config.dspBufferLength = Block;
        config.allowNoSoundFallback = false;
        config.mixObserver = &record;
        return config;
    }

    void Start(AudioSystem& audio, const TestedBackend& backend, const AudioConfig& config)
    {
        if (const auto failed = audio.Initialize(config, backend.system, backend.clip))
            throw std::runtime_error(*failed);
    }

    [[nodiscard]] std::vector<std::int16_t> Click()
    {
        std::vector<std::int16_t> samples(480);
        for (std::size_t index = 0; index < samples.size(); ++index)
            samples[index] = index % 2 == 0 ? 16'000 : -16'000;
        return samples;
    }

    void OfflineSoundIsExact(const TestedBackend& backend)
    {
        const TemporaryWave wave("offline", 1, Rate, Click());
        // A heard (here: silent, real-time) system runs beside it, as in the game.
        AudioSystem heard;
        AudioConfig heardConfig;
        heardConfig.preferredBackend = AudioOutputBackend::NoSound;
        Start(heard, backend, heardConfig);
        MixRecord record;
        AudioSystem audio;
        Start(audio, backend, OfflineConfig(record));
        Require(audio.ActiveOutput() == AudioOutputBackend::Offline && audio.SampleRate() == Rate, "Offline must open at its own rate.");
        Require(audio.DriverCount() == 0 && audio.OutputDrivers().empty(), "Offline has no devices.");
        auto loaded = audio.LoadSound(wave.path, AudioLoadMode::Sample);
        Require(std::holds_alternative<std::unique_ptr<AudioClip>>(loaded), "The click must load.");
        const auto clip = std::move(std::get<std::unique_ptr<AudioClip>>(loaded));

        const std::size_t before = record.Frames();
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        Require(record.Frames() == before, "Offline must not mix by itself.");
        audio.Update();
        Require(record.Frames() == before + Block, "One update must mix one block, not " + std::to_string(record.Frames() - before) + " frames (buffer " + std::to_string(audio.DspBufferLength()) + ").");

        const auto start = audio.CaptureClockSnapshot();
        const std::size_t origin = record.Frames();
        constexpr std::array<std::uint64_t, 4> Times{1'000, 24'001, 47'999, 460'123};
        std::vector<std::unique_ptr<AudioVoice>> voices;
        for (const std::uint64_t time : Times)
        {
            AudioPlaybackSettings settings;
            settings.startDspClock = start.dspClock + time;
            auto voice = clip->Play(settings, nullptr);
            Require(std::holds_alternative<std::unique_ptr<AudioVoice>>(voice), "A click must be scheduled.");
            voices.push_back(std::move(std::get<std::unique_ptr<AudioVoice>>(voice)));
        }
        const auto began = std::chrono::steady_clock::now();
        while (record.Frames() - origin < static_cast<std::size_t>(Rate) * 10)
            audio.Update();
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
        Require(seconds < 5.0, "Ten seconds of sound must mix faster than they play.");
        Require(record.stereo, "Offline must mix in stereo.");
        for (const std::uint64_t time : Times)
        {
            std::size_t first = origin + static_cast<std::size_t>(time) - 300;
            while (std::abs(record.mixed[first * 2]) < 0.05F)
                ++first;
            const auto late = static_cast<long long>(first) - static_cast<long long>(origin + time);
            Require(std::abs(late) <= 1, "A click must start on its sample, not " + std::to_string(late) + " away.");
        }
        const auto end = audio.CaptureClockSnapshot();
        const double clock = static_cast<double>(end.performanceCounterTicks - start.performanceCounterTicks) /
            static_cast<double>(end.performanceCounterFrequency);
        Require(std::abs(clock - static_cast<double>(end.dspClock - start.dspClock) / Rate) < 1e-6,
                "Offline snapshots must count mixed sound.");
        std::cout << backend.name << ": 10 s mixed in " << seconds << " s.\n";
        voices.clear();
    }

    // ---- Video files ----

    using Microsoft::WRL::ComPtr;

    void Check(const HRESULT result, const char* const step)
    {
        if (FAILED(result))
            throw std::runtime_error(std::string(step) + " failed: " + std::to_string(result));
    }

    struct VideoContent
    {
        std::uint32_t width{}, height{};
        std::vector<LONGLONG> frameTimes;
        // The average colour of every frame.
        std::vector<std::array<int, 3>> colors;
        std::vector<float> sound; // The left channel from time 0.
    };

    [[nodiscard]] VideoContent ReadVideo(const std::filesystem::path& path)
    {
        VideoContent content;
        ComPtr<IMFAttributes> attributes;
        Check(MFCreateAttributes(&attributes, 1), "Attributes");
        Check(attributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE), "Video processing");
        ComPtr<IMFSourceReader> reader;
        Check(MFCreateSourceReaderFromURL(path.c_str(), attributes.Get(), &reader), "Open the video");
        constexpr auto Video = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
        constexpr auto Sound = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
        const auto decodeAs = [&](const DWORD stream, const GUID& major, const GUID& format) {
            ComPtr<IMFMediaType> type;
            Check(MFCreateMediaType(&type), "Media type");
            Check(type->SetGUID(MF_MT_MAJOR_TYPE, major), "Major type");
            Check(type->SetGUID(MF_MT_SUBTYPE, format), "Subtype");
            Check(reader->SetCurrentMediaType(stream, nullptr, type.Get()), "Decode type");
        };
        decodeAs(Video, MFMediaType_Video, MFVideoFormat_RGB32);
        decodeAs(Sound, MFMediaType_Audio, MFAudioFormat_Float);
        ComPtr<IMFMediaType> native;
        Check(reader->GetNativeMediaType(Video, 0, &native), "Native type");
        Check(MFGetAttributeSize(native.Get(), MF_MT_FRAME_SIZE, &content.width, &content.height), "Frame size");
        const auto each = [&](const DWORD stream, const auto& take) {
            for (;;)
            {
                DWORD flags{};
                LONGLONG time{};
                ComPtr<IMFSample> sample;
                Check(reader->ReadSample(stream, 0, nullptr, &flags, &time, &sample), "Read a sample");
                if (sample)
                {
                    ComPtr<IMFMediaBuffer> buffer;
                    Check(sample->ConvertToContiguousBuffer(&buffer), "Buffer");
                    BYTE* data{};
                    DWORD length{};
                    Check(buffer->Lock(&data, nullptr, &length), "Lock");
                    take(time, std::span<const BYTE>(data, length));
                    static_cast<void>(buffer->Unlock());
                }
                if (flags & MF_SOURCE_READERF_ENDOFSTREAM)
                    return;
            }
        };
        each(Video, [&](const LONGLONG time, const std::span<const BYTE> pixels) {
            std::array<long long, 3> sums{};
            for (std::size_t at = 0; at + 3 < pixels.size(); at += 4)
                for (std::size_t channel = 0; channel < 3; ++channel)
                    sums[channel] += pixels[at + 2 - channel];
            const auto count = static_cast<long long>(pixels.size() / 4);
            content.frameTimes.push_back(time);
            content.colors.push_back({static_cast<int>(sums[0] / count), static_cast<int>(sums[1] / count), static_cast<int>(sums[2] / count)});
        });
        each(Sound, [&](const LONGLONG time, const std::span<const BYTE> bytes) {
            const auto start = static_cast<std::size_t>(std::llround(static_cast<double>(std::max<LONGLONG>(time, 0)) * Rate / 1e7));
            const std::span samples(reinterpret_cast<const float*>(bytes.data()), bytes.size() / sizeof(float));
            content.sound.resize(std::max(content.sound.size(), start + samples.size() / 2));
            for (std::size_t index = 0; index < samples.size() / 2; ++index)
                content.sound[start + index] = samples[index * 2];
        });
        return content;
    }

    [[nodiscard]] VideoPicture Plain(const WindowResolution size, const std::array<std::uint8_t, 3> color)
    {
        RgbaImage image{size.width, size.height, std::vector<std::uint8_t>(static_cast<std::size_t>(size.width) * size.height * 4, 255)};
        for (std::size_t at = 0; at < image.pixels.size(); at += 4)
            std::ranges::copy(color, image.pixels.begin() + static_cast<std::ptrdiff_t>(at));
        std::promise<FrameImage> made;
        made.set_value(FrameImage(std::move(image)));
        return made.get_future().share();
    }

    void WaitForRoom(const VideoFileWriter& writer)
    {
        while (!writer.TakesFrame() && !writer.Result())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    [[nodiscard]] VideoFileResult WaitForEnd(const VideoFileWriter& writer)
    {
        while (!writer.Result())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return *writer.Result();
    }

    [[nodiscard]] std::string Describe(const VideoFileResult& result)
    {
        return std::string(result.step) + " (" + std::to_string(result.errorCode) + ")";
    }

    class TemporaryFolder
    {
    public:
        TemporaryFolder() : path_(std::filesystem::temp_directory_path() / ("PhantomCore-video-" + std::to_string(GetCurrentProcessId())))
        {
            std::filesystem::remove_all(path_);
        }
        ~TemporaryFolder()
        {
            std::error_code ignored;
            std::filesystem::remove_all(path_, ignored);
        }
        TemporaryFolder(const TemporaryFolder&) = delete;
        TemporaryFolder& operator=(const TemporaryFolder&) = delete;
        [[nodiscard]] std::filesystem::path File(const char* const name) const { return path_ / name; }
        [[nodiscard]] std::size_t Files() const
        {
            std::error_code missing;
            std::size_t count = 0;
            for (const auto& entry : std::filesystem::directory_iterator(path_, missing))
                count += entry.is_regular_file() ? 1 : 0;
            return count;
        }

    private:
        std::filesystem::path path_;
    };

    constexpr std::uint32_t FrameRate = 60;
    constexpr std::size_t SoundPerFrame = Rate / FrameRate;

    // Two seconds: colours, then a white flash of one frame with a click at the same moment.
    // kept: where a copy of the file stays, or null.
    void PicturesAndSoundStayTogether(const TemporaryFolder& folder, const WindowResolution size, const char* const kept)
    {
        constexpr std::size_t Frames = 120, Flash = 90;
        constexpr std::array<std::array<std::uint8_t, 3>, 4> Shown{{{200, 40, 30}, {30, 180, 60}, {40, 60, 210}, {128, 128, 128}}};
        const VideoPicture black = Plain(size, {0, 0, 0}), white = Plain(size, {255, 255, 255});
        const auto path = folder.File(("sync" + std::to_string(size.height) + ".mp4").c_str());
        VideoFileWriter writer({path, size});
        for (std::size_t frame = 0; frame < Frames; ++frame)
        {
            std::vector<float> sound(SoundPerFrame * 2);
            if (frame == Flash)
                for (std::size_t index = 0; index < 400; ++index)
                    sound[index * 2] = sound[index * 2 + 1] = index % 24 < 12 ? 0.7F : -0.7F;
            WaitForRoom(writer);
            writer.AddSound(sound);
            if (frame < 40)
                writer.AddFrame(Plain(size, Shown[frame / 10]));
            else if (frame < 50)
                writer.AddMixedFrame(black, white, 0.25F);
            else
                writer.AddFrame(frame == Flash ? white : black);
        }
        writer.End();
        const auto result = WaitForEnd(writer);
        Require(result.outcome == VideoFileOutcome::Saved, "The video must be saved: " + Describe(result));
        Require(writer.WrittenFrames() == Frames, "Every frame must be counted.");
        const VideoContent content = ReadVideo(path);
        if (kept != nullptr)
            std::filesystem::copy_file(path, kept, std::filesystem::copy_options::overwrite_existing);
        Require(content.width == size.width - 1 && content.height == size.height - 1, "An odd size must lose one row and column.");
        Require(content.frameTimes.size() == Frames, "The video must keep every frame, not " + std::to_string(content.frameTimes.size()));
        Require(content.frameTimes[0] == 0, "The first frame must start with the sound, not " + std::to_string(content.frameTimes[0]) + " later.");
        for (std::size_t block = 0; block < Shown.size(); ++block)
            for (std::size_t channel = 0; channel < 3; ++channel)
            {
                const int got = content.colors[block * 10 + 5][channel], wanted = Shown[block][channel];
                Require(std::abs(got - wanted) <= 8, "Colour " + std::to_string(block) + "/" + std::to_string(channel) + " is " +
                    std::to_string(got) + " instead of " + std::to_string(wanted));
            }
        Require(std::abs(content.colors[45][0] - 64) <= 6, "A mixed frame must lie between its pictures.");
        Require(content.colors[Flash][0] > 200 && content.colors[Flash - 1][0] < 40 && content.colors[Flash + 1][0] < 40,
                "The flash must fill exactly its frame.");
        std::size_t click = 0;
        while (click < content.sound.size() && std::abs(content.sound[click]) < 0.3F)
            ++click;
        const double difference = (static_cast<double>(click) / Rate - static_cast<double>(content.frameTimes[Flash]) / 1e7) * 1000.0;
        std::cout << "The click starts " << difference << " ms after its frame.\n";
        Require(std::abs(difference) < 2.0, "The click must sound with its frame.");
    }

    void FilesAreKeptWhole(const TemporaryFolder& folder)
    {
        constexpr WindowResolution Size{320, 180};
        const VideoPicture picture = Plain(Size, {90, 120, 150});
        const std::size_t before = folder.Files();
        // Cancelled at different moments, by Cancel and by letting go; none leaves a file behind.
        for (int round = 0; round < 20; ++round)
        {
            VideoFileWriter writer({folder.File("cancelled.mp4"), Size});
            for (int frame = 0; frame < round * 3; ++frame)
            {
                WaitForRoom(writer);
                writer.AddFrame(picture);
            }
            if (round % 2 == 0)
            {
                writer.Cancel();
                Require(WaitForEnd(writer).outcome == VideoFileOutcome::Cancelled, "A cancelled file must say so.");
            }
        }
        Require(folder.Files() == before, "A cancelled file must leave nothing behind.");

        const auto taken = folder.File("taken.mp4");
        std::ofstream(taken) << "mine";
        VideoFileWriter writer({taken, Size});
        writer.AddFrame(picture);
        writer.End();
        Require(WaitForEnd(writer).outcome == VideoFileOutcome::Failed, "An existing file must not be replaced.");
        std::string kept;
        std::ifstream(taken) >> kept;
        Require(kept == "mine" && folder.Files() == before + 1, "The existing file must stay as it was.");

        VideoFileWriter nowhere({taken / "below a file.mp4", Size});
        nowhere.AddFrame(picture);
        nowhere.End();
        const auto failed = WaitForEnd(nowhere);
        Require(failed.outcome == VideoFileOutcome::Failed && failed.errorCode != 0 && !failed.step.empty(),
                "A folder that cannot be made must be reported.");
    }

    // A picture whose frame was lost: reading it throws, which fails the file.
    [[nodiscard]] VideoPicture Lost()
    {
        std::promise<FrameImage> made;
        made.set_exception(std::make_exception_ptr(std::runtime_error("The frame was lost.")));
        return made.get_future().share();
    }

    // A file that fails while every waiting frame is taken: a caller that waits for room must get it, since nothing
    // takes the frames any more.
    void FailedFileGivesRoom(const TemporaryFolder& folder)
    {
        const std::size_t before = folder.Files();
        const VideoPicture lost = Lost();
        VideoFileWriter writer({folder.File("lost.mp4"), {320, 180}});
        for (std::size_t frame = 0; frame < VideoFileWriter::MaxWaitingFrames; ++frame)
            writer.AddFrame(lost);
        Require(WaitForEnd(writer).outcome == VideoFileOutcome::Failed, "A lost frame must fail the file.");
        Require(writer.TakesFrame(), "A failed file must not keep its caller waiting for room.");
        writer.AddFrame(lost);
        Require(writer.TakesFrame() && folder.Files() == before, "A failed file keeps nothing and leaves nothing behind.");
    }

    // The path of a file that cannot be made: below this executable, which is a file.
    [[nodiscard]] std::filesystem::path BelowThisProgram()
    {
        std::array<wchar_t, MAX_PATH> program{};
        static_cast<void>(GetModuleFileNameW(nullptr, program.data(), static_cast<DWORD>(program.size())));
        return std::filesystem::path(program.data()) / "never.mp4";
    }

    // Three samples are a stereo frame and a half.
    void AddHalfASoundFrame()
    {
        VideoFileWriter writer({BelowThisProgram(), {64, 64}});
        const std::array<float, 3> samples{};
        writer.AddSound(samples);
    }

    // Window sizes people use; the encoder's limits are reported as a failure, never as a broken file.
    void WindowSizesAreTaken(const TemporaryFolder& folder)
    {
        constexpr std::array<WindowResolution, 8> Sizes{{{640, 360}, {1366, 768}, {1920, 1080}, {1920, 1200}, {2560, 1440}, {3440, 1440}, {3840, 2160}, {5120, 1440}}};
        for (const WindowResolution size : Sizes)
        {
            const std::string name = std::to_string(size.width) + "x" + std::to_string(size.height);
            const VideoPicture picture = Plain(size, {60, 160, 90});
            VideoFileWriter writer({folder.File((name + ".mp4").c_str()), size});
            constexpr int Frames = 30;
            const auto began = std::chrono::steady_clock::now();
            for (int frame = 0; frame < Frames; ++frame)
            {
                WaitForRoom(writer);
                writer.AddFrame(picture);
            }
            writer.End();
            const auto result = WaitForEnd(writer);
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
            std::cout << name << ": " << (result.outcome == VideoFileOutcome::Saved ? "saved" : "refused, " + Describe(result)) << ", "
                      << static_cast<int>(Frames / seconds) << " frames a second\n";
            Require(result.outcome == VideoFileOutcome::Saved || size.width > 1920, "A common window size must be taken: " + name);
        }
    }

    // ---- Frame images read in their readback buffers ----

    void RequireNoMessages(const GraphicsDiagnostics& diagnostics)
    {
        if (!diagnostics.messages.empty())
            throw std::runtime_error("D3D12: " + diagnostics.messages.front().description);
    }

    // One engine run after another in a process: each on a thread of its own, which starts with an empty message queue.
    [[nodiscard]] int RunOnOwnThread(const std::function<int()>& run)
    {
        std::packaged_task<int()> task(run);
        auto exitCode = task.get_future();
        std::jthread(std::move(task)).join();
        return exitCode.get();
    }

    // The colour only this frame is cleared to: frames near each other differ in every channel.
    [[nodiscard]] constexpr std::array<std::uint8_t, 3> ColorOf(const unsigned frame) noexcept
    {
        return {static_cast<std::uint8_t>(frame * 53 % 251), static_cast<std::uint8_t>(frame * 101 % 241),
                static_cast<std::uint8_t>(frame * 29 % 239)};
    }

    [[nodiscard]] ClearColor ClearOf(const std::array<std::uint8_t, 3> color) noexcept
    {
        return {static_cast<float>(color[0]) / 255.0F, static_cast<float>(color[1]) / 255.0F,
                static_cast<float>(color[2]) / 255.0F, 1.0F};
    }

    // Whether every pixel of the image has this colour.
    [[nodiscard]] bool Shows(const FrameImage& image, const std::array<std::uint8_t, 3> color) noexcept
    {
        for (std::uint32_t row = 0; row < image.Height(); ++row)
        {
            const std::span<const std::uint8_t> pixels = image.Row(row);
            for (std::size_t at = 0; at < pixels.size(); at += 4)
                if (!std::equal(color.begin(), color.end(), pixels.begin() + static_cast<std::ptrdiff_t>(at)))
                    return false;
        }
        return image.Height() != 0;
    }

    // A picture and the frame it was drawn for.
    struct Shown
    {
        VideoPicture picture;
        unsigned frame{};
    };

    // A frame cleared to its own colour, with nothing drawn.
    [[nodiscard]] Shown DrawPlain(IOffscreenRenderer& offscreen, const WindowResolution size, const unsigned frame)
    {
        return {offscreen.RenderImage(size, ClearOf(ColorOf(frame)), [](const RenderContext&) {}), frame};
    }

    // Stands in for the video writer's thread: it reads each picture a while after it was handed over, when later
    // frames have been drawn, and lets it go on its own thread.
    class LateReader final
    {
    public:
        static constexpr std::size_t Room = VideoFileWriter::MaxWaitingFrames;

        LateReader()
        {
            thread_ = std::jthread([this](const std::stop_token stop) { Run(stop); });
        }
        [[nodiscard]] bool HasRoom()
        {
            const std::scoped_lock lock(mutex_);
            return waiting_.size() < Room;
        }
        void Add(Shown shown)
        {
            {
                const std::scoped_lock lock(mutex_);
                waiting_.push_back(std::move(shown));
            }
            wake_.notify_one();
        }
        // Whether everything handed over was read and let go.
        [[nodiscard]] bool Idle()
        {
            const std::scoped_lock lock(mutex_);
            return waiting_.empty() && !reading_;
        }
        [[nodiscard]] unsigned Read()
        {
            const std::scoped_lock lock(mutex_);
            return read_;
        }
        [[nodiscard]] std::string Failure()
        {
            const std::scoped_lock lock(mutex_);
            return failure_;
        }

    private:
        void Run(const std::stop_token& stop)
        {
            for (;;)
            {
                Shown shown;
                {
                    std::unique_lock lock(mutex_);
                    if (!wake_.wait(lock, stop, [this] { return !waiting_.empty(); }))
                        return;
                    shown = std::move(waiting_.front());
                    waiting_.pop_front();
                    reading_ = true;
                }
                if (shown.frame % 3 == 0)
                    std::this_thread::sleep_for(std::chrono::microseconds(400));
                const bool right = Shows(shown.picture.get(), ColorOf(shown.frame));
                shown.picture = {};
                const std::scoped_lock lock(mutex_);
                reading_ = false;
                ++read_;
                if (!right && failure_.empty())
                    failure_ = "Frame " + std::to_string(shown.frame) + " changed while its picture was held.";
            }
        }

        std::mutex mutex_;
        std::condition_variable_any wake_;
        std::deque<Shown> waiting_;
        bool reading_{};
        unsigned read_{};
        std::string failure_;
        // Declared last: it is stopped and joined before the members it uses are destroyed.
        std::jthread thread_;
    };

    [[nodiscard]] EngineConfig HiddenWindow()
    {
        EngineConfig config;
        config.showWindow = false;
        config.windowWidth = 64;
        config.windowHeight = 64;
        config.audio.preferredBackend = AudioOutputBackend::NoSound;
        return config;
    }

    // A size whose rows are padded in the readback buffer, and another to change to.
    constexpr WindowResolution PaddedSize{203, 117}, SmallSize{64, 48};
    // Frames a caller draws ahead of the pictures that are completed.
    constexpr std::size_t MostPending = 4;

    struct ReuseReport
    {
        std::string failure;
        unsigned drawn{}, updates{}, read{};
        std::size_t kept{};
        std::uint32_t mostHeld{};
        // With the kept pictures still held after Finish, and after they went.
        OffscreenImageBuffers withKept, atEnd;
    };

    // Thousands of frames whose pictures a late reader holds, a few held through the whole series, with a change of
    // size and back in the middle. A buffer used again while its picture is held shows as a wrong colour.
    class ReuseClient final : public IGameClient
    {
    public:
        static constexpr unsigned Frames = 3000, KeptEvery = 500, SmallFrom = 1200, SmallUntil = 1800;

        explicit ReuseClient(ReuseReport& report) : report_(report) {}
        EngineConfig GetEngineConfig() const override { return HiddenWindow(); }
        void Initialize(const EngineServices& services) override { offscreen_ = services.offscreen; }
        bool Update(const UpdateContext&) override
        {
            ++report_.updates;
            if (offscreen_ == nullptr)
                return Fail("There is no off-screen renderer.");
            HandOver();
            for (int count = 0; count < 6 && CanDraw(); ++count)
                Draw();
            report_.drawn = drawn_;
            return drawn_ < Frames || !Ended();
        }
        void Render(const RenderContext&) override {}
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override
        {
            pending_.clear();
            kept_.clear();
        }

    private:
        bool Fail(const std::string& message)
        {
            if (report_.failure.empty())
                report_.failure = message;
            return false;
        }
        [[nodiscard]] bool CanDraw()
        {
            return drawn_ < Frames && pending_.size() < MostPending && reader_.HasRoom();
        }
        void Draw()
        {
            const bool other = drawn_ >= SmallFrom && drawn_ < SmallUntil;
            Shown shown = DrawPlain(*offscreen_, other ? SmallSize : PaddedSize, drawn_);
            if (drawn_ % KeptEvery == 0)
                kept_.push_back(shown);
            pending_.push_back(std::move(shown));
            ++drawn_;
            report_.mostHeld = std::max(report_.mostHeld, offscreen_->ImageBuffers().held);
        }
        // Hands the completed pictures to the reader, in order, while it has room.
        void HandOver()
        {
            while (!pending_.empty() && reader_.HasRoom() && Ready(pending_.front().picture))
            {
                if (!Shows(pending_.front().picture.get(), ColorOf(pending_.front().frame)))
                    static_cast<void>(Fail("Frame " + std::to_string(pending_.front().frame) + " is not its own picture."));
                reader_.Add(std::move(pending_.front()));
                pending_.pop_front();
            }
        }
        // After the last frame: every picture is completed, read and let go but the kept ones; then those go too.
        [[nodiscard]] bool Ended()
        {
            if (!std::exchange(finished_, true))
                offscreen_->Finish();
            HandOver();
            if (!pending_.empty() || !reader_.Idle())
                return false;
            report_.withKept = offscreen_->ImageBuffers();
            for (const Shown& shown : kept_)
                if (!Shows(shown.picture.get(), ColorOf(shown.frame)))
                    static_cast<void>(Fail("Frame " + std::to_string(shown.frame) + " changed while it was kept."));
            report_.kept = kept_.size();
            kept_.clear();
            report_.atEnd = offscreen_->ImageBuffers();
            report_.read = reader_.Read();
            if (report_.failure.empty())
                report_.failure = reader_.Failure();
            return true;
        }

        ReuseReport& report_;
        IOffscreenRenderer* offscreen_{};
        std::deque<Shown> pending_;
        std::vector<Shown> kept_;
        unsigned drawn_{};
        bool finished_{};
        // Declared last: its thread is joined before the pictures above go.
        LateReader reader_;
    };

    void FrameImageBuffersAreUsedAgain()
    {
        ReuseReport report;
        GraphicsDiagnostics diagnostics;
        Require(RunOnOwnThread([&] { return RunWithGraphicsDiagnostics(std::make_unique<ReuseClient>(report), diagnostics); }) == 0,
                "The run of held frame images failed: " + report.failure);
        RequireNoMessages(diagnostics);
        Require(report.failure.empty(), report.failure);
        Require(report.read == ReuseClient::Frames, "Every frame must be read once: " + std::to_string(report.read) + " read of " +
            std::to_string(report.drawn) + " drawn in " + std::to_string(report.updates) + " updates.");
        // Those waiting for the reader, the one it reads, those still drawn and the kept ones.
        const std::size_t most = LateReader::Room + 1 + MostPending + report.kept;
        Require(report.kept == ReuseClient::Frames / ReuseClient::KeptEvery, "The kept pictures were not all checked.");
        Require(report.mostHeld <= most, "No more buffers may be held than pictures: " + std::to_string(report.mostHeld));
        // Three stretches of one size.
        Require(report.withKept.made <= 3 * most, "Buffers must be used again, not " + std::to_string(report.withKept.made) +
            " made for " + std::to_string(ReuseClient::Frames) + " frames.");
        Require(report.withKept.held == report.kept && report.withKept.idle == 0,
                "After Finish only the pictures still held keep a buffer, not " + std::to_string(report.withKept.held) + " held and " +
                    std::to_string(report.withKept.idle) + " idle.");
        Require(report.atEnd.held == 0 && report.atEnd.idle == 0, "A picture let go after Finish must release its buffer.");
        std::cout << ReuseClient::Frames << " frames in " << report.withKept.made << " buffers, at most " << report.mostHeld
                  << " held at once.\n";
    }

    // A picture of the caller's own pixels: the way a video frame came before it was read in its buffer.
    [[nodiscard]] VideoPicture Own(RgbaImage image)
    {
        std::promise<FrameImage> made;
        made.set_value(FrameImage(std::move(image)));
        return made.get_future().share();
    }

    // The encoded pictures and sound of an MP4 file: what its `mdat` boxes hold. The rest of a file says when it was made.
    [[nodiscard]] std::vector<char> MediaData(const std::filesystem::path& path)
    {
        std::ifstream file(path, std::ios::binary);
        const std::vector<char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        constexpr std::size_t Header = 8, LargeHeader = 16;
        const auto number = [&](const std::size_t at, const std::size_t count) {
            std::uint64_t value = 0;
            for (std::size_t index = 0; index < count; ++index)
                value = value << 8 | static_cast<std::uint8_t>(bytes[at + index]);
            return value;
        };
        std::vector<char> media;
        for (std::size_t at = 0; at + Header <= bytes.size();)
        {
            // A size of 1 says the real size follows the type in eight bytes.
            const bool large = number(at, 4) == 1 && at + LargeHeader <= bytes.size();
            const std::uint64_t size = large ? number(at + Header, 8) : number(at, 4);
            const std::size_t header = large ? LargeHeader : Header;
            Require(size >= header && size <= bytes.size() - at, "The MP4 file has a broken box.");
            if (std::string_view(bytes.data() + at + 4, 4) == "mdat")
                media.insert(media.end(), bytes.begin() + static_cast<std::ptrdiff_t>(at + header),
                    bytes.begin() + static_cast<std::ptrdiff_t>(at + size));
            at += static_cast<std::size_t>(size);
        }
        return media;
    }

    struct SameContentReport
    {
        std::string failure;
        std::optional<VideoFileResult> lent, copied;
        OffscreenImageBuffers atEnd;
    };

    // Draws a moving picture and writes it twice: once from the frame images in their buffers, once from the copies
    // RenderContext::ReadImage makes of the same frames. The frames mix with the first picture at the start, and
    // the first picture stands alone at the end, as the result picture of a play does.
    class SameContentClient final : public IGameClient
    {
    public:
        static constexpr unsigned Moving = 72, Mixed = 12, Standing = 48, Total = Moving + Standing;

        SameContentClient(SameContentReport& report, std::filesystem::path lent, std::filesystem::path copied)
            : report_(report), lentPath_(std::move(lent)), copiedPath_(std::move(copied))
        {
        }
        EngineConfig GetEngineConfig() const override { return HiddenWindow(); }
        void Initialize(const EngineServices& services) override
        {
            offscreen_ = services.offscreen;
            clear_ = GetEngineConfig().clearColor;
            picture_.Initialize(*services.visual2DRendering, PaddedSize);
            lentWriter_.emplace(VideoFileSettings{lentPath_, PaddedSize});
            copiedWriter_.emplace(VideoFileSettings{copiedPath_, PaddedSize});
        }
        bool Update(const UpdateContext&) override
        {
            if (offscreen_ == nullptr)
                return Fail("There is no off-screen renderer.");
            while (CanWrite())
                Write();
            for (int count = 0; count < 3 && drawn_.size() < Moving && drawn_.size() - written_ < MostPending; ++count)
                Draw();
            return written_ < Total || !Ended();
        }
        void Render(const RenderContext&) override {}
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override
        {
            lentWriter_.reset();
            copiedWriter_.reset();
            drawn_.clear();
            first_ = {};
            picture_.Shutdown();
        }

    private:
        // One frame drawn: its image in the buffer, and the copy of the same frame.
        struct Drawn
        {
            VideoPicture lent;
            std::shared_future<RgbaImage> copy;
        };
        struct First
        {
            VideoPicture lent, copied;
        };

        bool Fail(const std::string& message)
        {
            if (report_.failure.empty())
                report_.failure = message;
            return false;
        }
        void Draw()
        {
            picture_.Place(static_cast<float>(drawn_.size()));
            picture_.Update();
            Drawn drawn;
            drawn.lent = offscreen_->RenderImage(PaddedSize, clear_, [&](const RenderContext& context) {
                picture_.Render(context);
                drawn.copy = context.ReadImage();
            });
            drawn_.push_back(std::move(drawn));
        }
        // Whether the next frame of the file can go to both writers.
        [[nodiscard]] bool CanWrite() const
        {
            if (written_ >= Total || !lentWriter_->TakesFrame() || !copiedWriter_->TakesFrame())
                return false;
            if (written_ >= Moving)
                return true;
            return written_ < drawn_.size() && Ready(drawn_[written_].lent) &&
                drawn_[written_].copy.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        }
        void Write()
        {
            // A file has its sound stream only when sound was given.
            static constexpr std::array<float, SoundPerFrame * 2> Silence{};
            lentWriter_->AddSound(Silence);
            copiedWriter_->AddSound(Silence);
            if (written_ >= Moving)
            {
                lentWriter_->AddFrame(first_.lent);
                copiedWriter_->AddFrame(first_.copied);
                ++written_;
                return;
            }
            Drawn drawn = std::exchange(drawn_[written_], {});
            const FrameImage& lent = drawn.lent.get();
            const RgbaImage& copy = drawn.copy.get();
            if (lent.RowBytes() <= lent.Width() * 4)
                static_cast<void>(Fail("The compared size must have padded rows."));
            if (Copy(lent).pixels != copy.pixels)
                static_cast<void>(Fail("Frame " + std::to_string(written_) + " differs from its copy."));
            if (lent.Width() != copy.width || lent.Height() != copy.height)
                static_cast<void>(Fail("A frame image must have the size of its copy."));
            const VideoPicture copied = Own(copy);
            if (written_ == 0)
                first_ = {drawn.lent, copied};
            if (written_ < Mixed)
            {
                const float share = static_cast<float>(written_) / Mixed;
                lentWriter_->AddMixedFrame(first_.lent, std::move(drawn.lent), share);
                copiedWriter_->AddMixedFrame(first_.copied, copied, share);
            }
            else
            {
                lentWriter_->AddFrame(std::move(drawn.lent));
                copiedWriter_->AddFrame(copied);
            }
            ++written_;
        }
        // After the last frame: both files end, and nothing keeps a buffer.
        [[nodiscard]] bool Ended()
        {
            if (!std::exchange(ended_, true))
            {
                lentWriter_->End();
                copiedWriter_->End();
                offscreen_->Finish();
                first_ = {};
            }
            if (!lentWriter_->Result() || !copiedWriter_->Result())
                return false;
            report_.lent = lentWriter_->Result();
            report_.copied = copiedWriter_->Result();
            lentWriter_.reset();
            copiedWriter_.reset();
            report_.atEnd = offscreen_->ImageBuffers();
            return true;
        }

        SameContentReport& report_;
        const std::filesystem::path lentPath_, copiedPath_;
        IOffscreenRenderer* offscreen_{};
        ClearColor clear_;
        Picture picture_;
        std::vector<Drawn> drawn_;
        First first_;
        std::size_t written_{};
        bool ended_{};
        // Declared last: they stop the files before the pictures go.
        std::optional<VideoFileWriter> lentWriter_, copiedWriter_;
    };

    void VideoFromBuffersIsTheSame(const TemporaryFolder& folder)
    {
        const auto lentPath = folder.File("lent.mp4"), copiedPath = folder.File("copied.mp4");
        SameContentReport report;
        GraphicsDiagnostics diagnostics;
        const auto run = [&] {
            return RunWithGraphicsDiagnostics(std::make_unique<SameContentClient>(report, lentPath, copiedPath), diagnostics);
        };
        Require(RunOnOwnThread(run) == 0,
                "The run of the two videos failed: " + report.failure);
        RequireNoMessages(diagnostics);
        Require(report.failure.empty(), report.failure);
        Require(report.lent && report.lent->outcome == VideoFileOutcome::Saved, "The video of the frame images must be saved.");
        Require(report.copied && report.copied->outcome == VideoFileOutcome::Saved, "The video of the copies must be saved.");
        Require(report.atEnd.held == 0 && report.atEnd.idle == 0, "A finished video must keep no buffer, not " +
            std::to_string(report.atEnd.held) + " held and " + std::to_string(report.atEnd.idle) + " idle.");
        const ComApartment apartment(COINIT_MULTITHREADED);
        Check(MFStartup(MF_VERSION), "MFStartup");
        const VideoContent lent = ReadVideo(lentPath), copied = ReadVideo(copiedPath);
        static_cast<void>(MFShutdown());
        Require(lent.frameTimes.size() == SameContentClient::Total, "The video must keep every frame, not " + std::to_string(lent.frameTimes.size()));
        Require(lent.width == copied.width && lent.height == copied.height, "The two videos must have one size.");
        Require(lent.frameTimes == copied.frameTimes, "The two videos must show their frames at the same times.");
        const std::vector<char> lentMedia = MediaData(lentPath), copiedMedia = MediaData(copiedPath);
        Require(lentMedia.size() > 10'000, "The compared video must not be empty.");
        Require(lentMedia == copiedMedia, "A video of frame images must be encoded as one made of copies of the same frames.");
        std::cout << SameContentClient::Total << " frames are encoded the same from buffers and from copies (" << lentMedia.size()
                  << " bytes).\n";
    }

    struct CancelReport
    {
        std::string failure;
        std::uint64_t made{};
        int rounds{};
    };

    // Files that stop in the middle: cancelled, let go, or failing because their folder cannot be made, each while
    // some pictures wait in the writer and others are still drawn. No round may leave a buffer behind.
    class CancelClient final : public IGameClient
    {
    public:
        static constexpr int Rounds = 30;
        static constexpr WindowResolution Size{320, 180};

        CancelClient(CancelReport& report, std::filesystem::path file, std::filesystem::path nowhere)
            : report_(report), file_(std::move(file)), nowhere_(std::move(nowhere))
        {
        }
        EngineConfig GetEngineConfig() const override { return HiddenWindow(); }
        void Initialize(const EngineServices& services) override { offscreen_ = services.offscreen; }
        bool Update(const UpdateContext&) override
        {
            if (offscreen_ == nullptr)
                return false;
            if (!writer_)
                writer_.emplace(VideoFileSettings{round_ % 5 == 4 ? nowhere_ : file_, Size});
            while (!pending_.empty() && writer_->TakesFrame() && Ready(pending_.front().picture))
            {
                writer_->AddFrame(std::move(pending_.front().picture));
                pending_.pop_front();
            }
            const unsigned wanted = static_cast<unsigned>(round_) * 2 + 1;
            for (int count = 0; count < 4 && drawn_ < wanted && pending_.size() < MostPending && writer_->TakesFrame(); ++count)
                pending_.push_back(DrawPlain(*offscreen_, Size, drawn_++));
            if (drawn_ == wanted)
                EndRound();
            return round_ < Rounds;
        }
        void Render(const RenderContext&) override {}
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override
        {
            writer_.reset();
            pending_.clear();
        }

    private:
        void EndRound()
        {
            if (round_ % 2 == 0)
                writer_->Cancel();
            // Either order: the pictures still drawn go before the file or after it.
            if (round_ % 3 == 0)
                pending_.clear();
            writer_.reset();
            pending_.clear();
            offscreen_->Finish();
            const OffscreenImageBuffers buffers = offscreen_->ImageBuffers();
            if ((buffers.held != 0 || buffers.idle != 0) && report_.failure.empty())
                report_.failure = "Round " + std::to_string(round_) + " left " + std::to_string(buffers.held) + " buffers held and " +
                    std::to_string(buffers.idle) + " idle.";
            report_.made = buffers.made;
            report_.rounds = ++round_;
            drawn_ = 0;
        }

        CancelReport& report_;
        const std::filesystem::path file_, nowhere_;
        IOffscreenRenderer* offscreen_{};
        std::deque<Shown> pending_;
        int round_{};
        unsigned drawn_{};
        // Declared last: it stops the file before the pictures go.
        std::optional<VideoFileWriter> writer_;
    };

    void StoppedFilesLeaveNoBuffer(const TemporaryFolder& folder)
    {
        const std::size_t before = folder.Files();
        CancelReport report;
        GraphicsDiagnostics diagnostics;
        const auto run = [&] {
            return RunWithGraphicsDiagnostics(
                std::make_unique<CancelClient>(report, folder.File("stopped.mp4"), BelowThisProgram()), diagnostics);
        };
        Require(RunOnOwnThread(run) == 0,
                "The run of stopped files failed.");
        RequireNoMessages(diagnostics);
        Require(report.failure.empty(), report.failure);
        Require(report.rounds == CancelClient::Rounds, "Every round must end.");
        Require(folder.Files() == before, "A stopped file must leave nothing behind.");
        std::cout << CancelClient::Rounds << " stopped files left no buffer (" << report.made << " made).\n";
    }

    struct LossReport
    {
        std::string failure;
        bool lost{};
        unsigned keptRead{}, handedOver{}, cancelled{};
    };

    class LossSink final : public IEngineDiagnosticSink
    {
    public:
        explicit LossSink(LossReport& report) noexcept : report_(report) {}
        void OnEngineRecord(std::string_view) noexcept override {}
        void OnGraphicsDeviceLost(const GraphicsDeviceLossReport&) noexcept override { report_.lost = true; }
        FatalErrorPresentation OnFatalError(std::string_view) noexcept override { return FatalErrorPresentation::Handled; }
        void OnMainLoopStalled(const MainLoopStallReport&) noexcept override {}
        void OnMainLoopResumed(double) noexcept override {}

    private:
        LossReport& report_;
    };

    // The device is removed while pictures are held, read on another thread and still drawn. The completed ones
    // stay readable; the ones the GPU never finished are cancelled.
    class LossClient final : public IGameClient
    {
    public:
        LossClient(LossReport& report, LossSink& sink) : report_(report), sink_(sink) {}
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config = HiddenWindow();
            config.renderRateOverrideHz = 240.0;
            config.diagnostics.sink = &sink_;
            config.diagnostics.removeGraphicsDeviceAfterRenderedFrames = 40;
            return config;
        }
        void Initialize(const EngineServices& services) override { offscreen_ = services.offscreen; }
        bool Update(const UpdateContext& context) override
        {
            if (offscreen_ == nullptr)
                return false;
            HandOver();
            for (int count = 0; count < 2 && pending_.size() < MostPending && reader_.HasRoom(); ++count)
                pending_.push_back(DrawPlain(*offscreen_, PaddedSize, drawn_++));
            return context.totalSeconds < 20.0;
        }
        void Render(const RenderContext&) override {}
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override
        {
            try
            {
                HandOver();
                for (const Shown& shown : kept_)
                    Count(Shows(shown.picture.get(), ColorOf(shown.frame)), shown.frame);
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                while (!reader_.Idle() && std::chrono::steady_clock::now() < until)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                if (!reader_.Idle())
                    report_.failure = "The reader did not finish after the device was lost.";
                if (report_.failure.empty())
                    report_.failure = reader_.Failure();
            }
            catch (const std::exception& error)
            {
                report_.failure = error.what();
            }
            kept_.clear();
            pending_.clear();
        }

    private:
        void Count(const bool right, const unsigned frame)
        {
            ++report_.keptRead;
            if (!right && report_.failure.empty())
                report_.failure = "Frame " + std::to_string(frame) + " was not readable after the device was lost.";
        }
        // Hands the completed pictures to the reader; one whose frame was lost is cancelled and only counted.
        void HandOver()
        {
            while (!pending_.empty() && reader_.HasRoom() && Ready(pending_.front().picture))
            {
                Shown shown = std::move(pending_.front());
                pending_.pop_front();
                try
                {
                    static_cast<void>(shown.picture.get());
                }
                catch (const std::exception&)
                {
                    ++report_.cancelled;
                    continue;
                }
                if (shown.frame % 4 == 0 && kept_.size() < 6)
                    kept_.push_back(shown);
                reader_.Add(std::move(shown));
                ++report_.handedOver;
            }
        }

        LossReport& report_;
        LossSink& sink_;
        IOffscreenRenderer* offscreen_{};
        std::deque<Shown> pending_;
        std::vector<Shown> kept_;
        unsigned drawn_{};
        // Declared last: its thread is joined before the pictures above go.
        LateReader reader_;
    };

    void HeldImagesOutliveALostDevice()
    {
        LossReport report;
        LossSink sink(report);
        const int result = RunOnOwnThread([&] { return Run(std::make_unique<LossClient>(report, sink)); });
        Require(report.lost && result != 0, "The device must be lost in this run.");
        Require(report.failure.empty(), report.failure);
        Require(report.keptRead > 0 && report.handedOver > report.keptRead, "Pictures must be held when the device is lost.");
        std::cout << "After the device was lost " << report.keptRead << " held pictures were read; " << report.handedOver
                  << " were read on the other thread, " << report.cancelled << " cancelled.\n";
    }

    struct IdleReport
    {
        // After many pictures went at once, after the next frame, and after Finish.
        OffscreenImageBuffers dropped, drawn, finished;
        bool ended{};
    };

    // More pictures than the engine keeps idle buffers are held and let go at once.
    class IdleClient final : public IGameClient
    {
    public:
        static constexpr std::uint32_t Pictures = IOffscreenRenderer::MaxIdleImageBuffers * 2 + 8;

        explicit IdleClient(IdleReport& report) : report_(report) {}
        EngineConfig GetEngineConfig() const override { return HiddenWindow(); }
        void Initialize(const EngineServices& services) override { offscreen_ = services.offscreen; }
        bool Update(const UpdateContext&) override
        {
            if (offscreen_ == nullptr)
                return false;
            while (pictures_.size() < Pictures)
                pictures_.push_back(DrawPlain(*offscreen_, PaddedSize, static_cast<unsigned>(pictures_.size())));
            // The window's frames complete the last ones.
            if (!std::ranges::all_of(pictures_, [](const Shown& shown) { return Ready(shown.picture); }))
                return true;
            pictures_.clear();
            report_.dropped = offscreen_->ImageBuffers();
            Shown next = DrawPlain(*offscreen_, PaddedSize, Pictures);
            report_.drawn = offscreen_->ImageBuffers();
            offscreen_->Finish();
            next = {};
            report_.finished = offscreen_->ImageBuffers();
            report_.ended = true;
            return false;
        }
        void Render(const RenderContext&) override {}
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override { pictures_.clear(); }

    private:
        IdleReport& report_;
        IOffscreenRenderer* offscreen_{};
        std::vector<Shown> pictures_;
    };

    void IdleBuffersHaveALimit()
    {
        IdleReport report;
        GraphicsDiagnostics diagnostics;
        Require(RunOnOwnThread([&] { return RunWithGraphicsDiagnostics(std::make_unique<IdleClient>(report), diagnostics); }) == 0,
                "The run of idle buffers failed.");
        RequireNoMessages(diagnostics);
        constexpr std::uint32_t Most = IOffscreenRenderer::MaxIdleImageBuffers;
        Require(report.ended && report.dropped.made == IdleClient::Pictures, "Every held picture needs a buffer of its own.");
        Require(report.dropped.held == 0 && report.dropped.idle == Most, "Only the limit of buffers stays idle, not " +
            std::to_string(report.dropped.idle));
        Require(report.drawn.made == IdleClient::Pictures && report.drawn.idle == Most - 1 && report.drawn.held == 1,
                "The next frame must take an idle buffer.");
        Require(report.finished.held == 0 && report.finished.idle == 0, "Finish must release the idle buffers.");
    }

    void FrameImagesWork()
    {
        FrameImageBuffersAreUsedAgain();
        IdleBuffersHaveALimit();
        {
            const TemporaryFolder folder;
            VideoFromBuffersIsTheSame(folder);
            StoppedFilesLeaveNoBuffer(folder);
        }
        HeldImagesOutliveALostDevice();
    }

    // Fifteen bytes for four pixels.
    void MakeAFrameImageOfTooFewBytes()
    {
        static_cast<void>(FrameImage(RgbaImage{2, 2, std::vector<std::uint8_t>(15)}));
    }

    void VideoFilesWork(const char* const kept)
    {
        const ComApartment apartment(COINIT_MULTITHREADED);
        Check(MFStartup(MF_VERSION), "MFStartup");
        {
            const TemporaryFolder folder;
            // One size in each of the two colour standards.
            PicturesAndSoundStayTogether(folder, {641, 361}, nullptr);
            PicturesAndSoundStayTogether(folder, {1281, 721}, kept);
            FilesAreKeptWhole(folder);
            FailedFileGivesRoom(folder);
            WindowSizesAreTaken(folder);
            Require(BreaksContract("video-sound-partial-frame"), "Sound that is not whole stereo frames must break the contract.");
            Require(BreaksContract("frame-image-pixel-count"), "A frame image with too few bytes must break the contract.");
        }
        static_cast<void>(MFShutdown());
    }
}

std::span<const ContractCase> VideoContractCases()
{
    static const std::array<ContractCase, 2> cases{{
        {"video-sound-partial-frame", "The sound of a video needs whole stereo frames.", [] { AddHalfASoundFrame(); }},
        {"frame-image-pixel-count", "A frame image needs four bytes for every pixel.", [] { MakeAFrameImageOfTooFewBytes(); }},
    }};
    return cases;
}

int TestOffscreenFrames()
{
    const int frames = Report("Off-screen frames", OffscreenFramesMatchTheWindow);
    const int images = Report("Frame images", FrameImagesWork);
    return frames != 0 || images != 0 ? 1 : 0;
}

int TestOfflineAudio()
{
    return Report("Offline audio", []
    {
        for (const TestedBackend& backend : TestedBackends)
            OfflineSoundIsExact(backend);
    });
}

int TestVideoFiles(const char* const kept)
{
    return Report("Video files", [kept] { VideoFilesWork(kept); });
}
