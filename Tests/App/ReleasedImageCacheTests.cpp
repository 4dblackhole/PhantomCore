#include "ReleasedImageCacheTests.h"
#include "PhantomCore.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace PhantomCore;

namespace
{
    // Allocations of this process, counted by the replaced operator new below.
    std::atomic<std::uint64_t> allocationCount{};
} // namespace

// The test executable's own global allocation functions: plain malloc and free, with a count.
_Ret_notnull_ _Post_writable_byte_size_(size) void *operator new(const std::size_t size)
{
    ++allocationCount;
    if (void *const memory = std::malloc(size == 0 ? 1 : size))
        return memory;
    throw std::bad_alloc();
}
void operator delete(void *const memory) noexcept { std::free(memory); }
void operator delete(void *const memory, std::size_t) noexcept { std::free(memory); }

namespace
{
    int failureCount = 0;

    void Check(const bool condition, const std::string_view description)
    {
        if (!condition)
        {
            ++failureCount;
            std::cerr << "FAILED: " << description << '\n';
        }
    }

    using Entry = ReleasedImageCache::Entry;

    [[nodiscard]] Entry Image(std::wstring path, const std::uint64_t slot, const std::uint64_t bytes = 1,
                              const std::uint32_t step = 0, const bool reduced = false)
    {
        Entry entry;
        entry.path = std::move(path);
        entry.step = step;
        entry.reduced = reduced;
        entry.slot = slot;
        entry.bytes = bytes;
        return entry;
    }

    // The slots pushed out after a Keep, oldest first.
    [[nodiscard]] std::vector<std::uint64_t> Evict(ReleasedImageCache &cache)
    {
        std::vector<std::uint64_t> slots;
        while (const auto entry = cache.TakeEvicted())
            slots.push_back(entry->slot);
        return slots;
    }

    [[nodiscard]] std::uint64_t SlotOf(const std::optional<Entry> &entry) { return entry ? entry->slot : 0; }

    void TestLimits()
    {
        ReleasedImageCache three({3, 100});
        for (std::uint64_t slot = 1; slot <= 3; ++slot)
            Check(three.Keep(Image(L"p" + std::to_wstring(slot), slot)), "An image within the limits is kept.");
        Check(Evict(three).empty() && three.Count() == 3 && three.Bytes() == 3, "Nothing leaves at the limit itself.");
        Check(three.Keep(Image(L"p4", 4)) && Evict(three) == std::vector<std::uint64_t>{1},
              "One over: the oldest leaves.");
        // Taken and kept again, p2 is the newest.
        auto again = three.Take(L"p2", 0);
        Check(SlotOf(again) == 2 && three.Count() == 2 && three.Bytes() == 2, "A taken image is out of the cache.");
        Check(three.Keep(std::move(*again)) && three.Keep(Image(L"p5", 5)), "It can be kept again.");
        Check(Evict(three) == std::vector<std::uint64_t>{3}, "An image used again is not the oldest any more.");

        ReleasedImageCache bytes({10, 100});
        for (std::uint64_t slot = 1; slot <= 4; ++slot)
            Check(bytes.Keep(Image(L"p" + std::to_wstring(slot), slot, 25)), "Four quarters fit.");
        Check(Evict(bytes).empty() && bytes.Bytes() == 100, "The byte limit itself is allowed.");
        Check(bytes.Keep(Image(L"big", 5, 60)) && Evict(bytes) == std::vector<std::uint64_t>{1, 2, 3},
              "One large image pushes out as many as it needs.");
        Check(bytes.Count() == 2 && bytes.Bytes() == 85, "The bytes follow what left.");
        Check(bytes.Keep(Image(L"all", 6, 100)) && Evict(bytes) == std::vector<std::uint64_t>{4, 5},
              "An image as large as the limit stays alone.");
        Check(!bytes.Keep(Image(L"larger", 7, 101)) && bytes.Count() == 1,
              "One over the byte limit is refused and pushes nothing out.");

        ReleasedImageCache none;
        Check(!none.Keep(Image(L"p", 1)) && none.Count() == 0 && none.Bytes() == 0, "No limits keep nothing.");
        Check(!none.Take(L"p", 0) && !none.TakeEvicted() && !none.TakeOldestReusable(~0ULL),
              "And have nothing to take.");

        // A caller that leaves images over the limit cannot make the storage grow.
        ReleasedImageCache two({2, 100});
        Check(two.Keep(Image(L"a", 1)) && two.Keep(Image(L"b", 2)) && two.Keep(Image(L"c", 3)), "One over is kept.");
        Check(!two.Keep(Image(L"d", 4)), "Until it is taken out nothing more is kept.");
        Check(Evict(two) == std::vector<std::uint64_t>{1} && two.Keep(Image(L"d", 4)), "Then it goes on.");
        two.Clear();
        Check(two.Count() == 0 && two.Bytes() == 0 && !two.HoldsPath(L"d"), "Clear forgets every image.");
    }

