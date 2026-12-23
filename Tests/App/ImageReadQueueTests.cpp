#include "ImageReadQueueTests.h"
#include "TestPng.h"
#include "Texture/ImageReadQueue.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>

using namespace PhantomCore;
using D3D12Detail::FinishedImageRead;
using D3D12Detail::ImageReadQueue;

namespace
{
    int failureCount = 0;

    void Check(const bool condition, const std::string_view message)
    {
        if (condition)
            return;
        ++failureCount;
        std::cerr << "Image read queue test: " << message << '\n';
    }

    constexpr std::uint32_t SmallSide = 8, OtherSide = 16;
    // Not a power of two, so a whole number of its mip chains never equals the pixel limit.
    constexpr std::uint32_t LargeSide = 1000;
    // Reads started beyond the ones whose pixels reach the limit.
    constexpr std::size_t ReadsPastLimit = 4;
    constexpr std::chrono::seconds LongestWait{120};
    constexpr std::chrono::milliseconds PauseCheck{300};
    constexpr unsigned ChurnSteps = 4'000;

    void WriteSolid(const std::filesystem::path &path, const std::uint32_t side)
    {
        TestPng::Write(path, side, side, [](std::uint32_t, std::uint32_t) { return TestPng::Rgba{10, 20, 30, 255}; });
    }

    // The next finished read, waited for.
    [[nodiscard]] std::optional<FinishedImageRead> Next(ImageReadQueue &queue)
    {
        queue.WaitForFinished();
        return queue.TakeFinished();
    }

    [[nodiscard]] const D3D12Detail::DecodedImage *Pixels(const std::optional<FinishedImageRead> &read)
    {
        return read ? std::get_if<D3D12Detail::DecodedImage>(&read->image) : nullptr;
    }

    [[nodiscard]] bool HasSide(const std::optional<FinishedImageRead> &read, const std::uint32_t side)
    {
        const auto *const pixels = Pixels(read);
        return pixels != nullptr && pixels->width == side && pixels->height == side;
    }

    struct Files
    {
        std::filesystem::path small, other, large, missing, broken;
    };

    // Reads finish in the order they were started, each with its own file's pixels or reason.
    void TestOrder(const Files &files)
    {
        ImageReadQueue queue;
        Check(queue.Outstanding() == 0 && !queue.TakeFinished(), "A new queue holds nothing.");
        queue.WaitForFinished();
        const std::uint64_t first = queue.Start({files.small, 0, {}});
        const std::uint64_t second = queue.Start({files.missing, 0, {}});
        const std::uint64_t third = queue.Start({files.other, 0, {}});
        Check(first != 0 && first < second && second < third, "Every read gets its own id, never 0.");
        Check(queue.Outstanding() == 3, "Three reads are outstanding until they are taken.");
        const auto a = Next(queue), b = Next(queue), c = Next(queue);
        Check(a && a->id == first && HasSide(a, SmallSide), "The first read finishes first, with its file's pixels.");
        Check(a && Pixels(a) != nullptr && Pixels(a)->stamp.has_value(), "A file's own pixels carry its stamp.");
        Check(b && b->id == second && std::holds_alternative<std::string>(b->image),
              "A missing file finishes with a reason, in its turn.");
        Check(c && c->id == third && HasSide(c, OtherSide), "The third read finishes third.");
        Check(queue.Outstanding() == 0 && !queue.TakeFinished(), "Taken reads are gone.");
        queue.WaitForFinished();
    }

