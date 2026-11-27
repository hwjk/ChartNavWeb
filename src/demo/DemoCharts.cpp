#include "demo/DemoCharts.h"

#include "core/FileUtil.h"
#include "demo/DemoWorld.h"
#include "server/ImageCodec.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <numbers>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace chartnav {
namespace {

constexpr int kWidth = 1600;
constexpr int kHeight = 1200;
constexpr COLORREF kInk = RGB(28, 34, 42);
constexpr COLORREF kMuted = RGB(102, 114, 128);
constexpr COLORREF kAccent = RGB(14, 116, 144);
constexpr COLORREF kWarning = RGB(186, 108, 12);
constexpr COLORREF kPaper = RGB(250, 249, 244);
constexpr COLORREF kMapPaper = RGB(252, 252, 248);
constexpr COLORREF kGrid = RGB(226, 231, 236);

class Canvas {
public:
    Canvas(int width, int height) : width_(width), height_(height) {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        HDC screen = GetDC(nullptr);
        dc_ = CreateCompatibleDC(screen);
        ReleaseDC(nullptr, screen);
        if (!dc_) {
            return;
        }
        bitmap_ = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &bits_, nullptr, 0);
        if (!bitmap_) {
            return;
        }
        previous_ = SelectObject(dc_, bitmap_);
        SetBkMode(dc_, TRANSPARENT);
        SetStretchBltMode(dc_, HALFTONE);
    }

    ~Canvas() {
        if (dc_) {
            if (previous_) {
                SelectObject(dc_, previous_);
            }
            if (bitmap_) {
                DeleteObject(bitmap_);
            }
            DeleteDC(dc_);
        }
    }

    Canvas(const Canvas&) = delete;
    Canvas& operator=(const Canvas&) = delete;

    bool valid() const { return dc_ != nullptr && bitmap_ != nullptr && bits_ != nullptr; }
    HDC dc() const { return dc_; }
    int width() const { return width_; }
    int height() const { return height_; }

    void fillRect(const RECT& rect, COLORREF color) const {
        HBRUSH brush = CreateSolidBrush(color);
        FillRect(dc_, &rect, brush);
        DeleteObject(brush);
    }

    void fillAll(COLORREF color) const { fillRect(RECT{0, 0, width_, height_}, color); }

    void toBitmap(BitmapRgba& out) const {
        out.width = width_;
        out.height = height_;
        out.pixels.resize(static_cast<std::size_t>(width_) * height_ * 4);
        const auto* src = static_cast<const std::uint8_t*>(bits_);
        const std::size_t count = static_cast<std::size_t>(width_) * height_;
        for (std::size_t i = 0; i < count; ++i) {
            out.pixels[i * 4] = src[i * 4 + 2];
            out.pixels[i * 4 + 1] = src[i * 4 + 1];
            out.pixels[i * 4 + 2] = src[i * 4];
            out.pixels[i * 4 + 3] = 255;
        }
    }

private:
    int width_ = 0;
    int height_ = 0;
    HDC dc_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    HGDIOBJ previous_ = nullptr;
    void* bits_ = nullptr;
};

HFONT makeFont(int pixelHeight, bool bold) {
    return CreateFontW(-pixelHeight, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
}

void line(Canvas& canvas, POINT a, POINT b, int widthPx, COLORREF color) {
    HPEN pen = CreatePen(PS_SOLID, std::max(1, widthPx), color);
    HGDIOBJ oldPen = SelectObject(canvas.dc(), pen);
    MoveToEx(canvas.dc(), a.x, a.y, nullptr);
    LineTo(canvas.dc(), b.x, b.y);
    SelectObject(canvas.dc(), oldPen);
    DeleteObject(pen);
}

void roundLine(Canvas& canvas, POINT a, POINT b, int widthPx, COLORREF color) {
    LOGBRUSH brush{};
    brush.lbStyle = BS_SOLID;
    brush.lbColor = color;
    HPEN pen = ExtCreatePen(PS_GEOMETRIC | PS_SOLID | PS_ENDCAP_ROUND | PS_JOIN_ROUND,
                            static_cast<DWORD>(std::max(1, widthPx)), &brush, 0, nullptr);
    HGDIOBJ oldPen = SelectObject(canvas.dc(), pen);
    MoveToEx(canvas.dc(), a.x, a.y, nullptr);
    LineTo(canvas.dc(), b.x, b.y);
    SelectObject(canvas.dc(), oldPen);
    DeleteObject(pen);
}

void frameRect(Canvas& canvas, const RECT& rect, int widthPx, COLORREF color) {
    HPEN pen = CreatePen(PS_SOLID, std::max(1, widthPx), color);
    HGDIOBJ oldPen = SelectObject(canvas.dc(), pen);
    HGDIOBJ oldBrush = SelectObject(canvas.dc(), GetStockObject(NULL_BRUSH));
    Rectangle(canvas.dc(), rect.left, rect.top, rect.right, rect.bottom);
    SelectObject(canvas.dc(), oldBrush);
    SelectObject(canvas.dc(), oldPen);
    DeleteObject(pen);
}

void textLeft(Canvas& canvas, int x, int y, int pixelHeight, bool bold, COLORREF color,
              const std::wstring& text) {
    HFONT font = makeFont(pixelHeight, bold);
    HGDIOBJ oldFont = SelectObject(canvas.dc(), font);
    SetTextColor(canvas.dc(), color);
    TextOutW(canvas.dc(), x, y, text.c_str(), static_cast<int>(text.size()));
    SelectObject(canvas.dc(), oldFont);
    DeleteObject(font);
}

void textBox(Canvas& canvas, RECT rect, int pixelHeight, bool bold, COLORREF color,
             const std::wstring& text, UINT align) {
    HFONT font = makeFont(pixelHeight, bold);
    HGDIOBJ oldFont = SelectObject(canvas.dc(), font);
    SetTextColor(canvas.dc(), color);
    DrawTextW(canvas.dc(), text.c_str(), -1, &rect, align | DT_SINGLELINE | DT_NOCLIP);
    SelectObject(canvas.dc(), oldFont);
    DeleteObject(font);
}

int textWidth(Canvas& canvas, const std::wstring& text, int pixelHeight, bool bold) {
    HFONT font = makeFont(pixelHeight, bold);
    HGDIOBJ oldFont = SelectObject(canvas.dc(), font);
    SIZE extent{};
    GetTextExtentPoint32W(canvas.dc(), text.c_str(), static_cast<int>(text.size()), &extent);
    SelectObject(canvas.dc(), oldFont);
    DeleteObject(font);
    return extent.cx;
}

std::wstring widen(const std::string& text) {
    if (text.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                           nullptr, 0);
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(),
                        needed);
    return wide;
}

