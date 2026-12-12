#include "layer_sink.h"

#if defined(KRKRNS_EMOTE_ENGINE_HOST)
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#if defined(__SWITCH__) || defined(__aarch64__)
#include <arm_neon.h>
#endif

#include "tjs.h"
#include <SDL.h>
#include "GLCompositeBridge.h"
#include "KrkrNSLog.h"
#include "KrkrNSProf.h"
#include "KrkrNSResourcePolicy.h"
#include "LayerIntf.h"
#include "LayerBitmapIntf.h"
#include "LayerBitmapImpl.h"
#endif

namespace emoteplayer {
namespace host {

int g_emote_sink_stage = 0;

namespace {

#if defined(KRKRNS_EMOTE_ENGINE_HOST)
void ConvertRgbaRowToBgra(const std::uint8_t* src, std::uint8_t* dst, int width) noexcept {
    int x = 0;
#if defined(__SWITCH__) || defined(__aarch64__)
    for (; x + 16 <= width; x += 16) {
        uint8x16x4_t px = vld4q_u8(src + x * 4);
        uint8x16_t tmp = px.val[0];
        px.val[0] = px.val[2];
        px.val[2] = tmp;
        vst4q_u8(dst + x * 4, px);
    }
#endif
    for (; x < width; ++x) {
        dst[x * 4 + 0] = src[x * 4 + 2];
        dst[x * 4 + 1] = src[x * 4 + 1];
        dst[x * 4 + 2] = src[x * 4 + 0];
        dst[x * 4 + 3] = src[x * 4 + 3];
    }
}

void ClearLayerRect(std::uint8_t* dst_base, int pitch, const Rect& rect) noexcept {
    if (rect.empty()) return;
    const std::size_t bytes = static_cast<std::size_t>(rect.w) * 4u;
    for (int y = rect.y; y < rect.bottom(); ++y) {
        std::memset(dst_base + static_cast<std::ptrdiff_t>(y) * pitch +
                        static_cast<std::ptrdiff_t>(rect.x) * 4,
                    0, bytes);
    }
}

Rect UnionRect(const Rect& a, const Rect& b) noexcept {
    if (a.empty()) return b;
    if (b.empty()) return a;
    const int x0 = std::min(a.x, b.x);
    const int y0 = std::min(a.y, b.y);
    const int x1 = std::max(a.right(), b.right());
    const int y1 = std::max(a.bottom(), b.bottom());
    return Rect{x0, y0, x1 - x0, y1 - y0};
}

bool CanUseDirectTextureForLayer(tTJSNI_BaseLayer* layer) noexcept {
#if defined(__SWITCH__)
    if (layer == nullptr) return false;
    if (!krkrsdl2_emote_direct()) return false;
    // Invisible work layers (e.g. D3DAdaptor's motionWorkLayer) are sampled by
    // CPU Layer.operateAffine/copyRect in KAG scripts and require CPU pixels.
    if (!layer->GetVisible()) return false;
    return true;
#else
    (void)layer;
    return false;
#endif
}
#endif

} // namespace

LayerSurfaceSink::LayerSurfaceSink(void* layer, int width, int height)
    : layer_(layer) {
    placeholder_.width = width;
    placeholder_.height = height;
}

bool LayerSurfaceSink::needs_cpu_pixels() const {
#if defined(KRKRNS_EMOTE_ENGINE_HOST)
    if (capture_ != nullptr) {
        // When GPU-direct composition is active (full GPU composition +
        // emote-direct.txt), render directly into the FBO texture without
        // glReadPixels; TjsD3DAdaptor::captureCanvas() binds the texture on
        // visible matching layers and lazily reads back only if a script
        // targets an invisible work layer or mismatched bitmap size.
        return !krkrsdl2_emote_direct();
    }
    if (layer_ != nullptr) {
        return !CanUseDirectTextureForLayer(static_cast<tTJSNI_BaseLayer*>(layer_));
    }
    return true;
#else
    return false;
#endif
}

bool LayerSurfaceSink::supports_delta_pixels() const {
#if defined(KRKRNS_EMOTE_ENGINE_HOST)
    if (capture_ != nullptr) return capture_delta_allowed_;
    if (layer_ != nullptr) return direct_prev_dirty_valid_;
    return false;
#else
    return false;
#endif
}

Result<Surface*> LayerSurfaceSink::Acquire(int width, int height) {
    placeholder_.width = width;
    placeholder_.height = height;
    placeholder_.damage = Rect{0, 0, width, height};
    return Result<Surface*>::Success(&placeholder_);
}

Status LayerSurfaceSink::BindDirectTextureToLayer(void* layer_ptr, const Surface& surface) {
#if defined(KRKRNS_EMOTE_ENGINE_HOST)
    if (layer_ptr == nullptr || surface.texture == 0) {
        return Status::Error(Code::InvalidArgument, "layer sink: no layer or texture");
    }
    auto* layer = static_cast<tTJSNI_BaseLayer*>(layer_ptr);
    auto* image = layer->GetMainImage();
    if (image == nullptr || image->GetBitmap() == nullptr) {
        return Status::Error(Code::State, "layer sink: layer has no bitmap");
    }
    auto* bitmap = image->GetBitmap();
    const int bitmap_width = static_cast<int>(bitmap->GetWidth());
    const int bitmap_height = static_cast<int>(bitmap->GetHeight());
    if (bitmap_width <= 0 || bitmap_height <= 0) {
        return Status::Error(Code::State, "layer sink: empty direct layer dimensions");
    }
    // SDLBitmapCompositor's GLTextureCopier::Copy reads view.width x view.height
    // directly from view.gpuTexture; mismatched sizes must fall back to CPU blit.
    if (surface.width != bitmap_width || surface.height != bitmap_height) {
        return Status::Error(Code::Unsupported, "layer sink: direct size mismatch");
    }
    bitmap->SetGPUDirectTexture(surface.texture);
    bitmap->BumpGPUDirectVersion();
    layer->SetImageModified(true);

    // Only touch bitmap->GetBits() (which marks CPUReadBufferExposed) when the
    // legacy GLComposite direct bridge is explicitly enabled.
    if (krkrsdl2_glc_emote_direct()) {
        const void* pixels = bitmap->GetBits();
        const int pitch = static_cast<int>(bitmap->GetPitch());
        const int bpp = static_cast<int>(bitmap->GetBPP());
        if (pixels != nullptr && bpp == 32 && pitch != 0) {
            const int span_pitch = pitch < 0 ? -pitch : pitch;
            krkrsdl2_glc_bind_emote_texture(pixels, surface.texture, bitmap_width, bitmap_height,
                                            span_pitch);
        }
    }
    tTVPRect damaged(0, 0, bitmap_width, bitmap_height);
    layer->Update(damaged);

    static unsigned direct_calls = 0;
    ++direct_calls;
    if (direct_calls <= 8 || (direct_calls % 240) == 0) {
        KRKRNS_LOG("[native-emote] direct present call=%u tex=%u size=%dx%d",
                   direct_calls, surface.texture, bitmap_width, bitmap_height);
    }
    return Status::Success();
#else
    (void)layer_ptr;
    (void)surface;
    return Status::Error(Code::Unsupported, "layer sink: built without engine host");
#endif
}

Status LayerSurfaceSink::Present(const Surface& surface, const Rect& dst,
                                 float opacity, std::uint64_t generation) {
#if defined(KRKRNS_EMOTE_ENGINE_HOST)
    (void)dst;
    (void)opacity;
    if (capture_ != nullptr) {
        capture_->surface = surface;
        capture_->width = surface.width;
        capture_->height = surface.height;
        capture_->tile_width = 0;
        capture_->bottom_up = surface.flipped;
        capture_->has_surface = true;
        capture_->has_pixels = false;
        ++capture_->generation;
        placeholder_.generation = generation;
        placeholder_.texture = surface.texture;
        return Status::Success();
    }
    Status status = BindDirectTextureToLayer(layer_, surface);
    if (!status.ok()) return status;
    placeholder_.generation = generation;
    placeholder_.texture = surface.texture;
    return Status::Success();
#else
    (void)surface;
    (void)dst;
    (void)opacity;
    (void)generation;
    return Status::Error(Code::Unsupported, "layer sink: built without engine host");
#endif
}

Status LayerSurfaceSink::BlitRgbaToLayer(void* layer_ptr, const std::uint8_t* rgba, int width,
                                         int height, bool bottom_up) {
    return BlitRgbaRegionToLayer(layer_ptr, rgba, width, height, Rect{0, 0, width, height},
                                 bottom_up, nullptr, false, false, false);
}

Status LayerSurfaceSink::BlitRgbaRegionToLayer(void* layer_ptr, const std::uint8_t* rgba,
                                               int buf_width, int buf_height, const Rect& dst_rect,
                                               bool bottom_up, Rect* prev_dirty,
                                               bool prev_dirty_valid, bool is_delta, bool is_bgra,
                                               int tile_width) {
#if defined(KRKRNS_EMOTE_ENGINE_HOST)
    if (layer_ptr == nullptr) {
        return Status::Error(Code::InvalidArgument, "layer sink: no layer");
    }
    if (is_delta && (rgba == nullptr || buf_width <= 0 || buf_height <= 0 || dst_rect.empty())) {
        // Nothing changed between frame N-1 and frame N: leave layer untouched.
        return Status::Success();
    }
    const Uint64 t0 = SDL_GetPerformanceCounter();
    auto* layer = static_cast<tTJSNI_BaseLayer*>(layer_ptr);
    if (auto* image = layer->GetMainImage(); image != nullptr && image->GetBitmap() != nullptr) {
        // A full copyRect can share the previous capture with a visible layer.
        // Detach without copying only when every pixel will be overwritten.
        if (rgba != nullptr && !dst_rect.empty() && dst_rect.x == 0 && dst_rect.y == 0 &&
            dst_rect.w == buf_width && dst_rect.h == buf_height &&
            image->Is32BPP() && static_cast<int>(image->GetWidth()) == buf_width &&
            static_cast<int>(image->GetHeight()) == buf_height && !image->IsIndependent()) {
            image->IndependNoCopy();
        }
        if (image->GetBitmap()->GetGPUDirectTexture() != 0) {
            image->GetBitmap()->SetGPUDirectTexture(0);
        }
    }
    g_emote_sink_stage = 1;
    auto* destination =
        static_cast<std::uint8_t*>(layer->GetMainImagePixelBufferForTransientWrite());
    g_emote_sink_stage = 2;
    const int destination_pitch = static_cast<int>(layer->GetMainImagePixelBufferPitch());
    const int layer_width = static_cast<int>(layer->GetImageWidth());
    const int layer_height = static_cast<int>(layer->GetImageHeight());
    if (destination == nullptr || destination_pitch == 0 || layer_width <= 0 || layer_height <= 0) {
        return Status::Error(Code::State, "layer sink: layer has no writable pixels");
    }
    if (std::abs(destination_pitch) < layer_width * 4) {
        return Status::Error(Code::State, "layer sink: layer pitch is smaller than a row");
    }

    const Rect layer_bounds{0, 0, layer_width, layer_height};
    const Rect curr = (rgba != nullptr && buf_width > 0 && buf_height > 0 && !dst_rect.empty())
                          ? Rect::Intersect(dst_rect, layer_bounds)
                          : Rect{};
    // For delta frames on the same target layer, untouched pixels outside `curr`
    // remain valid from frame N-1 and must NOT be cleared. For full frames, clear
    // stale margins from prev_dirty (or full layer on first capture).
    const Rect prev = is_delta
                          ? Rect{}
                          : (prev_dirty_valid
                                 ? (prev_dirty != nullptr ? Rect::Intersect(*prev_dirty, layer_bounds)
                                                          : Rect{})
                                 : layer_bounds);

    g_emote_sink_stage = 3;
    if (!prev.empty()) {
        const Rect overlap = Rect::Intersect(prev, curr);
        if (overlap.empty()) {
            ClearLayerRect(destination, destination_pitch, prev);
        } else {
            if (overlap.y > prev.y) {
                ClearLayerRect(destination, destination_pitch,
                               Rect{prev.x, prev.y, prev.w, overlap.y - prev.y});
            }
            if (prev.bottom() > overlap.bottom()) {
                ClearLayerRect(destination, destination_pitch,
                               Rect{prev.x, overlap.bottom(), prev.w,
                                    prev.bottom() - overlap.bottom()});
            }
            if (overlap.x > prev.x) {
                ClearLayerRect(destination, destination_pitch,
                               Rect{prev.x, overlap.y, overlap.x - prev.x, overlap.h});
            }
            if (prev.right() > overlap.right()) {
                ClearLayerRect(destination, destination_pitch,
                               Rect{overlap.right(), overlap.y, prev.right() - overlap.right(),
                                    overlap.h});
            }
        }
    }

    if (!curr.empty()) {
        const int strip_width = tile_width > 0 ? tile_width : buf_width;
        for (int sx = 0; sx < buf_width; sx += strip_width) {
            const int stride = std::min(strip_width, buf_width - sx);
            const Rect strip{dst_rect.x + sx, dst_rect.y, stride, buf_height};
            const Rect copy = Rect::Intersect(curr, strip);
            if (copy.empty()) continue;
            const std::uint8_t* base = rgba +
                (static_cast<std::ptrdiff_t>(sx) * buf_height + copy.x - strip.x) * 4;
            const std::size_t copy_bytes = static_cast<std::size_t>(copy.w) * 4u;
            for (int y = copy.y; y < copy.bottom(); ++y) {
                const int src_y = y - strip.y;
                const int row_index = bottom_up ? buf_height - 1 - src_y : src_y;
                const auto* source = base + static_cast<std::ptrdiff_t>(row_index) * stride * 4;
                auto* row = destination + static_cast<std::ptrdiff_t>(y) * destination_pitch +
                            static_cast<std::ptrdiff_t>(copy.x) * 4;
                if (is_bgra) {
                    std::memcpy(row, source, copy_bytes);
                } else {
                    ConvertRgbaRowToBgra(source, row, copy.w);
                }
            }
        }
    }

    if (prev_dirty != nullptr) {
        *prev_dirty = is_delta ? UnionRect(*prev_dirty, curr) : curr;
    }
    const Rect updated = is_delta ? curr : UnionRect(prev, curr);

    const Uint64 freq = SDL_GetPerformanceFrequency();
    if (freq != 0) {
        krkrsdl2_prof_emote_convert(
            static_cast<double>(SDL_GetPerformanceCounter() - t0) * 1000.0 /
            static_cast<double>(freq));
    }

    g_emote_sink_stage = 4;
    if (!updated.empty()) {
        layer->SetImageModified(true);
        g_emote_sink_stage = 5;
        tTVPRect damaged(updated.x, updated.y, updated.right(), updated.bottom());
        layer->Update(damaged);
    }
    g_emote_sink_stage = 6;

    static unsigned pixel_calls = 0;
    ++pixel_calls;
    if (pixel_calls <= 8 || (pixel_calls % 240) == 0) {
        KRKRNS_LOG("[native-emote] blit call=%u delta=%d bgra=%d curr=%d,%d+%dx%d upd=%d,%d+%dx%d tile=%d",
                   pixel_calls, is_delta ? 1 : 0, is_bgra ? 1 : 0, curr.x, curr.y, curr.w, curr.h,
                   updated.x, updated.y, updated.w, updated.h, tile_width);
    }
    return Status::Success();
#else
    (void)layer_ptr;
    (void)rgba;
    (void)buf_width;
    (void)buf_height;
    (void)dst_rect;
    (void)bottom_up;
    (void)prev_dirty;
    (void)prev_dirty_valid;
    (void)is_delta;
    (void)is_bgra;
    (void)tile_width;
    return Status::Error(Code::Unsupported, "layer sink: built without engine host");
#endif
}

Status LayerSurfaceSink::PresentPixels(const std::uint8_t* rgba, int width, int height,
                                       bool bottom_up, const Rect& dst, float opacity) {
    return PresentPixelsDelta(rgba, width, height, bottom_up, dst, opacity, false, false);
}

Status LayerSurfaceSink::PresentPixelsDelta(const std::uint8_t* rgba, int width, int height,
                                            bool bottom_up, const Rect& dst, float opacity,
                                            bool is_delta, bool is_bgra) {
#if defined(KRKRNS_EMOTE_ENGINE_HOST)
    (void)opacity;
    if (capture_ != nullptr) {
        if (rgba == nullptr || width <= 0 || height <= 0 || dst.empty()) {
            capture_->rgba.clear();
            capture_->PublishPixels(Rect{}, bottom_up, is_delta, is_bgra);
            return Status::Success();
        }
        const std::size_t bytes =
            static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u;
        capture_->rgba.resize(bytes);
        std::memcpy(capture_->rgba.data(), rgba, bytes);
        capture_->PublishPixels(dst, bottom_up, is_delta, is_bgra);
        capture_->width = width;
        capture_->height = height;
        return Status::Success();
    }
    Status status = BlitRgbaRegionToLayer(layer_, rgba, width, height, dst, bottom_up,
                                          &direct_prev_dirty_, direct_prev_dirty_valid_,
                                          is_delta, is_bgra);
    if (status.ok()) direct_prev_dirty_valid_ = true;
    return status;
#else
    (void)rgba;
    (void)width;
    (void)height;
    (void)bottom_up;
    (void)dst;
    (void)opacity;
    (void)is_delta;
    (void)is_bgra;
    return Status::Error(Code::Unsupported, "layer sink: built without engine host");
#endif
}

void LayerSurfaceSink::Release(Surface* surface) {
    (void)surface;
}

} // namespace host
} // namespace emoteplayer