    // A file that does not decode gives its fallback's pixels, without a stamp; its own reason when neither decodes.
    void TestFallback(const Files &files)
    {
        ImageReadQueue queue;
        static_cast<void>(queue.Start({files.missing, 0, files.small}));
        static_cast<void>(queue.Start({files.broken, 0, files.other}));
        static_cast<void>(queue.Start({files.small, 0, files.other}));
        static_cast<void>(queue.Start({files.missing, 0, files.broken}));
        static_cast<void>(queue.Start({files.large, SmallSide, files.small}));
        const auto missing = Next(queue), broken = Next(queue), own = Next(queue), neither = Next(queue), stepped = Next(queue);
        Check(HasSide(missing, SmallSide) && !Pixels(missing)->stamp, "A missing file reads its fallback, without a stamp.");
        Check(HasSide(broken, OtherSide) && !Pixels(broken)->stamp, "A broken file reads its fallback, without a stamp.");
        Check(HasSide(own, SmallSide) && Pixels(own)->stamp.has_value(), "A file that decodes does not use its fallback.");
        const auto alone = D3D12Detail::DecodeImageFile(files.missing, 0);
        Check(neither && std::holds_alternative<std::string>(neither->image) &&
                  std::get<std::string>(neither->image) == std::get<std::string>(alone),
              "When the fallback fails too, the reason is the file's own.");
        Check(Pixels(stepped) != nullptr && Pixels(stepped)->width < LargeSide && Pixels(stepped)->reduced,
              "A read keeps its size step.");
    }

