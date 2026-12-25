#include "Mixer/PcmSupply.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>

namespace PhantomCore
{
PcmSupply::PcmSupply(std::unique_ptr<PcmBlockStream> stream, std::shared_ptr<PcmWindow> window)
    : stream_(std::move(stream)), window_(std::move(window)),
      thread_([this](const std::stop_token& stop) { Run(stop); })
{
}

PcmSupply::~PcmSupply()
{
    thread_.request_stop();
    thread_.join();
    window_->Close("The clip of the sound was released.");
}

void PcmSupply::Run(const std::stop_token& stop)
{
    // The place the stream was asked for last.
    std::optional<std::uint64_t> asked;
    while (!stop.stop_requested())
    {
        const PcmBlockStream::State state = stream_->Current();
        if (const std::string* const failed = std::get_if<std::string>(&state))
        {
            window_->Close(*failed);
            return;
        }
        const PcmWindow::Place target = window_->Target();
        // Never Arrive: then the stream takes the place from here alone, and reading ahead does not move it.
        if (asked != target.frame)
            stream_->Request(target.frame);
        asked = target.frame;
        // A start waits until the seconds behind it are decoded too; what plays already takes all there is.
        if (target.read || stream_->Available(target.frame))
            window_->Fill(target.frame, [this](const std::uint64_t frame, const std::span<float> samples) {
                return stream_->Read(frame, samples);
            });
        window_->WaitForTurn(stop);
    }
}

} // namespace PhantomCore
