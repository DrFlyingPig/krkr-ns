#pragma once

#include "emoteplayer/surface.h"

#include <cstdint>
#include <vector>

namespace emoteplayer {
namespace host {

extern int g_emote_sink_stage;

// Staging buffer used by Motion.D3DAdaptor between player.draw(adaptor) and
// adaptor.captureCanvas(layer).
struct CapturedFrame {
    std::vector<std::uint8_t> rgba;
    Rect dst_rect{};
    int width = 0;
    int height = 0;
    bool bottom_up = true;
    bool is_delta = false;
    bool is_bgra = false;
    Surface surface{};
    std::uint64_t generation = 0;
    bool has_pixels = false;
    bool has_surface = false;

    void Clear() noexcept {
        rgba.clear();
        dst_rect = Rect{};
        width = 0;
        height = 0;
        bottom_up = true;
        is_delta = false;
        is_bgra = false;
        surface = Surface{};
        has_pixels = false;
        has_surface = false;
    }
};

// Publishes the renderer's frame on a KiriKiri layer (or into a D3DAdaptor's
// staging buffer when drawing offscreen).
class LayerSurfaceSink final : public SurfaceSink {
public:
    LayerSurfaceSink() = default;
    LayerSurfaceSink(void* layer, int width, int height);
    ~LayerSurfaceSink() override = default;

    void SetLayer(void* layer) noexcept {
        if (layer_ != layer) {
            layer_ = layer;
            direct_prev_dirty_valid_ = false;
            direct_prev_dirty_ = Rect{};
        }
        capture_ = nullptr;
    }
    void SetCapture(CapturedFrame* capture, bool delta_allowed = false) noexcept {
        capture_ = capture;
        capture_delta_allowed_ = delta_allowed;
        layer_ = nullptr;
    }

    Result<Surface*> Acquire(int width, int height) override;
    Status Present(const Surface& surface, const Rect& dst, float opacity,
                   std::uint64_t generation) override;
    bool needs_cpu_pixels() const override;
    bool supports_delta_pixels() const override;
    Status PresentPixels(const std::uint8_t* rgba, int width, int height, bool bottom_up,
                         const Rect& dst, float opacity) override;
    Status PresentPixelsDelta(const std::uint8_t* pixels, int width, int height, bool bottom_up,
                              const Rect& dst, float opacity, bool is_delta, bool is_bgra) override;
    void Release(Surface* surface) override;

    // Shared blit helpers used by both direct Layer drawing and D3DAdaptor::captureCanvas.
    static Status BlitRgbaToLayer(void* layer, const std::uint8_t* rgba, int width, int height,
                                  bool bottom_up);
    static Status BlitRgbaRegionToLayer(void* layer, const std::uint8_t* pixels, int buf_width,
                                        int buf_height, const Rect& dst_rect, bool bottom_up,
                                        Rect* prev_dirty, bool prev_dirty_valid,
                                        bool is_delta = false, bool is_bgra = false);
    static Status BindDirectTextureToLayer(void* layer, const Surface& surface);

private:
    void* layer_ = nullptr;
    CapturedFrame* capture_ = nullptr;
    bool capture_delta_allowed_ = false;
    Surface placeholder_{};
    Rect direct_prev_dirty_{};
    bool direct_prev_dirty_valid_ = false;
};

} // namespace host
} // namespace emoteplayer
