#include "AudioOutputTests.h"
#include "MixerTestSupport.h"
#include "PhantomCore.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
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

    // Counts what an output asks of its source.
    class ProbeSource final : public IAudioOutputSource
    {
    public:
        void Render(const AudioOutputBlock& block) noexcept override
        {
            blocks.fetch_add(1);
            frames.fetch_add(block.frames);
            skippedFrames.fetch_add(block.skippedFrames);
            wrongSize.fetch_add(block.samples.size() == static_cast<std::size_t>(block.frames) * AudioOutputChannels ? 0 : 1);
            thread.store(std::this_thread::get_id());
        }

        std::atomic<std::uint64_t> blocks{}, frames{}, skippedFrames{}, wrongSize{};
        std::atomic<std::thread::id> thread{};
    };

    void TestPacer()
    {
        constexpr std::int64_t TicksPerSecond = 10'000'000;
        constexpr std::int64_t Start = 123'456'789;
        AudioOutputPacer pacer;
        pacer.Reset(48000, 480, 4800, Start, TicksPerSecond);
        AudioOutputPacer::Wake wake = pacer.Advance(Start);
        Check(wake.blocks == 10 && wake.skippedFrames == 0, "a pacer first fills its buffer");
        Check(wake.queuedFrames == 0, "nothing waits ahead of the first block of an empty buffer");
        wake = pacer.Advance(Start + TicksPerSecond / 100);
        Check(wake.blocks == 1 && wake.skippedFrames == 0, "a pacer asks for the block that was played");
        Check(wake.queuedFrames == 4800 - 480, "a block waits behind what the buffer still holds");
        wake = pacer.Advance(Start + TicksPerSecond / 100 + TicksPerSecond / 400);
        Check(wake.blocks == 0 && wake.skippedFrames == 0, "a pacer asks for nothing while less than a block was played");
        wake = pacer.Advance(Start + TicksPerSecond * 25 / 1000);
        Check(wake.blocks == 1, "a pacer asks for whole blocks only");
        // The buffer holds 100 ms; a second without a wake leaves it empty for the rest.
        wake = pacer.Advance(Start + TicksPerSecond);
        Check(wake.skippedFrames == 48000 - 12 * 480 && wake.blocks == 10, "a pacer skips what was played from an empty buffer, then fills it");
        wake = pacer.Advance(Start + TicksPerSecond);
        Check(wake.blocks == 0 && wake.skippedFrames == 0, "a pacer asked twice at one time asks for nothing more");
        // Long after the start, the count neither overflows nor drifts.
        constexpr std::int64_t Hours = 100;
        wake = pacer.Advance(Start + TicksPerSecond * 3600 * Hours);
        Check(wake.skippedFrames == static_cast<std::uint64_t>(48000) * 3600 * Hours - 48000 - 4800, "a pacer counts real time exactly over hours");
    }

    [[nodiscard]] AudioOutputBlock BlockAt(const std::int64_t ticks, const std::uint32_t frames, const std::uint32_t latencyFrames = 0)
    {
        AudioOutputBlock block;
        block.frames = frames;
        block.performanceCounterTicks = ticks;
        block.latencyFrames = latencyFrames;
        return block;
    }

    void TestStreamHandover()
    {
        constexpr std::int64_t TicksPerSecond = 10'000'000;
        constexpr std::int64_t Millisecond = TicksPerSecond / 1000;
        constexpr int Rate = 48000;
        constexpr std::int64_t Start = 123'456'789;
        AudioStreamHandover handover;
        handover.Begin(Rate, TicksPerSecond, true);
        Check(handover.Take(BlockAt(Start, 480)) == 0, "the first stream of a timeline continues nothing");
        Check(handover.Take(BlockAt(Start + 500 * Millisecond, 480)) == 0, "what passes between the blocks of one stream is the output's to count");

        // The stream stops, and the next one asks for its first block 200 ms after the last block was asked for.
        std::int64_t last = Start + 500 * Millisecond;
        handover.Begin(Rate, TicksPerSecond, true);
        Check(handover.Take(BlockAt(last + 200 * Millisecond, 480)) == 9600 - 480,
              "the next stream's first block is told the frames nobody heard: the time that passed less the block handed last");
        last += 200 * Millisecond;
        Check(handover.Take(BlockAt(last + 10 * Millisecond, 480)) == 0, "and only its first block");
        last += 10 * Millisecond;

        // What waited in the device's buffer counts as played; a block that waits itself is heard that much later.
        static_cast<void>(handover.Take(BlockAt(last + 10 * Millisecond, 480, 960)));
        last += 10 * Millisecond;
        handover.Begin(Rate, TicksPerSecond, true);
        Check(handover.Take(BlockAt(last + 200 * Millisecond, 256, 100)) == 9600 + 100 - (960 + 480),
              "the frames nobody heard run from the end of what was handed over to when the new block is heard");
        last += 200 * Millisecond;

        // A stream that starts before the last block would have ended skips nothing.
        handover.Begin(Rate, TicksPerSecond, true);
        Check(handover.Take(BlockAt(last + Millisecond, 256)) == 0, "a stream that takes over at once skips nothing");
        last += Millisecond;

        // A stream that follows no clock neither continues the one before nor is continued.
        handover.Begin(Rate, TicksPerSecond, false);
        Check(handover.Take(BlockAt(last + 300 * Millisecond, 256)) == 0, "a stream that follows no clock skips nothing");
        handover.Begin(Rate, TicksPerSecond, true);
        Check(handover.Take(BlockAt(last + 900 * Millisecond, 256)) == 0, "nor does the stream after it");
        last += 900 * Millisecond;

        // A timeline that starts over continues nothing.
        handover.Forget();
        handover.Begin(Rate, TicksPerSecond, true);
        Check(handover.Take(BlockAt(last + 300 * Millisecond, 256)) == 0, "a timeline that started over continues nothing");
        last += 300 * Millisecond;

        // Hours between the streams neither overflow nor drift.
        constexpr std::int64_t Hours = 100;
        handover.Begin(Rate, TicksPerSecond, true);
        Check(handover.Take(BlockAt(last + TicksPerSecond * 3600 * Hours, 256)) == static_cast<std::uint64_t>(Rate) * 3600 * Hours - 256,
              "the time between streams is counted exactly over hours");
    }

    void TestOffline()
    {
        const std::unique_ptr<IAudioOutput> output = CreateOfflineAudioOutput();
        ProbeSource probe;
        Check(output->Kind() == AudioOutputBackend::Offline, "the offline output says what it is");
        Check(output->Start(probe).has_value(), "an output that is not open does not start");
        const auto devices = output->Devices();
        Check(std::holds_alternative<std::vector<AudioDeviceInfo>>(devices) && std::get<std::vector<AudioDeviceInfo>>(devices).empty(),
              "the offline output has no devices");
        const auto opened = output->Open(AudioOutputRequest{std::nullopt, 44100, 128});
        Check(std::holds_alternative<AudioOutputStream>(opened), "the offline output opens");
        if (const AudioOutputStream* const stream = std::get_if<AudioOutputStream>(&opened))
        {
            const bool asAsked = stream->sampleRate == 44100 && stream->blockFrames == 128;
            Check(asAsked && stream->bufferFrames == 0 && !stream->deviceIndex, "the offline output opens what was asked for, without a device");
            Check(!stream->realTime, "the offline output's stream follows no clock");
        }
        static_cast<void>(output->Update());
        Check(probe.blocks == 0, "an output that was not started renders nothing");
        Check(!output->Start(probe).has_value(), "the offline output starts");
        for (int update = 0; update < 3; ++update)
            static_cast<void>(output->Update());
        Check(probe.blocks == 3 && probe.frames == 3 * 128, "the offline output renders one block per Update");
        Check(probe.skippedFrames == 0 && probe.wrongSize == 0, "the offline output never skips");
        Check(probe.thread.load() == std::this_thread::get_id(), "the offline output renders on the thread that updates it");
        output->Stop();
        static_cast<void>(output->Update());
        Check(probe.blocks == 3, "a stopped output renders nothing");

        const auto defaults = CreateOfflineAudioOutput()->Open(AudioOutputRequest{});
        const AudioOutputStream* const stream = std::get_if<AudioOutputStream>(&defaults);
        Check(stream != nullptr && stream->sampleRate == 48000 && stream->blockFrames == 256, "the offline output defaults to 48000 Hz and 256 frames");
        Check(std::holds_alternative<std::string>(CreateOfflineAudioOutput()->Open(AudioOutputRequest{std::nullopt, 0, 0})), "a rate of 0 is refused");
    }

    void TestNoSound()
    {
        const std::unique_ptr<IAudioOutput> output = CreateNoSoundAudioOutput();
        ProbeSource probe;
        const auto opened = output->Open(AudioOutputRequest{});
        const AudioOutputStream* const stream = std::get_if<AudioOutputStream>(&opened);
        Check(stream != nullptr && output->Kind() == AudioOutputBackend::NoSound, "the silent output opens");
        if (stream == nullptr)
            return;
        Check(stream->sampleRate == 48000 && stream->blockFrames == 480 && stream->bufferFrames == 4800, "the silent output defaults to 48000 Hz, 10 ms blocks and a 100 ms buffer");
        Check(stream->realTime, "the silent output's stream follows the system clock");
        const auto begin = std::chrono::steady_clock::now();
        Check(!output->Start(probe).has_value(), "the silent output starts");
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        output->Stop();
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
        const std::uint64_t handed = probe.frames + probe.skippedFrames;
        const auto most = static_cast<std::uint64_t>(seconds * stream->sampleRate) + stream->bufferFrames + stream->blockFrames;
        Check(handed >= 48000 / 4 && handed <= most,
              "the silent output asks for sound at the pace of the clock (" + std::to_string(handed) + " frames in " + std::to_string(seconds) + " s)");
        Check(probe.wrongSize == 0 && probe.thread.load() != std::this_thread::get_id(), "the silent output renders whole blocks on its own thread");
        const std::uint64_t afterStop = probe.blocks;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        Check(probe.blocks == afterStop, "no block is asked for once Stop has returned");
        Check(!output->Start(probe).has_value(), "a stopped output starts again");
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        output->Close();
        Check(probe.blocks > afterStop, "an output started again renders again");
        Check(output->Start(probe).has_value(), "a closed output does not start");
    }

    // The mixer behind an output: what the Client starts is rendered by the output's thread.
    void TestMixerBehindOutput()
    {
        AudioMixer mixer{AudioMixerLimits{}};
        const std::unique_ptr<IAudioOutput> output = CreateNoSoundAudioOutput();
        const auto opened = output->Open(AudioOutputRequest{});
        const AudioOutputStream* const stream = std::get_if<AudioOutputStream>(&opened);
        if (stream == nullptr)
            return;
        mixer.Configure(stream->sampleRate);
        MemoryMixerSource source(2, 48000, std::vector<float>(2 * 4800, 0.5F));
        Check(!output->Start(mixer).has_value(), "the silent output starts with the mixer as its source");
        MixerVoiceStart start;
        start.source = &source;
        const auto voice = mixer.StartVoice(start);
        Check(std::holds_alternative<MixerVoiceId>(voice), "a voice starts while the output runs");
        bool ended = false;
        for (int wait = 0; wait < 200 && !ended; ++wait)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            mixer.Collect();
            ended = std::holds_alternative<MixerVoiceId>(voice) && !mixer.IsVoiceLive(std::get<MixerVoiceId>(voice));
        }
        Check(ended, "the output's thread plays a voice to its end");
        Check(mixer.Clock() > 4800, "the mixer's clock moves with the output");
        output->Close();
    }
}

int TestAudioOutputs()
{
    failureCount = 0;
    TestPacer();
    TestStreamHandover();
    TestOffline();
    TestNoSound();
    TestMixerBehindOutput();
    return failureCount;
}
