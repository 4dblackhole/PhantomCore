#include "PhantomCore.h"
#include "SampleChannelTests.h"
#include "TemporaryWave.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace PhantomCore;

namespace
{
    constexpr std::uint32_t ToneRate = 48000;
    constexpr double ToneHertz = 1000.0;
    constexpr double ToneLevel = 0.25;

    void Require(const bool value, const std::string& message)
    {
        if (!value)
            throw std::runtime_error(message);
    }

    void SleepFor(const int milliseconds)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds{milliseconds});
    }

    TemporaryWave Tone(const std::string& name, const int milliseconds)
    {
        const auto frames = static_cast<std::size_t>(ToneRate) * static_cast<std::size_t>(milliseconds) / 1000;
        std::vector<std::int16_t> samples(frames);
        for (std::size_t i = 0; i < frames; ++i)
        {
            const double phase = 2.0 * 3.14159265358979323846 * ToneHertz * static_cast<double>(i) / ToneRate;
            samples[i] = static_cast<std::int16_t>(std::lround(std::sin(phase) * ToneLevel * 32767.0));
        }
        return TemporaryWave("sample-channels-" + name, 1, ToneRate, samples);
    }

    std::unique_ptr<AudioClip> LoadReady(AudioSystem& audio, const TemporaryWave& wave, const AudioLoadMode mode)
    {
        std::string error;
        auto clip = audio.LoadSound(wave.path, mode, error);
        Require(clip != nullptr, error);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
        while (true)
        {
            audio.Update();
            const auto status = clip->Poll();
            if (const auto* const reason = std::get_if<std::string>(&status))
                throw std::runtime_error(*reason);
            if (std::get<AudioClipLoadState>(status) != AudioClipLoadState::Loading)
                return clip;
            Require(std::chrono::steady_clock::now() < deadline, "Loading the tone timed out.");
            SleepFor(1);
        }
    }

    std::unique_ptr<AudioVoice> Start(AudioClip& clip, const AudioPlaybackSettings& settings = {})
    {
        std::string error;
        auto voice = clip.Play(settings, nullptr, error);
        Require(voice != nullptr, error);
        return voice;
    }

    void Restart(AudioVoice& voice, const AudioPlaybackSettings& settings = {})
    {
        std::string error;
        Require(voice.Restart(settings, nullptr, error), error);
    }

    // A restart right around the end of the sound must be heard. Rewinding a channel the mixer was just ending
    // was silent: FMOD accepted every call and released the channel at the next update. Restarts sweep the end of
    // the sound in quarter milliseconds, as the manager makes them: only while the voice still reports playing.
    void VerifyRestartAroundEnd(AudioSystem& audio)
    {
        constexpr int ToneMilliseconds = 60;
        constexpr int SweepQuarterMilliseconds = 64;
        constexpr int HeardAfterMilliseconds = 20;
        const auto wave = Tone("short", ToneMilliseconds);
        auto clip = LoadReady(audio, wave, AudioLoadMode::SampleAsync);
        int restarted = 0;
        int silent = 0;
        for (int step = 0; step < SweepQuarterMilliseconds; ++step)
        {
            auto voice = Start(*clip);
            const auto started = std::chrono::steady_clock::now();
            audio.Update();
            const auto restartAt = started + std::chrono::microseconds{
                (ToneMilliseconds - SweepQuarterMilliseconds / 8) * 1000 + step * 250};
            while (std::chrono::steady_clock::now() < restartAt)
                std::this_thread::yield();
            if (!voice->IsPlaying())
                continue;
            ++restarted;
            Restart(*voice);
            audio.Update();
            SleepFor(HeardAfterMilliseconds);
            audio.Update();
            silent += voice->IsPlaying() ? 0 : 1;
            std::string error;
            static_cast<void>(voice->Stop(error));
        }
        std::cout << "Restarts around the end: " << restarted << " of " << SweepQuarterMilliseconds
                  << " while still playing, " << silent << " silent.\n";
        Require(restarted != 0, "The sweep restarts at least once while the sound still plays.");
        Require(silent == 0, "Every restart around the end of the sound is heard.");
    }

    // Starts beyond the ring stop the oldest channel: one start sounds one, then SampleChannelRingSize at most.
    void VerifyRing(AudioSystem& audio)
    {
        constexpr int Starts = 6;
        const auto wave = Tone("long", 1000);
        auto clip = LoadReady(audio, wave, AudioLoadMode::SampleAsync);
        auto voice = Start(*clip);
        audio.Update();
        Require(voice->SoundingChannels() == 1, "One start sounds one channel.");
        for (int start = 1; start < Starts; ++start)
        {
            Restart(*voice);
            audio.Update();
            const std::size_t expected = std::min<std::size_t>(static_cast<std::size_t>(start) + 1, SampleChannelRingSize);
            Require(voice->SoundingChannels() == expected,
                    std::to_string(start + 1) + " starts sound " + std::to_string(expected) + " channels, not " +
                        std::to_string(voice->SoundingChannels()) + ".");
        }
        std::string error;
        Require(voice->Stop(error), error);
        audio.Update();
        Require(voice->SoundingChannels() == 0 && !voice->IsPlaying(), "Stop stops every channel.");
    }

    // Pause, volume and pitch reach the earlier channel as well as the newest; each start uses its own settings.
    void VerifyChannelControl(AudioSystem& audio)
    {
        const auto wave = Tone("control", 300);
        auto clip = LoadReady(audio, wave, AudioLoadMode::SampleAsync);
        std::string error;
        auto voice = Start(*clip);
        Restart(*voice);
        audio.Update();
        Require(voice->SoundingChannels() == SampleChannelRingSize, "Two starts sound on two channels.");
        Require(voice->SetPaused(true, error), error);
        SleepFor(450);
        audio.Update();
        Require(voice->SoundingChannels() == SampleChannelRingSize, "Pausing holds both channels.");
        Require(voice->SetVolume(0.5F, error), error);
        Require(voice->SetPaused(false, error), error);
        SleepFor(450);
        audio.Update();
        Require(voice->SoundingChannels() == 0, "Resuming plays both channels to the end.");

        voice = Start(*clip);
        Restart(*voice);
        Require(voice->SetPitch(4.0F, error), error);
        SleepFor(150);
        audio.Update();
        Require(voice->SoundingChannels() == 0, "Pitch speeds up both channels.");

        voice = Start(*clip);
        AudioPlaybackSettings fast;
        fast.pitch = 4.0F;
        Restart(*voice, fast);
        SleepFor(150);
        audio.Update();
        Require(voice->SoundingChannels() == 1, "The restart's pitch applies to the new channel only.");
        Require(voice->Stop(error), "Stop after the pitch check: " + error);

        // A restart on a bus plays its new channel through that bus: a bus at four times the pitch ends it early.
        const auto fastBus = audio.CreateBus("fast", nullptr, error);
        Require(fastBus != nullptr && fastBus->SetPitch(4.0F, error), error);
        const auto busVoice = Start(*clip);
        Require(busVoice->Restart({}, fastBus.get(), error), error);
        SleepFor(150);
        audio.Update();
        Require(busVoice->SoundingChannels() == 1, "The restart's bus applies to the new channel only.");
        Require(busVoice->Stop(error), "Stop after the bus check: " + error);
    }

    // The manager keeps one ID for a voice whose restarts sound on several channels.
    void VerifyManager(AudioSystem& audio)
    {
        const auto wave = Tone("manager", 1000);
        std::shared_ptr<AudioClip> clip = LoadReady(audio, wave, AudioLoadMode::SampleAsync);
        AudioPlaybackManager manager;
        std::string error;
        const auto id = manager.Play(clip, {}, nullptr, error);
        Require(id.has_value(), error);
        for (int start = 0; start < 3; ++start)
            Require(manager.Restart(*id, {}, nullptr, error), error);
        audio.Update();
        manager.Update();
        const AudioVoice* const voice = manager.FindVoice(*id);
        Require(manager.PlaybackCount() == 1 && voice != nullptr && voice->SoundingChannels() == SampleChannelRingSize,
                "Restarts through the manager keep one playback and two channels.");
        Require(manager.Stop(*id, error) && manager.PlaybackCount() == 0, error);
    }

    // A stream still seeks its one channel.
    void VerifyStream(AudioSystem& audio)
    {
        const auto wave = Tone("stream", 1000);
        auto clip = LoadReady(audio, wave, AudioLoadMode::StreamAsyncAccurate);
        auto voice = Start(*clip);
        for (int start = 0; start < 3; ++start)
            Restart(*voice);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{3};
        while (voice->PreparationState() != AudioPreparationStatus{AudioPreparationState::Ready})
        {
            Require(std::chrono::steady_clock::now() < deadline, "The stream seek timed out.");
            audio.Update();
            SleepFor(1);
        }
        audio.Update();
        Require(voice->SoundingChannels() == 1, "A restarted stream sounds on one channel.");
        std::string error;
        Require(voice->Stop(error), error);
    }

    // Many restarts as Buzz ticks make them: never more channels than the limit, and the cost of one restart.
    void VerifyStress(AudioSystem& audio)
    {
        constexpr int Restarts = 3000;
        constexpr int BurstRestarts = 1000;
        const auto wave = Tone("stress", 300);
        auto clip = LoadReady(audio, wave, AudioLoadMode::SampleAsync);
        auto voice = Start(*clip);
        std::size_t most = 0;
        const auto begin = std::chrono::steady_clock::now();
        for (int restart = 0; restart < Restarts; ++restart)
        {
            Restart(*voice);
            audio.Update();
            most = std::max(most, voice->SoundingChannels());
        }
        const auto elapsed = std::chrono::steady_clock::now() - begin;
        for (int restart = 0; restart < BurstRestarts; ++restart)
            Restart(*voice);
        audio.Update();
        Require(most == SampleChannelRingSize && voice->SoundingChannels() == SampleChannelRingSize,
                "Repeated restarts keep two channels, most " + std::to_string(most) + ".");
        std::string error;
        Require(voice->Stop(error), error);
        audio.Update();
        Require(voice->SoundingChannels() == 0, "Stop after the stress leaves no channel.");
        const auto microseconds = std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
        std::cout << Restarts << " restarts with an update after each: " << microseconds / Restarts
                  << " us each on average.\n";
    }
}

int TestSampleChannels()
{
    try
    {
        AudioSystem audio;
        AudioConfig config;
        config.preferredBackend = AudioOutputBackend::NoSound;
        std::string error;
        Require(audio.Initialize(config, CreateFmodAudioBackend, CreateFmodAudioClipBackend, error), error);
        VerifyRestartAroundEnd(audio);
        VerifyRing(audio);
        VerifyChannelControl(audio);
        VerifyManager(audio);
        VerifyStream(audio);
        VerifyStress(audio);
        audio.Shutdown();
    }
    catch (const std::exception& failure)
    {
        std::cerr << "FAILED: " << failure.what() << '\n';
        return 1;
    }
    std::cout << "All sample channel tests passed.\n";
    return 0;
}
