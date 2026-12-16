#include "AudioPcmDecoder.h"
#include "Submodules/PcmDecoders.h"

#include <Contract/ContractFailure.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <string_view>
#include <utility>
#include <variant>

namespace PhantomCore
{
namespace
{
    using FileHeader = std::array<unsigned char, 10>;

    [[nodiscard]] bool StartsWith(const FileHeader& header, const std::string_view magic) noexcept
    {
        return magic.size() <= header.size() &&
            std::equal(magic.begin(), magic.end(), header.begin(),
                       [](const char expected, const unsigned char actual)
                       { return static_cast<unsigned char>(expected) == actual; });
    }

    enum class AudioCodec : std::uint8_t
    {
        Vorbis,
        Mp3,
        Other, // Media Foundation decides.
    };

    // The codec of the file, from its content, or the reason it could not be opened or its header does not read.
    std::variant<AudioCodec, std::string> ProbeCodec(const std::filesystem::path& path)
    {
        std::ifstream input(path, std::ios::binary);
        if (!input)
            return "Could not open the audio file for PCM decoding.";
        FileHeader header{};
        input.read(reinterpret_cast<char*>(header.data()), header.size());
        if (input.gcount() < 4)
            return "Audio file has an incomplete header.";
        if (StartsWith(header, "OggS"))
            return AudioCodec::Vorbis;

        // Probe the codec after ID3 rather than trusting the filename extension.
        // AAC may also have ID3, so a tag alone must not select the MP3 decoder.
        if (StartsWith(header, "ID3") && input.gcount() == 10)
        {
            std::uint32_t bytes{};
            for (std::size_t i = 6; i < 10; ++i)
            {
                if (header[i] & 0x80)
                    return "Invalid ID3 size in the audio header.";
                bytes = (bytes << 7) | header[i];
            }
            const auto footer = header[3] == 4 && (header[5] & 0x10) ? 10 : 0;
            input.clear();
            input.seekg(static_cast<std::streamoff>(10) + bytes + footer);
            input.read(reinterpret_cast<char*>(header.data()), 4);
        }
        const bool mp3 = input.gcount() >= 4 && header[0] == 0xff &&
                         (header[1] & 0xe0) == 0xe0 && (header[1] & 6) == 2 &&
                         (header[1] & 0x18) != 8 && (header[2] & 0xf0) != 0xf0 &&
                         (header[2] & 0x0c) != 0x0c;
        return mp3 ? AudioCodec::Mp3 : AudioCodec::Other;
    }
}

std::optional<std::string> TryDecodeAudioPcm(const std::filesystem::path& path,
                                             const std::stop_token stop, const AudioPcmConsumer& consume)
{
    if (stop.stop_requested())
        return std::nullopt;
    if (!consume)
        FailContract("PCM decoding requires a consumer.");
    auto codec = ProbeCodec(path);
    if (std::string* const unopened = std::get_if<std::string>(&codec))
        return std::move(*unopened);
    if (std::get<AudioCodec>(codec) == AudioCodec::Vorbis)
        return DecodeVorbis(path, stop, consume);
    if (std::get<AudioCodec>(codec) == AudioCodec::Mp3)
        return DecodeMp3(path, stop, consume);
    return DecodeMediaFoundation(path, stop, consume);
}

std::variant<std::unique_ptr<ISeekablePcm>, std::string> OpenSeekablePcm(const std::filesystem::path& path,
                                                                        const std::stop_token stop)
{
    auto codec = ProbeCodec(path);
    if (std::string* const unopened = std::get_if<std::string>(&codec))
        return std::move(*unopened);
    if (std::get<AudioCodec>(codec) == AudioCodec::Vorbis)
        return OpenSeekableVorbis(path, stop);
    if (std::get<AudioCodec>(codec) == AudioCodec::Mp3)
        return OpenSeekableMp3(path, stop);
    return std::unique_ptr<ISeekablePcm>{};
}

} // namespace PhantomCore
