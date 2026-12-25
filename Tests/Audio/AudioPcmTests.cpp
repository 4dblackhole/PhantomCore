#include "PhantomCore.h"
#include "AudioResults.h"
#include "AudioPcmTests.h"
#include "TemporaryWave.h"
#include <Windows.h>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>

using namespace PhantomCore;

namespace
{
    void Require(bool value, const std::string& message)
    {
        if (!value)
            throw std::runtime_error(message);
    }
    struct PcmProbe
    {
        std::uint32_t channels{}, rate{};
        std::uint64_t frames{}, attackFrame{UINT64_MAX};
        std::vector<float> samples;
    };
    PcmProbe Probe(const std::filesystem::path& path)
    {
        PcmProbe pcm;
        const auto failed = TryDecodeAudioPcm(path, {}, [&](std::uint32_t channels, std::uint32_t rate,
                                                            std::span<const float> samples)
        {
            Require(channels > 0 && rate > 0 && samples.size() % channels == 0,
                    "Decoder provides complete PCM frames and a source format.");
            Require(samples.size() / channels <= 4096, "Decoder delivers bounded chunks.");
            pcm.channels = channels;
            pcm.rate = rate;
            for (std::size_t i = 0; i < samples.size(); ++i)
                if (pcm.attackFrame == UINT64_MAX && std::abs(samples[i]) > .0316227766F)
                    pcm.attackFrame = pcm.frames + i / channels;
            pcm.frames += samples.size() / channels;
            pcm.samples.insert(pcm.samples.end(), samples.begin(), samples.end());
        });
        Require(!failed, failed.value_or(""));
        return pcm;
    }
    void WaitReady(AudioSystem& audio, AudioClip& clip)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
        while (true)
        {
            audio.Update();
            const auto status = clip.Poll();
            if (const auto* const reason = std::get_if<std::string>(&status))
                throw std::runtime_error(*reason);
            if (std::get<AudioClipLoadState>(status) != AudioClipLoadState::Loading)
                return;
            Require(std::chrono::steady_clock::now() < deadline, "PCM clip loading timed out.");
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
    }
    // Polls until the clip fails; a cancelled clip must never pass through Ready on the way.
    void WaitFailed(AudioSystem& audio, AudioClip& clip, std::string& error)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
        while (true)
        {
            audio.Update();
            const auto status = clip.Poll();
            if (const auto* const reason = std::get_if<std::string>(&status))
            {
                error = *reason;
                return;
            }
            Require(std::get<AudioClipLoadState>(status) == AudioClipLoadState::Loading,
                    "A cancelled clip never becomes Ready or Playing.");
            Require(std::chrono::steady_clock::now() < deadline, "Cancelled clip loading did not stop.");
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
    }
    void WaitVoice(AudioSystem& audio, AudioVoice& voice)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{3};
        while (true)
        {
            audio.Update();
            const auto status = voice.PreparationState();
            if (const auto* const reason = std::get_if<std::string>(&status))
                throw std::runtime_error(*reason);
            if (std::get<AudioPreparationState>(status) == AudioPreparationState::Ready)
                return;
            Require(std::chrono::steady_clock::now() < deadline, "PCM source seeking timed out.");
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
    }
    void VerifyStretch()
    {
        constexpr std::uint32_t rate = 24000;
        std::vector<float> tone(rate * 2);
        for (std::size_t frame = 0; frame < rate; ++frame)
        {
            tone[frame * 2] = static_cast<float>(0.5 * std::sin(frame * 2.0 * 3.141592653589793 * 440 / rate));
            tone[frame * 2 + 1] = tone[frame * 2] * 0.5F;
        }
        for (double speed : {0.5, 1.0, 1.5, 2.0})
        {
            const auto stretched = TimeStretchPcm(tone, 2, rate, speed, {});
            Require(stretched.has_value(), "An uncancelled stretch returns PCM.");
            const auto &output = *stretched;
            const auto frames = output.size() / 2;
            Require(frames == static_cast<std::size_t>(std::llround(rate / speed)), "Stretch produces exact rounded duration.");
            std::size_t crossings{};
            double stereoError{};
            const auto begin = frames / 4, end = frames * 3 / 4;
            for (auto i = begin; i < end; ++i)
            {
                Require(std::isfinite(output[i * 2]), "Stretch output is finite.");
                if (output[(i - 1) * 2] < 0 && output[i * 2] >= 0) ++crossings;
                stereoError += std::abs(output[i * 2 + 1] - output[i * 2] * .5F);
            }
            const double frequency = static_cast<double>(crossings) * rate / (end - begin);
            Require(std::abs(frequency - 440) < 8, "Stretch keeps pitch independently of rate.");
            Require(stereoError / (end - begin) < .002, "Stretch preserves coherent stereo channels.");
        }
        // A short burst at 0.4 s detects algorithm latency left in the output.
        std::vector<float> burst(rate, 0);
        for (std::size_t i = rate * 4 / 10; i < rate * 41 / 100; ++i) burst[i] = .8F;
        for (double speed : {0.5, 1.5, 2.0})
        {
            const auto stretched = TimeStretchPcm(burst, 1, rate, speed, {});
            Require(stretched.has_value(), "An uncancelled stretch returns PCM.");
            const auto &output = *stretched;
            const auto peak = std::max_element(output.begin(), output.end());
            const double seconds = static_cast<double>(peak - output.begin()) / rate;
            Require(std::abs(seconds - .405 / speed) < .05, "Time stretch removes algorithm latency at transients.");
        }
        // Cancelling is an expected outcome: no PCM and no exception.
        std::stop_source stop; stop.request_stop();
        const ThrownExceptionWatch watch;
        Require(!TimeStretchPcm(tone, 2, rate, 1.5, stop.get_token()).has_value(),
                "Cancelled stretch never publishes partial PCM.");
        Require(watch.Count() == 0, "Cancelling a stretch throws no exception.");
    }
    // A file that cannot be opened is expected: the clip does not load, reports the decoder's reason, and nothing
    // throws, whether the load is synchronous or runs on a worker.
    void VerifyMissingFile(AudioSystem& audio)
    {
        const ThrownExceptionWatch watch;
        for (const auto mode : {AudioLoadMode::Sample, AudioLoadMode::StreamAsyncAccurate, AudioLoadMode::StreamAsyncBuffered})
        {
            std::string error;
            auto clip = Made(audio.LoadSound("missing-audio-file.ogg", mode), error);
            if (clip)
            {
                WaitFailed(audio, *clip, error);
                audio.RetireClip(std::move(clip));
            }
            Require(error.find("Could not open") != std::string::npos,
                    "A missing audio file reports why it did not load: " + error);
        }
        Require(watch.Count() == 0, "A missing audio file throws no exception.");
    }
    // A file in the temp folder with the given bytes, named after the test and process; removed again when it goes.
    struct TemporaryFile
    {
        TemporaryFile(const std::string& name, const std::string_view bytes)
            : path(std::filesystem::temp_directory_path() /
                   ("PhantomCore-" + std::to_string(GetCurrentProcessId()) + "-" + name))
        {
            std::ofstream output(path, std::ios::binary);
            output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            Require(static_cast<bool>(output), "Could not write the temporary file " + name + ".");
        }
        ~TemporaryFile()
        {
            std::error_code ignored;
            std::filesystem::remove(path, ignored);
        }
        TemporaryFile(const TemporaryFile&) = delete;
        TemporaryFile& operator=(const TemporaryFile&) = delete;
        std::filesystem::path path;
    };
    // Why decoding the file failed; the frames it gave before are counted in `frames`.
    std::string DecodeFailure(const std::filesystem::path& path, std::uint64_t& frames)
    {
        const auto failed = TryDecodeAudioPcm(path, {}, [&](auto channels, auto, auto samples) {
            frames += samples.size() / channels;
        });
        return failed.value_or("");
    }
    // Data that does not decode is a reason, as a file that does not open is: for the decoder, the seekable reader,
    // the block stream and every clip mode, with no exception thrown on the way.
    void VerifyBrokenFiles(AudioSystem& audio)
    {
        const ThrownExceptionWatch watch;
        using namespace std::string_view_literals;
        const TemporaryFile shortHeader("short.ogg", "Og"sv);
        const TemporaryFile badTag("bad-tag.mp3", "ID3\x03\x00\x00\x80\x00\x00\x00"sv);
        const TemporaryFile ogg("broken.ogg", "OggS" + std::string(60, '\0'));
        const TemporaryFile mp3("broken.mp3", "\xFF\xFB\x90\x00" + std::string(60, '\0'));
        const TemporaryFile other("broken.wav", "RIFF\x10\x00\x00\x00WAVEjunkjunk"sv);
        const struct
        {
            const TemporaryFile& file;
            std::string_view reason;
        } broken[]{{shortHeader, "incomplete header"}, {badTag, "Invalid ID3 size"}, {ogg, "Ogg Vorbis"},
                   {mp3, "MP3 PCM decoding"}, {other, "Media Foundation"}};
        for (const auto& [file, reason] : broken)
        {
            std::uint64_t frames{};
            const std::string failed = DecodeFailure(file.path, frames);
            Require(failed.find(reason) != std::string::npos && frames == 0,
                    "Data that does not decode is returned as its reason (" + std::string(reason) + "): " + failed);
        }
        for (const TemporaryFile* const seekable : {&ogg, &mp3})
        {
            auto opened = OpenSeekablePcm(seekable->path, {});
            Require(std::holds_alternative<std::string>(opened), "A seekable reader of broken data is its reason.");
            PcmBlockStream stream(seekable->path, 1.0);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
            while (std::holds_alternative<PcmBlockStream::Opening>(stream.Current()))
            {
                Require(std::chrono::steady_clock::now() < deadline, "The block stream of broken data does not end.");
                std::this_thread::sleep_for(std::chrono::milliseconds{1});
            }
            Require(std::holds_alternative<std::string>(stream.Current()), "A block stream of broken data is its reason.");
        }
        const TemporaryWave silent("no-frames", 1, 44100, {});
        const struct
        {
            const std::filesystem::path& path;
            std::string_view reason;
        } clips[]{{ogg.path, "Ogg Vorbis"}, {silent.path, "no audio frames"}};
        for (const auto& [path, reason] : clips)
            for (const auto mode : {AudioLoadMode::Sample, AudioLoadMode::StreamAsyncAccurate, AudioLoadMode::StreamAsyncBuffered})
            {
                std::string error;
                auto clip = Made(audio.LoadSound(path, mode), error);
                if (clip)
                {
                    WaitFailed(audio, *clip, error);
                    audio.RetireClip(std::move(clip));
                }
                Require(error.find(reason) != std::string::npos,
                        "A clip of data that does not decode fails with its reason (" + std::string(reason) + "): " + error);
            }
        audio.ReleaseRetiredClips();
        Require(watch.Count() == 0, "Data that does not decode throws no exception.");
    }
    // ReleaseRetiredClips closes a discarded clip's file in the same frame, so the file can be deleted at once: a
    // streamed clip that reads its file while it plays, and a decoding clip whose decode stops on the discard. Repeated,
    // as deleting songs one after another does.
    void VerifyReleasingRetiredClips(AudioSystem& audio, const std::filesystem::path& source)
    {
        constexpr int Rounds = 25;
        const auto copy = std::filesystem::temp_directory_path() /
                          ("PhantomCore-release-" + std::to_string(GetCurrentProcessId()) + ".mp3");
        std::string error;
        for (int round = 0; round < Rounds; ++round)
        {
            for (const auto mode : {AudioLoadMode::StreamAsyncBuffered, AudioLoadMode::StreamAsyncAccurate})
            {
                std::filesystem::copy_file(source, copy, std::filesystem::copy_options::overwrite_existing);
                auto clip = Made(audio.LoadSound(copy, mode), error);
                Require(clip != nullptr, error);
                if (mode == AudioLoadMode::StreamAsyncBuffered)
                    WaitReady(audio, *clip);
                audio.DiscardClip(std::move(clip));
                audio.ReleaseRetiredClips();
                // The Recycle Bin moves the file; a file still open without delete sharing cannot be moved.
                const auto moved = std::filesystem::path(copy).replace_extension(".moved");
                std::error_code renamed;
                std::filesystem::rename(copy, moved, renamed);
                Require(!renamed, "A released retired clip's file can be moved (round " + std::to_string(round) +
                                      ", mode " + std::to_string(static_cast<int>(mode)) + "): " + renamed.message());
                std::error_code removed;
                Require(std::filesystem::remove(moved, removed), "The moved file is deleted: " + removed.message());
            }
        }
    }
    // CancelLoading: a clip dropped while it loads stops its worker, fails instead of becoming Ready, has no
    // duration or voice, and is released once retired. The same file loads normally again, cancelling a Ready
    // clip changes nothing, and a worker that finished before the cancel still has its result discarded.
    void VerifyCancellation(AudioSystem& audio, const std::filesystem::path& path, std::uint64_t expectedDuration)
    {
        // Cancelling, failing, dropping and releasing clips are expected outcomes and throw nothing anywhere.
        const ThrownExceptionWatch watch;
        std::string error;
        const auto started = std::chrono::steady_clock::now();
        auto cancelled = Made(audio.LoadSound(path, AudioLoadMode::StreamAsyncAccurate), error);
        Require(cancelled != nullptr, error);
        Require(cancelled->CancelLoading(), "A loading clip accepts cancellation.");
        Require(cancelled->CancelLoading(), "Repeated cancellation reports the cancelled load again.");
        auto again = Made(audio.LoadSound(path, AudioLoadMode::StreamAsyncAccurate), error);
        Require(again != nullptr, error);
        WaitFailed(audio, *cancelled, error);
        const auto cancelledAfter = std::chrono::steady_clock::now() - started;
        Require(error.find("cancelled") != std::string::npos, "A cancelled clip reports the cancellation: " + error);
        Require(!Value(cancelled->GetDurationMicroseconds(), error), "A cancelled clip has no duration.");
        AudioPlaybackSettings settings;
        settings.startPaused = true;
        Require(Made(cancelled->Play(settings, nullptr), error) == nullptr, "A cancelled clip never gets a voice.");
        const bool stillCancelled = cancelled->CancelLoading();
        Require(stillCancelled && std::holds_alternative<std::string>(cancelled->Poll()),
                "Cancelling a failed cancelled clip reports the cancellation and leaves it failed.");

        // The same file requested again decodes on its own worker to the full source.
        WaitReady(audio, *again);
        const auto fullLoad = std::chrono::steady_clock::now() - started;
        Require(Value(again->GetDurationMicroseconds(), error) == expectedDuration,
                "A file loads completely after an earlier load of it was cancelled.");
        // A long source (the optional --audio-pcm path) shows that the worker stopped early, not at the end.
        if (fullLoad > std::chrono::milliseconds{300})
            Require(cancelledAfter < fullLoad / 2, "Cancellation stops decoding before the whole file is read.");
        Require(!again->CancelLoading(), "A Ready clip has nothing left to cancel.");
        Require(again->Poll() == AudioClipStatus{AudioClipLoadState::Ready}, "Cancelling a Ready clip leaves it Ready.");
        auto voice = Made(again->Play(settings, nullptr), error);
        Require(voice != nullptr, error);
        WaitVoice(audio, *voice);
        Require(Done(voice->Stop(), error), error);
        voice.reset();
        again.reset();

        // The worker may finish before the cancel arrives; its unpublished PCM is still discarded.
        auto finished = Made(audio.LoadSound(path, AudioLoadMode::StreamAsyncAccurate), error);
        Require(finished != nullptr, error);
        std::this_thread::sleep_for(std::chrono::milliseconds{200});
        Require(finished->CancelLoading(), "A decoded but unpublished clip can still be cancelled.");
        WaitFailed(audio, *finished, error);

        // Retired cancelled clips are released by Update: the mixer restarts once no clip is alive.
        audio.RetireClip(std::move(cancelled));
        audio.RetireClip(std::move(finished));
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
        while (true)
        {
            audio.Update();
            if (Done(audio.SetDspBufferSize(audio.DspBufferLength(), audio.DspBufferCount()), error))
                break;
            Require(std::chrono::steady_clock::now() < deadline, "Retired cancelled clips are released: " + error);
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }

        // A clip dropped while it still decodes stops its worker in its destructor.
        auto dropped = Made(audio.LoadSound(path, AudioLoadMode::StreamAsyncAccurate), error);
        Require(dropped != nullptr, error);
        dropped.reset();
        Require(watch.Count() == 0, "Cancelled and dropped clips throw no exception (worker or caller): " +
                                        std::string(watch.Count() ? watch.Records().front().what.data() : ""));
    }
    class WorkRecorder final : public IBackgroundWorkObserver
    {
    public:
        void OnBackgroundWork(const BackgroundWorkEvent& event) noexcept override
        {
            const std::scoped_lock lock(mutex_);
            events_.push_back(event);
        }
        [[nodiscard]] std::vector<BackgroundWorkEvent> Events()
        {
            const std::scoped_lock lock(mutex_);
            return events_;
        }

