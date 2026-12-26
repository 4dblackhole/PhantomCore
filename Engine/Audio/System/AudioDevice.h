#pragma once

// Audio feature: the kinds of output and what is known of an output device.

#include <cstdint>
#include <limits>
#include <string>

namespace PhantomCore
{
enum class AudioOutputBackend
{
    Automatic,
    Wasapi,
    Asio,
    NoSound,
    // Mixes into nothing but AudioConfig::mixObserver, in stereo and only when told: each AudioSystem::Update mixes
    // one block (dspBufferLength) on the calling thread, as fast as it is called. Its clock snapshots count mixed sound
    // instead of real time, so whatever schedules by them runs at that pace. For an AudioSystem of its own beside the
    // one that is heard, such as the sound of a video file.
    Offline,
    // WASAPI with the device held alone: no other program is heard on it, and Windows' volume for this program does
    // not reach it. Asked for by name; Automatic never chooses it. PhantomAudio plays through Wasapi in its place
    // while the device cannot be held (ActiveOutput tells); FMOD has no such output and refuses it.
    WasapiExclusive,
};

// A mixer buffer length that asks for the output's own (AudioConfig::dspBufferLength, AudioSystem::SetDspBufferSize).
inline constexpr std::uint32_t AudioOwnDspBufferLength = 0;

// The mixer buffer lengths the output in use opens as they are asked for: `least`, then every `step` frames more, up
// to `most`. A shorter one opens `least`, one between two of them the next one up, a longer one `own`.
struct AudioBufferLengths
{
    // What AudioOwnDspBufferLength opens. 0 for a backend that has no length of its own and needs one named (FMOD).
    std::uint32_t own{};
    std::uint32_t least{1};
    std::uint32_t most{std::numeric_limits<std::uint32_t>::max()};
    std::uint32_t step{1};

    // Whether asking for `frames` opens a buffer of exactly that length.
    [[nodiscard]] constexpr bool Opens(const std::uint32_t frames) const noexcept
    {
        return frames >= least && frames <= most && (frames - least) % step == 0;
    }
};

struct AudioDeviceInfo
{
    AudioOutputBackend backend{AudioOutputBackend::Automatic};
    // The device's place in the output's driver list (OutputDrivers fills every entry).
    int driverIndex{};
    std::string name;
    int sampleRate{};
    int speakerChannels{};
};
} // namespace PhantomCore
