#include "MixerDeviceTests.h"

#include "TemporaryWave.h"

#include "PhantomCore.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <variant>
#include <vector>

using namespace PhantomCore;

// The PhantomAudio backend on devices, through the engine's contracts. How the library follows devices, keeps one
// timeline across streams and makes up for a device that moves the sound is tested in its own repository, with
// devices a test steers (Dependencies/PhantomAudio: system-devices).
namespace
{
    constexpr int Rate = 48000;

    void Require(const bool condition, const std::string& message)
    {
        if (!condition)
            throw std::runtime_error(message);
    }

    void Expect(const std::optional<std::string>& failed, const char* const what)
    {
        if (failed)
            throw std::runtime_error(std::string(what) + ": " + *failed);
    }

    void AKindWithoutAnOutputIsRefused()
    {
        const std::unique_ptr<IAudioBackend> backend = CreatePhantomAudioBackend();
        AudioConfig config;
        config.preferredBackend = AudioOutputBackend::Asio;
        const std::optional<std::string> failed = backend->Initialize(config);
        Require(failed && failed->find("ASIO") != std::string::npos, "ASIO must be refused by name until there is such an output.");

        // AudioSystem goes on to NoSound when it may not try WASAPI.
        AudioSystem audio;
        config.fallBackToWasapi = false;
        Expect(audio.Initialize(config, CreatePhantomAudioBackend, CreatePhantomAudioClipBackend), "fall back");
        Require(audio.ActiveOutput() == AudioOutputBackend::NoSound, "The fallback must end at NoSound.");
        Require(audio.SetOutputDriver(0).has_value(), "NoSound has no devices to choose from.");
    }

    void Wait(IAudioBackend& backend, const int milliseconds)
    {
        constexpr int Step = 2;
        for (int waited = 0; waited < milliseconds; waited += Step)
        {
            backend.Update();
            std::this_thread::sleep_for(std::chrono::milliseconds(Step));
        }
    }

    // Prints what the backend recorded since the last time; true when it told of a stream that plays.
    bool PrintRecords(IAudioBackend& backend)
    {
        bool playing = false;
        for (const std::string& record : backend.TakeRecords())
        {
            std::cout << "  " << record << '\n';
            playing = playing || record.find("audio: playing on") != std::string::npos;
        }
        return playing;
    }

    // The clock must go on, at about the system clock's pace, across what the test did to the stream.
    void RequireTheClockWentOn(IAudioBackend& backend, const char* const after)
    {
        constexpr int Milliseconds = 300;
        const auto began = std::chrono::steady_clock::now();
        const std::uint64_t before = backend.DspClock();
        Wait(backend, Milliseconds);
        const std::uint64_t mixed = backend.DspClock() - before;
        // A sleep lasts longer than it was asked to, so the time is measured.
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
        const double pace = static_cast<double>(mixed) / (static_cast<double>(backend.SampleRate()) * seconds);
        std::cout << "  " << after << ": the clock ran at " << pace << " of the system clock's pace\n";
        if (pace <= 0.8 || pace >= 1.2)
            static_cast<void>(PrintRecords(backend));
        Require(pace > 0.8 && pace < 1.2, std::string("The clock must keep its pace ") + after + ", not " + std::to_string(pace) + " of it.");
    }

