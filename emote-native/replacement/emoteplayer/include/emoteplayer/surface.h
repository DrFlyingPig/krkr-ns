#pragma once

#include "emoteplayer/status.h"
#include "emoteplayer/types.h"

#include <cstdint>
#include <vector>

namespace emoteplayer {

// A rendered frame owned by the GPU backend. The texture lives in the
// compositor's share group; no CPU copy is implied or required.
struct Surface {
    std::uint32_t texture = 0;
    int width = 0;
    int height = 0;
    std::uint64_t generation = 0;
    bool flipped = true; // GL bottom-up rows
    Rect damage{};
};

// Storage retained by a host that captures the result of Draw() for later use.
// A nonzero tile_width means tightly packed vertical strips from left to right.
// Each strip has its own row stride and the last one can be narrower.
struct CapturedFrame {
    std::vector<std::uint8_t> rgba;
    Rect dst_rect{};
    int width = 0;
    int height = 0;
    int tile_width = 0;
    bool bottom_up = true;
    bool is_delta = false;
    bool is_bgra = false;
    Surface surface{};
    std::uint64_t generation = 0;
    bool has_pixels = false;
    bool has_surface = false;

    void PublishPixels(const Rect& rect, bool flipped, bool delta, bool bgra, int tile = 0) noexcept {
        dst_rect = rect;
        width = rect.w;
        height = rect.h;
        tile_width = tile;
        bottom_up = flipped;
        is_delta = delta;
        is_bgra = bgra;
        surface = Surface{};
        has_surface = false;
        has_pixels = true;
        ++generation;
    }
};

class SurfaceSink {
public:
    virtual ~SurfaceSink() = default;

    // Returns a surface of at least the requested size. The same surface may be
    // reused; Release() ends the current frame's ownership.
    virtual Result<Surface*> Acquire(int width, int height) = 0;

    // Publishes the surface into the layer/compositor. Must make GPU writes
    // visible before returning. Implementations must not read pixels back.
    virtual Status Present(const Surface& surface, const Rect& dst, float opacity,
                           std::uint64_t generation) = 0;

    // True when the host composites on the CPU and needs the finished frame as
    // bytes: the runtime then reads the target back once per frame and calls
    // PresentPixels() instead of Present(). A GPU-direct sink leaves this false.
    virtual bool needs_cpu_pixels() const { return false; }

    // Optional alternative to PresentPixelsDelta. The renderer swaps completed
    // pixels into this frame only on success. The sink must accept tiled rows.
    virtual CapturedFrame* cpu_capture() { return nullptr; }

    // Publishes a CPU copy of the frame. ottom_up is true when pixel row 0
    // of the buffer is the bottom row (GL read order). Default: unsupported.
    virtual Status PresentPixels(const std::uint8_t* rgba, int width, int height, bool bottom_up,
                                 const Rect& dst, float opacity) {
        (void)rgba; (void)width; (void)height; (void)bottom_up; (void)dst; (void)opacity;
        return Status::Error(Code::Unsupported, "surface sink: CPU pixels not supported");
    }

    // Optional fast path for hosts that accept delta updates (only `dst` changed
    // relative to the previous frame on the same target) and/or pre-swizzled BGRA
    // buffers. Default falls back to PresentPixels().
    virtual Status PresentPixelsDelta(const std::uint8_t* pixels, int width, int height,
                                      bool bottom_up, const Rect& dst, float opacity,
                                      bool is_delta, bool is_bgra) {
        (void)is_delta;
        (void)is_bgra;
        return PresentPixels(pixels, width, height, bottom_up, dst, opacity);
    }

    // Returns true when the sink guarantees its target still holds the previous
    // frame's pixels untouched, enabling delta-only readback.
    virtual bool supports_delta_pixels() const { return false; }

    virtual void Release(Surface* surface) = 0;
};

} // namespace emoteplayer
