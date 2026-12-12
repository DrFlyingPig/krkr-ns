#pragma once

#include "emoteplayer/surface.h"

#include <cstdint>

namespace emoteplayer {
namespace host {

extern int g_emote_sink_stage;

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
    CapturedFrame* cpu_capture() override { return capture_; }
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
                                        bool is_delta = false, bool is_bgra = false,
                                        int tile_width = 0);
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
