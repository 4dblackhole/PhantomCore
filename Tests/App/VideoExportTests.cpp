#include "VideoExportTests.h"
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
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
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

    struct OffscreenState
    {
        VideoPicture window, same, other;
        std::vector<VideoPicture> series;
        bool allCompletedByFinish{};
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
            window_.Initialize(services.visual2DRendering, WindowSize);
            same_.Initialize(services.visual2DRendering, WindowSize);
            other_.Initialize(services.visual2DRendering, OtherSize);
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
            state_.same = offscreen_->RenderImage(WindowSize, clear_, draw(same_));
            other_.Update();
            for (int count = 0; count < 4 && state_.series.size() < OffscreenFrames; ++count)
            {
                other_.Place(static_cast<float>(state_.series.size() % 50));
                state_.series.push_back(offscreen_->RenderImage(OtherSize, clear_, draw(other_)));
            }
            if (state_.series.size() < OffscreenFrames || !windowDrawn_)
                return true;
            offscreen_->Finish();
            state_.allCompletedByFinish = Ready(state_.same) && std::ranges::all_of(state_.series, Ready);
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
            window_.Shutdown();
            same_.Shutdown();
            other_.Shutdown();
        }

    private:
        OffscreenState& state_;
        IOffscreenRenderer* offscreen_{};
        ClearColor clear_;
        Picture window_, same_, other_;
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
        const RgbaImage &window = state.window.get(), &same = state.same.get();
        Require(same.width == WindowSize.width && same.height == WindowSize.height, "The off-screen size is wrong.");
        const auto drawn = std::ranges::count_if(window.pixels, [&](const std::uint8_t value) { return value != window.pixels[0]; });
        Require(drawn > 10'000, "The compared picture must not be empty.");
        Require(window.pixels == same.pixels, "An off-screen frame must have the window's pixels.");
        for (std::size_t index = 0; index < state.series.size(); ++index)
        {
            const RgbaImage &image = state.series[index].get(), &first = state.series[index % 50].get();
            Require(image.width == OtherSize.width && image.height == OtherSize.height, "A frame of a series has a wrong size.");
            Require(image.pixels == first.pixels, "The same picture must be drawn the same later in the series.");
        }
        Require(state.series[0].get().pixels != state.series[1].get().pixels, "Each frame must show its own picture.");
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

    void Start(AudioSystem& audio, const AudioConfig& config)
    {
        if (const auto failed = audio.Initialize(config, CreateFmodAudioBackend, CreateFmodAudioClipBackend))
            throw std::runtime_error(*failed);
    }

    [[nodiscard]] std::vector<std::int16_t> Click()
    {
        std::vector<std::int16_t> samples(480);
        for (std::size_t index = 0; index < samples.size(); ++index)
            samples[index] = index % 2 == 0 ? 16'000 : -16'000;
        return samples;
    }

    void OfflineSoundIsExact()
    {
        const TemporaryWave wave("offline", 1, Rate, Click());
        // A heard (here: silent, real-time) system runs beside it, as in the game.
        AudioSystem heard;
        AudioConfig heardConfig;
        heardConfig.preferredBackend = AudioOutputBackend::NoSound;
        Start(heard, heardConfig);
        MixRecord record;
        AudioSystem audio;
        Start(audio, OfflineConfig(record));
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
        std::cout << "10 s mixed in " << seconds << " s.\n";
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
        std::promise<RgbaImage> made;
        made.set_value(std::move(image));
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
        std::promise<RgbaImage> made;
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
        }
        static_cast<void>(MFShutdown());
    }
}

std::span<const ContractCase> VideoContractCases()
{
    static const std::array<ContractCase, 1> cases{{
        {"video-sound-partial-frame", "The sound of a video needs whole stereo frames.", [] { AddHalfASoundFrame(); }},
    }};
    return cases;
}

int TestOffscreenFrames()
{
    return Report("Off-screen frames", OffscreenFramesMatchTheWindow);
}

int TestOfflineAudio()
{
    return Report("Offline audio", OfflineSoundIsExact);
}

int TestVideoFiles(const char* const kept)
{
    return Report("Video files", [kept] { VideoFilesWork(kept); });
}
