#pragma once

#include "PhantomCore.h"

#include <array>

// The audio backends, for tests that hold every one of them to the same contract.
struct TestedBackend
{
    const char* name;
    PhantomCore::AudioBackendFactory system;
    PhantomCore::AudioClipBackendFactory clip;
};
inline constexpr TestedBackend FmodBackend{"FMOD", PhantomCore::CreateFmodAudioBackend, PhantomCore::CreateFmodAudioClipBackend};
inline constexpr TestedBackend PhantomAudioTestedBackend{"PhantomAudio", PhantomCore::CreatePhantomAudioBackend,
                                                         PhantomCore::CreatePhantomAudioClipBackend};
inline constexpr std::array TestedBackends{FmodBackend, PhantomAudioTestedBackend};
