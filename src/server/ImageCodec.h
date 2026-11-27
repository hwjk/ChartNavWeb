#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace chartnav {

struct BitmapRgba {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> pixels;
};

// All functions below need COM (WIC) initialized on the calling thread. The
// server keeps every decode/encode on one worker thread; the demo tool does the
// same on its main thread. pdfium itself is loaded per thread because it keeps
// thread-local state.
bool decodeImageToRgba(const std::filesystem::path& path, int maxDimension,
                       BitmapRgba& out, std::string& error);
bool encodePng(const BitmapRgba& bitmap, std::vector<std::uint8_t>& out, std::string& error);
bool encodeJpeg(const BitmapRgba& bitmap, int quality, std::vector<std::uint8_t>& out,
                std::string& error);

class PdfRenderer {
public:
    PdfRenderer();
    ~PdfRenderer();

    PdfRenderer(const PdfRenderer&) = delete;
    PdfRenderer& operator=(const PdfRenderer&) = delete;

    bool load(const std::filesystem::path& pdfiumPath);
    bool available() const { return api_ != nullptr; }
    bool renderPage(const std::filesystem::path& pdf, int pageIndex, int maxDimension,
                    BitmapRgba& out, int& pageCount, std::string& error);

private:
    struct Api;
    Api* api_ = nullptr;
};

}  // namespace chartnav