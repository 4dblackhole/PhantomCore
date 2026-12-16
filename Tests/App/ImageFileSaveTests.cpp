#include "ImageFileSaveTests.h"
#include "PhantomCore.h"

#include <Windows.h>
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <future>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "windowscodecs.lib")

using namespace PhantomCore;
using Microsoft::WRL::ComPtr;

namespace
{
    constexpr std::array<Color, 3> Colors{{{1, 0, 0, 1}, {0, 1, 0, 1}, {0, 0, 1, 1}}};
    constexpr Color ResizedColor{1, 1, 0, 1};
    constexpr Color BusyColor{0, 1, 1, 1};
    constexpr WindowResolution FirstSize{96, 54};
    constexpr WindowResolution ResizedSize{160, 90};
    // Requests in one frame past the writer's limit.
    constexpr std::uint32_t BusyExtra = 2;
    // A run that does not reach its end in this many frames has stalled.
    constexpr std::uint64_t FrameLimit = 20000;

    void Require(const bool condition, const std::string& message)
    {
        if (!condition)
            throw std::runtime_error(message);
    }

    [[nodiscard]] std::filesystem::path TestFolder(const wchar_t* const name)
    {
        auto folder = std::filesystem::temp_directory_path() /
                      (std::wstring(name) + std::to_wstring(GetCurrentProcessId()));
        std::error_code ignored;
        std::filesystem::remove_all(folder, ignored);
        std::filesystem::create_directories(folder);
        return folder;
    }

