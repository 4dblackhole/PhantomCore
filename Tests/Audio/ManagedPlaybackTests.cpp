#include "ManagedPlaybackTests.h"
#include "PhantomCore.h"
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

using namespace PhantomCore;

namespace
{
    int failureCount = 0;

    void Check(const bool condition, const std::string_view description)
    {
        if (!condition)
        {
            ++failureCount;
            std::cerr << "FAILED: " << description << '\n';
        }
    }

    // What a call that makes an object made, or null when it gave a reason instead.
    template <class T>
    std::unique_ptr<T> Made(std::variant<std::unique_ptr<T>, std::string> made)
    {
        auto* const object = std::get_if<std::unique_ptr<T>>(&made);
        return object != nullptr ? std::move(*object) : nullptr;
    }
    // The started playback's ID, or none when Play gave a reason.
    std::optional<AudioPlaybackId> Started(const std::variant<AudioPlaybackId, std::string>& played)
    {
        const auto* const id = std::get_if<AudioPlaybackId>(&played);
        return id != nullptr ? std::optional<AudioPlaybackId>(*id) : std::nullopt;
    }
    // The reason Play gave, or empty when it started.
    std::string Reason(const std::variant<AudioPlaybackId, std::string>& played)
    {
        const auto* const reason = std::get_if<std::string>(&played);
        return reason != nullptr ? *reason : std::string{};
    }

    struct PlaybackProbe
    {
        bool playing{true};
        bool paused{};
        bool failStop{};
        bool finishOnRestart{};
        bool failRestart{};
        int stops{};
        int restarts{};
        std::optional<std::uint64_t> startDspClock;
        std::uint64_t startPositionMicroseconds{};
        IAudioBusBackend* restartBus{};
    };
    std::vector<std::shared_ptr<PlaybackProbe>> playbackProbes;
    bool failTestPlayback{};
    AudioClipLoadState testClipState{AudioClipLoadState::Ready};

    class TestVoice final : public IAudioVoiceBackend
    {
    public:
        explicit TestVoice(std::shared_ptr<PlaybackProbe> probe)
            : probe_(std::move(probe)) {}
        bool IsPlaying() const noexcept override { return probe_->playing; }
        std::optional<std::string> Restart(
            const AudioPlaybackSettings& settings,
            IAudioBusBackend* bus) override
        {
            if (probe_->finishOnRestart)
            {
                probe_->playing = false;
                return "ended during restart";
            }
            if (probe_->failRestart)
            {
                return "active restart failure";
            }
            ++probe_->restarts;
            probe_->playing = true;
            probe_->paused = settings.startPaused;
            probe_->startDspClock = settings.startDspClock;
            probe_->startPositionMicroseconds = settings.startPositionMicroseconds;
            probe_->restartBus = bus;
            return std::nullopt;
        }
        std::optional<std::string> Stop() override
        {
            if (probe_->failStop)
            {
                return "test stop failure";
            }
            ++probe_->stops;
            probe_->playing = false;
            return std::nullopt;
        }
        std::optional<std::string> SetPaused(bool paused) override
        {
            probe_->paused = paused;
            return std::nullopt;
        }
        std::optional<std::string> SetVolume(float) override { return std::nullopt; }
        std::optional<std::string> SetPitch(float) override { return std::nullopt; }
        std::optional<std::string> SetDelay(std::uint64_t start, std::optional<std::uint64_t>) override
        { probe_->startDspClock = start; return std::nullopt; }
    private:
        std::shared_ptr<PlaybackProbe> probe_;
    };

