#include "ImageFileEncodingTests.h"
#include "Rendering/ImageFile.h"
#include "Texture/ImageFileDecoding.h"

#include <Windows.h>
#include <aclapi.h>
#include <objbase.h>
#include <sddl.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <variant>

#pragma comment(lib, "advapi32.lib")

using namespace PhantomCore;

namespace
{
    int failureCount = 0;

    void Check(const bool condition, const std::string_view message)
    {
        if (condition)
            return;
        ++failureCount;
        std::cerr << "Image file encoding test: " << message << '\n';
    }

    constexpr std::int32_t AlreadyExists = static_cast<std::int32_t>(0x800700B7); // HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)
    constexpr std::int32_t AccessDenied = static_cast<std::int32_t>(0x80070005);
    constexpr std::int32_t InvalidArgument = static_cast<std::int32_t>(0x80070057);
    constexpr int StressSaves = 200;

    // Every pixel differs, and alpha varies so a kept alpha channel would show.
    [[nodiscard]] RgbaImage Pattern(const std::uint32_t width, const std::uint32_t height)
    {
        RgbaImage image{width, height, {}};
        image.pixels.resize(static_cast<std::size_t>(width) * height * 4);
        for (std::uint32_t y = 0; y < height; ++y)
            for (std::uint32_t x = 0; x < width; ++x)
            {
                const std::size_t at = (static_cast<std::size_t>(y) * width + x) * 4;
                image.pixels[at] = static_cast<std::uint8_t>(x * 3);
                image.pixels[at + 1] = static_cast<std::uint8_t>(y * 5);
                image.pixels[at + 2] = static_cast<std::uint8_t>(x + y);
                image.pixels[at + 3] = static_cast<std::uint8_t>((x % 3) * 100);
            }
        return image;
    }

    // The file's pixels equal the image's colour channels with alpha 255.
    void CheckRoundTrip(const RgbaImage& image, const std::filesystem::path& path, const std::string_view what)
    {
        const auto decoded = D3D12Detail::DecodeImageFile(path, 0);
        const auto* const file = std::get_if<D3D12Detail::DecodedImage>(&decoded);
        Check(file != nullptr, std::string(what) + " does not decode.");
        if (file == nullptr)
            return;
        Check(file->width == image.width && file->height == image.height, std::string(what) + " has another size.");
        bool same = file->pixels.size() >= image.pixels.size();
        for (std::size_t at = 0; same && at < image.pixels.size(); ++at)
        {
            const auto expected = at % 4 == 3 ? std::uint8_t{255} : image.pixels[at];
            same = std::to_integer<std::uint8_t>(file->pixels[at]) == expected;
        }
        Check(same, std::string(what) + " does not keep the colours, or keeps alpha.");
    }

    [[nodiscard]] std::size_t TemporaryFiles(const std::filesystem::path& folder)
    {
        std::size_t count = 0;
        for (const auto& entry : std::filesystem::directory_iterator(folder))
            count += entry.path().extension() == L".tmp" ? 1 : 0;
        return count;
    }

    // A folder whose ACL refuses new files to everyone; the ACL is opened again before the folder is removed.
    class RefusingFolder final
    {
    public:
        explicit RefusingFolder(std::filesystem::path path) : path_(std::move(path))
        {
            std::filesystem::create_directories(path_);
            // Deny "add file" (0x2) and "add subfolder" (0x4) to everyone, allow everything else.
            applied_ = Apply(L"D:P(D;;0x6;;;WD)(A;OICI;FA;;;WD)");
        }
        ~RefusingFolder()
        {
            static_cast<void>(Apply(L"D:P(A;OICI;FA;;;WD)"));
            std::error_code ignored;
            std::filesystem::remove_all(path_, ignored);
        }
        RefusingFolder(const RefusingFolder&) = delete;
        RefusingFolder& operator=(const RefusingFolder&) = delete;

        [[nodiscard]] bool Applied() const noexcept { return applied_; }
        [[nodiscard]] const std::filesystem::path& Path() const noexcept { return path_; }