struct Bounds {
    double minLat = 90.0;
    double maxLat = -90.0;
    double minLon = 180.0;
    double maxLon = -180.0;
    bool valid = false;

    void add(const LatLon& point) {
        if (!point.isFinite() || (std::abs(point.lat) < 1e-9 && std::abs(point.lon) < 1e-9)) {
            return;
        }
        minLat = std::min(minLat, point.lat);
        maxLat = std::max(maxLat, point.lat);
        minLon = std::min(minLon, point.lon);
        maxLon = std::max(maxLon, point.lon);
        valid = true;
    }
};

struct Projector {
    double lat0 = 0.0;
    double lon0 = 0.0;
    double lonScale = 1.0;
    double pxPerDeg = 1.0;
    double cx = 0.0;
    double cy = 0.0;

    POINT project(const LatLon& point) const {
        return POINT{static_cast<LONG>(std::lround(cx + (point.lon - lon0) * lonScale * pxPerDeg)),
                     static_cast<LONG>(std::lround(cy - (point.lat - lat0) * pxPerDeg))};
    }

    double metersToPixels(double meters) const { return meters / 111320.0 * pxPerDeg; }
};

Projector makeProjector(const Bounds& bounds, const RECT& area, double padding) {
    Projector projector;
    projector.lat0 = (bounds.minLat + bounds.maxLat) * 0.5;
    projector.lon0 = (bounds.minLon + bounds.maxLon) * 0.5;
    projector.lonScale = std::cos(projector.lat0 * kDegToRad);
    const double latSpan = std::max(1e-7, bounds.maxLat - bounds.minLat);
    const double lonSpan = std::max(1e-7, (bounds.maxLon - bounds.minLon) * projector.lonScale);
    const double availableWidth = (area.right - area.left) - padding * 2.0;
    const double availableHeight = (area.bottom - area.top) - padding * 2.0;
    projector.pxPerDeg = std::min(availableWidth / lonSpan, availableHeight / latSpan);
    projector.cx = (area.left + area.right) * 0.5;
    projector.cy = (area.top + area.bottom) * 0.5;
    return projector;
}

POINT polar(POINT center, double bearingDeg, double radiusPx) {
    const double radians = bearingDeg * kDegToRad;
    return POINT{static_cast<LONG>(std::lround(center.x + std::sin(radians) * radiusPx)),
                 static_cast<LONG>(std::lround(center.y - std::cos(radians) * radiusPx))};
}

double segmentBearing(POINT from, POINT to) {
    const double radians =
        std::atan2(static_cast<double>(to.x - from.x), static_cast<double>(from.y - to.y));
    return radians * kRadToDeg;
}

void arrowHead(Canvas& canvas, POINT tip, double bearingDeg, int sizePx, COLORREF color) {
    const POINT left = polar(tip, bearingDeg + 155.0, sizePx);
    const POINT right = polar(tip, bearingDeg - 155.0, sizePx);
    POINT points[3] = {tip, left, right};
    HBRUSH brush = CreateSolidBrush(color);
    HPEN pen = CreatePen(PS_SOLID, 1, color);
    HGDIOBJ oldBrush = SelectObject(canvas.dc(), brush);
    HGDIOBJ oldPen = SelectObject(canvas.dc(), pen);
    Polygon(canvas.dc(), points, 3);
    SelectObject(canvas.dc(), oldBrush);
    SelectObject(canvas.dc(), oldPen);
    DeleteObject(brush);
    DeleteObject(pen);
}

void drawGrid(Canvas& canvas, const RECT& area) {
    constexpr int step = 96;
    for (int x = area.left + step; x < area.right; x += step) {
        line(canvas, POINT{x, area.top}, POINT{x, area.bottom}, 1, kGrid);
    }
    for (int y = area.top + step; y < area.bottom; y += step) {
        line(canvas, POINT{area.left, y}, POINT{area.right, y}, 1, kGrid);
    }
}