    private:
        std::mutex mutex_;
        std::vector<BackgroundWorkEvent> events_;
    };
    // An asynchronous clip reads its file as one marked piece of background work, on a thread of its own.
    void VerifyWorkMarks(AudioSystem& audio, const std::filesystem::path& path)
    {
        WorkRecorder recorder;
        {
            const BackgroundWorkObservation observation(recorder);
            std::string error;
            auto clip = Made(audio.LoadSound(path, AudioLoadMode::StreamAsyncAccurate), error);
            Require(clip != nullptr, error);
            WaitReady(audio, *clip);
        }
        // The streams of clips released before can still be ending.
        auto events = recorder.Events();
        std::erase_if(events, [](const BackgroundWorkEvent& event) { return std::string_view(event.name) != "read sound"; });
        Require(events.size() == 2, "Reading one sound is one piece of work: a start and an end.");
        const bool named = std::string_view(events[0].name) == "read sound" && events[0].name == events[1].name;
        Require(named && !events[0].end, "The piece is named and starts first.");
        const bool ended = events[1].end && events[1].end->outcome == BackgroundWorkOutcome::Succeeded;
        Require(ended && events[1].threadId != GetCurrentThreadId(), "It succeeds on a thread of its own.");
    }
    // Both backends keep the same promises.
    struct Backend
    {
        const char* name;
        AudioBackendFactory system;
        AudioClipBackendFactory clip;
    };
    constexpr Backend Backends[]{{"FMOD", CreateFmodAudioBackend, CreateFmodAudioClipBackend},
                                 {"mixer", CreateMixerAudioBackend, CreateMixerAudioClipBackend}};