    private:
        [[nodiscard]] bool Apply(const wchar_t* const sddl) const
        {
            PSECURITY_DESCRIPTOR descriptor = nullptr;
            if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &descriptor, nullptr))
                return false;
            const bool applied = SetFileSecurityW(path_.c_str(), DACL_SECURITY_INFORMATION, descriptor) != FALSE;
            LocalFree(descriptor);
            return applied;
        }

        const std::filesystem::path path_;
        bool applied_{};
    };

    void TestSaving(const std::filesystem::path& folder)
    {
        const RgbaImage odd = Pattern(67, 39); // rows that are not a multiple of the encoder's chunk
        const auto first = folder / L"nested" / L"twice" / L"frame.png";
        const auto saved = SaveImageFile(odd, first);
        Check(saved.outcome == ImageFileOutcome::Saved && saved.errorCode == 0 && saved.step.empty(),
              "A frame is not saved into new nested folders.");
        CheckRoundTrip(odd, first, "An odd-sized frame");

        const RgbaImage tall = Pattern(3, 300); // more rows than one encoder chunk
        const auto second = folder / L"tall.png";
        Check(SaveImageFile(tall, second).outcome == ImageFileOutcome::Saved, "A tall frame is not saved.");
        CheckRoundTrip(tall, second, "A tall frame");

        const auto before = std::filesystem::last_write_time(first);
        const auto again = SaveImageFile(Pattern(5, 5), first);
        Check(again.outcome == ImageFileOutcome::Failed && again.errorCode == AlreadyExists,
              "Saving over an existing file does not fail as 'already exists'.");
        Check(std::filesystem::last_write_time(first) == before, "An existing file was replaced.");
        CheckRoundTrip(odd, first, "The existing file after a refused save");

        RgbaImage wrong = Pattern(4, 4);
        wrong.pixels.pop_back();
        const auto refused = SaveImageFile(wrong, folder / L"wrong.png");
        Check(refused.outcome == ImageFileOutcome::Failed && refused.errorCode == InvalidArgument,
              "Pixels that do not match the size are not refused.");
        Check(SaveImageFile(RgbaImage{}, folder / L"empty.png").outcome == ImageFileOutcome::Failed,
              "An empty image is not refused.");
        Check(!std::filesystem::exists(folder / L"wrong.png") && !std::filesystem::exists(folder / L"empty.png"),
              "A refused image left a file.");
        Check(TemporaryFiles(folder) == 0 && TemporaryFiles(folder / L"nested" / L"twice") == 0,
              "A temporary file was left behind.");
    }

    void TestRefusingFolder(const std::filesystem::path& folder)
    {
        const RefusingFolder refusing(folder / L"refusing");
        Check(refusing.Applied(), "The test could not make a folder that refuses new files.");
        if (!refusing.Applied())
            return;
        const auto denied = SaveImageFile(Pattern(8, 8), refusing.Path() / L"frame.png");
        Check(denied.outcome == ImageFileOutcome::Failed && denied.errorCode == AccessDenied && !denied.step.empty(),
              "A folder that refuses new files does not fail as 'access denied'.");
        const auto deniedFolder = SaveImageFile(Pattern(8, 8), refusing.Path() / L"inner" / L"frame.png");
        Check(deniedFolder.outcome == ImageFileOutcome::Failed && deniedFolder.errorCode == AccessDenied,
              "A folder that cannot be made does not fail as 'access denied'.");
        Check(TemporaryFiles(refusing.Path()) == 0, "A refused save left a temporary file.");
    }

    // Short stress: many saves in a row keep each file and leave nothing temporary, at a bounded time per save.
    void TestRepeatedSaves(const std::filesystem::path& folder)
    {
        const RgbaImage image = Pattern(320, 180);
        const auto started = std::chrono::steady_clock::now();
        int saved = 0;
        for (int index = 0; index < StressSaves; ++index)
            saved += SaveImageFile(image, folder / (L"stress" + std::to_wstring(index) + L".png")).outcome ==
                         ImageFileOutcome::Saved ? 1 : 0;
        const auto milliseconds =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        Check(saved == StressSaves, "Not every repeated save was kept.");
        Check(TemporaryFiles(folder) == 0, "Repeated saves left a temporary file.");
        std::cout << "Image file encoding: " << StressSaves << " saves of 320x180 in " << milliseconds << " ms.\n";
    }
} // namespace

int TestImageFileEncoding()
{
    failureCount = 0;
    const auto folder = std::filesystem::temp_directory_path() /
                        (L"PhantomCoreImageFileEncoding" + std::to_wstring(GetCurrentProcessId()));
    std::error_code ignored;
    std::filesystem::remove_all(folder, ignored);
    std::filesystem::create_directories(folder);
    // DecodeImageFile needs COM on this thread; SaveImageFile enters it itself.
    const HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    TestSaving(folder);
    TestRefusingFolder(folder);
    TestRepeatedSaves(folder);
    if (SUCCEEDED(apartment))
        CoUninitialize();
    std::filesystem::remove_all(folder, ignored);
    if (failureCount == 0)
        std::cout << "Image file encoding: round trip, no overwrite, no temporary file, refused sizes and folders passed.\n";
    return failureCount == 0 ? 0 : 1;
}