void drawRunway(Canvas& canvas, const Projector& projector, const Runway& runway) {
    const POINT a = projector.project(runway.ends[0].position);
    const POINT b = projector.project(runway.ends[1].position);
    const double dx = static_cast<double>(b.x - a.x);
    const double dy = static_cast<double>(b.y - a.y);
    const double length = std::hypot(dx, dy);
    if (length < 4.0) {
        return;
    }
    const double ux = dx / length;
    const double uy = dy / length;
    const int bodyWidth =
        std::max(10, static_cast<int>(std::lround(projector.metersToPixels(runway.widthM))));

    line(canvas, a, b, bodyWidth + 5, RGB(46, 50, 54));
    line(canvas, a, b, bodyWidth, RGB(250, 250, 246));

    const int dashWidth = std::max(2, bodyWidth / 9);
    const int dashLength = std::max(8, bodyWidth * 2);
    const int gap = std::max(6, bodyWidth);
    for (int offset = gap; offset + dashLength < length - gap; offset += dashLength + gap) {
        const POINT start{static_cast<LONG>(std::lround(a.x + ux * offset)),
                          static_cast<LONG>(std::lround(a.y + uy * offset))};
        const POINT end{static_cast<LONG>(std::lround(a.x + ux * (offset + dashLength))),
                        static_cast<LONG>(std::lround(a.y + uy * (offset + dashLength)))};
        line(canvas, start, end, dashWidth, RGB(150, 150, 146));
    }

    for (int end = 0; end < 2; ++end) {
        const POINT point = end == 0 ? a : b;
        const double direction = end == 0 ? -1.0 : 1.0;
        const POINT outward{static_cast<LONG>(std::lround(point.x + ux * direction * 30)),
                            static_cast<LONG>(std::lround(point.y + uy * direction * 30))};
        const std::wstring label = widen(runway.ends[end].id);
        const int width = textWidth(canvas, label, 24, true);
        RECT background{outward.x - width / 2 - 6, outward.y - 14, outward.x + width / 2 + 6,
                        outward.y + 20};
        canvas.fillRect(background, kMapPaper);
        textLeft(canvas, outward.x - width / 2, outward.y - 14, 24, true, kInk, label);
    }
}

void drawTaxiNetwork(Canvas& canvas, const Projector& projector, const AirportInfo& airport,
                     bool strong) {
    std::unordered_map<int, POINT> nodes;
    nodes.reserve(airport.taxiNodes.size());
    for (const TaxiNode& node : airport.taxiNodes) {
        nodes.emplace(node.id, projector.project(node.position));
    }
    const COLORREF edgeColor = strong ? RGB(140, 118, 70) : RGB(190, 196, 204);
    const COLORREF fillColor = strong ? RGB(206, 184, 128) : RGB(232, 232, 226);
    for (const TaxiEdge& edge : airport.taxiEdges) {
        if (edge.runway) {
            continue;
        }
        const auto from = nodes.find(edge.from);
        const auto to = nodes.find(edge.to);
        if (from == nodes.end() || to == nodes.end()) {
            continue;
        }
        roundLine(canvas, from->second, to->second, strong ? 17 : 13, edgeColor);
        roundLine(canvas, from->second, to->second, strong ? 12 : 9, fillColor);
    }
    for (const TaxiNode& node : airport.taxiNodes) {
        if (node.name.empty()) {
            continue;
        }
        const auto point = nodes.find(node.id);
        if (point == nodes.end()) {
            continue;
        }
        textLeft(canvas, point->second.x + 8, point->second.y - 24, 16, false, kMuted,
                 widen(node.name));
    }
}

void drawScaleBar(Canvas& canvas, const Projector& projector, POINT origin) {
    int meters = 1000;
    double pixels = projector.metersToPixels(meters);
    while (pixels > 300.0) {
        meters /= 2;
        pixels = projector.metersToPixels(meters);
    }
    while (pixels < 90.0) {
        meters *= 2;
        pixels = projector.metersToPixels(meters);
    }
    const int length = static_cast<int>(std::lround(pixels));
    const POINT start{origin.x, origin.y};
    const POINT end{origin.x + length, origin.y};
    line(canvas, start, end, 4, kInk);
    line(canvas, start, POINT{start.x, start.y - 10}, 3, kInk);
    line(canvas, end, POINT{end.x, end.y - 10}, 3, kInk);
    const std::wstring label = meters >= 1000 ? std::to_wstring(meters / 1000) + L" km"
                                              : std::to_wstring(meters) + L" m";
    textLeft(canvas, start.x, start.y - 42, 20, true, kInk, label);
}

