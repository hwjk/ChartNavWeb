#include "server/ImageCodec.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <pdfium/fpdfview.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <type_traits>

using Microsoft::WRL::ComPtr;

namespace chartnav {

struct PdfRenderer::Api {
    HMODULE module = nullptr;
    void (*initLibrary)() = nullptr;
    void (*destroyLibrary)() = nullptr;
    unsigned long (*getLastError)() = nullptr;
    FPDF_DOCUMENT (*loadMemDocument64)(const void*, std::size_t, const char*) = nullptr;
    int (*getPageCount)(FPDF_DOCUMENT) = nullptr;
    FPDF_PAGE (*loadPage)(FPDF_DOCUMENT, int) = nullptr;
    float (*getPageWidth)(FPDF_PAGE) = nullptr;
    float (*getPageHeight)(FPDF_PAGE) = nullptr;
    void (*renderPageBitmap)(FPDF_BITMAP, FPDF_PAGE, int, int, int, int, int, int) = nullptr;
    FPDF_BITMAP (*bitmapCreate)(int, int, int) = nullptr;
    int (*bitmapFillRect)(FPDF_BITMAP, int, int, int, int, FPDF_DWORD) = nullptr;
    void* (*bitmapGetBuffer)(FPDF_BITMAP) = nullptr;
    int (*bitmapGetStride)(FPDF_BITMAP) = nullptr;
    void (*bitmapDestroy)(FPDF_BITMAP) = nullptr;
    void (*closePage)(FPDF_PAGE) = nullptr;
    void (*closeDocument)(FPDF_DOCUMENT) = nullptr;

    bool load(const std::filesystem::path& path) {
        if (path.empty() || !path.is_absolute()) {
            return false;
        }
        // Only the DLL's directory, the application directory and the system
        // directory: the default search order also consults the working
        // directory, which scenery installers routinely write to.
        module = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!module) {
            return false;
        }
        auto resolve = [&](auto& target, const char* name) {
            target = reinterpret_cast<std::decay_t<decltype(target)>>(
                GetProcAddress(module, name));
            return target != nullptr;
        };
        const bool ok =
            resolve(initLibrary, "FPDF_InitLibrary") &&
            resolve(destroyLibrary, "FPDF_DestroyLibrary") &&
            resolve(getLastError, "FPDF_GetLastError") &&
            resolve(loadMemDocument64, "FPDF_LoadMemDocument64") &&
            resolve(getPageCount, "FPDF_GetPageCount") &&
            resolve(loadPage, "FPDF_LoadPage") &&
            resolve(getPageWidth, "FPDF_GetPageWidthF") &&
            resolve(getPageHeight, "FPDF_GetPageHeightF") &&
            resolve(renderPageBitmap, "FPDF_RenderPageBitmap") &&
            resolve(bitmapCreate, "FPDFBitmap_Create") &&
            resolve(bitmapFillRect, "FPDFBitmap_FillRect") &&
            resolve(bitmapGetBuffer, "FPDFBitmap_GetBuffer") &&
            resolve(bitmapGetStride, "FPDFBitmap_GetStride") &&
            resolve(bitmapDestroy, "FPDFBitmap_Destroy") &&
            resolve(closePage, "FPDF_ClosePage") &&
            resolve(closeDocument, "FPDF_CloseDocument");
        if (!ok) {
            FreeLibrary(module);
            module = nullptr;
            return false;
        }
        initLibrary();
        return true;
    }

    void shutdown() {
        if (module) {
            if (destroyLibrary) {
                destroyLibrary();
            }
            FreeLibrary(module);
            module = nullptr;
        }
    }
};

namespace {

std::string hresultToString(HRESULT hr) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "0x%08lX", static_cast<unsigned long>(hr));
    return buffer;
}

std::string pdfiumErrorText(unsigned long code) {
    switch (code) {
        case 1: return "unknown error";
        case 2: return "file not found or could not be opened";
        case 3: return "file format error";
        case 4: return "password required or incorrect";
        case 5: return "unsupported security scheme";
        case 6: return "page error";
        default: return "PDFium error " + std::to_string(code);
    }
}

void compositeOverWhite(std::vector<std::uint8_t>& pixels) {
    for (std::size_t i = 0; i + 3 < pixels.size(); i += 4) {
        const unsigned alpha = pixels[i + 3];
        if (alpha == 255) {
            continue;
        }
        const unsigned inverse = 255 - alpha;
        pixels[i] = static_cast<std::uint8_t>((pixels[i] * alpha + 255 * inverse) / 255);
        pixels[i + 1] =
            static_cast<std::uint8_t>((pixels[i + 1] * alpha + 255 * inverse) / 255);
        pixels[i + 2] =
            static_cast<std::uint8_t>((pixels[i + 2] * alpha + 255 * inverse) / 255);
        pixels[i + 3] = 255;
    }
}

