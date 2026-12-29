#include "PhantomCore.h"
#include "AudioBackends.h"
#include "AudioResults.h"
#include "SampleChannelTests.h"
#include "TemporaryWave.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <numbers>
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
    constexpr double FullScale = std::numeric_limits<std::int16_t>::max();
    // Tone lengths, and how long the checks wait for a channel to end: SettleMilliseconds outlasts the short tone and
    // the long tone at FastPitch, yet ends well before the long tone does; FastSettleMilliseconds outlasts the short
    // tone at FastPitch. The margins keep a late sleep (another process using the PC) from failing a check.
    constexpr int ShortToneMilliseconds = 300;
    constexpr int LongToneMilliseconds = 1000;
    constexpr float FastPitch = 4.0F;
    constexpr int SettleMilliseconds = 450;
    constexpr int FastSettleMilliseconds = 150;
    static_assert(SettleMilliseconds > ShortToneMilliseconds);
    static_assert(SettleMilliseconds > LongToneMilliseconds / FastPitch);
    static_assert(LongToneMilliseconds - SettleMilliseconds >= 500);
    static_assert(FastSettleMilliseconds > ShortToneMilliseconds / FastPitch);
    // A sleep may wake one Windows timer tick (15.6 ms by default) late, so a timed restart sleeps until this long
    // before its moment and spins only the rest.
    constexpr auto SpinMargin = std::chrono::milliseconds{20};
    // How long a seek may take to become Ready, and the poll interval while it does.
    constexpr auto SeekTimeout = std::chrono::seconds{3};
    constexpr int PollMilliseconds = 1;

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
            const double phase = 2.0 * std::numbers::pi * ToneHertz * static_cast<double>(i) / ToneRate;
            samples[i] = static_cast<std::int16_t>(std::lround(std::sin(phase) * ToneLevel * FullScale));
        }
        return TemporaryWave("sample-channels-" + name, 1, ToneRate, samples);
    }

    std::unique_ptr<AudioClip> LoadReady(AudioSystem& audio, const TemporaryWave& wave, const AudioLoadMode mode)
    {
        std::string error;
        auto clip = Made(audio.LoadSound(wave.path, mode), error);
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
        auto voice = Made(clip.Play(settings, nullptr), error);
        Require(voice != nullptr, error);
        return voice;
    }

    void Restart(AudioVoice& voice, const AudioPlaybackSettings& settings = {})
    {
        std::string error;
        Require(Done(voice.Restart(settings, nullptr), error), error);
    }

    void WaitReady(AudioSystem& audio, AudioVoice& voice)
    {
        const auto deadline = std::chrono::steady_clock::now() + SeekTimeout;
        while (voice.PreparationState() != AudioPreparationStatus{AudioPreparationState::Ready})
        {
            Require(std::chrono::steady_clock::now() < deadline, "The seek timed out.");
            audio.Update();
            SleepFor(PollMilliseconds);
        }
    }

    // Sleeps until SpinMargin before the moment, then spins the rest, so one core is busy only for the margin.
    void WaitUntil(const std::chrono::steady_clock::time_point moment)
    {
        std::this_thread::sleep_until(moment - SpinMargin);
        while (std::chrono::steady_clock::now() < moment)
            std::this_thread::yield();
    }

    // A restart right around the end of the sound must be heard. Rewinding a channel the mixer was just ending
    // would be silent though every call is accepted. Restarts sweep the end of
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
            WaitUntil(restartAt);
            if (!voice->IsPlaying())
                continue;
            ++restarted;
            Restart(*voice);
            audio.Update();
            SleepFor(HeardAfterMilliseconds);
            audio.Update();
            silent += voice->IsPlaying() ? 0 : 1;
            std::string error;
            static_cast<void>(Done(voice->Stop(), error));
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
        const auto wave = Tone("long", LongToneMilliseconds);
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
        Require(Done(voice->Stop(), error), error);
        audio.Update();
        Require(voice->SoundingChannels() == 0 && !voice->IsPlaying(), "Stop stops every channel.");
    }

    // Pause, volume and pitch reach the earlier channel as well as the newest; each start uses its own settings.
    void VerifyChannelControl(AudioSystem& audio)
    {
        const auto shortWave = Tone("control", ShortToneMilliseconds);
        auto clip = LoadReady(audio, shortWave, AudioLoadMode::SampleAsync);
        const auto longWave = Tone("control-long", LongToneMilliseconds);
        auto longClip = LoadReady(audio, longWave, AudioLoadMode::SampleAsync);
        std::string error;
        auto voice = Start(*clip);
        Restart(*voice);
        audio.Update();
        Require(voice->SoundingChannels() == SampleChannelRingSize, "Two starts sound on two channels.");
        Require(Done(voice->SetPaused(true), error), error);
        SleepFor(SettleMilliseconds);
        audio.Update();
        Require(voice->SoundingChannels() == SampleChannelRingSize, "Pausing holds both channels.");
        Require(Done(voice->SetVolume(0.5F), error), error);
        Require(Done(voice->SetPaused(false), error), error);
        SleepFor(SettleMilliseconds);
        audio.Update();
        Require(voice->SoundingChannels() == 0, "Resuming plays both channels to the end.");

        voice = Start(*clip);
        Restart(*voice);
        Require(Done(voice->SetPitch(FastPitch), error), error);
        SleepFor(FastSettleMilliseconds);
        audio.Update();
        Require(voice->SoundingChannels() == 0, "Pitch speeds up both channels.");

        // The earlier start plays the long tone at its own pitch; only the fast restart ends within the wait.
        voice = Start(*longClip);
        AudioPlaybackSettings fast;
        fast.pitch = FastPitch;
        Restart(*voice, fast);
        SleepFor(SettleMilliseconds);
        audio.Update();
        Require(voice->SoundingChannels() == 1, "The restart's pitch applies to the new channel only.");
        Require(Done(voice->Stop(), error), "Stop after the pitch check: " + error);

        // A restart on a bus plays its new channel through that bus: a bus at FastPitch ends it early.
        const auto fastBus = Made(audio.CreateBus("fast", nullptr), error);
        Require(fastBus != nullptr && Done(fastBus->SetPitch(FastPitch), error), error);
        const auto busVoice = Start(*longClip);
        Require(Done(busVoice->Restart({}, fastBus.get()), error), error);
        SleepFor(SettleMilliseconds);
        audio.Update();
        Require(busVoice->SoundingChannels() == 1, "The restart's bus applies to the new channel only.");
        Require(Done(busVoice->Stop(), error), "Stop after the bus check: " + error);
    }

    // A paused earlier tail and a restart that seeks: the tail never comes back cut off, and only the seeking start
    // is held paused.
    void VerifyPausedRestarts(AudioSystem& audio)
    {
        constexpr std::uint64_t SeekMicroseconds = 100'000;
        const auto wave = Tone("paused", ShortToneMilliseconds);
        auto clip = LoadReady(audio, wave, AudioLoadMode::SampleAsync);
        std::string error;

        // Restarting a paused voice stops the paused tail; resuming later plays only the new start.
        auto voice = Start(*clip);
        Require(Done(voice->SetPaused(true), error), error);
        Restart(*voice);
        audio.Update();
        Require(voice->SoundingChannels() == 1, "A restart stops the paused earlier channel.");
        SleepFor(SettleMilliseconds);
        audio.Update();
        Require(voice->SoundingChannels() == 0, "Nothing paused is left behind after the new start ends.");

        // A paused restart at a position holds only the new channel: the earlier tail plays on and ends.
        voice = Start(*clip);
        AudioPlaybackSettings seek;
        seek.startPositionMicroseconds = SeekMicroseconds;
        seek.startPaused = true;
        Restart(*voice, seek);
        WaitReady(audio, *voice);
        audio.Update();
        Require(voice->SoundingChannels() == SampleChannelRingSize, "The tail and the held start both sound.");
        SleepFor(SettleMilliseconds);
        audio.Update();
        Require(voice->SoundingChannels() == 1, "The earlier tail was not paused by the seek; the new start waits.");
        Require(Done(voice->SetPaused(false), error), error);
        SleepFor(SettleMilliseconds);
        audio.Update();
        Require(voice->SoundingChannels() == 0, "Resuming plays the held start to the end, with no cut-off tail.");

        // A restart that is refused (a position past the end) leaves nothing paused to sound later from the start. The
        // earlier tail plays on, and the voice still works.
        voice = Start(*clip);
        AudioPlaybackSettings pastEnd;
        pastEnd.startPositionMicroseconds = static_cast<std::uint64_t>(LongToneMilliseconds) * 1000;
        Require(!Done(voice->Restart(pastEnd, nullptr), error) && !error.empty(), "A restart past the end fails.");
        audio.Update();
        Require(voice->SoundingChannels() == 1, "The refused restart starts nothing; the earlier one plays on.");
        Restart(*voice);
        audio.Update();
        Require(voice->PreparationState() == AudioPreparationStatus{AudioPreparationState::Ready} &&
                    voice->SoundingChannels() == SampleChannelRingSize,
                "The same voice restarts again after the refusal, beside the earlier tail.");
        Require(Done(voice->SetPaused(false), error), error);
        SleepFor(SettleMilliseconds);
        audio.Update();
        Require(voice->SoundingChannels() == 0, "Nothing from the refused restart sounds later.");
    }

    // The manager keeps one ID for a voice whose restarts sound on several channels, and the bus of every start the
    // voice may still sound: an earlier tail keeps its bus after a restart on another bus.
    void VerifyManager(AudioSystem& audio)
    {
        const auto wave = Tone("manager", LongToneMilliseconds);
        std::shared_ptr<AudioClip> clip = LoadReady(audio, wave, AudioLoadMode::SampleAsync);
        AudioPlaybackManager manager;
        std::string error;
        const auto id = Value(manager.Play(clip, {}, nullptr), error);
        Require(id.has_value(), error);
        for (int start = 0; start < 3; ++start)
            Require(Done(manager.Restart(*id, {}, nullptr), error), error);
        audio.Update();
        manager.Update();
        const AudioVoice* const voice = manager.FindVoice(*id);
        Require(manager.PlaybackCount() == 1 && voice != nullptr && voice->SoundingChannels() == SampleChannelRingSize,
                "Restarts through the manager keep one playback and two channels.");
        Require(Done(manager.Stop(*id), error) && manager.PlaybackCount() == 0, error);

        std::shared_ptr<AudioBus> first = Made(audio.CreateBus("first", nullptr), error);
        Require(first != nullptr, error);
        const std::weak_ptr<AudioBus> firstHeld = first;
        const auto busId = Value(manager.Play(clip, {}, std::move(first)), error);
        Require(busId.has_value(), error);
        const std::shared_ptr<AudioBus> second = Made(audio.CreateBus("second", nullptr), error);
        Require(second != nullptr && Done(manager.Restart(*busId, {}, second), error), error);
        Require(!firstHeld.expired(), "The earlier tail keeps its bus after a restart on another bus.");
        Require(Done(manager.Restart(*busId, {}, second), error), error);
        Require(firstHeld.expired(), "The start that replaced the earlier tail releases its bus.");
        Require(Done(manager.Stop(*busId), error), error);
    }

    // A stream still seeks its one channel.
    void VerifyStream(AudioSystem& audio)
    {
        const auto wave = Tone("stream", LongToneMilliseconds);
        auto clip = LoadReady(audio, wave, AudioLoadMode::StreamAsyncAccurate);
        auto voice = Start(*clip);
        for (int start = 0; start < 3; ++start)
            Restart(*voice);
        WaitReady(audio, *voice);
        audio.Update();
        Require(voice->SoundingChannels() == 1, "A restarted stream sounds on one channel.");
        std::string error;
        Require(Done(voice->Stop(), error), error);
    }

    // Until the mixer has mixed `blocks` more, which is when what was stopped gives its place back.
    void WaitForBlocks(AudioSystem& audio, const std::uint64_t blocks)
    {
        const std::uint64_t wanted = audio.DspClock() + blocks * audio.DspBufferLength();
        const auto deadline = std::chrono::steady_clock::now() + SeekTimeout;
        while (audio.DspClock() < wanted)
        {
            Require(std::chrono::steady_clock::now() < deadline, "The mixer must go on.");
            SleepFor(PollMilliseconds);
        }
        audio.Update();
    }

    // Many restarts as Buzz ticks make them, but far faster: never more channels than the limit, and the cost of one
    // restart. A stopped channel is free again once the mixer mixed a block, so within one block there are only as many
    // starts as the mixer has voices: the starts past them are refused with a reason, and nothing that sounds is cut.
    void VerifyStress(AudioSystem& audio)
    {
        constexpr int Rounds = 30;
        constexpr int RestartsPerRound = 100;
        constexpr int BurstRestarts = 1000;
        const auto wave = Tone("stress", LongToneMilliseconds);
        auto clip = LoadReady(audio, wave, AudioLoadMode::SampleAsync);
        auto voice = Start(*clip);
        std::size_t most = 0;
        std::chrono::steady_clock::duration spent{};
        for (int round = 0; round < Rounds; ++round)
        {
            const auto begin = std::chrono::steady_clock::now();
            for (int restart = 0; restart < RestartsPerRound; ++restart)
            {
                Restart(*voice);
                audio.Update();
                most = std::max(most, voice->SoundingChannels());
            }
            spent += std::chrono::steady_clock::now() - begin;
            WaitForBlocks(audio, 2);
        }
        Require(most == SampleChannelRingSize && voice->SoundingChannels() == SampleChannelRingSize,
                "Repeated restarts keep two channels, most " + std::to_string(most) + ".");

        int refused = 0;
        std::string error;
        for (int restart = 0; restart < BurstRestarts; ++restart)
        {
            if (Done(voice->Restart({}, nullptr), error))
                continue;
            ++refused;
            Require(!error.empty(), "A refused restart must have a reason.");
        }
        Require(voice->SoundingChannels() == SampleChannelRingSize, "A burst past the mixer's voices cuts nothing that sounds.");
        WaitForBlocks(audio, 2);
        Restart(*voice);
        audio.Update();
        Require(voice->SoundingChannels() == SampleChannelRingSize, "After a block the voice restarts again.");
        Require(Done(voice->Stop(), error), error);
        audio.Update();
        Require(voice->SoundingChannels() == 0, "Stop after the stress leaves no channel.");
        const auto microseconds = std::chrono::duration_cast<std::chrono::microseconds>(spent).count();
        std::cout << Rounds * RestartsPerRound << " restarts with an update after each: "
                  << microseconds / (Rounds * RestartsPerRound) << " us each on average. " << refused << " of " << BurstRestarts
                  << " in one burst refused.\n";
    }
}

int TestSampleChannels()
{
    try
    {
        for (const TestedBackend& backend : TestedBackends)
        {
            std::cout << backend.name << '\n';
            AudioSystem audio;
            AudioConfig config;
            config.preferredBackend = AudioOutputBackend::NoSound;
            std::string error;
            Require(Done(audio.Initialize(config, backend.system, backend.clip), error), error);
            VerifyRestartAroundEnd(audio);
            VerifyRing(audio);
            VerifyChannelControl(audio);
            VerifyPausedRestarts(audio);
            VerifyManager(audio);
            VerifyStream(audio);
            VerifyStress(audio);
        }
    }
    catch (const std::exception& failure)
    {
        std::cerr << "FAILED: " << failure.what() << '\n';
        return 1;
    }
    std::cout << "All sample channel tests passed.\n";
    return 0;
}
