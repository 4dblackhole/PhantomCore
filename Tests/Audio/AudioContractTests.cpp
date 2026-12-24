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
    constexpr std::string_view NotOpened = "An audio output is started before it is opened.";
    constexpr std::string_view NoChannels = "A device sample format needs at least one channel.";
    constexpr std::string_view OtherLength = "The device buffer does not hold as many frames as the mix.";
    constexpr std::uint32_t Rate = 44100;
    constexpr double Speed = 1.5;

    // 32 stereo frames of silence.
    [[nodiscard]] const std::vector<float>& Stereo()
    {
        static const std::vector<float> samples(64, 0.0F);
        return samples;
    }

    // Needs no device: the output is never opened.
    void StartBeforeOpen()
    {
        struct Silence final : IAudioOutputSource
        {
            void Render(const AudioOutputBlock&) noexcept override {}
        } source;
        WasapiSharedOutput output;
        static_cast<void>(output.Start(source));
    }

    // 32 stereo frames into a device buffer for one.
    void WriteOtherLength()
    {
        std::array<std::byte, 2 * sizeof(float)> device{};
        DeviceSampleWriter({DeviceSampleEncoding::Float32, 2}).Write(Stereo(), device);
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
        cases.emplace_back("output-start-before-open", NotOpened, [] { StartBeforeOpen(); });
        cases.emplace_back("device-format-no-channels", NoChannels,
                           [] { static_cast<void>(DeviceSampleWriter({DeviceSampleEncoding::Float32, 0})); });
        cases.emplace_back("device-buffer-length", OtherLength, [] { WriteOtherLength(); });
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