    // A PNG read back through WIC as tightly packed RGBA rows.
    [[nodiscard]] std::optional<RgbaImage> ReadPng(const std::filesystem::path& path)
    {
        const HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const struct Apartment
        {
            bool entered{};
            ~Apartment()
            {
                if (entered)
                    CoUninitialize();
            }
        } guard{SUCCEEDED(apartment)};
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICFormatConverter> converter;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory2, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(factory.GetAddressOf()))))
            return std::nullopt;
        if (FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                      WICDecodeMetadataCacheOnLoad, decoder.GetAddressOf())))
            return std::nullopt;
        if (FAILED(decoder->GetFrame(0, frame.GetAddressOf())) ||
            FAILED(factory->CreateFormatConverter(converter.GetAddressOf())))
            return std::nullopt;
        if (FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone,
                                         nullptr, 0, WICBitmapPaletteTypeCustom)))
            return std::nullopt;
        RgbaImage image;
        if (FAILED(converter->GetSize(&image.width, &image.height)))
            return std::nullopt;
        image.pixels.resize(static_cast<std::size_t>(image.width) * image.height * 4);
        const UINT stride = image.width * 4;
        if (FAILED(converter->CopyPixels(nullptr, stride, static_cast<UINT>(image.pixels.size()), image.pixels.data())))
            return std::nullopt;
        return image;
    }

    void RequireFile(const std::filesystem::path& path, const WindowResolution size, const Color color)
    {
        const auto image = ReadPng(path);
        Require(image.has_value(), "A saved frame image does not decode: " + path.string());
        Require(image->width == size.width && image->height == size.height,
                "A saved frame image has another size than its frame: " + path.string());
        const std::array<std::uint8_t, 4> expected{static_cast<std::uint8_t>(color.red * 255),
                                                   static_cast<std::uint8_t>(color.green * 255),
                                                   static_cast<std::uint8_t>(color.blue * 255), 255};
        for (std::size_t at = 0; at < image->pixels.size(); ++at)
            Require(image->pixels[at] == expected[at % 4], "A saved frame image has other pixels: " + path.string());
    }

    [[nodiscard]] bool NoTemporaryFile(const std::filesystem::path& folder)
    {
        return std::ranges::none_of(std::filesystem::directory_iterator(folder),
                                    [](const auto& entry) { return entry.path().extension() == L".tmp"; });
    }

    // Draws one colour over the whole window.
    class ColorFill final
    {
    public:
        ColorFill()
        {
            panel_ = CreatePanel(canvas_.Root(), {-4000, -4000, 8000, 8000}).GetComponent<SpriteVisualComponent>();
        }
        void Draw(const RenderContext& context, const Color color)
        {
            canvas_.SetViewportSize({static_cast<float>(context.width), static_cast<float>(context.height)});
            panel_->SetTint(color);
            context.visual2DRendering->SubmitScreen(canvas_, context);
        }

    private:
        Visual2DCanvas canvas_{{static_cast<float>(FirstSize.width), static_cast<float>(FirstSize.height)}};
        SpriteVisualComponent* panel_{}; // A node of canvas_, which owns it.
    };

    struct SaveRecord final
    {
        std::shared_ptr<const ImageFileSave> save; // Shared with the engine's writer thread.
        std::filesystem::path path;
        WindowResolution size;
        Color color;
        bool expectSaved{true};
    };

    // Saves each colour after the last save finished, resizes and saves again, then asks for more files in one frame
    // than the writer takes.
    class SaveClient final : public IGameClient
    {
    public:
        SaveClient(std::filesystem::path folder, std::vector<SaveRecord>& records)
            : folder_(std::move(folder)), records_(records)
        {
        }
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.windowWidth = FirstSize.width;
            config.windowHeight = FirstSize.height;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            config.autoExitAfterRenderedFrames = FrameLimit;
            return config;
        }
        void Initialize(const EngineServices& services) override { window_ = services.windowControl; }
        bool Update(const UpdateContext&) override
        {
            const bool waiting = std::ranges::any_of(records_, [](const auto& record) { return !record.save->Finished(); });
            ready_ = !waiting;
            if (!ready_ || step_ != Colors.size() || resized_)
                return step_ <= Colors.size() + 1;
            Require(window_ != nullptr, "The test has no window to resize.");
            const auto refused = window_->SetClientSize(ResizedSize);
            Require(!refused, "The test window was not resized: " + refused.value_or(std::string{}));
            resized_ = true;
            return true;
        }
        void Render(const RenderContext& context) override
        {
            const WindowResolution size{context.width, context.height};
            const Color color = step_ < Colors.size() ? Colors[step_] : step_ == Colors.size() ? ResizedColor : BusyColor;
            fill_.Draw(context, color);
            const bool resizePending = step_ == Colors.size() && size != ResizedSize;
            if (!ready_ || resizePending || step_ > Colors.size() + 1)
                return;
            if (step_ <= Colors.size())
                Save(context, L"frame" + std::to_wstring(step_) + L".png", size, color, true);
            else
                SaveBeyondLimit(context, size, color);
            ready_ = false;
            ++step_;
        }
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override {}

    private:
        void Save(const RenderContext& context, const std::wstring& name, const WindowResolution size,
                  const Color color, const bool expectSaved)
        {
            records_.push_back({context.SaveImageFile(folder_ / name), folder_ / name, size, color, expectSaved});
        }
        void SaveBeyondLimit(const RenderContext& context, const WindowResolution size, const Color color)
        {
            for (std::uint32_t index = 0; index < MaxPendingFrameImageFiles + BusyExtra; ++index)
            {
                const bool accepted = index < MaxPendingFrameImageFiles;
                Save(context, L"busy" + std::to_wstring(index) + L".png", size, color, accepted);
                const auto& save = *records_.back().save;
                Require(save.Finished() != accepted, "A save within the limit finished at once, or one past it did not.");
                Require(accepted || save.Result().outcome == ImageFileOutcome::Busy, "A save past the limit is not Busy.");
            }
        }

        const std::filesystem::path folder_;
        std::vector<SaveRecord>& records_;
        IWindowControl* window_{}; // The engine's, for the run.
        ColorFill fill_;
        std::size_t step_{};
        bool ready_{};
        bool resized_{};
    };

    // Frames a lost device leaves behind: the engine removes the device after DeviceLostAfterFrames; the frames still
    // in the ring then and the ones after ask for a file and an image. Fence waits end as if the GPU had finished, so
    // none of them may be saved or read.
    constexpr std::uint64_t DeviceLostAfterFrames = 6;
    // The renderer's frame ring (FrameCount in the internal Renderer/FrameResources.h): a frame's requests complete
    // when its slot is reused this many frames later, or at the full GPU wait.
    constexpr std::uint64_t FramesInFlight = 2;
    struct DeviceLostRecord final
    {
        std::vector<std::shared_ptr<const ImageFileSave>> saves; // Shared with the engine's writer thread.
        std::vector<std::filesystem::path> paths;
        std::vector<std::shared_future<RgbaImage>> images;
    };
    class DeviceLostClient final : public IGameClient
    {
    public:
        DeviceLostClient(std::filesystem::path folder, DeviceLostRecord& record)
            : folder_(std::move(folder)), record_(record)
        {
        }
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.windowWidth = FirstSize.width;
            config.windowHeight = FirstSize.height;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            config.diagnostics.removeGraphicsDeviceAfterRenderedFrames = DeviceLostAfterFrames;
            config.autoExitAfterRenderedFrames = FrameLimit;
            return config;
        }
        void Initialize(const EngineServices&) override {}
        bool Update(const UpdateContext&) override { return true; }
        void Render(const RenderContext& context) override
        {
            fill_.Draw(context, Colors[frame_ % Colors.size()]);
            // Only the frames still in the ring when the device goes, and the ones after, ask: at most
            // FramesInFlight + 1 saves are pending, below the writer's limit, so none ends Busy however slow it is.
            if (frame_++ + FramesInFlight < DeviceLostAfterFrames)
                return;
            // The image first: after the loss it cannot make its buffer and throws (the frame fails), and then the
            // frame records nothing.
            auto image = context.ReadImage();
            const auto path = folder_ / (L"lost" + std::to_wstring(frame_) + L".png");
            record_.saves.push_back(context.SaveImageFile(path));
            record_.paths.push_back(path);
            record_.images.push_back(std::move(image));
        }
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override {}

    private:
        const std::filesystem::path folder_;
        DeviceLostRecord& record_;
        ColorFill fill_;
        std::uint64_t frame_{};
    };

    // After the run: a saved file exists and decodes, anything else left no file, and the frames still in flight
    // when the device was lost ended Cancelled (their images report failure).
    void RequireDeviceLostOutcomes(const DeviceLostRecord& record, const std::filesystem::path& folder)
    {
        // The last FramesInFlight frames before the loss, and the one after it when its requests could still be made.
        Require(record.saves.size() >= FramesInFlight, "The device-lost run did not draw its frames.");
        Require(record.images.size() == record.saves.size(), "Every recorded frame has its image request.");
        std::string outcomes;
        for (const auto& save : record.saves)
            outcomes += std::to_string(static_cast<int>(save->Result().outcome)) + ' ';
        for (std::size_t index = 0; index < record.saves.size(); ++index)
        {
            Require(record.saves.at(index)->Finished(), "A save had not finished when the device-lost run returned.");
            Require(!std::filesystem::exists(record.paths.at(index)), "A frame completed after the loss left a file.");
            // They complete only through the lost device's fence, so none of them may be saved or read.
            const auto outcome = record.saves.at(index)->Result().outcome;
            Require(outcome == ImageFileOutcome::Cancelled,
                    "Save " + std::to_string(index) + " completed after the loss must end Cancelled (outcomes: " +
                        outcomes + ").");
            Require(record.images.at(index).wait_for(std::chrono::seconds(0)) == std::future_status::ready,
                    "Image " + std::to_string(index) + " had not completed when the device-lost run returned.");
            bool imageFailed = false;
            try { (void)record.images.at(index).get(); }
            catch (const std::exception&) { imageFailed = true; }
            Require(imageFailed, "Image " + std::to_string(index) + " completed after the loss must report failure.");
        }
        Require(NoTemporaryFile(folder), "A device-lost save left a temporary file.");
    }

    // Asks for a file and then fails the frame before it is submitted.
    class CancelClient final : public IGameClient
    {
    public:
        CancelClient(std::filesystem::path path, std::shared_ptr<const ImageFileSave>& save)
            : path_(std::move(path)), save_(save)
        {
        }
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.windowWidth = FirstSize.width;
            config.windowHeight = FirstSize.height;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            config.autoExitAfterRenderedFrames = 2;
            return config;
        }
        void Initialize(const EngineServices&) override {}
        bool Update(const UpdateContext&) override { return true; }
        void Render(const RenderContext& context) override
        {
            save_ = context.SaveImageFile(path_);
            throw std::runtime_error("Intentional failure after requesting a frame image file.");
        }
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override {}

    private:
        const std::filesystem::path path_;
        std::shared_ptr<const ImageFileSave>& save_;
    };

    [[nodiscard]] int RunOnOwnThread(const std::function<int()>& run)
    {
        // A dedicated thread starts with a fresh Win32 message queue.
        std::packaged_task<int()> task(run);
        auto exitCode = task.get_future();
        std::jthread(std::move(task)).join();
        return exitCode.get();
    }

    // What one timing run saw: render loop intervals and the frames that asked for an image.
    struct TimingRecord final
    {
        WindowResolution size;
        std::vector<double> intervals;
        std::vector<std::uint64_t> trialFrames;
        std::vector<std::shared_ptr<const ImageFileSave>> saves; // Shared with the engine's writer thread.
        std::vector<std::shared_future<RgbaImage>> images;
    };

    constexpr std::uint64_t WarmUpFrames = 60;
    constexpr std::uint64_t TrialSpacing = 40;
    constexpr std::uint64_t Trials = 10;
    // Frames after a request in which its cost can land (the request, the frame ring's slot reuse, one more).
    constexpr std::uint64_t TrialWindow = 5;
    // Unlimited frames are short; a timing run that does not end in this many has stalled.
    constexpr std::uint64_t TimingFrameLimit = 5'000'000;

    // Render loop intervals around frame image requests, for MeasureFrameImageStall.
    class TimingClient final : public IGameClient
    {
    public:
        TimingClient(const WindowResolution size, const bool saveFile, std::filesystem::path folder,
                     TimingRecord& record)
            : size_(size), saveFile_(saveFile), folder_(std::move(folder)), record_(record)
        {
        }
        EngineConfig GetEngineConfig() const override
        {
            EngineConfig config;
            config.showWindow = false;
            config.windowWidth = size_.width;
            config.windowHeight = size_.height;
            config.renderRateMode = RenderRateMode::Unlimited;
            config.audio.preferredBackend = AudioOutputBackend::NoSound;
            config.autoExitAfterRenderedFrames = TimingFrameLimit;
            return config;
        }
        void Initialize(const EngineServices&) override {}
        // Ends once every trial has completed and a spacing of frames has followed the last.
        bool Update(const UpdateContext&) override
        {
            if (record_.trialFrames.size() < Trials || !LastDone())
                return true;
            return frame_ < record_.trialFrames.back() + TrialSpacing;
        }
        void Render(const RenderContext& context) override
        {
            const auto now = std::chrono::steady_clock::now();
            if (frame_ > 0)
                record_.intervals.push_back(std::chrono::duration<double, std::milli>(now - last_).count());
            last_ = now;
            record_.size = {context.width, context.height};
            fill_.Draw(context, Colors[frame_ % Colors.size()]);
            // A request waits for the last one to complete, so the writer's limit (Busy) is never reached.
            const bool spaced = record_.trialFrames.empty() || frame_ >= record_.trialFrames.back() + TrialSpacing;
            const bool trial = frame_ >= WarmUpFrames && spaced && LastDone();
            if (trial && record_.trialFrames.size() < Trials)
            {
                record_.trialFrames.push_back(frame_);
                if (saveFile_)
                    record_.saves.push_back(
                        context.SaveImageFile(folder_ / (L"timing" + std::to_wstring(frame_) + L".png")));
                else
                    record_.images.push_back(context.ReadImage());
            }
            ++frame_;
        }
        void OnResize(std::uint32_t, std::uint32_t) override {}
        void Shutdown() noexcept override {}

    private:
        [[nodiscard]] bool LastDone() const
        {
            if (saveFile_)
                return record_.saves.empty() || record_.saves.back()->Finished();
            return record_.images.empty() ||
                   record_.images.back().wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        }

        const WindowResolution size_;
        const bool saveFile_;
        const std::filesystem::path folder_;
        TimingRecord& record_;
        ColorFill fill_;
        std::uint64_t frame_{};
        std::chrono::steady_clock::time_point last_{};
    };

    [[nodiscard]] double Median(std::vector<double> values)
    {
        if (values.empty())
            return 0;
        std::ranges::sort(values);
        return values[values.size() / 2];
    }

    // Interval i is the loop that rendered frame i + 1, so a request at frame f lands in intervals f - 1 .. f + window.
    void Report(const char* const name, const TimingRecord& record)
    {
        const auto nearTrial = [&](const std::size_t index) {
            return std::ranges::any_of(record.trialFrames, [&](const std::uint64_t frame) {
                return index + 1 >= frame && index + 1 <= frame + TrialWindow;
            });
        };
        std::vector<double> baseline;
        for (std::size_t index = WarmUpFrames; index < record.intervals.size(); ++index)
            if (!nearTrial(index))
                baseline.push_back(record.intervals[index]);
        const double median = Median(baseline);
        std::vector<double> costs;
        for (const std::uint64_t frame : record.trialFrames)
        {
            double worst = 0;
            for (std::uint64_t index = frame - 1; index < frame + TrialWindow && index < record.intervals.size(); ++index)
                worst = std::max(worst, record.intervals[index]);
            costs.push_back(std::max(0.0, worst - median));
        }
        const double first = costs.empty() ? 0 : costs.front();
        const std::vector<double> later(costs.begin() + (costs.empty() ? 0 : 1), costs.end());
        const double laterWorst = later.empty() ? 0 : *std::ranges::max_element(later);
        std::printf("| %s | %ux%u | %.2f | %.2f | %.2f | %.2f |\n", name, record.size.width, record.size.height, median,
                    first, Median(later), laterWorst);
    }
} // namespace