    class TestClip final : public IAudioClipBackend
    {
    public:
        std::variant<std::uint64_t, std::string> GetDurationMicroseconds() const override
        { return std::uint64_t{1'000'000}; }
        AudioClipStatus Poll() override { return testClipState; }
        std::variant<std::unique_ptr<IAudioVoiceBackend>, std::string> Play(
            const AudioPlaybackSettings& settings,
            IAudioBusBackend*) override
        {
            if (failTestPlayback)
            {
                return "test playback failure";
            }
            auto probe = std::make_shared<PlaybackProbe>();
            probe->paused = settings.startPaused;
            probe->startDspClock = settings.startDspClock;
            probe->startPositionMicroseconds = settings.startPositionMicroseconds;
            playbackProbes.push_back(probe);
            return std::make_unique<TestVoice>(std::move(probe));
        }
    };

    std::variant<std::unique_ptr<IAudioClipBackend>, std::string> CreateTestClip(
        IAudioBackend&, const std::filesystem::path&,
        AudioLoadMode)
    {
        return std::make_unique<TestClip>();
    }

    void TestManagedAudioPlayback()
    {

        AudioSystem audio;
        AudioConfig config;
        config.preferredBackend = AudioOutputBackend::NoSound;
        const bool initialized = !audio.Initialize(config, nullptr, &CreateTestClip);
        Check(initialized, "audio test initializes without an output device");
        if (!initialized) { return; }

        AudioPlaybackManager manager;
        Check(!Started(manager.Play(nullptr, {}, nullptr)).has_value(),
            "managed playback rejects null clips");
        std::shared_ptr<AudioClip> clip = Made(audio.LoadSound("probe"));
        std::shared_ptr<AudioBus> bus = Made(audio.CreateBus("probe", nullptr));
        Check(clip != nullptr && bus != nullptr, "audio test creates resources");
        if (clip == nullptr || bus == nullptr) { return; }
        Check(clip->GetDurationMicroseconds() == std::variant<std::uint64_t, std::string>{std::uint64_t{1'000'000}},
            "clip forwards source duration in microseconds");
        const std::weak_ptr<AudioClip> weakClip = clip;
        const std::weak_ptr<AudioBus> weakBus = bus;
        AudioPlaybackSettings settings;
        settings.startPaused = true;
        settings.startDspClock = 123456;
        settings.startPositionMicroseconds = 456789;
        const auto firstPlayback = Started(manager.Play(clip, settings, bus));
        const auto secondPlayback = Started(manager.Play(clip, {}, bus));
        const bool bothStarted = firstPlayback.has_value() && secondPlayback.has_value();
        Check(bothStarted && firstPlayback != secondPlayback,
            "overlapping playback has independent IDs");
        if (!bothStarted) { return; }
        const AudioPlaybackId first = *firstPlayback;
        const AudioPlaybackId second = *secondPlayback;
        clip.reset();
        bus.reset();
        manager.Update();
        Check(!weakClip.expired() && !weakBus.expired() &&
            manager.PlaybackCount() == 2 && playbackProbes[0]->paused &&
            playbackProbes[0]->startDspClock == 123456,
            "manager retains assets and paused/scheduled voices after owner releases them");
        Check(playbackProbes[0]->startPositionMicroseconds == 456789 &&
            !manager.FindVoice(first)->SetDelay(222222, std::nullopt) &&
            playbackProbes[0]->startDspClock == 222222,
            "source seek and prepared-voice DSP start are forwarded independently");
        Check(!manager.FindVoice(first)->SetPaused(false) &&
            !playbackProbes[0]->paused, "managed voice supports resume");
        std::shared_ptr<AudioBus> restartBus = Made(audio.CreateBus("restart", nullptr));
        const std::weak_ptr<AudioBus> weakRestartBus = restartBus;
        AudioPlaybackSettings restartSettings;
        restartSettings.startPaused = true;
        restartSettings.startDspClock = 654321;
        restartSettings.startPositionMicroseconds = 1234;
        Check(!manager.Restart(first, restartSettings, restartBus) &&
            manager.PlaybackCount() == 2 &&
            playbackProbes.size() == 2 &&
            playbackProbes[0]->restarts == 1 &&
            playbackProbes[0]->paused &&
            playbackProbes[0]->startDspClock == 654321 &&
            playbackProbes[0]->startPositionMicroseconds == 1234 &&
            playbackProbes[0]->restartBus != nullptr,
            "managed playback restarts its existing voice without allocating another one");
        restartBus.reset();
        Check(!weakRestartBus.expired(),
            "restarted playback retains its replacement bus");
        playbackProbes[0]->failStop = true;
        Check(manager.Stop(first) && manager.FindVoice(first) != nullptr,
            "failed stop keeps the voice controllable");
        playbackProbes[0]->failStop = false;
        Check(!manager.Stop(first) && playbackProbes[0]->stops == 1 &&
            playbackProbes[1]->playing && manager.FindVoice(first) == nullptr,
            "stopping one playback explicitly stops only that voice");
        Check(weakRestartBus.expired(),
            "stopping restarted playback releases its replacement bus");
        Check(manager.Restart(first, {}, nullptr).has_value(),
            "stale playback IDs cannot restart another voice");
        Check(manager.Stop(first).has_value(), "stale playback IDs cannot stop another voice");
        playbackProbes[1]->playing = false;
        manager.Update();
        Check(manager.PlaybackCount() == 0 && weakClip.expired() && weakBus.expired(),
            "natural completion releases manager resources");

        clip = Made(audio.LoadSound("probe"));
        failTestPlayback = true;
        Check(Reason(manager.Play(clip, {}, nullptr)) == "test playback failure" &&
            manager.PlaybackCount() == 0,
            "failed playback leaves no entry and preserves the backend error");
        failTestPlayback = false;
        const AudioPlaybackId third = Started(manager.Play(clip, {}, nullptr)).value_or(0);
        manager.StopAll();
        const AudioPlaybackId fourth = Started(manager.Play(clip, {}, nullptr)).value_or(0);
        Check(third > second && fourth > third && playbackProbes[2]->stops == 1,
            "StopAll explicitly stops voices without reusing IDs");
        manager.StopAll();
        Check(manager.PlaybackCount() == 0 && playbackProbes[3]->stops == 1,
            "shutdown clears remaining managed playback");
        {
            AudioPlaybackManager temporary;
            Check(Started(temporary.Play(clip, {}, nullptr)).has_value(),
                "temporary manager starts playback");
        }
        Check(playbackProbes.back()->stops == 1,
            "manager destructor explicitly stops playback");
        const AudioPlaybackId recovered = Started(manager.Play(clip, {}, nullptr)).value_or(0);
        const auto ended = playbackProbes.back();
        ended->finishOnRestart = true;
        Check(!manager.Restart(recovered, settings, nullptr) &&
                  manager.PlaybackCount() == 1 && playbackProbes.back() != ended,
              "a mixer ending the channel during Restart recreates a voice under the same ID");
        const auto live = playbackProbes.back();
        live->failRestart = true;
        Check(manager.Restart(recovered, settings, nullptr) == std::optional<std::string>("active restart failure") &&
                  playbackProbes.back() == live,
              "an error on a live channel is preserved rather than hidden by replacement");
        manager.StopAll();
        playbackProbes.clear();
        std::shared_ptr<AudioClip> retired = Made(audio.LoadSound("retired"));
        const std::weak_ptr<AudioClip> weakRetired = retired;
        testClipState = AudioClipLoadState::Loading;
        audio.RetireClip(std::move(retired));
        audio.Update();
        Check(!weakRetired.expired(), "retired loading clips survive until native I/O settles");
        testClipState = AudioClipLoadState::Ready;
        audio.Update();
        Check(weakRetired.expired(), "settled retired clips release on the audio update");
    }

}

int TestManagedPlayback()
{
    failureCount = 0;
    TestManagedAudioPlayback();
    if (failureCount != 0) return 1;
    std::cout << "All managed audio playback tests passed.\n";
    return 0;
}