    void TestKeys()
    {
        ReleasedImageCache cache({16, 1000});
        Check(cache.Keep(Image(L"skin/note.png", 1, 1, 64, true)) &&
                  cache.Keep(Image(L"skin/note.png", 2, 1, 256, true)) &&
                  cache.Keep(Image(L"skin/note.png2", 3)),
              "Steps and paths are images of their own.");
        Check(!cache.HoldsPath(L"skin/note") && !cache.HoldsPath(L"skin/note.pn") && cache.HoldsPath(L"skin/note.png"),
              "A path is never matched by its beginning.");
        Check(!cache.Take(L"skin/note.png", 128) && !cache.Take(L"skin/note.png", 0), "Take wants the very step.");
        Check(cache.Hits() == 0, "A miss is no hit.");
        Check(cache.Covers(L"skin/note.png", 128) && !cache.Covers(L"skin/note.png", 512) &&
                  !cache.Covers(L"skin/note.png", 0),
              "A reduced image covers its step and smaller ones, never the file's size.");
        Check(SlotOf(cache.TakeCovering(L"skin/note.png", 64)) == 1, "The smallest covering step answers.");
        Check(SlotOf(cache.TakeCovering(L"skin/note.png", 64)) == 2, "Then the next larger one.");
        Check(!cache.TakeCovering(L"skin/note.png", 64) && cache.Hits() == 2, "Each answer is one hit.");

        Check(cache.Keep(Image(L"bg", 4)) && cache.Keep(Image(L"bg", 5, 1, 1024, true)),
              "A file-size read and a step of it.");
        Check(SlotOf(cache.TakeCovering(L"bg", 512)) == 5, "The file-size read answers last, though it is older.");
        Check(SlotOf(cache.TakeCovering(L"bg", 512)) == 4, "But it answers.");
        Check(cache.Keep(Image(L"small", 6, 1, 64, false)), "A file no larger than its step is not reduced.");
        Check(SlotOf(cache.TakeCovering(L"small", 0)) == 6, "So it covers every step and the file's size.");
        Check(SlotOf(cache.Take(L"skin/note.png2", 0)) == 3 && cache.Count() == 0 && cache.Bytes() == 0,
              "Nothing is left over.");
    }