void drawNorthArrow(Canvas& canvas, POINT center) {
    HBRUSH brush = CreateSolidBrush(RGB(255, 255, 255));
    HPEN pen = CreatePen(PS_SOLID, 2, kInk);
    HGDIOBJ oldBrush = SelectObject(canvas.dc(), brush);
    HGDIOBJ oldPen = SelectObject(canvas.dc(), pen);
    Ellipse(canvas.dc(), center.x - 32, center.y - 32, center.x + 32, center.y + 32);
    SelectObject(canvas.dc(), oldBrush);
    SelectObject(canvas.dc(), oldPen);
    DeleteObject(brush);
    DeleteObject(pen);
    POINT tip{center.x, center.y - 24};
    POINT left{center.x - 9, center.y + 12};
    POINT right{center.x + 9, center.y + 12};
    POINT points[3] = {tip, left, right};
    HBRUSH dark = CreateSolidBrush(kInk);
    HGDIOBJ old = SelectObject(canvas.dc(), dark);
    Polygon(canvas.dc(), points, 3);
    SelectObject(canvas.dc(), old);
    DeleteObject(dark);
    textBox(canvas, RECT{center.x - 16, center.y + 12, center.x + 16, center.y + 30}, 16, true,
            kInk, L"N", DT_CENTER | DT_VCENTER);
}

void drawFix(Canvas& canvas, POINT point, const std::wstring& name, bool accent) {
    const int width = std::max(86, textWidth(canvas, name, 20, true) + 24);
    RECT box{point.x - width / 2, point.y - 18, point.x + width / 2, point.y + 18};
    canvas.fillRect(box, RGB(255, 255, 255));
    frameRect(canvas, box, 2, accent ? kAccent : kInk);
    textBox(canvas, box, 20, true, kInk, name, DT_CENTER | DT_VCENTER);
}

std::string chartTitle(const AirportInfo& airport, const std::string& suffix) {
    return airport.icao + " " + suffix;
}

void drawHeader(Canvas& canvas, const AirportInfo& airport, const std::string& title,
                const std::string& subtitle, bool taxi) {
    canvas.fillRect(RECT{0, 0, kWidth, 148}, RGB(16, 24, 32));
    canvas.fillRect(RECT{0, 0, 10, 148}, kAccent);
    textLeft(canvas, 42, 24, 38, true, RGB(240, 246, 250), widen(title));
    textLeft(canvas, 44, 82, 19, false, RGB(150, 168, 184), widen(subtitle));
    textBox(canvas, RECT{1150, 22, kWidth - 42, 84}, 44, true, RGB(90, 208, 232), widen(airport.icao),
            DT_RIGHT | DT_VCENTER);
    textBox(canvas, RECT{1100, 88, kWidth - 42, 118}, 17, false, RGB(150, 168, 184),
            widen(airport.name), DT_RIGHT | DT_VCENTER);
    if (taxi) {
        canvas.fillRect(RECT{0, 148, kWidth, 198}, RGB(255, 243, 214));
        canvas.fillRect(RECT{0, 148, 10, 198}, kWarning);
        textLeft(canvas, 30, 160, 20, true, RGB(120, 72, 8),
                 L"地面图：首次使用需要手动校准 —— 在图上点选两处可识别的参考点，同目录航图共享一次校准");
    }
}

void drawFooter(Canvas& canvas, const AirportInfo& airport) {
    canvas.fillRect(RECT{0, 1128, kWidth, kHeight}, RGB(238, 238, 232));
    line(canvas, POINT{0, 1128}, POINT{kWidth, 1128}, 2, RGB(198, 198, 190));
    textLeft(canvas, 30, 1144, 17, false, kMuted,
             L"ChartNav Web 演示航图 · 仅用于软件功能演示，不可用于真实飞行");
    textBox(canvas, RECT{900, 1140, kWidth - 30, 1174}, 17, false, kMuted,
            widen(airport.icao + " / " + airport.name), DT_RIGHT | DT_VCENTER);
}

bool writePng(const BitmapRgba& bitmap, const std::filesystem::path& path, std::string& error) {
    std::vector<std::uint8_t> bytes;
    if (!encodePng(bitmap, bytes, error)) {
        error = fsutil::pathToUtf8(path) + ": " + error;
        return false;
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        error = "无法写入 " + fsutil::pathToUtf8(path);
        return false;
    }
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    if (!file) {
        error = "写入失败 " + fsutil::pathToUtf8(path);
        return false;
    }
    return true;
}

bool saveCanvas(Canvas& canvas, const std::filesystem::path& path, std::string& error) {
    BitmapRgba bitmap;
    canvas.toBitmap(bitmap);
    return writePng(bitmap, path, error);
}

