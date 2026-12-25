#include "AudioContractTests.h"
#include "PhantomCore.h"

#include <array>
#include <cstddef>
#include <vector>

using namespace PhantomCore;

namespace
{
    constexpr std::string_view NoConsumer = "PCM decoding requires a consumer.";
    constexpr std::string_view BadFrames = "PCM to time-stretch needs whole frames of 1..32 channels at a known sample rate.";
    constexpr std::string_view BadRate = "The time-stretch rate must be 0.5..2.0.";
    constexpr std::uint32_t Rate = 44100;
    constexpr double Speed = 1.5;

    // 32 stereo frames of silence.
    [[nodiscard]] const std::vector<float>& Stereo()
    {
        static const std::vector<float> samples(64, 0.0F);
        return samples;
    }

    [[nodiscard]] std::vector<ContractCase> MakeCases()
    {
        std::vector<ContractCase> cases;
        cases.emplace_back("decode-without-consumer", NoConsumer,
                           [] { static_cast<void>(TryDecodeAudioPcm("never-opened.ogg", {}, {})); });
        cases.emplace_back("stretch-channels", BadFrames,
                           [] { static_cast<void>(TimeStretchPcm(Stereo(), 33, Rate, Speed, {})); });
        cases.emplace_back("stretch-partial-frame", BadFrames,
                           [] { static_cast<void>(TimeStretchPcm(std::span{Stereo()}.first(63), 2, Rate, Speed, {})); });
        cases.emplace_back("stretch-rate", BadRate, [] { static_cast<void>(TimeStretchPcm(Stereo(), 2, Rate, 2.5, {})); });
        return cases;
    }
} // namespace

std::span<const ContractCase> AudioContractCases()
{
    static const std::vector<ContractCase> cases = MakeCases();
    return cases;
}

int TestAudioContracts()
{
    return BreaksEveryContract(AudioContractCases(), "Audio contracts") ? 0 : 1;
}