    void TestStaleImages()
    {
        ReleasedImageCache cache({16, 1000});
        const ImageFileStamp old{10, 100}, now{10, 101};
        const auto keep = [&cache](std::wstring path, const std::uint64_t slot, const std::uint32_t step,
                                   const ImageFileStamp stamp)
        {
            Entry entry = Image(std::move(path), slot, 1, step, step != 0);
            entry.stamp = stamp;
            Check(cache.Keep(std::move(entry)), "Every version is kept.");
        };
        keep(L"a", 1, 64, old);
        keep(L"b", 2, 64, old);
        keep(L"a", 3, 128, now);
        keep(L"a", 4, 0, old);
        Check(!cache.TakeStale(L"c", std::nullopt), "Another path's file outdates nothing.");
        Check(SlotOf(cache.TakeStale(L"a", now)) == 1 && SlotOf(cache.TakeStale(L"a", now)) == 4 &&
                  !cache.TakeStale(L"a", now),
              "A changed file outdates every step read before, and only those.");
        Check(cache.Count() == 2 && cache.Hits() == 0, "The current read and the other path stay; none was a hit.");
        Check(SlotOf(cache.TakeStale(L"a", std::nullopt)) == 3 && !cache.HoldsPath(L"a"),
              "A file that is gone outdates all.");
        Check(SlotOf(cache.TakeStale(L"b", ImageFileStamp{11, 100})) == 2, "A size alone tells versions apart.");
    }

    void TestReusableSlots()
    {
        ReleasedImageCache cache({16, 1000});
        const auto keep = [&cache](const std::uint64_t slot, const std::uint64_t reusableAt)
        {
            Entry entry = Image(L"p" + std::to_wstring(slot), slot);
            entry.reusableAt = reusableAt;
            Check(cache.Keep(std::move(entry)), "It is kept.");
        };
        // Used again in between, the older entry may have to wait longer.
        keep(1, 9);
        keep(2, 5);
        keep(3, 5);
        Check(!cache.TakeOldestReusable(4), "No slot is given while its frames may still run.");
        Check(SlotOf(cache.TakeOldestReusable(5)) == 2, "The oldest of those that may go.");
        Check(SlotOf(cache.TakeOldestReusable(9)) == 1 && SlotOf(cache.TakeOldestReusable(9)) == 3, "Then in order.");
        Check(cache.Count() == 0 && cache.Hits() == 0, "Giving up a slot is no hit.");
    }

    // Four times as many images as are kept, used in a changing order: the limits hold at every step, every slot is
    // either in the cache or handed back once, and nothing allocates after the constructor.
    void TestChurn()
    {
        constexpr std::size_t Kept = 256, Files = 4 * Kept, Rounds = 200'000;
        constexpr std::uint64_t Bytes = 700 * Kept / 2;
        std::vector<std::wstring> paths;
        for (std::size_t file = 0; file < Files; ++file)
            paths.push_back(L"d:/songs/a folder name long enough to need its own memory/bg-" + std::to_wstring(file) +
                            L".png");
        ReleasedImageCache cache({Kept, Bytes});
        std::vector<char> held(Files, 0);
        std::uint64_t heldBytes = 0, handedBack = 0, hits = 0;
        bool consistent = true, bounded = true;
        const auto drop = [&](Entry &entry)
        {
            consistent = consistent && held[entry.slot] == 1;
            held[entry.slot] = 0;
            heldBytes -= entry.bytes;
            // The caller's path string comes back as it went in.
            paths[entry.slot] = std::move(entry.path);
        };
        const std::uint64_t before = allocationCount;
        const auto start = std::chrono::steady_clock::now();
        std::uint32_t random = 1;
        for (std::size_t round = 0; round < Rounds; ++round)
        {
            random = random * 1'664'525U + 1'013'904'223U;
            const std::size_t file = (random >> 8) % Files;
            if (held[file] != 0)
            {
                auto taken = cache.TakeCovering(L"d:/songs/no such file.png", 0);
                consistent = consistent && !taken;
                // The path moved into the cache, so it is spelled out again only here, in a fixed buffer.
                wchar_t name[128]{};
                std::swprintf(name, std::size(name),
                              L"d:/songs/a folder name long enough to need its own memory/bg-%zu.png", file);
                taken = cache.Take(name, 0);
                consistent = consistent && taken && taken->slot == file;
                if (taken)
                    drop(*taken);
                ++hits;
            }
            Entry entry;
            entry.path = std::move(paths[file]);
            entry.slot = file;
            entry.bytes = 100 + file % 600;
            entry.reusableAt = round;
            const std::uint64_t bytes = entry.bytes;
            consistent = cache.Keep(std::move(entry)) && consistent;
            held[file] = 1;
            heldBytes += bytes;
            while (auto evicted = cache.TakeEvicted())
            {
                drop(*evicted);
                ++handedBack;
            }
            bounded = bounded && cache.Count() <= Kept && cache.Bytes() <= Bytes && cache.Bytes() == heldBytes;
        }
        const double microseconds =
            std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
        const std::uint64_t allocations = allocationCount - before;
        Check(consistent, "Every image is kept once and handed back once.");
        Check(bounded, "The limits hold after every step.");
        // Checked builds give every moved string a debug record of its own.
        if constexpr (_ITERATOR_DEBUG_LEVEL == 0)
            Check(allocations == 0, "Nothing allocates after the constructor.");
        else
            std::cout << "Allocations of the checked build: " << allocations << '\n';
        Check(cache.Hits() == hits && hits > 0 && handedBack > 0, "Reuse and eviction both happened.");
        std::cout << "Kept images: " << Rounds << " rounds, " << hits << " hits, " << handedBack << " evictions, "
                  << microseconds / static_cast<double>(Rounds) << " us a round at " << cache.Count() << " kept\n";
    }