    // Through WASAPI on this PC's devices, with a quiet tone.
    void ThisComputersDevices()
    {
        {
            AudioSystem audio;
            AudioConfig config;
            config.dspBufferLength = 480;
            Expect(audio.Initialize(config, CreatePhantomAudioBackend, CreatePhantomAudioClipBackend), "initialize");
            if (audio.ActiveOutput() != AudioOutputBackend::Wasapi)
            {
                std::cout << "This PC has no playback device that opens; the device part was skipped.\n";
                return;
            }
            Require(audio.DriverCount() >= 1 && audio.ActiveDriverIndex() == 0, "The default device must be in use and first in the list.");
            for (int update = 0; update < 100; ++update)
            {
                audio.Update();
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            const AudioClockSnapshot snapshot = audio.CaptureClockSnapshot();
            Require(snapshot.outputLatencyFrames > 0, "A device has a latency, and the clock snapshot must carry it.");
            std::cout << "  latency in the clock snapshot: " << snapshot.outputLatencyFrames << " frames at " << audio.SampleRate() << " Hz\n";
        }

        constexpr double Loudness = 0.05;
        std::vector<std::int16_t> tone(static_cast<std::size_t>(Rate) * 2 * 20);
        for (std::size_t frame = 0; frame < tone.size() / 2; ++frame)
        {
            const double sample = Loudness * std::sin(2.0 * std::numbers::pi * 440.0 * static_cast<double>(frame) / Rate);
            tone[frame * 2] = tone[frame * 2 + 1] = static_cast<std::int16_t>(sample * 32767.0);
        }
        const TemporaryWave wave("mixer-device-tone", 2, Rate, tone);

        // The backend is used directly: AudioSystem refuses a change of the buffer while the Client holds a clip or a
        // voice.
        const std::unique_ptr<IAudioBackend> backend = CreatePhantomAudioBackend();
        AudioConfig config;
        config.dspBufferLength = 480;
        Expect(backend->Initialize(config), "initialize");
        auto loaded = CreatePhantomAudioClipBackend(*backend, wave.path, AudioLoadMode::Sample);
        Require(std::holds_alternative<std::unique_ptr<IAudioClipBackend>>(loaded), "The tone must load.");
        const std::unique_ptr<IAudioClipBackend> clip = std::move(std::get<std::unique_ptr<IAudioClipBackend>>(loaded));
        auto played = clip->Play(AudioPlaybackSettings{}, nullptr);
        Require(std::holds_alternative<std::unique_ptr<IAudioVoiceBackend>>(played), "The tone must play.");
        const std::unique_ptr<IAudioVoiceBackend> voice = std::move(std::get<std::unique_ptr<IAudioVoiceBackend>>(played));
        const int rate = backend->SampleRate();
        bool told = PrintRecords(*backend);
        RequireTheClockWentOn(*backend, "on the default device");

        std::uint64_t clock = backend->DspClock();
        const auto requireOneTimeline = [&](const char* const after) {
            Require(voice->IsPlaying(), std::string("The tone must go on ") + after + ".");
            Require(backend->DspClock() >= clock && backend->SampleRate() == rate,
                    std::string("The clock and the rate must go on ") + after + ".");
            clock = backend->DspClock();
            RequireTheClockWentOn(*backend, after);
        };
        Expect(backend->SetDspBufferSize(128, 4), "a small buffer");
        Require(backend->DspBufferLength() == 128, "The stream must have blocks of the length asked for.");
        requireOneTimeline("after a change of the buffer");
        // The device's own buffer, and what the device says it takes.
        const AudioBufferLengths lengths = backend->DspBufferLengths();
        std::cout << "  the device's own buffer is " << lengths.own << " frames; it takes " << lengths.least << " to " << lengths.most
                  << " in steps of " << lengths.step << '\n';
        Require(lengths.own > 0 && lengths.Opens(lengths.own) && lengths.Opens(128), "The device must tell the buffers it takes.");
        Expect(backend->SetDspBufferSize(AudioOwnDspBufferLength, 4), "the device's own buffer");
        Require(backend->DspBufferLength() == lengths.own, "The device's own buffer must open when no length is asked for.");
        requireOneTimeline("on the device's own buffer");
        Expect(backend->SetDspBufferSize(128, 4), "the small buffer again");
        if (backend->DriverCount() > 1)
        {
            // A device that does not open (nothing is plugged into it) leaves the stream that played.
            if (const std::optional<std::string> failed = backend->SetOutputDriver(1))
                std::cout << "  another device did not open: " << *failed << '\n';
            else
                Require(backend->ActiveDriverIndex() == 1, "The device asked for must be in use.");
            requireOneTimeline("after another device");
            Expect(backend->SetOutputDriver(0), "the first device again");
        }
        // A chosen device is let go: the default one, first in the list, plays.
        Expect(backend->SetOutputDriver(0), "choose the device that plays");
        Expect(backend->UseDefaultOutputDriver(), "the default device again");
        Require(backend->ActiveDriverIndex() == 0, "The default device must play once the choice is let go.");
        requireOneTimeline("after letting go of the chosen device");
        Expect(backend->SetOutputBackend(AudioOutputBackend::NoSound), "NoSound");
        Require(backend->ActiveOutput() == AudioOutputBackend::NoSound && backend->DriverCount() == 0, "NoSound has no devices.");
        requireOneTimeline("after NoSound");
        Expect(backend->SetOutputBackend(AudioOutputBackend::Automatic), "back to the device");
        Require(backend->ActiveOutput() == AudioOutputBackend::Wasapi, "Automatic must be WASAPI again.");
        requireOneTimeline("back on the device");

        told = PrintRecords(*backend) || told;
        Require(told, "The engine record must say what plays.");
    }
}

int TestMixerDevices()
{
    try
    {
        AKindWithoutAnOutputIsRefused();
        ThisComputersDevices();
        std::cout << "Mixer devices passed.\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "Mixer devices failed: " << error.what() << '\n';
        return 1;
    }
}
