#pragma once

#include <Windows.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

// A 16-bit PCM WAV in the temp folder, named after the test and process; removed again when it goes out of scope.
struct TemporaryWave
{
    TemporaryWave(const std::string& name, std::uint16_t channels, std::uint32_t rate,
                  const std::vector<std::int16_t>& samples)
        : path(std::filesystem::temp_directory_path() /
               ("PhantomCore-" + name + "-" + std::to_string(GetCurrentProcessId()) + ".wav"))
    {
        std::ofstream output(path, std::ios::binary);
        const auto put32 = [&](std::uint32_t value) { output.write(reinterpret_cast<const char*>(&value), 4); };
        const auto put16 = [&](std::uint16_t value) { output.write(reinterpret_cast<const char*>(&value), 2); };
        const auto bytes = static_cast<std::uint32_t>(samples.size() * sizeof(std::int16_t));
        output.write("RIFF", 4); put32(36 + bytes); output.write("WAVE", 4);
        output.write("fmt ", 4); put32(16); put16(1); put16(channels); put32(rate);
        put32(rate * channels * 2); put16(static_cast<std::uint16_t>(channels * 2)); put16(16);
        output.write("data", 4); put32(bytes);
        output.write(reinterpret_cast<const char*>(samples.data()), bytes);
        if (!output)
            throw std::runtime_error("Could not write the temporary WAV file.");
    }
    ~TemporaryWave()
    {
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
    }
    TemporaryWave(const TemporaryWave&) = delete;
    TemporaryWave& operator=(const TemporaryWave&) = delete;
    std::filesystem::path path;
};