bool drawAirportSheet(const AirportInfo& airport, bool taxi, const std::filesystem::path& path,
                      std::string& error) {
    Canvas canvas(kWidth, kHeight);
    if (!canvas.valid()) {
        error = "无法创建绘图画布";
        return false;
    }
    canvas.fillAll(kPaper);
    drawHeader(canvas, airport, chartTitle(airport, taxi ? "滑行图" : "机场平面图"),
               airport.name + (taxi ? " · 手动校准（一次）" : " · 自动校准 · 无需手动标定"), taxi);

    const int mapTop = taxi ? 216 : 170;
    RECT mapRect{30, mapTop, kWidth - 30, 1112};
    canvas.fillRect(mapRect, kMapPaper);
    drawGrid(canvas, mapRect);

    Bounds bounds;
    for (const Runway& runway : airport.runways) {
        bounds.add(runway.ends[0].position);
        bounds.add(runway.ends[1].position);
    }
    for (const Helipad& pad : airport.helipads) {
        bounds.add(pad.position);
    }
    for (const Gate& gate : airport.gates) {
        bounds.add(gate.position);
    }
    for (const TaxiNode& node : airport.taxiNodes) {
        bounds.add(node.position);
    }
    bounds.add(airport.effectiveReference());
    if (!bounds.valid) {
        bounds.add(airport.effectiveReference());
    }
    const Projector projector = makeProjector(bounds, mapRect, 100.0);

    drawTaxiNetwork(canvas, projector, airport, taxi);
    for (const Runway& runway : airport.runways) {
        drawRunway(canvas, projector, runway);
    }

    for (const Helipad& pad : airport.helipads) {
        const POINT point = projector.project(pad.position);
        HBRUSH brush = CreateSolidBrush(RGB(210, 240, 220));
        HPEN pen = CreatePen(PS_SOLID, 3, RGB(24, 100, 60));
        HGDIOBJ oldBrush = SelectObject(canvas.dc(), brush);
        HGDIOBJ oldPen = SelectObject(canvas.dc(), pen);
        Ellipse(canvas.dc(), point.x - 22, point.y - 22, point.x + 22, point.y + 22);
        SelectObject(canvas.dc(), oldBrush);
        SelectObject(canvas.dc(), oldPen);
        DeleteObject(brush);
        DeleteObject(pen);
        textBox(canvas, RECT{point.x - 22, point.y - 12, point.x + 22, point.y + 14}, 20, true,
                RGB(16, 70, 40), widen(pad.id), DT_CENTER | DT_VCENTER);
    }

    for (const Gate& gate : airport.gates) {
        const POINT point = projector.project(gate.position);
        RECT box{point.x - 9, point.y - 9, point.x + 9, point.y + 9};
        canvas.fillRect(box, RGB(60, 176, 120));
        frameRect(canvas, box, 2, RGB(20, 84, 56));
        textLeft(canvas, point.x + 14, point.y - 12, 16, false, kInk, widen(gate.name));
    }

    const POINT reference = projector.project(airport.effectiveReference());
    HBRUSH refBrush = CreateSolidBrush(kAccent);
    HGDIOBJ old = SelectObject(canvas.dc(), refBrush);
    Ellipse(canvas.dc(), reference.x - 7, reference.y - 7, reference.x + 7, reference.y + 7);
    SelectObject(canvas.dc(), old);
    DeleteObject(refBrush);

    drawScaleBar(canvas, projector, POINT{mapRect.left + 46, mapRect.bottom - 46});
    drawNorthArrow(canvas, POINT{mapRect.right - 74, mapRect.top + 76});
    frameRect(canvas, mapRect, 3, RGB(160, 168, 176));
    drawFooter(canvas, airport);
    return saveCanvas(canvas, path, error);
}

void drawCompass(Canvas& canvas, POINT center, int radius) {
    HPEN pen = CreatePen(PS_DOT, 1, RGB(196, 202, 210));
    HGDIOBJ oldPen = SelectObject(canvas.dc(), pen);
    HGDIOBJ oldBrush = SelectObject(canvas.dc(), GetStockObject(NULL_BRUSH));
    Ellipse(canvas.dc(), center.x - radius, center.y - radius, center.x + radius,
            center.y + radius);
    SelectObject(canvas.dc(), oldBrush);
    SelectObject(canvas.dc(), oldPen);
    DeleteObject(pen);
    for (int bearing = 0; bearing < 360; bearing += 30) {
        const bool major = bearing % 90 == 0;
        const int inner = radius - (major ? 20 : 10);
        const POINT a = polar(center, static_cast<double>(bearing), inner);
        const POINT b = polar(center, static_cast<double>(bearing), radius);
        line(canvas, a, b, major ? 2 : 1, RGB(160, 168, 178));
        if (major) {
            const POINT labelPoint = polar(center, static_cast<double>(bearing), radius + 24);
            const std::wstring label = bearing == 0 ? L"N" : bearing == 90 ? L"E"
                                       : bearing == 180 ? L"S" : L"W";
            textBox(canvas, RECT{labelPoint.x - 12, labelPoint.y - 12, labelPoint.x + 12,
                                 labelPoint.y + 12},
                    18, true, kMuted, label, DT_CENTER | DT_VCENTER);
        }
    }
}

