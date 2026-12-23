#include "Texture/ImageFileDecoding.h"

#include "Renderer/D3D12Error.h"
#include "Rendering/ImageFit.h"

#include <d3d12.h>
#include <Windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#pragma comment(lib, "windowscodecs.lib")

namespace PhantomCore::D3D12Detail
{
using Microsoft::WRL::ComPtr;

namespace
{
    // Decoded images fit a D3D12 texture side and a budget of 64 million pixels (256 MB of RGBA8, about 341 MB with
    // the mip chain, and as much again in the upload buffer): larger files are scaled down to fit, keeping their
    // aspect ratio.
    constexpr std::uint64_t DecodedPixelBudget = 8192ULL * 8192ULL;

    struct DecodedImageSize
    {
        UINT width{};
        UINT height{};
    };

    [[nodiscard]] DecodedImageSize FitTextureLimits(const UINT width, const UINT height) noexcept
    {
        constexpr double side = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
        const double pixels = static_cast<double>(width) * static_cast<double>(height);
        double scale = std::min({1.0, side / width, side / height});
        scale = std::min(scale, std::sqrt(static_cast<double>(DecodedPixelBudget) / pixels));
        if (scale >= 1.0)
            return {width, height};
        const auto scaled = [scale](const UINT value)
        { return static_cast<UINT>(std::clamp(std::floor(value * scale), 1.0, side)); };
        return {scaled(width), scaled(height)};
    }

    // The size a file is decoded at: the texture limits, or the size step it was asked for (ImageFitExtent) when
    // that is smaller. Both keep the file's aspect ratio.
    [[nodiscard]] DecodedImageSize FitDecodedImage(const UINT width, const UINT height, const std::uint32_t step) noexcept
    {
        const DecodedImageSize limited = FitTextureLimits(width, height);
        const ImageExtent fitted = ImageFitExtent(width, height, step);
        const auto area = [](const std::uint64_t w, const std::uint64_t h) { return w * h; };
        if (area(fitted.width, fitted.height) < area(limited.width, limited.height))
            return {fitted.width, fitted.height};
        return limited;
    }

    // Whether a decoded frame can hold transparent pixels. When WIC cannot say, the premultiplied path is taken: it
    // is right for opaque pixels too, only slower.
    [[nodiscard]] bool MayHaveAlpha(IWICImagingFactory& factory, IWICBitmapSource& frame) noexcept
    {
        WICPixelFormatGUID format{};
        if (FAILED(frame.GetPixelFormat(&format)))
            return true;
        ComPtr<IWICComponentInfo> component;
        if (FAILED(factory.CreateComponentInfo(format, component.ReleaseAndGetAddressOf())))
            return true;
        ComPtr<IWICPixelFormatInfo2> pixelFormat;
        if (FAILED(component.As(&pixelFormat)))
            return true;
        BOOL transparency = TRUE;
        if (FAILED(pixelFormat->SupportsTransparency(&transparency)))
            return true;
        return transparency != FALSE;
    }

