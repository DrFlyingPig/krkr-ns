#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace emoteplayer {

struct Point {
    float x = 0.0f;
    float y = 0.0f;
};

struct Rect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;

    constexpr bool empty() const noexcept { return w <= 0 || h <= 0; }
    constexpr int right() const noexcept { return x + w; }
    constexpr int bottom() const noexcept { return y + h; }
    constexpr int area() const noexcept { return empty() ? 0 : w * h; }

    constexpr bool contains(int px, int py) const noexcept {
        return px >= x && py >= y && px < right() && py < bottom();
    }

    static constexpr Rect Intersect(const Rect& a, const Rect& b) noexcept {
        const int left = std::max(a.x, b.x);
        const int top = std::max(a.y, b.y);
        const int right = std::min(a.right(), b.right());
        const int bottom = std::min(a.bottom(), b.bottom());
        return {left, top, std::max(0, right - left), std::max(0, bottom - top)};
    }

    static constexpr Rect Union(const Rect& a, const Rect& b) noexcept {
        if (a.empty()) return b;
        if (b.empty()) return a;
        const int left = std::min(a.x, b.x);
        const int top = std::min(a.y, b.y);
        const int right = std::max(a.right(), b.right());
        const int bottom = std::max(a.bottom(), b.bottom());
        return {left, top, right - left, bottom - top};
    }
};

struct Color {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
    float a = 0.0f;
};

struct Mat3 {
    float m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};

    static constexpr Mat3 Identity() noexcept { return {}; }

    constexpr Point Apply(Point p) const noexcept {
        return {m[0] * p.x + m[1] * p.y + m[2],
                m[3] * p.x + m[4] * p.y + m[5]};
    }
};

inline float Clamp01(float v) noexcept {
    return std::min(1.0f, std::max(0.0f, v));
}

inline float Lerp(float a, float b, float t) noexcept {
    return a + (b - a) * t;
}

inline float SmoothStep(float t) noexcept {
    t = Clamp01(t);
    return t * t * (3.0f - 2.0f * t);
}

} // namespace emoteplayer