    void VerifyPlaybackOn(const Backend& backend, const std::filesystem::path& path, const PcmProbe& pcm)
    {
        AudioSystem audio;
        AudioConfig config;
        config.preferredBackend = AudioOutputBackend::NoSound;
        std::string error;
        Require(Done(audio.Initialize(config, backend.system, backend.clip), error), error);
        for (double speed : {0.5, 1.5, 2.0})
        {
            auto clip = Made(audio.LoadSound(path, AudioLoadMode::StreamAsyncAccurate), error);
            Require(clip && Done(clip->PrepareTimeStretch(speed), error), error);
            WaitReady(audio, *clip);
            const std::optional<std::uint64_t> sourceDuration = Value(clip->GetDurationMicroseconds(), error);
            Require(sourceDuration.has_value(), error);
            const std::uint64_t duration = *sourceDuration;
            Require(duration == static_cast<std::uint64_t>(std::llround(static_cast<long double>(pcm.frames) * 1'000'000 / pcm.rate)),
                    "Stretched clips expose original source duration.");
            AudioPlaybackSettings settings; settings.startPaused = true; settings.startPositionMicroseconds = duration / 3;
            auto voice = Made(clip->Play(settings, nullptr), error);
            Require(voice != nullptr, error); WaitVoice(audio, *voice);
            settings.startPositionMicroseconds = duration - 1;
            Require(Done(voice->Restart(settings, nullptr), error), error); WaitVoice(audio, *voice);
            settings.startPositionMicroseconds = duration;
            Require(!Done(voice->Restart(settings, nullptr), error), "Stretched source seeks reject the source end.");
            Require(Done(voice->Stop(), error), error);
            voice.reset(); clip.reset();
        }
        for (auto mode : {AudioLoadMode::Sample, AudioLoadMode::SampleAsync, AudioLoadMode::StreamAsyncAccurate,
                          AudioLoadMode::StreamAsyncBuffered})
        {
            auto clip = Made(audio.LoadSound(path, mode), error);
            Require(clip != nullptr, error);
            WaitReady(audio, *clip);
            const std::optional<std::uint64_t> sourceDuration = Value(clip->GetDurationMicroseconds(), error);
            Require(sourceDuration.has_value(), error);
            const std::uint64_t duration = *sourceDuration;
            const auto expected = static_cast<std::uint64_t>(std::llround(
                static_cast<long double>(pcm.frames) * 1'000'000 / pcm.rate));
            Require(duration == expected, "Playback and analysis expose exactly the same PCM frame count.");
            AudioPlaybackSettings settings;
            settings.startPaused = true;
            settings.startPositionMicroseconds = duration / 3;
            auto voice = Made(clip->Play(settings, nullptr), error);
            Require(voice != nullptr, error);
            WaitVoice(audio, *voice);
            for (auto position : {std::uint64_t{0}, duration / 2, duration - 1, std::uint64_t{0}})
            {
                settings.startPositionMicroseconds = position;
                Require(Done(voice->Restart(settings, nullptr), error), error);
                WaitVoice(audio, *voice);
            }
            Require(Done(voice->Stop(), error), error);
            settings.startPositionMicroseconds = duration;
            Require(Made(clip->Play(settings, nullptr), error) == nullptr,
                    "The normalized PCM end position is rejected before allocating a voice.");
        }
        VerifyWorkMarks(audio, path);
        VerifyCancellation(audio, path, static_cast<std::uint64_t>(std::llround(
                                            static_cast<long double>(pcm.frames) * 1'000'000 / pcm.rate)));
        VerifyMissingFile(audio);
        VerifyBrokenFiles(audio);
        VerifyReleasingRetiredClips(audio, path);
        // Cancellation/shutdown must not leave a decoder referencing the device.
        auto cancelled = Made(audio.LoadSound(path, AudioLoadMode::StreamAsyncAccurate), error);
        audio.RetireClip(std::move(cancelled));
        audio.Shutdown();
        std::cout << "Playback on the " << backend.name << " backend passed.\n";
    }
    void VerifyPlayback(const std::filesystem::path& path, const PcmProbe& pcm)
    {
        for (const Backend& backend : Backends)
            VerifyPlaybackOn(backend, path, pcm);
    }
}