int TestImageFileSaves()
{
    try
    {
        bool rejected = false;
        try { (void)RenderContext{}.SaveImageFile("never.png"); }
        catch (const std::logic_error&) { rejected = true; }
        Require(rejected, "An inactive RenderContext must reject frame image file requests.");

        const auto folder = TestFolder(L"PhantomCoreImageFileSaves");
        std::vector<SaveRecord> records;
        Require(RunOnOwnThread([&] { return Run(std::make_unique<SaveClient>(folder, records)); }) == 0,
                "The frame image file run failed.");
        Require(records.size() == Colors.size() + 1 + MaxPendingFrameImageFiles + BusyExtra,
                "The frame image file run did not reach its end.");
        for (const auto& record : records)
        {
            Require(record.save->Finished(), "A frame image file save had not finished when Run returned.");
            const auto& result = record.save->Result();
            Require((result.outcome == ImageFileOutcome::Saved) == record.expectSaved,
                    "A frame image file save has an unexpected outcome (" + std::string(result.step) + ", " + std::to_string(static_cast<std::uint32_t>(result.errorCode)) + ").");
            Require(std::filesystem::exists(record.path) == record.expectSaved,
                    "A saved frame image file is missing, or a Busy one exists.");
            if (record.expectSaved)
                RequireFile(record.path, record.size, record.color);
        }
        Require(NoTemporaryFile(folder), "A temporary frame image file was left behind.");

        std::shared_ptr<const ImageFileSave> cancelled;
        const auto cancelledPath = folder / L"cancelled.png";
        Require(RunOnOwnThread([&] { return Run(std::make_unique<CancelClient>(cancelledPath, cancelled)); }) != 0,
                "The intentional Render exception must fail the engine run.");
        Require(cancelled != nullptr && cancelled->Finished() &&
                    cancelled->Result().outcome == ImageFileOutcome::Cancelled,
                "A save of an unsubmitted frame must end Cancelled by the time Run returns.");
        Require(!std::filesystem::exists(cancelledPath) && NoTemporaryFile(folder),
                "A cancelled save left a file.");

        DeviceLostRecord lost;
        const auto lostFolder = folder / L"lost";
        static_cast<void>(RunOnOwnThread([&] { return Run(std::make_unique<DeviceLostClient>(lostFolder, lost)); }));
        std::filesystem::create_directories(lostFolder);
        RequireDeviceLostOutcomes(lost, lostFolder);
        std::error_code ignored;
        std::filesystem::remove_all(folder, ignored);
        std::cout << "Frame image files: three frames, size change, Busy past the limit, cancellation, a lost device "
                     "and no temporary file passed.\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "Frame image files failed: " << error.what() << '\n';
        return 1;
    }
}

