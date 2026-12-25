#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <variant>

namespace PhantomCore
{
struct PcmFormat
{
    std::uint32_t channels{}, rate{};
    // Source frames without codec priming and padding. Some files say a little more than they hold.
    std::uint64_t frames{};
};

// Reads a file's PCM from any frame, sample for sample what TryDecodeAudioPcm gives there. One thread uses it at a time.
// Data that does not decode ends the reader: Read gives no more frames, Seek fails, and Failure says why.
class ISeekablePcm
{
public:
    virtual ~ISeekablePcm() = default;
    [[nodiscard]] virtual const PcmFormat& Format() const noexcept = 0;
    // The next frames, interleaved. Fewer frames than fit only at the end of the source, or when it was stopped.
    [[nodiscard]] virtual std::size_t Read(std::span<float> samples) = 0;
    // Makes `frame` the next one read. False when the source ends before it or the reader was stopped.
    [[nodiscard]] virtual bool Seek(std::uint64_t frame) = 0;
    // Why the data stopped decoding; nothing while it decodes.
    [[nodiscard]] virtual const std::optional<std::string>& Failure() const noexcept = 0;
};

// The reader, null for a codec that cannot be read this way (the whole file has to be decoded), or the reason the
// file does not open or decode. `stop` ends a call of the reader early; what it gave is then not used.
[[nodiscard]] std::variant<std::unique_ptr<ISeekablePcm>, std::string> OpenSeekablePcm(
    const std::filesystem::path& path, std::stop_token stop);

// What opens a file's reader for a source read in blocks: OpenSeekablePcm, or a test's own, which makes a reader
// that stops decoding where the test wants.
using SeekablePcmOpener =
    std::function<std::variant<std::unique_ptr<ISeekablePcm>, std::string>(const std::filesystem::path&, std::stop_token)>;

} // namespace PhantomCore
