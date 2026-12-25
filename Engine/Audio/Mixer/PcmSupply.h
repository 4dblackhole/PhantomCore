#pragma once
// Audio feature (internal): keeps a PcmWindow filled from a file that is decoded in blocks.

#include "Decode/PcmBlockStream.h"
#include "Mixer/PcmWindow.h"

#include <memory>
#include <stop_token>
#include <thread>

namespace PhantomCore
{
// Owns the file's block stream and the thread that copies from its blocks, which are behind a lock, to the window.
// The stream is told where the mixer reads, not where this thread does, so its blocks change places as they are heard.
class PcmSupply final
{
public:
    // The stream's format is known (`window` was made from it).
    PcmSupply(std::unique_ptr<PcmBlockStream> stream, std::shared_ptr<PcmWindow> window);
    // Stops the thread, closes the window and lets go of the file and the blocks.
    ~PcmSupply();
    PcmSupply(const PcmSupply&) = delete;
    PcmSupply& operator=(const PcmSupply&) = delete;

private:
    void Run(const std::stop_token& stop);

    const std::unique_ptr<PcmBlockStream> stream_;
    // Shared with the clip, its voices and the mixer core: the mixer's thread reads what the window holds until the
    // last voice's end is collected, which can be after the file is closed.
    const std::shared_ptr<PcmWindow> window_;
    // Declared last: it uses everything above, so it stops first.
    std::jthread thread_;
};

} // namespace PhantomCore