int MeasureFrameImageStall(const unsigned width, const unsigned height)
{
    try
    {
        const auto folder = TestFolder(L"PhantomCoreImageFileTiming");
        std::printf("| API | size | loop median ms | first request extra ms | later median extra ms | later worst extra ms |\n");
        std::printf("| --- | --- | --- | --- | --- | --- |\n");
        TimingRecord read;
        Require(RunOnOwnThread([&] {
                    return Run(std::make_unique<TimingClient>(WindowResolution{width, height}, false, folder, read));
                }) == 0,
                "The ReadImage timing run failed.");
        Require(std::ranges::all_of(read.images, [](const auto& image) {
                    return image.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
                }),
                "A timed ReadImage did not complete.");
        Report("ReadImage", read);
        TimingRecord save;
        Require(RunOnOwnThread([&] {
                    return Run(std::make_unique<TimingClient>(WindowResolution{width, height}, true, folder, save));
                }) == 0,
                "The SaveImageFile timing run failed.");
        Require(std::ranges::all_of(save.saves, [](const auto& file) {
                    return file->Finished() && file->Result().outcome == ImageFileOutcome::Saved;
                }),
                "A timed SaveImageFile was not saved.");
        Report("SaveImageFile", save);
        std::error_code ignored;
        std::filesystem::remove_all(folder, ignored);
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "Frame image timing failed: " << error.what() << '\n';
        return 1;
    }
}
