#pragma once

// Audio feature: the kinds of output and what is known of an output device.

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
