#include "PcmDecoders.h"
#include <Windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>
#include <string>

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")

namespace PhantomCore
{
namespace
{
    // Why Media Foundation failed, or nothing when it succeeded.
    [[nodiscard]] std::optional<std::string> Failed(const HRESULT result)
    {
        if (FAILED(result))
            return "PCM decoding failed (Media Foundation): " + std::to_string(result);
        return std::nullopt;
    }
    // Media Foundation counts MFStartup calls: the call that starts it from zero creates its work queues, and the
    // last MFShutdown tears them down, leaving thread pool handles behind each time. One reference taken after the
    // first decode's own and held until process exit turns every later decode's pair into a count change.
    class MediaPlatformReference
    {
    public:
        // Best effort: without the held reference decoding still works, starting and stopping per decode.
        static void Hold() noexcept
        {
            static const MediaPlatformReference reference;
        }
        // Runs at process exit (static destruction, after the engine's main-thread apartment has ended and its
        // decode workers have finished). Like each decode's own MFShutdown, it runs inside the multithreaded
        // apartment.
        ~MediaPlatformReference()
        {
            if (!held_)
                return;
            const auto com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            MFShutdown();
            if (SUCCEEDED(com))
                CoUninitialize();
        }
        MediaPlatformReference(const MediaPlatformReference&) = delete;
        MediaPlatformReference& operator=(const MediaPlatformReference&) = delete;

    private:
        MediaPlatformReference() noexcept : held_(SUCCEEDED(MFStartup(MF_VERSION))) {}
        bool held_{};
    };
    // COM and Media Foundation on this thread for one decode, ended as it goes. Failure says why they did not start.
    class MediaRuntime
    {
    public:
        MediaRuntime()
        {
            const auto com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            ownsCom_ = SUCCEEDED(com);
            // A thread already in another apartment model still runs Media Foundation.
            if (com != RPC_E_CHANGED_MODE)
                failure_ = Failed(com);
            if (failure_)
                return;
            failure_ = Failed(MFStartup(MF_VERSION));
            started_ = !failure_;
            // Each decode keeps its own reference as well, so one still running at process exit outlives the held
            // reference's MFShutdown.
            if (started_)
                MediaPlatformReference::Hold();
        }
        ~MediaRuntime()
        {
            if (started_)
                MFShutdown();
            if (ownsCom_)
                CoUninitialize();
        }
        MediaRuntime(const MediaRuntime&) = delete;
        MediaRuntime& operator=(const MediaRuntime&) = delete;

        [[nodiscard]] const std::optional<std::string>& Failure() const noexcept { return failure_; }

    private:
        bool ownsCom_{}, started_{};
        std::optional<std::string> failure_;
    };
    // Locks a buffer for one scope.
    class LockedBuffer
    {
    public:
        explicit LockedBuffer(IMFMediaBuffer& source) : buffer_(source)
        {
            BYTE* data{};
            DWORD length{};
            result_ = buffer_.Lock(&data, nullptr, &length);
            if (SUCCEEDED(result_))
                bytes_ = {reinterpret_cast<const std::byte*>(data), length};
        }
        ~LockedBuffer()
        {
            if (SUCCEEDED(result_))
                static_cast<void>(buffer_.Unlock());
        }
        LockedBuffer(const LockedBuffer&) = delete;
        LockedBuffer& operator=(const LockedBuffer&) = delete;

        [[nodiscard]] HRESULT Result() const noexcept { return result_; }
        // The buffer's current bytes, valid while this lock lives; empty when the lock failed.
        [[nodiscard]] std::span<const std::byte> Bytes() const noexcept { return bytes_; }

    private:
        IMFMediaBuffer& buffer_;
        HRESULT result_{};
        std::span<const std::byte> bytes_;
    };
}

std::optional<std::string> DecodeMediaFoundation(const std::filesystem::path& path, const std::stop_token stop,
                                                 const AudioPcmConsumer& consume)
{
    const MediaRuntime runtime;
    if (runtime.Failure())
        return runtime.Failure();
    using Microsoft::WRL::ComPtr;
    constexpr DWORD stream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
    ComPtr<IMFSourceReader> reader;
    if (auto failed = Failed(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &reader)))
        return failed;
    if (auto failed = Failed(reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE)))
        return failed;
    if (auto failed = Failed(reader->SetStreamSelection(stream, TRUE)))
        return failed;
    ComPtr<IMFMediaType> type;
    if (auto failed = Failed(MFCreateMediaType(&type)))
        return failed;
    if (auto failed = Failed(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio)))
        return failed;
    if (auto failed = Failed(type->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float)))
        return failed;
    if (auto failed = Failed(reader->SetCurrentMediaType(stream, nullptr, type.Get())))
        return failed;
    type.Reset();
    if (auto failed = Failed(reader->GetCurrentMediaType(stream, &type)))
        return failed;
    const auto channels = MFGetAttributeUINT32(type.Get(), MF_MT_AUDIO_NUM_CHANNELS, 0);
    const auto rate = MFGetAttributeUINT32(type.Get(), MF_MT_AUDIO_SAMPLES_PER_SECOND, 0);
    if (channels == 0 || channels > 32 || rate == 0)
        return "PCM decoding returned an invalid format.";
    consume(channels, rate, {});

    while (!stop.stop_requested())
    {
        DWORD flags{};
        ComPtr<IMFSample> sample;
        if (auto failed = Failed(reader->ReadSample(stream, 0, nullptr, &flags, nullptr, &sample)))
            return failed;
        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)
            return "Changing PCM formats are not supported.";
        if (sample)
        {
            ComPtr<IMFMediaBuffer> buffer;
            if (auto failed = Failed(sample->ConvertToContiguousBuffer(&buffer)))
                return failed;
            const LockedBuffer locked(*buffer.Get());
            if (auto failed = Failed(locked.Result()))
                return failed;
            const std::span<const std::byte> bytes = locked.Bytes();
            if (bytes.size() % (sizeof(float) * channels) != 0)
                return "PCM decoding returned an incomplete sample frame.";
            auto samples = std::span{reinterpret_cast<const float*>(bytes.data()), bytes.size() / sizeof(float)};
            while (!samples.empty() && !stop.stop_requested())
            {
                const auto count = std::min(samples.size(), std::size_t{4096} * channels);
                consume(channels, rate, samples.first(count));
                samples = samples.subspan(count);
            }
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM)
            break;
    }
    return std::nullopt;
}

} // namespace PhantomCore