bool drawProcedureSheet(const AirportInfo& airport, const std::string& kind,
                        const std::filesystem::path& path, std::string& error) {
    Canvas canvas(kWidth, kHeight);
    if (!canvas.valid()) {
        error = "无法创建绘图画布";
        return false;
    }
    canvas.fillAll(kPaper);
    std::string title;
    std::string subtitle = airport.name + " · 演示程序航图 · 自动校准";
    if (kind == "SID") {
        title = chartTitle(airport, "标准仪表离场程序 (SID)");
    } else if (kind == "STAR") {
        title = chartTitle(airport, "标准仪表进场程序 (STAR)");
    } else {
        title = chartTitle(airport, "仪表进近图 (ILS)");
    }
    drawHeader(canvas, airport, title, subtitle, false);

    RECT mapRect{30, 170, kWidth - 30, 1112};
    canvas.fillRect(mapRect, kMapPaper);
    drawGrid(canvas, mapRect);

    const POINT center{800, 760};
    drawCompass(canvas, center, 430);

    const bool arrival = kind == "STAR";
    const bool approach = kind == "APP";
    const COLORREF routeColor = arrival ? RGB(46, 110, 170) : RGB(20, 120, 120);
    if (approach) {
        line(canvas, polar(center, 190.0, 470.0), polar(center, 190.0, 40.0), 3, routeColor);
        line(canvas, polar(center, 190.0, 470.0), polar(center, 183.0, 60.0), 1, RGB(150, 160, 170));
        line(canvas, polar(center, 190.0, 470.0), polar(center, 197.0, 60.0), 1, RGB(150, 160, 170));
        const POINT iaf = polar(center, 190.0, 350.0);
        const POINT faf = polar(center, 190.0, 210.0);
        const POINT mapT = polar(center, 190.0, 110.0);
        drawFix(canvas, iaf, L"IAF", false);
        drawFix(canvas, faf, L"FAF", true);
        drawFix(canvas, mapT, L"MAPt", true);
        arrowHead(canvas, polar(center, 190.0, 285.0), 10.0, 20, routeColor);
        arrowHead(canvas, polar(center, 190.0, 155.0), 10.0, 20, routeColor);
        textLeft(canvas, 980, 880, 20, false, kMuted, L"FINAL COURSE 010°  ·  GS 3.00°  ·  TCH 55 ft");
        textLeft(canvas, 980, 916, 20, false, kMuted, L"LOC 110.30  ·  DA 320 ft (RA 220 ft)");
    } else {
        struct FixSpec {
            const wchar_t* name;
            double bearing;
            double radius;
        };
        const FixSpec departure[] = {{L"DAGAB", 315.0, 300.0}, {L"TEBAK", 45.0, 330.0},
                                     {L"PIMOL", 110.0, 310.0}};
        const FixSpec arrivalFixes[] = {{L"IRVOP", 305.0, 340.0}, {L"KALMA", 200.0, 360.0},
                                        {L"SABIN", 120.0, 330.0}};
        const FixSpec* fixes = arrival ? arrivalFixes : departure;
        const int count = 3;
        POINT previous = center;
        for (int i = 0; i < count; ++i) {
            const POINT fix = polar(center, fixes[i].bearing, fixes[i].radius);
            const POINT from = arrival ? fix : previous;
            const POINT to = arrival ? previous : fix;
            line(canvas, from, to, 3, routeColor);
            const POINT mid{static_cast<LONG>((from.x * 2 + to.x) / 3),
                            static_cast<LONG>((from.y * 2 + to.y) / 3)};
            arrowHead(canvas, mid, segmentBearing(from, to), 20, routeColor);
            drawFix(canvas, fix, fixes[i].name, false);
            previous = fix;
        }
        textLeft(canvas, 980, 880, 20, false, kMuted,
                 arrival ? L"ARRIVAL RWY 19  ·  TRANSITION 250 kt" : L"DEPARTURE RWY 01  ·  CLIMB 5000 ft");
    }

    HBRUSH airportBrush = CreateSolidBrush(kInk);
    HGDIOBJ old = SelectObject(canvas.dc(), airportBrush);
    Ellipse(canvas.dc(), center.x - 9, center.y - 9, center.x + 9, center.y + 9);
    SelectObject(canvas.dc(), old);
    DeleteObject(airportBrush);
    textBox(canvas, RECT{center.x - 120, center.y + 18, center.x + 120, center.y + 50}, 22, true,
            kInk, widen(airport.icao), DT_CENTER | DT_VCENTER);

    RECT legend{52, 1000, 560, 1086};
    canvas.fillRect(legend, RGB(248, 248, 243));
    frameRect(canvas, legend, 2, RGB(180, 186, 192));
    textLeft(canvas, legend.left + 16, legend.top + 12, 18, true, kInk, L"图例");
    textLeft(canvas, legend.left + 16, legend.top + 42, 17, false, kMuted,
             L"□ 航路点 / 定位点    ● 本场    —  飞行航迹");
    textLeft(canvas, legend.left + 360, legend.top + 42, 17, false, kWarning,
             L"演示数据");

    frameRect(canvas, mapRect, 3, RGB(160, 168, 176));
    drawFooter(canvas, airport);
    return saveCanvas(canvas, path, error);
}

std::string pdfNumber(double value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.2f", value);
    return buffer;
}

std::string pdfEscape(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char ch : text) {
        if (ch == '(' || ch == ')' || ch == '\\') {
            out.push_back('\\');
        }
        out.push_back(ch);
    }
    return out;
}

std::string pdfText(double x, double y, double size, bool bold, std::string_view text,
                    std::string_view color = "0.07 0.10 0.13") {
    std::string out(color);
    out += " rg BT /F";
    out += bold ? '2' : '1';
    out += ' ';
    out += pdfNumber(size);
    out += " Tf ";
    out += pdfNumber(x);
    out += ' ';
    out += pdfNumber(y);
    out += " Td (";
    out += pdfEscape(text);
    out += ") Tj ET\n";
    return out;
}

std::string pdfLine(double x1, double y1, double x2, double y2, double width,
                    std::string_view color) {
    std::string out(color);
    out += " RG ";
    out += pdfNumber(width);
    out += " w ";
    out += pdfNumber(x1);
    out += ' ';
    out += pdfNumber(y1);
    out += " m ";
    out += pdfNumber(x2);
    out += ' ';
    out += pdfNumber(y2);
    out += " l S\n";
    return out;
}