constexpr std::uint64_t kMaxPixels = 180'000'000ull;

bool readableStream(IStream* stream, std::vector<std::uint8_t>& out, std::string& error) {
    STATSTG stat{};
    HRESULT hr = stream->Stat(&stat, STATFLAG_NONAME);
    if (FAILED(hr)) {
        error = "无法读取编码结果: " + hresultToString(hr);
        return false;
    }
    std::uint64_t size = stat.cbSize.QuadPart;
    if (size == 0 || size > 256ull * 1024 * 1024) {
        error = "编码结果大小异常";
        return false;
    }
    LARGE_INTEGER zero{};
    hr = stream->Seek(zero, STREAM_SEEK_SET, nullptr);
    if (FAILED(hr)) {
        error = "无法回卷编码结果流";
        return false;
    }
    out.resize(static_cast<std::size_t>(size));
    ULONG read = 0;
    hr = stream->Read(out.data(), static_cast<ULONG>(size), &read);
    if (FAILED(hr) || read != size) {
        error = "无法读取编码结果";
        out.clear();
        return false;
    }
    return true;
}

bool encodeBitmap(const BitmapRgba& bitmap, bool png, int quality,
                  std::vector<std::uint8_t>& out, std::string& error) {
    out.clear();
    if (bitmap.width <= 0 || bitmap.height <= 0 ||
        bitmap.pixels.size() !=
            static_cast<std::size_t>(bitmap.width) * static_cast<std::size_t>(bitmap.height) * 4) {
        error = "位图数据无效";
        return false;
    }

    ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        error = "无法创建 WIC 工厂: " + hresultToString(hr);
        return false;
    }
    const UINT width = static_cast<UINT>(bitmap.width);
    const UINT height = static_cast<UINT>(bitmap.height);
    ComPtr<IWICBitmap> source;
    hr = factory->CreateBitmapFromMemory(
        width, height, GUID_WICPixelFormat32bppRGBA, width * 4,
        static_cast<UINT>(bitmap.pixels.size()),
        const_cast<BYTE*>(bitmap.pixels.data()), &source);
    if (FAILED(hr)) {
        error = "无法载入位图: " + hresultToString(hr);
        return false;
    }
    ComPtr<IWICFormatConverter> converter;
    hr = factory->CreateFormatConverter(&converter);
    if (FAILED(hr) ||
        FAILED(hr = converter->Initialize(source.Get(), GUID_WICPixelFormat24bppBGR,
                                          WICBitmapDitherTypeNone, nullptr, 0.0,
                                          WICBitmapPaletteTypeCustom))) {
        error = "无法转换位图格式: " + hresultToString(hr);
        return false;
    }

    ComPtr<IStream> stream;
    hr = CreateStreamOnHGlobal(nullptr, TRUE, &stream);
    if (FAILED(hr)) {
        error = "无法创建编码流: " + hresultToString(hr);
        return false;
    }
    ComPtr<IWICBitmapEncoder> encoder;
    hr = factory->CreateEncoder(png ? GUID_ContainerFormatPng : GUID_ContainerFormatJpeg,
                               nullptr, &encoder);
    if (FAILED(hr) || FAILED(hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) {
        error = "无法初始化图像编码器: " + hresultToString(hr);
        return false;
    }
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> options;
    hr = encoder->CreateNewFrame(&frame, &options);
    if (FAILED(hr)) {
        error = "无法创建图像帧: " + hresultToString(hr);
        return false;
    }
    if (!png && options) {
        PROPBAG2 property{};
        property.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
        VARIANT value;
        VariantInit(&value);
        value.vt = VT_R4;
        value.fltVal = static_cast<float>(std::clamp(quality, 1, 100)) / 100.0f;
        options->Write(1, &property, &value);
        VariantClear(&value);
    }
    if (FAILED(hr = frame->Initialize(options.Get())) || FAILED(hr = frame->SetSize(width, height))) {
        error = "无法配置图像帧: " + hresultToString(hr);
        return false;
    }
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    if (FAILED(hr = frame->SetPixelFormat(&format))) {
        error = "无法设置帧像素格式: " + hresultToString(hr);
        return false;
    }
    if (!IsEqualGUID(format, GUID_WICPixelFormat24bppBGR)) {
        error = "编码器不支持所需像素格式";
        return false;
    }
    if (FAILED(hr = frame->WriteSource(converter.Get(), nullptr)) ||
        FAILED(hr = frame->Commit()) || FAILED(hr = encoder->Commit())) {
        error = "图像编码失败: " + hresultToString(hr);
        return false;
    }
    return readableStream(stream.Get(), out, error);
}

}  // namespace

