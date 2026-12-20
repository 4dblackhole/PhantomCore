#include "Texture/ImageFileEncoding.h"

#include <Windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <span>
#include <system_error>
#include <utility>
#include <vector>

#pragma comment(lib, "windowscodecs.lib")

namespace PhantomCore::D3D12Detail
{
using Microsoft::WRL::ComPtr;

namespace
{
    // Rows converted and handed to the encoder at a time: a small buffer instead of a copy of the whole image.
    constexpr std::uint32_t RowsPerWrite = 64;
    constexpr std::size_t RgbaBytes = 4;
    constexpr std::size_t BgrBytes = 3;

    [[nodiscard]] ImageFileResult Failure(const HRESULT result, const char* const step)
    {
        return {ImageFileOutcome::Failed, static_cast<std::int32_t>(result), step};
    }

    [[nodiscard]] std::filesystem::path TemporaryPath(const std::filesystem::path& path)
    {
        return path.parent_path() / (L"." + path.filename().wstring() + L".tmp");
    }

    // The temporary file is removed unless it was renamed into place.
    class TemporaryFile final
    {
    public:
        explicit TemporaryFile(std::filesystem::path path) noexcept : path_(std::move(path)) {}
        ~TemporaryFile()
        {
            if (!kept_)
                static_cast<void>(DeleteFileW(path_.c_str()));
        }
        TemporaryFile(const TemporaryFile&) = delete;
        TemporaryFile& operator=(const TemporaryFile&) = delete;

        [[nodiscard]] const std::filesystem::path& Path() const noexcept { return path_; }
        void Keep() noexcept { kept_ = true; }

    private:
        const std::filesystem::path path_;
        bool kept_{};
    };

    // RGBA rows to the encoder's BGR order, RowsPerWrite at a time.
    [[nodiscard]] HRESULT WriteRows(IWICBitmapFrameEncode& frame, const RgbaRows& rows)
    {
        const std::size_t stride = static_cast<std::size_t>(rows.width) * BgrBytes;
        std::vector<BYTE> converted(stride * std::min(RowsPerWrite, rows.height));
        for (std::uint32_t top = 0; top < rows.height; top += RowsPerWrite)
        {
            const std::uint32_t count = std::min(RowsPerWrite, rows.height - top);
            for (std::uint32_t row = 0; row < count; ++row)
            {
                const std::size_t start = (static_cast<std::size_t>(top) + row) * rows.rowPitch;
                const std::span<const std::byte> source =
                    rows.data.subspan(start, static_cast<std::size_t>(rows.width) * RgbaBytes);
                BYTE* target = converted.data() + row * stride;
                for (std::size_t pixel = 0; pixel < source.size(); pixel += RgbaBytes, target += BgrBytes)
                {
                    target[0] = static_cast<BYTE>(source[pixel + 2]);
                    target[1] = static_cast<BYTE>(source[pixel + 1]);
                    target[2] = static_cast<BYTE>(source[pixel]);
                }
            }
            const HRESULT written = frame.WritePixels(count, static_cast<UINT>(stride),
                                                      static_cast<UINT>(stride * count), converted.data());
            if (FAILED(written))
                return written;
        }
        return S_OK;
    }

    // Encodes rows into a PNG at path. The stream is released before returning, so the file can be renamed.
    [[nodiscard]] ImageFileResult Encode(const RgbaRows& rows, const std::filesystem::path& path)
    {
        ComPtr<IWICImagingFactory> factory;
        if (const HRESULT made = CoCreateInstance(CLSID_WICImagingFactory2, nullptr, CLSCTX_INPROC_SERVER,
                                                  IID_PPV_ARGS(factory.GetAddressOf()));
            FAILED(made))
            return Failure(made, "Create WIC imaging factory");
        ComPtr<IWICStream> stream;
        HRESULT result = factory->CreateStream(stream.GetAddressOf());
        if (SUCCEEDED(result))
            result = stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
        if (FAILED(result))
            return Failure(result, "Create the image file");
        ComPtr<IWICBitmapEncoder> encoder;
        ComPtr<IWICBitmapFrameEncode> frame;
        result = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.GetAddressOf());
        if (SUCCEEDED(result))
            result = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
        if (SUCCEEDED(result))
            result = encoder->CreateNewFrame(frame.GetAddressOf(), nullptr);
        if (SUCCEEDED(result))
            result = frame->Initialize(nullptr);
        if (SUCCEEDED(result))
            result = frame->SetSize(rows.width, rows.height);
        WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
        if (SUCCEEDED(result))
            result = frame->SetPixelFormat(&format);
        if (SUCCEEDED(result) && format != GUID_WICPixelFormat24bppBGR)
            result = WINCODEC_ERR_UNSUPPORTEDPIXELFORMAT;
        if (FAILED(result))
            return Failure(result, "Start the PNG encoder");
        result = WriteRows(*frame.Get(), rows);
        if (SUCCEEDED(result))
            result = frame->Commit();
        if (SUCCEEDED(result))
            result = encoder->Commit();
        if (FAILED(result))
            return Failure(result, "Write the PNG file");
        return {ImageFileOutcome::Saved, 0, {}};
    }
} // namespace

ImageFileResult WritePngFile(const RgbaRows& rows, const std::filesystem::path& path)
{
    const bool empty = rows.width == 0 || rows.height == 0;
    if (empty || rows.rowPitch < rows.width * RgbaBytes)
        return Failure(E_INVALIDARG, "Check the image size");
    const std::size_t lastRowEnd =
        (static_cast<std::size_t>(rows.height) - 1) * rows.rowPitch + static_cast<std::size_t>(rows.width) * RgbaBytes;
    if (rows.data.size() < lastRowEnd)
        return Failure(E_INVALIDARG, "Check the image size");
    std::error_code folderError;
    if (const auto folder = path.parent_path(); !folder.empty())
        std::filesystem::create_directories(folder, folderError);
    if (folderError)
        return Failure(HRESULT_FROM_WIN32(static_cast<DWORD>(folderError.value())), "Create the image folder");

    TemporaryFile temporary(TemporaryPath(path));
    if (auto encoded = Encode(rows, temporary.Path()); encoded.outcome != ImageFileOutcome::Saved)
        return encoded;
    // Without MOVEFILE_REPLACE_EXISTING an existing file at path stays and the rename fails.
    if (!MoveFileExW(temporary.Path().c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH))
        return Failure(HRESULT_FROM_WIN32(GetLastError()), "Rename the image file into place");
    temporary.Keep();
    return {ImageFileOutcome::Saved, 0, {}};
}
} // namespace PhantomCore::D3D12Detail

namespace PhantomCore
{
ImageFileResult SaveImageFile(const RgbaImage& image, const std::filesystem::path& path)
{
    const std::size_t rowBytes = static_cast<std::size_t>(image.width) * 4;
    if (image.pixels.size() != rowBytes * image.height)
        return {ImageFileOutcome::Failed, static_cast<std::int32_t>(E_INVALIDARG), "Check the image size"};
    // WIC needs COM on this thread. A thread already in a single-threaded apartment (RPC_E_CHANGED_MODE) keeps it:
    // WIC works there too, and only a successful call is undone.
    const HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const struct Apartment final
    {
        bool entered{};
        ~Apartment()
        {
            if (entered)
                CoUninitialize();
        }
    } guard{SUCCEEDED(apartment)};
    return D3D12Detail::WritePngFile(
        {std::as_bytes(std::span(image.pixels)), image.width, image.height, rowBytes}, path);
}
} // namespace PhantomCore