std::string pdfRect(double x, double y, double w, double h, std::string_view fill) {
    std::string out(fill);
    out += " rg ";
    out += pdfNumber(x) + ' ' + pdfNumber(y) + ' ' + pdfNumber(w) + ' ' + pdfNumber(h) + " re f\n";
    return out;
}

std::string pdfBox(double x, double y, double w, double h) {
    std::string out = "0.05 0.10 0.14 RG 1.2 w ";
    out += pdfNumber(x) + ' ' + pdfNumber(y) + ' ' + pdfNumber(w) + ' ' + pdfNumber(h) + " re S\n";
    return out;
}

std::string pdfPageOne(const AirportInfo& airport) {
    std::string s;
    s += pdfRect(0, 0, 842, 595, "0.98 0.97 0.93");
    s += pdfRect(0, 512, 842, 83, "0.06 0.09 0.12");
    s += pdfText(36, 558, 24, true, airport.icao + " DEPARTURE - RWY 01", "1 1 1");
    s += pdfText(36, 536, 10, false, "DEMO PROCEDURE CHART - PAGE 1 OF 2", "0.76 0.84 0.90");
    s += pdfText(36, 522, 9, false, "BEIJING DAXING INTL / NOT FOR REAL NAVIGATION",
                 "0.60 0.70 0.78");
    s += pdfBox(30, 30, 782, 462);
    s += pdfRect(30, 492, 782, 16, "0.90 0.92 0.90");

    const double cx = 430;
    const double cy = 200;
    s += pdfLine(cx, cy, 300, 380, 1.6, "0.08 0.35 0.45");
    s += pdfLine(300, 380, 520, 400, 1.6, "0.08 0.35 0.45");
    s += pdfLine(520, 400, 640, 300, 1.6, "0.08 0.35 0.45");
    s += pdfLine(cx, cy, 640, 300, 0.8, "0.55 0.60 0.64");

    s += pdfLine(cx, cy, cx, cy + 150, 0.6, "0.65 0.68 0.70");
    s += pdfLine(cx, cy, cx + 150, cy, 0.6, "0.65 0.68 0.70");
    s += pdfLine(cx, cy, cx - 150, cy, 0.6, "0.65 0.68 0.70");
    s += pdfLine(cx, cy, cx, cy - 150, 0.6, "0.65 0.68 0.70");

    s += pdfBox(292, 372, 16, 16);
    s += pdfText(314, 374, 10, true, "DAGAB");
    s += pdfBox(512, 392, 16, 16);
    s += pdfText(534, 394, 10, true, "TEBAK");
    s += pdfBox(632, 292, 16, 16);
    s += pdfText(654, 294, 10, true, "PIMOL");
    s += pdfText(406, 178, 14, true, airport.icao);
    s += pdfText(cx + 8, cy + 156, 8, false, "N");
    s += pdfText(cx + 154, cy - 3, 8, false, "E");

    s += pdfText(46, 468, 11, true, "SID RWY 01  (DAGAB 1A / TEBAK 1B / PIMOL 1C)");
    s += pdfText(46, 448, 9, false, "Climb on runway heading to 5000 ft, then proceed to assigned fix.");
    s += pdfText(46, 434, 9, false, "Maximum 250 kt below FL100. Contact BEIJING DEP 126.10.");
    s += pdfText(46, 42, 8, false, "ChartNav Web demo chart - generated for software testing only.");
    s += pdfText(700, 42, 8, false, "PAGE 1 / 2");
    return s;
}

std::string pdfPageTwo(const AirportInfo& airport) {
    std::string s;
    s += pdfRect(0, 0, 842, 595, "0.98 0.97 0.93");
    s += pdfRect(0, 512, 842, 83, "0.06 0.09 0.12");
    s += pdfText(36, 558, 24, true, airport.icao + " DEPARTURE - TEXTUAL", "1 1 1");
    s += pdfText(36, 536, 10, false, "DEMO PROCEDURE CHART - PAGE 2 OF 2", "0.76 0.84 0.90");
    s += pdfText(36, 522, 9, false, "TEXTUAL DESCRIPTION / NOT FOR REAL NAVIGATION",
                 "0.60 0.70 0.78");
    s += pdfBox(30, 30, 782, 462);

    double y = 450;
    s += pdfText(60, y, 13, true, "FIX");
    s += pdfText(220, y, 13, true, "COURSE");
    s += pdfText(380, y, 13, true, "DIST NM");
    s += pdfText(540, y, 13, true, "ALTITUDE");
    y -= 12;
    s += pdfLine(56, y, 786, y, 1.0, "0.30 0.34 0.38");

    struct Row {
        const char* fix;
        const char* course;
        const char* distance;
        const char* altitude;
    };
    const Row rows[] = {{"RWY 01", "010", "0.0", "5000 ft"},
                        {"DAGAB", "315", "18.2", "FL150"},
                        {"TEBAK", "045", "26.4", "FL210"},
                        {"PIMOL", "110", "31.0", "FL240"},
                        {"END", "--", "--", "Contact ACC"}};
    y -= 30;
    for (const Row& row : rows) {
        s += pdfText(60, y, 11, false, row.fix);
        s += pdfText(220, y, 11, false, row.course);
        s += pdfText(380, y, 11, false, row.distance);
        s += pdfText(540, y, 11, false, row.altitude);
        y -= 40;
    }
    s += pdfLine(56, 88, 786, 88, 1.0, "0.30 0.34 0.38");
    s += pdfText(60, 68, 10, true, "NOTES");
    s += pdfText(60, 52, 9, false,
                 "1. All distances are DME distances from the airport reference point.");
    s += pdfText(60, 38, 9, false,
                 "2. Speed 250 kt until advised by ATC. Minimum climb gradient 5%.");
    s += pdfText(700, 42, 8, false, "PAGE 2 / 2");
    return s;
}