    // A WIC source converted to format, or the reason it could not be (what names the step in the message).
    [[nodiscard]] std::variant<ComPtr<IWICBitmapSource>, std::string> ConvertSource(
        IWICImagingFactory& factory, IWICBitmapSource& source, const WICPixelFormatGUID& format, const char* const what)
    {
        ComPtr<IWICFormatConverter> converter;
        D3D12Detail::ThrowIfFailed(factory.CreateFormatConverter(converter.ReleaseAndGetAddressOf()),
                                   "Create WIC format converter");
        if (const HRESULT converted = converter->Initialize(
                &source, format, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
            FAILED(converted))
        {
            return D3D12Detail::FailureMessage(converted, what);
        }
        return ComPtr<IWICBitmapSource>{converter};
    }

    // source scaled to width x height with the Fant filter, or the reason it could not be.
    [[nodiscard]] std::variant<ComPtr<IWICBitmapSource>, std::string> ScaleSource(
        IWICImagingFactory& factory, IWICBitmapSource& source, const UINT width, const UINT height)
    {
        ComPtr<IWICBitmapScaler> scaler;
        D3D12Detail::ThrowIfFailed(factory.CreateBitmapScaler(scaler.ReleaseAndGetAddressOf()),
                                   "Create WIC bitmap scaler");
        if (const HRESULT scaled = scaler->Initialize(&source, width, height, WICBitmapInterpolationModeFant);
            FAILED(scaled))
        {
            return D3D12Detail::FailureMessage(scaled, "Scale texture image");
        }
        return ComPtr<IWICBitmapSource>{scaler};
    }

    // The RGBA8 source of a frame decoded at size. A frame that keeps its size, or has no alpha, is scaled first
    // (a JPEG decoder then skips the pixels it drops) and converted after. A frame with alpha that is scaled is
    // converted to premultiplied 16-bit RGBA first: the scaler then blends premultiplied colour in floating point, so
    // a transparent pixel's colour never bleeds into its neighbours (the dark rim of a straight-alpha scale) and a
    // faint pixel keeps its hue (8-bit premultiplied colour bands it), and the last conversion straightens it.
    // The scaler may hand back another format (a float or BGRA one), so its output is always converted to the
    // RGBA8 that is uploaded.
    [[nodiscard]] std::variant<ComPtr<IWICBitmapSource>, std::string> SourceAtSize(
        IWICImagingFactory& factory, IWICBitmapFrameDecode& frame, const DecodedImageSize size, const bool scaled)
    {
        std::variant<ComPtr<IWICBitmapSource>, std::string> step = ComPtr<IWICBitmapSource>{&frame};
        if (scaled && MayHaveAlpha(factory, frame))
            step = ConvertSource(factory, frame, GUID_WICPixelFormat64bppPRGBA, "Convert texture to premultiplied RGBA16");
        if (scaled && std::holds_alternative<ComPtr<IWICBitmapSource>>(step))
            step = ScaleSource(factory, *std::get<ComPtr<IWICBitmapSource>>(step).Get(), size.width, size.height);
        if (std::holds_alternative<ComPtr<IWICBitmapSource>>(step))
            step = ConvertSource(factory, *std::get<ComPtr<IWICBitmapSource>>(step).Get(),
                                 GUID_WICPixelFormat32bppRGBA, "Convert texture to RGBA8");
        return step;
    }

    [[nodiscard]] ComPtr<IWICImagingFactory> CreateFactory()
    {
        // Creating WIC objects does not depend on the file, so it still throws.
        ComPtr<IWICImagingFactory> factory;
        D3D12Detail::ThrowIfFailed(
            CoCreateInstance(
                CLSID_WICImagingFactory2,
                nullptr,
                CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(factory.ReleaseAndGetAddressOf())),
            "Create WIC imaging factory");
        return factory;
    }

    // An image file's first frame and its size. The decoder stays with its frame: the frame reads the file through
    // it, and a codec need not keep it alive on its own.
    struct OpenedFrame final
    {
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        UINT width{};
        UINT height{};
    };

    // Every step that reads the file returns its failure, with the text ThrowIfFailed would report.
    [[nodiscard]] std::variant<OpenedFrame, std::string> OpenFrame(
        IWICImagingFactory& factory, const std::filesystem::path& path, const WICDecodeOptions metadata)
    {
        OpenedFrame opened;
        if (const HRESULT found = factory.CreateDecoderFromFilename(
                path.c_str(),
                nullptr,
                GENERIC_READ,
                metadata,
                opened.decoder.ReleaseAndGetAddressOf());
            FAILED(found))
        {
            return D3D12Detail::FailureMessage(found, "Open texture image");
        }

        if (const HRESULT read = opened.decoder->GetFrame(0, opened.frame.ReleaseAndGetAddressOf()); FAILED(read))
            return D3D12Detail::FailureMessage(read, "Read texture frame");
        if (const HRESULT measured = opened.frame->GetSize(&opened.width, &opened.height); FAILED(measured))
            return D3D12Detail::FailureMessage(measured, "Read texture dimensions");
        if (opened.width == 0 || opened.height == 0)
            return std::string("The texture dimensions are empty.");
        return opened;
    }
} // namespace

std::variant<ImageFileHeader, std::string> ReadImageFileHeader(const std::filesystem::path& path)
{
    const ComPtr<IWICImagingFactory> factory = CreateFactory();
    const std::optional<ImageFileStamp> stamp = ReadImageFileStamp(path);
    std::variant<OpenedFrame, std::string> opened = OpenFrame(*factory.Get(), path, WICDecodeMetadataCacheOnDemand);
    if (std::string* const failure = std::get_if<std::string>(&opened))
        return std::move(*failure);
    const OpenedFrame& frame = std::get<OpenedFrame>(opened);
    return ImageFileHeader{frame.width, frame.height, stamp};
}

DecodedExtent DecodedExtentOf(const std::uint32_t fileWidth, const std::uint32_t fileHeight,
                              const std::uint32_t step) noexcept
{
    const DecodedImageSize size = FitDecodedImage(fileWidth, fileHeight, step);
    const DecodedImageSize fileSize = FitDecodedImage(fileWidth, fileHeight, 0);
    return {size.width, size.height, size.width != fileSize.width || size.height != fileSize.height};
}

DecodeResult DecodeImageFile(const std::filesystem::path& path, const std::uint32_t step)
{
    const ComPtr<IWICImagingFactory> factory = CreateFactory();
    const std::optional<ImageFileStamp> stamp = ReadImageFileStamp(path);
    std::variant<OpenedFrame, std::string> opened = OpenFrame(*factory.Get(), path, WICDecodeMetadataCacheOnLoad);
    if (std::string* const failure = std::get_if<std::string>(&opened))
        return std::move(*failure);
    const ComPtr<IWICBitmapFrameDecode> frame = std::get<OpenedFrame>(opened).frame;
    const UINT sourceWidth = std::get<OpenedFrame>(opened).width;
    const UINT sourceHeight = std::get<OpenedFrame>(opened).height;

    // The size is known before any pixel is decoded. An image larger than a D3D12 texture side or the pixel
    // budget, or than the size step it was asked for, is scaled down, keeping its aspect ratio, while WIC decodes
    // it: the full-size pixels are never held.
    const DecodedImageSize size = FitDecodedImage(sourceWidth, sourceHeight, step);
    const UINT width = size.width;
    const UINT height = size.height;
    const bool scaled = width != sourceWidth || height != sourceHeight;
    std::variant<ComPtr<IWICBitmapSource>, std::string> sized = SourceAtSize(*factory.Get(), *frame.Get(), size, scaled);
    if (std::string* const failure = std::get_if<std::string>(&sized))
        return std::move(*failure);
    const ComPtr<IWICBitmapSource> source = std::get<ComPtr<IWICBitmapSource>>(std::move(sized));

    const UINT stride = width * 4;
    const std::uint64_t pixelByteCount =
        static_cast<std::uint64_t>(stride) * height;
    if (pixelByteCount > std::numeric_limits<UINT>::max() ||
        pixelByteCount > std::numeric_limits<std::size_t>::max())
    {
        return std::string("The decoded texture exceeds WIC buffer limits.");
    }

    // The file's pixels go to the front of one buffer that also holds its smaller levels.
    DecodedImage image{};
    image.width = width;
    image.height = height;
    image.stamp = stamp;
    image.reduced = DecodedExtentOf(sourceWidth, sourceHeight, step).reduced;
    image.levels = MipLevelsOf(width, height);
    image.pixels.resize(MipChainBytes(image.levels));
    if (const HRESULT copied = source->CopyPixels(
            nullptr,
            stride,
            static_cast<UINT>(pixelByteCount),
            reinterpret_cast<BYTE*>(image.pixels.data()));
        FAILED(copied))
    {
        return D3D12Detail::FailureMessage(copied, "Copy decoded texture pixels");
    }
    if (!FillMipChain(image.pixels, image.levels))
        return std::string("The decoded texture's mip chain does not fit its buffer.");
    return image;
}

} // namespace PhantomCore::D3D12Detail
