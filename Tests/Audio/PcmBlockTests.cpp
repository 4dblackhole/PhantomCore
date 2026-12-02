#include "PcmBlockTests.h"
#include "PhantomCore.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <variant>
#include <vector>

using namespace PhantomCore;

namespace
{
    constexpr double TestBlockSeconds = 2.0;
    constexpr std::size_t PieceFrames = 1024;

    void Require(const bool value, const std::string& message)
    {
        if (!value)
            throw std::runtime_error(message);
    }
    struct Whole
    {
        std::uint32_t channels{}, rate{};
        std::vector<float> samples;
        [[nodiscard]] std::uint64_t Frames() const { return samples.size() / channels; }
    };
    Whole DecodeWhole(const std::filesystem::path& path)
    {
        Whole whole;
        DecodeAudioPcm(path, {}, [&](const std::uint32_t channels, const std::uint32_t rate, const std::span<const float> samples) {
            whole.channels = channels;
            whole.rate = rate;
            whole.samples.insert(whole.samples.end(), samples.begin(), samples.end());
        });
        return whole;
    }
    // Whether frames from `at` are those of the whole source, bit by bit.
    bool Same(const Whole& whole, const std::uint64_t at, const std::span<const float> samples)
    {
        return std::memcmp(whole.samples.data() + at * whole.channels, samples.data(), samples.size_bytes()) == 0;
    }
    // A small generator with the same numbers in every run.
    class Numbers final
    {
    public:
        std::uint64_t Next(const std::uint64_t limit)
        {
            state_ = state_ * 6364136223846793005ULL + 1442695040888963407ULL;
            return (state_ >> 16U) % limit;
        }

    private:
        std::uint64_t state_{20261203};
    };

    // The fixture's MP3 frames over and over, without the frame that tells the length: a source of many seconds.
    class LongMp3 final
    {
    public:
        LongMp3(const std::filesystem::path& fixture, const int times)
            : path_(std::filesystem::temp_directory_path() / "phantomcore-long.mp3")
        {
            std::ifstream input(fixture, std::ios::binary);
            std::vector<char> bytes((std::istreambuf_iterator<char>(input)), {});
            const auto at = [&](const std::size_t i) { return static_cast<unsigned char>(bytes.at(i)); };
            std::size_t begin = 0;
            if (bytes.size() > 10 && std::string_view(bytes.data(), 3) == "ID3")
                begin = 10 + (at(6) << 21 | at(7) << 14 | at(8) << 7 | at(9));
            // The first frame is the tag: the next one starts at the next frame header like it.
            std::size_t next = begin + 4;
            while (!(at(next) == 0xff && at(next + 1) == at(begin + 1) && at(next + 2) == at(begin + 2)))
                ++next;
            std::ofstream output(path_, std::ios::binary);
            for (int i = 0; i < times; ++i)
                output.write(bytes.data() + next, static_cast<std::streamsize>(bytes.size() - next));
        }
        ~LongMp3()
        {
            std::error_code ignored;
            std::filesystem::remove(path_, ignored);
        }
        LongMp3(const LongMp3&) = delete;
        LongMp3& operator=(const LongMp3&) = delete;
        [[nodiscard]] const std::filesystem::path& Path() const noexcept { return path_; }

    private:
        std::filesystem::path path_;
    };

    void VerifySeekable(const std::filesystem::path& path, const Whole& whole)
    {
        auto opened = OpenSeekablePcm(path, {});
        Require(std::holds_alternative<std::unique_ptr<ISeekablePcm>>(opened), "The source must open.");
        auto& reader = *std::get<std::unique_ptr<ISeekablePcm>>(opened);
        Require(reader.Format().channels == whole.channels && reader.Format().rate == whole.rate,
                "The format is the decoder's.");
        // Some files say a little more than they hold; never less, or the end would be cut off.
        Require(reader.Format().frames >= whole.Frames() && reader.Format().frames - whole.Frames() < whole.rate,
                "The length is what decoding gives: " + std::to_string(reader.Format().frames) + " and " +
                    std::to_string(whole.Frames()));
        std::vector<float> piece(PieceFrames * whole.channels);
        Numbers numbers;
        // The start, the end, places already passed and places far ahead.
        std::vector<std::uint64_t> places{0, whole.Frames() - PieceFrames, 1, whole.Frames() / 2, 0};
        constexpr int RandomPlaces = 200;
        for (int i = 0; i < RandomPlaces; ++i)
            places.push_back(numbers.Next(whole.Frames() - PieceFrames));
        for (const auto place : places)
        {
            Require(reader.Seek(place) && reader.Read(piece) == PieceFrames, "A place inside the source can be read.");
            Require(Same(whole, place, piece), "A read from " + std::to_string(place) + " must be what the whole source has there.");
        }
        Require(reader.Seek(whole.Frames() - 10) && reader.Read(piece) == 10, "A read ends at the end of the source.");
        std::stop_source stop;
        auto stopped = OpenSeekablePcm(path, stop.get_token());
        auto& ended = *std::get<std::unique_ptr<ISeekablePcm>>(stopped);
        stop.request_stop();
        Require(!ended.Seek(whole.Frames() - 1), "A stopped reader does not go on to a far place.");
    }

