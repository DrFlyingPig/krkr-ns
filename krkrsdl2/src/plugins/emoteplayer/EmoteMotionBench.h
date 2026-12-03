#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>

// Optional diagnostic state. The caller controls activation and emits records
// after a motion, outside the measured draw. Clocks are motion units, not ms.
struct EmoteMotionBench
{
    static constexpr int BinWidth = 5;
    static constexpr int BinCount = 256;
    struct Bin
    {
        unsigned progress = 0, draws = 0, rendered = 0, invalidRead = 0;
        double first = 0, last = 0, drawMs = 0, drawMaxMs = 0, readMs = 0;
        std::uint64_t signature = 1469598103934665603ull;
    };
    std::string chara, motion;
    const std::uint64_t serial;
    bool fixed = false;
    bool completed = false;
    unsigned overflow = 0;
    std::array<Bin, BinCount> bins{};

    EmoteMotionBench(const std::string& c, const std::string& m, bool f, std::uint64_t s)
        : chara(c), motion(m), serial(s), fixed(f) {}

    Bin* bin(double clock)
    {
        if (!std::isfinite(clock) || clock < 0 || clock >= BinWidth * BinCount)
        {
            ++overflow;
            return nullptr;
        }
        return &bins[static_cast<int>(clock) / BinWidth];
    }
    static void mix(Bin& b, std::uint64_t value)
    {
        b.signature = (b.signature ^ value) * 1099511628211ull;
    }
    void progressAt(double clock)
    {
        if (auto* b = bin(clock))
        {
            ++b->progress;
            mix(*b, 0x50524f47u);
            mix(*b, static_cast<std::uint64_t>(std::llround(clock * 1000.0)));
        }
    }
    void drawAt(double clock, int width, int height, bool rendered,
                double drawMs, double readMs)
    {
        auto* b = bin(clock);
        if (!b) return;
        if (!b->draws) b->first = clock;
        b->last = clock;
        ++b->draws;
        b->rendered += rendered;
        b->drawMs += drawMs;
        b->drawMaxMs = std::max(b->drawMaxMs, drawMs);
        if (readMs >= 0.0) b->readMs += readMs;
        else ++b->invalidRead;
        // Captures the ordered clock/dimensions/render-or-skip sequence, not
        // the full mesh command stream or output pixels.
        mix(*b, 0x44524157u);
        mix(*b, static_cast<std::uint64_t>(std::llround(clock * 1000.0)));
        mix(*b, static_cast<std::uint32_t>(width));
        mix(*b, static_cast<std::uint32_t>(height));
        mix(*b, rendered ? 1 : 0);
    }
};