    void WriteFile(const std::filesystem::path &path, const std::string_view text)
    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file << text;
    }

    void TestFileStamps()
    {
        const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto folder = std::filesystem::temp_directory_path() / ("phantomcore-image-stamp-" + std::to_string(nonce));
        std::filesystem::create_directories(folder);
        const auto file = folder / L"\uADF8\uB9BC.png";
        Check(!ReadImageFileStamp(file) && !ReadImageFileStamp({}), "A missing file and an empty path have no stamp.");
        Check(!ReadImageFileStamp(folder), "A folder has no stamp.");
        WriteFile(file, "1234");
        const auto first = ReadImageFileStamp(file);
        Check(first && first->size == 4 && first == ReadImageFileStamp(file), "An untouched file keeps its stamp.");
        if (!first)
            return;
        const auto written = std::filesystem::last_write_time(file);
        WriteFile(file, "12345");
        std::filesystem::last_write_time(file, written);
        const auto longer = ReadImageFileStamp(file);
        Check(longer && longer != first && longer->writeTime == first->writeTime, "The size alone changes it.");
        WriteFile(file, "4321");
        std::filesystem::last_write_time(file, written + std::chrono::milliseconds(1));
        const auto later = ReadImageFileStamp(file);
        Check(later && later != first && later->size == first->size, "The write time alone changes it.");
        const std::uint64_t before = allocationCount;
        for (int round = 0; round < 1'000; ++round)
            static_cast<void>(ReadImageFileStamp(file));
        Check(allocationCount == before, "Asking for a stamp allocates nothing.");
        {
            // The query does not open the file, so a program writing it is no obstacle.
            std::ofstream writing(file, std::ios::binary | std::ios::app);
            Check(ReadImageFileStamp(file).has_value(), "A file open elsewhere still has its stamp.");
        }
        std::filesystem::remove(file);
        Check(!ReadImageFileStamp(file), "A deleted file has none.");
        // Made again with the same size it is another version once its write time differs; the file system's clock
        // ticks too slowly for a test to rely on that alone.
        WriteFile(file, "1234");
        std::filesystem::last_write_time(file, written + std::chrono::milliseconds(2));
        Check(ReadImageFileStamp(file) != first, "Made again it is another version.");
        std::filesystem::remove_all(folder);
    }
} // namespace

int TestReleasedImageCache()
{
    failureCount = 0;
    TestLimits();
    TestKeys();
    TestStaleImages();
    TestReusableSlots();
    TestChurn();
    TestFileStamps();
    std::cout << (failureCount == 0 ? "Released image cache tests passed.\n" : "Released image cache tests failed.\n");
    return failureCount;
}
