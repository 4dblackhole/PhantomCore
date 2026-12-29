#pragma once

#include "PhantomCore.h"

#include <array>

// The audio backends, for tests that hold every one of them to the same contract. A new one is added here.
struct TestedBackend
{
    const char* name;
    PhantomCore::AudioBackendFactory system;
    PhantomCore::AudioClipBackendFactory clip;
};
inline constexpr TestedBackend PhantomAudioTestedBackend{"PhantomAudio", PhantomCore::CreatePhantomAudioBackend,
                                                         PhantomCore::CreatePhantomAudioClipBackend};
inline constexpr std::array TestedBackends{PhantomAudioTestedBackend};