bool decodeImageToRgba(const std::filesystem::path& path, int maxDimension, BitmapRgba& out,
                       std::string& error) {
    out = BitmapRgba{};
    error.clear();
    ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        error = "无法创建 WIC 工厂: " + hresultToString(hr);
        return false;
    }
    ComPtr<IWICBitmapDecoder> decoder;
    hr = factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                            WICDecodeMetadataCacheOnDemand, &decoder);
    if (FAILED(hr)) {
        error = "无法打开图片: " + path.filename().string();
        return false;
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) {
        error = "无法解码图片帧";
        return false;
    }
    UINT sourceWidth = 0;
    UINT sourceHeight = 0;
    hr = frame->GetSize(&sourceWidth, &sourceHeight);
    if (FAILED(hr) || sourceWidth == 0 || sourceHeight == 0) {
        error = "图片尺寸无效";
        return false;
    }
    const std::uint64_t sourcePixels =
        static_cast<std::uint64_t>(sourceWidth) * sourceHeight;
    if (sourcePixels > kMaxPixels) {
        error = "图片过大，无法安全解码";
        return false;
    }
    const int limit = std::clamp(maxDimension, 256, 4096);
    const double scale = std::min(1.0, static_cast<double>(limit) /
                                            static_cast<double>(std::max(sourceWidth, sourceHeight)));
    const UINT width = std::max<UINT>(1, static_cast<UINT>(std::lround(sourceWidth * scale)));
    const UINT height = std::max<UINT>(1, static_cast<UINT>(std::lround(sourceHeight * scale)));

    ComPtr<IWICBitmapSource> source = frame;
    if (width != sourceWidth || height != sourceHeight) {
        ComPtr<IWICBitmapScaler> scaler;
        hr = factory->CreateBitmapScaler(&scaler);
        if (FAILED(hr) ||
            FAILED(hr = scaler->Initialize(frame.Get(), width, height,
                                           WICBitmapInterpolationModeHighQualityCubic))) {
            error = "无法缩放图片: " + hresultToString(hr);
            return false;
        }
        source = scaler;
    }
    ComPtr<IWICFormatConverter> converter;
    hr = factory->CreateFormatConverter(&converter);
    if (FAILED(hr) || FAILED(hr = converter->Initialize(source.Get(), GUID_WICPixelFormat32bppRGBA,
                                                        WICBitmapDitherTypeNone, nullptr, 0.0,
                                                        WICBitmapPaletteTypeCustom))) {
        error = "无法转换图片格式: " + hresultToString(hr);
        return false;
    }
    const UINT stride = width * 4;
    out.width = static_cast<int>(width);
    out.height = static_cast<int>(height);
    out.pixels.resize(static_cast<std::size_t>(stride) * height);
    hr = converter->CopyPixels(nullptr, stride, static_cast<UINT>(out.pixels.size()),
                               out.pixels.data());
    if (FAILED(hr)) {
        error = "无法读取图片像素: " + hresultToString(hr);
        out = BitmapRgba{};
        return false;
    }
    compositeOverWhite(out.pixels);
    return true;
}

bool encodePng(const BitmapRgba& bitmap, std::vector<std::uint8_t>& out, std::string& error) {
    return encodeBitmap(bitmap, true, 100, out, error);
}

bool encodeJpeg(const BitmapRgba& bitmap, int quality, std::vector<std::uint8_t>& out,
                std::string& error) {
    return encodeBitmap(bitmap, false, quality, out, error);
}

PdfRenderer::PdfRenderer() = default;

PdfRenderer::~PdfRenderer() {
    if (api_) {
        api_->shutdown();
        delete api_;
        api_ = nullptr;
    }
}

bool PdfRenderer::load(const std::filesystem::path& pdfiumPath) {
    if (api_) {
        return true;
    }
    auto api = std::make_unique<Api>();
    if (!api->load(pdfiumPath)) {
        return false;
    }
    api_ = api.release();
    return true;
}