    PcmFormat WaitFormat(const PcmBlockStream& stream)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
        while (true)
        {
            const auto state = stream.Current();
            if (const auto* const format = std::get_if<PcmFormat>(&state))
                return *format;
            Require(std::holds_alternative<PcmBlockStream::Opening>(state), "The source must open in blocks.");
            Require(std::chrono::steady_clock::now() < deadline, "Opening a block stream took too long.");
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
    }
    void WaitAvailable(const PcmBlockStream& stream, const std::uint64_t frame)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
        while (!stream.Available(frame))
        {
            Require(std::chrono::steady_clock::now() < deadline, "Loading " + std::to_string(frame) + " took too long.");
            std::this_thread::sleep_for(std::chrono::microseconds{200});
        }
    }

    void VerifyBlocks(const std::filesystem::path& path, const Whole& whole)
    {
        PcmBlockStream stream(path, TestBlockSeconds);
        const PcmFormat format = WaitFormat(stream);
        Require(format.frames >= whole.Frames(), "A block stream knows the length of its source.");
        std::vector<float> piece(PieceFrames * whole.channels);

        // From start to end, across every change of the blocks.
        stream.Arrive(0);
        for (std::uint64_t at = 0; at + PieceFrames <= whole.Frames(); at += PieceFrames)
        {
            WaitAvailable(stream, at);
            Require(stream.Read(at, piece) == PieceFrames && Same(whole, at, piece),
                    "Reading on must give the whole source, at " + std::to_string(at));
        }
        Require(stream.Underruns() == 0, "Reading what is there never runs out.");
        const std::uint64_t tail = whole.Frames() % PieceFrames;
        const std::uint64_t said = format.frames - whole.Frames();
        WaitAvailable(stream, whole.Frames() - tail);
        Require(stream.Read(whole.Frames() - tail, piece) == std::min<std::uint64_t>(tail + said, PieceFrames),
                "The last read ends with the source.");
        Require(stream.Read(format.frames, piece) == 0 && stream.Underruns() == 0, "Nothing follows the end, and that is no lack.");

        // Anywhere: back, ahead, the same place, next to the changes of the blocks.
        Numbers numbers;
        constexpr int Places = 300;
        const auto block = static_cast<std::uint64_t>(TestBlockSeconds * format.rate);
        for (int i = 0; i < Places; ++i)
        {
            std::uint64_t place = numbers.Next(whole.Frames() - 2 * PieceFrames);
            if (i % 3 == 0)
                place = std::min(place / block * block + numbers.Next(5), whole.Frames() - 2 * PieceFrames);
            stream.Request(place);
            WaitAvailable(stream, place);
            stream.Arrive(place);
            for (int follow = 0; follow < 2; ++follow)
                Require(stream.Read(place + follow * PieceFrames, piece) == PieceFrames &&
                            Same(whole, place + follow * PieceFrames, piece),
                        "A requested place must be what the whole source has there: " + std::to_string(place));
        }
        // What a player still reads elsewhere while a place is loading does not take the blocks away from it.
        const std::uint64_t far = whole.Frames() - block / 2;
        stream.Request(far);
        for (int i = 0; i < 50; ++i)
            static_cast<void>(stream.Read(0, piece));
        WaitAvailable(stream, far);
        Require(stream.Available(far), "A requested place stays while the old one is still read.");
        stream.Arrive(far);
        Require(stream.Read(far, piece) == PieceFrames && Same(whole, far, piece), "The requested place is read.");
        // A read that finds nothing says so and is counted.
        stream.Arrive(0);
        const auto before = stream.Underruns();
        if (stream.Read(0, piece) < PieceFrames)
            Require(stream.Underruns() == before + 1, "A read that lacks frames is counted.");
    }

    // What is not needed at once comes slowly, what is needed comes at once.
    void VerifyPace(const std::filesystem::path& path)
    {
        PcmBlockStream stream(path, TestBlockSeconds);
        const PcmFormat format = WaitFormat(stream);
        WaitAvailable(stream, 0);
        const auto started = std::chrono::steady_clock::now();
        // The rest of the first block and the whole second one.
        const auto last = static_cast<std::uint64_t>(2 * TestBlockSeconds * format.rate) - format.rate / 2;
        WaitAvailable(stream, last);
        const std::chrono::duration<double> took = std::chrono::steady_clock::now() - started;
        constexpr double Pace = PcmBlockStream::FillSeconds / PcmBlockStream::BlockSeconds;
        constexpr double SourceSeconds = 2 * TestBlockSeconds - 1.0, Tolerance = 0.5;
        Require(took.count() > SourceSeconds * Pace * (1 - Tolerance),
                "Filling ahead must be spread out: " + std::to_string(took.count()) + " s");
        // A far place is needed now, so it does not wait for that pace.
        const auto far = format.frames - format.rate;
        const auto asked = std::chrono::steady_clock::now();
        stream.Request(far);
        WaitAvailable(stream, far);
        const std::chrono::duration<double> waited = std::chrono::steady_clock::now() - asked;
        std::cout << "PCM blocks: filling ahead took " << took.count() << " s for " << SourceSeconds
                  << " s of sound, a far place " << waited.count() << " s\n";
    }

    void VerifyOpening(const std::filesystem::path& mp3, const std::filesystem::path& wave)
    {
        const ThrownExceptionWatch watch;
        const auto settled = [](const PcmBlockStream& stream) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
            auto state = stream.Current();
            while (std::holds_alternative<PcmBlockStream::Opening>(state) && std::chrono::steady_clock::now() < deadline)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds{1});
                state = stream.Current();
            }
            return state;
        };
        Require(std::holds_alternative<std::string>(settled(PcmBlockStream("missing-audio-file.mp3"))),
                "A missing file is a reason.");
        Require(std::holds_alternative<PcmBlockStream::Unsupported>(settled(PcmBlockStream(wave))),
                "A codec without exact seeking is not read in blocks.");
        Require(watch.Count() == 0, "A missing file and another codec throw no exception.");
        // Made and dropped at every moment of opening and loading.
        constexpr int Rounds = 200;
        for (int i = 0; i < Rounds; ++i)
        {
            PcmBlockStream stream(mp3, TestBlockSeconds);
            if (i % 2 == 0)
                std::this_thread::sleep_for(std::chrono::microseconds{i * 10});
            stream.Request(static_cast<std::uint64_t>(i) * 100);
        }
    }

    void VerifyRelease()
    {
        struct Counted
        {
            std::shared_ptr<int> alive;
            std::thread::id* from{};
            Counted(std::shared_ptr<int> counter, std::thread::id* thread) : alive(std::move(counter)), from(thread) {}
            Counted(Counted&&) = default;
            ~Counted()
            {
                if (alive)
                    *from = std::this_thread::get_id();
            }
        };
        const auto counter = std::make_shared<int>(1);
        std::thread::id from;
        {
            BackgroundRelease release;
            release.Take(Counted(counter, &from));
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
            while (counter.use_count() > 1 && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
        Require(counter.use_count() == 1 && from != std::this_thread::get_id(), "A taken value is destroyed on another thread.");
        {
            BackgroundRelease release;
            for (int i = 0; i < 1000; ++i)
                release.Take(Counted(counter, &from));
        }
        Require(counter.use_count() == 1, "What still waits is destroyed with the release thread.");
    }

    // 16-bit stereo silence with a tone, which Media Foundation decodes.
    class SmallWave final
    {
    public:
        SmallWave() : path(std::filesystem::temp_directory_path() / "phantomcore-small.wav")
        {
            constexpr std::uint32_t rate = 44100, frames = 4410, blockBytes = 4;
            const std::uint32_t data = frames * blockBytes, riff = 36 + data, byteRate = rate * blockBytes, format = 16;
            const std::uint16_t pcm = 1, channels = 2, align = blockBytes, bits = 16;
            std::ofstream out(path, std::ios::binary);
            const auto put = [&](const auto& value) { out.write(reinterpret_cast<const char*>(&value), sizeof(value)); };
            out << "RIFF"; put(riff); out << "WAVEfmt "; put(format); put(pcm); put(channels); put(rate); put(byteRate);
            put(align); put(bits); out << "data"; put(data);
            for (std::uint32_t i = 0; i < frames * channels; ++i)
                put(static_cast<std::int16_t>(i % 1000));
        }
        ~SmallWave()
        {
            std::error_code ignored;
            std::filesystem::remove(path, ignored);
        }
        SmallWave(const SmallWave&) = delete;
        SmallWave& operator=(const SmallWave&) = delete;
        std::filesystem::path path;
    };
} // namespace

int TestPcmBlocks(const char* source)
{
    try
    {
        const auto fixture = std::filesystem::path(__FILE__).parent_path() / "Fixtures/PaddedTone.mp3";
        // Past two of the MP3 reader's checkpoints.
        constexpr int FixtureTimes = 75;
        const LongMp3 generated(fixture, FixtureTimes);
        const std::filesystem::path path = source != nullptr
            ? std::filesystem::path(std::u8string_view{reinterpret_cast<const char8_t*>(source)}) : generated.Path();
        const Whole whole = DecodeWhole(path);
        Require(whole.Frames() > static_cast<std::uint64_t>(whole.rate) * 10, "The test source is long enough.");
        VerifySeekable(path, whole);
        const Whole padded = DecodeWhole(fixture);
        VerifySeekable(fixture, padded);
        auto exact = OpenSeekablePcm(fixture, {});
        Require(std::get<std::unique_ptr<ISeekablePcm>>(exact)->Format().frames == padded.Frames(),
                "A file that says its length says what decoding gives.");
        VerifyBlocks(path, whole);
        VerifyPace(path);
        const SmallWave wave;
        VerifyOpening(path, wave.path);
        VerifyRelease();
        std::cout << "PCM blocks: " << whole.Frames() / whole.rate << " s read in blocks of " << TestBlockSeconds
                  << " s equal decoding the whole source.\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "PCM block test failed: " << error.what() << '\n';
        return 1;
    }
}
