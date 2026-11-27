#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>

namespace chartnav {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;
constexpr double kRadToDeg = 180.0 / kPi;
constexpr double kMetersPerNm = 1852.0;

inline double clamp(double value, double lo, double hi) {
    return std::max(lo, std::min(hi, value));
}

inline float clampf(float value, float lo, float hi) {
    return std::max(lo, std::min(hi, value));
}

inline int clampi(int value, int lo, int hi) {
    return std::max(lo, std::min(hi, value));
}

struct Vec2 {
    double x = 0.0;
    double y = 0.0;

    Vec2() = default;
    Vec2(double xValue, double yValue) : x(xValue), y(yValue) {}

    Vec2 operator+(const Vec2& rhs) const { return {x + rhs.x, y + rhs.y}; }
    Vec2 operator-(const Vec2& rhs) const { return {x - rhs.x, y - rhs.y}; }
    Vec2 operator*(double scalar) const { return {x * scalar, y * scalar}; }
    Vec2 operator/(double scalar) const { return {x / scalar, y / scalar}; }
    Vec2& operator+=(const Vec2& rhs) { x += rhs.x; y += rhs.y; return *this; }

    double dot(const Vec2& rhs) const { return x * rhs.x + y * rhs.y; }
    double cross(const Vec2& rhs) const { return x * rhs.y - y * rhs.x; }
    double lengthSquared() const { return x * x + y * y; }
    double length() const { return std::sqrt(lengthSquared()); }
    Vec2 normalized() const {
        const double len = length();
        return len > 1e-12 ? (*this / len) : Vec2{};
    }
    Vec2 perpendicular() const { return {-y, x}; }
};

struct LatLon {
    double lat = 0.0;
    double lon = 0.0;

    LatLon() = default;
    LatLon(double latitude, double longitude) : lat(latitude), lon(longitude) {}

    bool isFinite() const {
        return std::isfinite(lat) && std::isfinite(lon) &&
               lat >= -90.0 && lat <= 90.0 && lon >= -180.0 && lon <= 180.0;
    }
    bool approxValid() const { return isFinite() && (std::abs(lat) > 1e-9 || std::abs(lon) > 1e-9); }
};

struct RectF {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;

    float right() const { return x + w; }
    float bottom() const { return y + h; }
    float centerX() const { return x + w * 0.5f; }
    float centerY() const { return y + h * 0.5f; }
    bool empty() const { return w <= 0.0f || h <= 0.0f; }
    bool contains(float px, float py) const {
        return px >= x && py >= y && px < right() && py < bottom();
    }
    RectF inset(float amount) const {
        return {x + amount, y + amount, std::max(0.0f, w - amount * 2.0f),
                std::max(0.0f, h - amount * 2.0f)};
    }
    RectF intersect(const RectF& other) const {
        const float nx = std::max(x, other.x);
        const float ny = std::max(y, other.y);
        const float nr = std::min(right(), other.right());
        const float nb = std::min(bottom(), other.bottom());
        return {nx, ny, std::max(0.0f, nr - nx), std::max(0.0f, nb - ny)};
    }
    bool intersects(const RectF& other) const {
        return right() > other.x && other.right() > x && bottom() > other.y && other.bottom() > y;
    }
};

struct Color {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
    float a = 1.0f;

    Color() = default;
    constexpr Color(float red, float green, float blue, float alpha = 1.0f)
        : r(red), g(green), b(blue), a(alpha) {}

    Color withAlpha(float alpha) const { return {r, g, b, alpha}; }
};

namespace colors {
constexpr Color Background{0.055f, 0.070f, 0.090f, 1.0f};
constexpr Color Panel{0.085f, 0.105f, 0.132f, 1.0f};
constexpr Color PanelRaised{0.110f, 0.137f, 0.172f, 1.0f};
constexpr Color Border{0.210f, 0.260f, 0.320f, 1.0f};
constexpr Color Text{0.880f, 0.910f, 0.940f, 1.0f};
constexpr Color TextMuted{0.545f, 0.610f, 0.680f, 1.0f};
constexpr Color TextDim{0.390f, 0.450f, 0.520f, 1.0f};
constexpr Color Accent{0.180f, 0.760f, 0.920f, 1.0f};
constexpr Color AccentDim{0.110f, 0.420f, 0.560f, 1.0f};
constexpr Color Success{0.330f, 0.850f, 0.560f, 1.0f};
constexpr Color Warning{1.000f, 0.740f, 0.260f, 1.0f};
constexpr Color Danger{0.960f, 0.350f, 0.350f, 1.0f};
constexpr Color MapBackground{0.040f, 0.058f, 0.075f, 1.0f};
constexpr Color Taxiway{0.360f, 0.420f, 0.500f, 0.90f};
constexpr Color Runway{0.690f, 0.640f, 0.500f, 0.95f};
constexpr Color Gate{0.300f, 0.800f, 0.560f, 0.95f};
constexpr Color Ownship{1.000f, 0.860f, 0.300f, 1.0f};
constexpr Color Route{0.200f, 0.830f, 1.000f, 1.0f};
constexpr Color RouteShadow{0.010f, 0.060f, 0.090f, 0.85f};
constexpr Color Trail{0.200f, 0.830f, 1.000f, 0.45f};
}  // namespace colors

}  // namespace chartnav