    // A cancelled read is never handed out, whether it waited, was being decoded or had finished.
    void TestCancel(const Files &files)
    {
        ImageReadQueue queue;
        const std::uint64_t kept = queue.Start({files.large, 0, {}});
        std::vector<std::uint64_t> cancelled;
        for (int read = 0; read < 40; ++read)
            cancelled.push_back(queue.Start({files.large, 0, {}}));
        for (const std::uint64_t id : cancelled)
            queue.Cancel(id);
        Check(queue.Outstanding() == 1, "Cancelled reads are not outstanding.");
        const auto first = Next(queue);
        Check(first && first->id == kept && HasSide(first, LargeSide), "The read that was not cancelled finishes.");
        queue.WaitForFinished();
        Check(!queue.TakeFinished() && queue.Outstanding() == 0, "No cancelled read is handed out.");

        const std::uint64_t finished = queue.Start({files.small, 0, {}});
        queue.WaitForFinished();
        Check(queue.WaitingPixelBytes() > 0, "Finished pixels wait to be taken.");
        queue.Cancel(finished);
        Check(!queue.TakeFinished() && queue.WaitingPixelBytes() == 0, "A finished read that is cancelled gives its pixels up.");
        queue.Cancel(finished);
        queue.Cancel(0);
        queue.Cancel(finished + 1'000);
        Check(queue.Outstanding() == 0, "Cancelling an unknown id does nothing.");

        // Being decoded: the large file is still read when the cancel arrives, or has finished; neither hands it out.
        const std::uint64_t decoding = queue.Start({files.large, 0, {}});
        const std::uint64_t after = queue.Start({files.small, 0, {}});
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        queue.Cancel(decoding);
        const auto next = Next(queue);
        Check(next && next->id == after, "A read cancelled while it is decoded is dropped; the next one finishes.");
    }

    // Finished pixels that nobody takes stop the worker at the limit, and taking them starts it again.
    void TestPixelLimit(const Files &files)
    {
        ImageReadQueue queue;
        static_cast<void>(queue.Start({files.large, 0, {}}));
        const auto first = Next(queue);
        if (Pixels(first) == nullptr)
        {
            Check(false, "The large file does not decode.");
            return;
        }
        const std::uint64_t each = Pixels(first)->pixels.size();
        const std::size_t reachLimit = static_cast<std::size_t>((ImageReadQueue::WaitingPixelLimit + each - 1) / each);
        const std::size_t reads = reachLimit + ReadsPastLimit;
        for (std::size_t read = 0; read < reads; ++read)
            static_cast<void>(queue.Start({files.large, 0, {}}));
        const auto deadline = std::chrono::steady_clock::now() + LongestWait;
        while (queue.WaitingPixelBytes() < ImageReadQueue::WaitingPixelLimit && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        std::this_thread::sleep_for(PauseCheck);
        Check(queue.WaitingPixelBytes() == reachLimit * each,
              "The worker reads on while finished pixels wait at the limit: " + std::to_string(queue.WaitingPixelBytes()) +
                  " bytes, " + std::to_string(reachLimit * each) + " expected.");
        Check(queue.Outstanding() == reads, "Reads behind the limit stay outstanding.");
        std::size_t taken = 0;
        while (taken < reads)
        {
            const auto next = Next(queue);
            if (!next)
                break;
            Check(HasSide(next, LargeSide), "A read behind the limit finishes with its pixels.");
            ++taken;
        }
        Check(taken == reads && queue.Outstanding() == 0, "Every read finishes once the pixels before it are taken.");
    }

    // A queue that goes away with reads waiting and one being decoded returns, and reads nothing more.
    void TestDestruction(const Files &files)
    {
        const auto start = std::chrono::steady_clock::now();
        {
            ImageReadQueue queue;
            for (int read = 0; read < 200; ++read)
                static_cast<void>(queue.Start({files.large, 0, {}}));
        }
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        std::cout << "Image read queue: 200 waiting reads dropped in " << seconds * 1000.0 << " ms\n";
        {
            ImageReadQueue untouched;
        }
    }

    // Reads started, cancelled and taken in a changing order: every read that was not cancelled is handed out once,
    // and none that was cancelled.
    void TestChurn(const Files &files)
    {
        ImageReadQueue queue;
        std::set<std::uint64_t> waited, taken, cancelled;
        std::uint32_t random = 1;
        const auto take = [&](const FinishedImageRead &read) {
            Check(waited.erase(read.id) == 1, "A read was handed out that nobody waits for.");
            Check(taken.insert(read.id).second, "A read was handed out twice.");
            Check(!cancelled.contains(read.id), "A cancelled read was handed out.");
        };
        for (unsigned step = 0; step < ChurnSteps; ++step)
        {
            random = random * 1'664'525U + 1'013'904'223U;
            const std::uint32_t choice = (random >> 16) % 8;
            if (choice < 4)
                waited.insert(queue.Start({(random & 0x100U) != 0 ? files.small : files.missing, 0, {}}));
            else if (choice < 6 && !waited.empty())
            {
                const auto victim = std::next(waited.begin(), static_cast<std::ptrdiff_t>((random >> 8) % waited.size()));
                queue.Cancel(*victim);
                cancelled.insert(*victim);
                waited.erase(victim);
            }
            else if (const auto finished = queue.TakeFinished())
                take(*finished);
        }
        while (!waited.empty())
        {
            const auto next = Next(queue);
            if (!next)
                break;
            take(*next);
        }
        Check(waited.empty() && queue.Outstanding() == 0, "Reads were lost: " + std::to_string(waited.size()));
        std::cout << "Image read queue churn: " << taken.size() << " taken, " << cancelled.size() << " cancelled\n";
    }
} // namespace

int TestImageReadQueue()
{
    failureCount = 0;
    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto directory = std::filesystem::temp_directory_path() / ("phantomcore-image-reads-" + std::to_string(nonce));
    try
    {
        std::filesystem::create_directories(directory);
        const Files files{directory / "small.png", directory / "other.png", directory / "large.png",
                          directory / "missing.png", directory / "broken.png"};
        WriteSolid(files.small, SmallSide);
        WriteSolid(files.other, OtherSide);
        WriteSolid(files.large, LargeSide);
        std::ofstream(files.broken, std::ios::binary) << "no image";
        TestOrder(files);
        TestFallback(files);
        TestCancel(files);
        TestPixelLimit(files);
        TestDestruction(files);
        TestChurn(files);
    }
    catch (const std::exception &error)
    {
        ++failureCount;
        std::cerr << "Image read queue test: " << error.what() << '\n';
    }
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
    std::cout << (failureCount == 0 ? "Image read queue tests passed.\n" : "Image read queue tests failed.\n");
    return failureCount;
}