namespace
{
    DWORD ProcessHandles()
    {
        DWORD count{};
        Require(GetProcessHandleCount(GetCurrentProcess(), &count) != 0, "GetProcessHandleCount failed.");
        return count;
    }
    // A WAV is decoded by Media Foundation. Decoding it again and again returns the same samples and leaves no
    // work-queue handles behind (each start/stop of Media Foundation used to keep thread pool handles).
    void VerifyMediaFoundationRepeat()
    {
        constexpr std::uint16_t channels = 2;
        constexpr std::uint32_t rate = 44100, frames = 4410;
        std::vector<std::int16_t> written(static_cast<std::size_t>(frames) * channels);
        for (std::size_t i = 0; i < written.size(); ++i)
            written[i] = static_cast<std::int16_t>(static_cast<int>(i * 7919 % 65536) - 32768);
        const TemporaryWave wave("pcm", channels, rate, written);
        const auto first = Probe(wave.path);
        Require(first.channels == channels && first.rate == rate && first.frames == frames,
                "Media Foundation returns the WAV's own format and length.");
        for (std::size_t i = 0; i < written.size(); ++i)
            Require(std::abs(first.samples[i] * 32768.0F - written[i]) <= 1.0F,
                    "Media Foundation returns the WAV's samples.");
        constexpr int Repeats = 24, Rounds = 6;
        constexpr DWORD Allowed = 4;
        // A leak adds handles in every round. Threads the system adds to its pools while the PC is busy come once.
        std::string counts = std::to_string(ProcessHandles());
        bool steady = false;
        for (int round = 0; round < Rounds && !steady; ++round)
        {
            const auto before = ProcessHandles();
            for (int i = 0; i < Repeats; ++i)
                Require(Probe(wave.path).samples == first.samples,
                        "Repeated Media Foundation decodes return identical samples.");
            const auto after = ProcessHandles();
            counts += " -> " + std::to_string(after);
            steady = after <= before + Allowed;
        }
        std::cout << "Process handles after each " << Repeats << " decodes: " << counts << '\n';
        Require(steady, "Repeated Media Foundation decodes leave no handles behind: " + counts);
    }
}

