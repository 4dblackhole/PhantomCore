#pragma once

#include <process.h>

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

// The fixture's MP3 frames over and over, without the frame that tells the length: a source of many seconds.
class LongMp3 final
{
public:
    LongMp3(const std::filesystem::path& fixture, const int times)
        : path_(std::filesystem::temp_directory_path() / ("phantomcore-long-" + std::to_string(_getpid()) + ".mp3"))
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