std::string pdfStream(const std::string& content) {
    return "<< /Length " + std::to_string(content.size()) + " >>\nstream\n" + content +
           "\nendstream";
}

bool writePdf(const AirportInfo& airport, const std::filesystem::path& path, std::string& error) {
    const std::string content1 = pdfPageOne(airport);
    const std::string content2 = pdfPageTwo(airport);
    std::vector<std::string> objects(9);
    objects[1] = "<< /Type /Catalog /Pages 2 0 R >>";
    objects[2] = "<< /Type /Pages /Kids [3 0 R 5 0 R] /Count 2 >>";
    objects[3] =
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 842 595] /Resources << /Font << /F1 7 0 R "
        "/F2 8 0 R >> >> /Contents 4 0 R >>";
    objects[4] = pdfStream(content1);
    objects[5] =
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 842 595] /Resources << /Font << /F1 7 0 R "
        "/F2 8 0 R >> >> /Contents 6 0 R >>";
    objects[6] = pdfStream(content2);
    objects[7] =
        "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>";
    objects[8] =
        "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica-Bold /Encoding /WinAnsiEncoding >>";

    std::string pdf = "%PDF-1.4\n%\xE2\xE3\xCF\xD3\n";
    std::vector<std::size_t> offsets(objects.size(), 0);
    for (std::size_t i = 1; i < objects.size(); ++i) {
        offsets[i] = pdf.size();
        pdf += std::to_string(i) + " 0 obj\n";
        pdf += objects[i];
        pdf += "\nendobj\n";
    }
    const std::size_t xrefOffset = pdf.size();
    pdf += "xref\n0 " + std::to_string(objects.size()) + "\n";
    pdf += "0000000000 65535 f \n";
    for (std::size_t i = 1; i < objects.size(); ++i) {
        char line[32];
        std::snprintf(line, sizeof(line), "%010zu 00000 n \n", offsets[i]);
        pdf += line;
    }
    pdf += "trailer\n<< /Size " + std::to_string(objects.size()) + " /Root 1 0 R >>\n";
    pdf += "startxref\n" + std::to_string(xrefOffset) + "\n%%EOF\n";

    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        error = "无法写入 " + fsutil::pathToUtf8(path);
        return false;
    }
    file.write(pdf.data(), static_cast<std::streamsize>(pdf.size()));
    if (!file) {
        error = "写入失败 " + fsutil::pathToUtf8(path);
        return false;
    }
    return true;
}

bool ensureDirectory(const std::filesystem::path& dir, std::string& error) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        error = "无法创建目录 " + fsutil::pathToUtf8(dir) + ": " + ec.message();
        return false;
    }
    return true;
}

bool generateForAirport(const AirportInfo& airport, const std::filesystem::path& root,
                        std::string& error) {
    const std::filesystem::path dir = root / airport.icao;
    if (!ensureDirectory(dir, error)) {
        return false;
    }
    // Narrow source literals are UTF-8; std::filesystem::path would decode them
    // with the ANSI code page and corrupt the Chinese file names.
    const auto chartPath = [&dir](const std::string& name) {
        return dir / fsutil::pathFromUtf8(name);
    };
    const std::string prefix = "01_机场平面图_" + airport.icao + ".png";
    if (!drawAirportSheet(airport, false, chartPath(prefix), error)) {
        return false;
    }
    if (!drawAirportSheet(airport, true, chartPath("02_滑行图_" + airport.icao + "_TAXI.png"),
                          error)) {
        return false;
    }
    const std::string runway =
        airport.runways.empty() ? std::string("01") : airport.runways.front().ends[0].id;
    if (!drawProcedureSheet(airport, "SID",
                            chartPath("03_SID_" + airport.icao + "_RWY" + runway + ".png"),
                            error)) {
        return false;
    }
    if (!drawProcedureSheet(airport, "STAR",
                            chartPath("04_STAR_" + airport.icao + "_RWY19.png"), error)) {
        return false;
    }
    if (!drawProcedureSheet(airport, "APP",
                            chartPath("05_APP_" + airport.icao + "_ILS01.png"), error)) {
        return false;
    }
    if (airport.icao == "ZBAD" &&
        !writePdf(airport, chartPath("06_SID_ZBAD_RWY01_PAGES.pdf"), error)) {
        return false;
    }
    return true;
}

}  // namespace

bool generateDemoCharts(const std::filesystem::path& chartsDir, std::string& error) {
    error.clear();
    if (chartsDir.empty()) {
        error = "演示航图目录为空";
        return false;
    }
    if (!ensureDirectory(chartsDir, error)) {
        return false;
    }
    for (const AirportInfo& airport : demoAirports()) {
        if (!generateForAirport(airport, chartsDir, error)) {
            return false;
        }
    }
    return true;
}

}  // namespace chartnav