int TestAudioPcm(const char* source)
{
    try
    {
        VerifyStretch();
        VerifyMediaFoundationRepeat();
        const auto fixture = std::filesystem::path(__FILE__).parent_path() / "Fixtures/PaddedTone.mp3";
        auto pcm = Probe(fixture);
        Require(pcm.rate == 44100 && pcm.channels == 2 && pcm.frames == 44100,
                "LAME priming and end padding are removed while preserving the exact source length.");
        const double attack = static_cast<double>(pcm.attackFrame) * 1000 / pcm.rate;
        Require(attack >= 249 && attack < 252,
                "Intentional 250 ms leading silence is preserved without an MP3 frame shift.");
        VerifyPlayback(fixture, pcm);
        std::stop_source stop;
        stop.request_stop();
        bool called{};
        const auto cancelled = TryDecodeAudioPcm("must-not-open-a-cancelled-file", stop.get_token(),
                                                 [&](auto, auto, auto) { called = true; });
        Require(!cancelled && !called, "Cancelled reads do not open the file or invoke consumers.");
        const auto unopened = TryDecodeAudioPcm("missing-audio-file.ogg", {}, [&](auto, auto, auto) { called = true; });
        Require(unopened.has_value() && !called, "A file that cannot be opened is returned as a reason, unread.");
        std::stop_source partial;
        std::uint64_t frames{};
        const auto stopped = TryDecodeAudioPcm(fixture, partial.get_token(), [&](auto channels, auto, auto samples)
        {
            frames += samples.size() / channels;
            if (frames)
                partial.request_stop();
        });
        Require(!stopped && frames == 4096, "Cancellation stops after the first delivered PCM block.");
        if (source)
        {
            const std::filesystem::path path(std::u8string_view{reinterpret_cast<const char8_t*>(source)});
            pcm = Probe(path);
            VerifyPlayback(path, pcm);
            std::cout << "Source rate=" << pcm.rate << " channels=" << pcm.channels
                      << " frames=" << pcm.frames << " first_attack_ms="
                      << static_cast<double>(pcm.attackFrame) * 1000 / pcm.rate << '\n';
        }
        std::cout << "PCM decoding, exact duration, async loading, load cancellation, seek/restart and cancellation passed.\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "PCM test failed: " << error.what() << '\n';
        return 1;
    }
}