bool PdfRenderer::renderPage(const std::filesystem::path& pdf, int pageIndex,
                             int maxDimension, BitmapRgba& out, int& pageCount,
                             std::string& error) {
    out = BitmapRgba{};
    pageCount = 1;
    error.clear();
    if (!api_) {
        error = "PDF 渲染组件未加载 (pdfium.dll 缺失)";
        return false;
    }

    std::ifstream file(pdf, std::ios::binary | std::ios::ate);
    if (!file) {
        error = "无法打开 PDF: " + pdf.filename().string();
        return false;
    }
    const std::streamoff length = file.tellg();
    if (length <= 0 || length > 512ll * 1024ll * 1024ll) {
        error = "PDF 文件大小无效";
        return false;
    }
    file.seekg(0);
    std::vector<char> data(static_cast<std::size_t>(length));
    if (!file.read(data.data(), length)) {
        error = "无法读取 PDF 文件";
        return false;
    }

    FPDF_DOCUMENT document = api_->loadMemDocument64(data.data(), data.size(), nullptr);
    if (!document) {
        error = "PDF 解析失败: " + pdfiumErrorText(api_->getLastError());
        return false;
    }
    struct DocumentGuard {
        PdfRenderer::Api* api;
        FPDF_DOCUMENT document;
        ~DocumentGuard() { api->closeDocument(document); }
    } documentGuard{api_, document};

    pageCount = std::max(1, api_->getPageCount(document));
    if (pageIndex < 0 || pageIndex >= pageCount) {
        error = "PDF 页码超出范围";
        return false;
    }
    FPDF_PAGE page = api_->loadPage(document, pageIndex);
    if (!page) {
        error = "无法加载 PDF 页面";
        return false;
    }
    struct PageGuard {
        PdfRenderer::Api* api;
        FPDF_PAGE page;
        ~PageGuard() { api->closePage(page); }
    } pageGuard{api_, page};

    const float pageWidth = api_->getPageWidth(page);
    const float pageHeight = api_->getPageHeight(page);
    if (!std::isfinite(pageWidth) || !std::isfinite(pageHeight) || pageWidth <= 1.0f ||
        pageHeight <= 1.0f) {
        error = "PDF 页面尺寸无效";
        return false;
    }
    const int limit = std::clamp(maxDimension, 256, 4096);
    const double scale =
        std::clamp(static_cast<double>(limit) /
                       static_cast<double>(std::max(pageWidth, pageHeight)),
                   0.02, 8.0);
    const double widePixels = static_cast<double>(pageWidth) * scale;
    const double highPixels = static_cast<double>(pageHeight) * scale;
    if (!std::isfinite(widePixels) || !std::isfinite(highPixels) ||
        widePixels * highPixels > static_cast<double>(kMaxPixels)) {
        error = "PDF 页面过大，无法安全渲染";
        return false;
    }
    const int width = std::max(1, static_cast<int>(std::lround(widePixels)));
    const int height = std::max(1, static_cast<int>(std::lround(highPixels)));

    FPDF_BITMAP bitmap = api_->bitmapCreate(width, height, 1);
    if (!bitmap) {
        error = "无法分配 PDF 渲染位图";
        return false;
    }
    struct BitmapGuard {
        PdfRenderer::Api* api;
        FPDF_BITMAP bitmap;
        ~BitmapGuard() { api->bitmapDestroy(bitmap); }
    } bitmapGuard{api_, bitmap};

    api_->bitmapFillRect(bitmap, 0, 0, width, height, 0xFFFFFFFF);
    api_->renderPageBitmap(bitmap, page, 0, 0, width, height, 0, FPDF_ANNOT | FPDF_LCD_TEXT);

    const int stride = api_->bitmapGetStride(bitmap);
    const auto* source = static_cast<const std::uint8_t*>(api_->bitmapGetBuffer(bitmap));
    if (!source || stride < width * 4) {
        error = "PDF 渲染器返回了无效位图";
        return false;
    }
    out.width = width;
    out.height = height;
    out.pixels.resize(static_cast<std::size_t>(width) * height * 4);
    for (int y = 0; y < height; ++y) {
        const std::uint8_t* srcRow = source + static_cast<std::size_t>(y) * stride;
        std::uint8_t* dstRow = out.pixels.data() + static_cast<std::size_t>(y) * width * 4;
        for (int x = 0; x < width; ++x) {
            dstRow[x * 4] = srcRow[x * 4 + 2];
            dstRow[x * 4 + 1] = srcRow[x * 4 + 1];
            dstRow[x * 4 + 2] = srcRow[x * 4];
            dstRow[x * 4 + 3] = srcRow[x * 4 + 3];
        }
    }
    compositeOverWhite(out.pixels);
    return true;
}

}  // namespace chartnav