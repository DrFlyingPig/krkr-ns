#pragma once

// Motion.D3DAdaptor shim for the native replacement.
//
// Scripts construct Motion.D3DAdaptor(win, width, height, orgX, orgY), draw
// one or more players into it via player.draw(adaptor), and then transfer the
// rendered frame onto a KiriKiri Layer via adaptor.captureCanvas(targetLayer).
// Storing the rendered frame on the adaptor guarantees captureCanvas() succeeds
// on frame 1 (including single-frame still motions) and whenever targetLayer
// changes.

#include "layer_sink.h"

#include <memory>

#if defined(KRKRNS_EMOTE_ENGINE_HOST)
#include "tjs.h"
#endif

class tTJSNI_BaseLayer;

namespace emoteplayer {
namespace host {

#if defined(KRKRNS_EMOTE_ENGINE_HOST)

class TjsPlayer;

class TjsD3DAdaptor {
public:
    TjsD3DAdaptor(iTJSDispatch2* window, tjs_int width, tjs_int height,
                  tjs_int org_x, tjs_int org_y);
    ~TjsD3DAdaptor();

    TjsD3DAdaptor(const TjsD3DAdaptor&) = delete;
    TjsD3DAdaptor& operator=(const TjsD3DAdaptor&) = delete;

    void setClearColor(tjs_uint32 color);
    void captureCanvas(iTJSDispatch2* target_layer);
    void unloadUnusedTextures();

    CapturedFrame& frame() noexcept { return frame_; }
    const CapturedFrame& frame() const noexcept { return frame_; }
    tjs_int width() const noexcept { return width_; }
    tjs_int height() const noexcept { return height_; }
    tjs_int org_x() const noexcept { return org_x_; }
    tjs_int org_y() const noexcept { return org_y_; }
    tjs_uint32 clear_color() const noexcept { return clear_color_; }
    void MarkCleared() noexcept { pending_clear_ = true; }
    void FinishDraw(TjsPlayer* owner, std::uint64_t state_hash,
                    const std::weak_ptr<bool>& owner_alive) noexcept {
        pending_clear_ = false;
        last_owner_ = owner;
        last_player_ = owner;
        owner_alive_ = owner_alive;
        last_state_hash_ = state_hash;
    }
    bool CanReuseDraw(const void* owner, std::uint64_t state_hash) const noexcept {
        return (frame_.has_pixels || frame_.has_surface) &&
               last_owner_ == owner && last_state_hash_ == state_hash &&
               state_hash != 0;
    }
    bool CanDeltaForOwner(const void* owner) const noexcept {
        return prev_dirty_valid_ && last_owner_ == owner && last_target_layer_ != nullptr;
    }
    void ReuseDraw() noexcept { pending_clear_ = false; }

private:
    iTJSDispatch2* window_ = nullptr;
    tjs_int width_ = 0;
    tjs_int height_ = 0;
    tjs_int org_x_ = 0;
    tjs_int org_y_ = 0;
    tjs_uint32 clear_color_ = 0;
    CapturedFrame frame_{};
    void* last_target_layer_ = nullptr;
    int last_target_width_ = 0;
    int last_target_height_ = 0;
    std::uint32_t last_direct_texture_ = 0;
    Rect prev_dirty_{};
    bool prev_dirty_valid_ = false;
    std::uint64_t last_blitted_generation_ = 0;
    bool pending_clear_ = false;
    const void* last_owner_ = nullptr;
    TjsPlayer* last_player_ = nullptr;
    std::weak_ptr<bool> owner_alive_;
    std::uint64_t last_state_hash_ = 0;
    bool warned_target_ = false;
};

// Motion.SeparateLayerAdaptor shim for the native replacement.
//
// MotionAffineSourceLayer (entryOwner) switches the owner Layer to ltBinder
// and constructs Motion.SeparateLayerAdaptor(owner) so E-mote/Motion frames
// render into an owned child Layer without disturbing the parent's image or
// sibling layers.
class TjsSeparateLayerAdaptor {
public:
    explicit TjsSeparateLayerAdaptor(iTJSDispatch2* target_layer);
    ~TjsSeparateLayerAdaptor();

    TjsSeparateLayerAdaptor(const TjsSeparateLayerAdaptor&) = delete;
    TjsSeparateLayerAdaptor& operator=(const TjsSeparateLayerAdaptor&) = delete;

    void assign(iTJSDispatch2* another_adaptor);
    void clear();

    tjs_int get_absolute();
    void set_absolute(tjs_int v);
    bool get_isPrimary();
    void set_isPrimary(bool v);
    tTJSVariant get_parent();
    void set_parent(tTJSVariant v);

    tTJSNI_BaseLayer* SyncAndGetLayer();

private:
    tTJSNI_BaseLayer* GetValidLayer() const;

    iTJSDispatch2* child_layer_obj_ = nullptr;
    tTJSNI_BaseLayer* child_layer_ = nullptr;
};

#endif // KRKRNS_EMOTE_ENGINE_HOST

} // namespace host
} // namespace emoteplayer
