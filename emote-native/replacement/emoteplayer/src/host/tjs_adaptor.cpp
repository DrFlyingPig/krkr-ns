#include "tjs_adaptor.h"

#if defined(KRKRNS_EMOTE_ENGINE_HOST)
#include "KrkrNSLog.h"
#include "KrkrNSResourcePolicy.h"
#include "LayerIntf.h"
#include "LayerBitmapIntf.h"
#include "LayerBitmapImpl.h"
#include "LayerTreeOwner.h"
#include "MsgIntf.h"
#include "ScriptMgnIntf.h"
#include "tjs_player.h"
#endif

namespace emoteplayer {
namespace host {

#if defined(KRKRNS_EMOTE_ENGINE_HOST)

TjsD3DAdaptor::TjsD3DAdaptor(iTJSDispatch2* window, tjs_int width, tjs_int height,
                             tjs_int org_x, tjs_int org_y)
    : window_(window), width_(width), height_(height), org_x_(org_x), org_y_(org_y) {
    KRKRNS_LOG("[native-emote] adaptor created size=%dx%d org=%d,%d",
               width_, height_, org_x_, org_y_);
}

TjsD3DAdaptor::~TjsD3DAdaptor() = default;

void TjsD3DAdaptor::setClearColor(tjs_uint32 color) {
    clear_color_ = color;
}

void TjsD3DAdaptor::captureCanvas(iTJSDispatch2* target_layer) {
    if (target_layer == nullptr) return;
    tTJSNI_BaseLayer* native = nullptr;
    if (TJS_FAILED(target_layer->NativeInstanceSupport(
            TJS_NIS_GETINSTANCE, tTJSNC_Layer::ClassID,
            reinterpret_cast<iTJSNativeInstance**>(&native))) ||
        native == nullptr) {
        if (!warned_target_) {
            warned_target_ = true;
            KRKRNS_LOG("[native-emote] adaptor capture rejected target=%p",
                       static_cast<void*>(target_layer));
        }
        return;
    }

    if (pending_clear_) {
        pending_clear_ = false;
        last_owner_ = nullptr;
        last_player_ = nullptr;
        owner_alive_.reset();
        last_state_hash_ = 0;
        last_direct_texture_ = 0;
        frame_.rgba.clear();
        frame_.dst_rect = Rect{};
        frame_.width = 0;
        frame_.height = 0;
        frame_.surface = Surface{};
        frame_.has_surface = false;
        frame_.has_pixels = true;
        ++frame_.generation;
    }

    const int lw = static_cast<int>(native->GetImageWidth());
    const int lh = static_cast<int>(native->GetImageHeight());
    const bool same_target = (last_target_layer_ == native &&
                              last_target_width_ == lw &&
                              last_target_height_ == lh);

    if (frame_.has_surface && frame_.surface.texture != 0) {
        auto* image = native->GetMainImage();
        auto* bitmap = image != nullptr ? image->GetBitmap() : nullptr;
        const bool visible = native->GetVisible();
        const bool size_match =
            bitmap != nullptr &&
            static_cast<int>(bitmap->GetWidth()) == frame_.surface.width &&
            static_cast<int>(bitmap->GetHeight()) == frame_.surface.height;
        // Match legacy CopyRenderTargetToLayer (emoteplayerclass.cpp:397-427):
        // KAG's AffineSourceMotion captures onto an invisible workLayer and then
        // full-layer copyRects (AssignBitmap) it onto the visible layer, sharing
        // the tTVPBitmap and its GPUDirectTexture straight into SDLBitmapCompositor.
        const bool can_direct = krkrsdl2_emote_direct() && size_match;

        static unsigned direct_capture_logs = 0;
        if (direct_capture_logs < 12) {
            ++direct_capture_logs;
            KRKRNS_LOG("[native-emote] adaptor capture#%u direct=%d vis=%d layer=%dx%d surf=%dx%d tex=%u",
                       direct_capture_logs, can_direct ? 1 : 0, visible ? 1 : 0,
                       lw, lh, frame_.surface.width, frame_.surface.height,
                       frame_.surface.texture);
        }

        if (can_direct) {
            if (same_target &&
                last_direct_texture_ == frame_.surface.texture &&
                frame_.generation != 0 &&
                frame_.generation == last_blitted_generation_ &&
                bitmap->GetGPUDirectTexture() == frame_.surface.texture) {
                return;
            }
            const Status status = LayerSurfaceSink::BindDirectTextureToLayer(native, frame_.surface);
            if (status.ok()) {
                last_target_layer_ = native;
                last_target_width_ = lw;
                last_target_height_ = lh;
                last_direct_texture_ = frame_.surface.texture;
                last_blitted_generation_ = frame_.generation;
                prev_dirty_valid_ = false;
                prev_dirty_ = Rect{};
                return;
            }
            KRKRNS_LOG("[native-emote] adaptor capture direct failed code=%d msg=%s",
                       static_cast<int>(status.code), status.message);
        }

        // Layer is invisible (e.g. offscreen motionWorkLayer for CPU operateAffine)
        // or size-mismatched: lazily read back from the already-rendered GPU FBO.
        if (!frame_.has_pixels) {
            if (same_target && prev_dirty_valid_ &&
                frame_.generation != 0 && frame_.generation == last_blitted_generation_) {
                return;
            }
            const bool allow_delta = same_target && prev_dirty_valid_;
            if (!owner_alive_.expired() && last_player_ != nullptr) {
                if (!last_player_->ReadbackIntoCapture(frame_, allow_delta)) {
                    KRKRNS_LOG("[native-emote] adaptor lazy readback failed");
                    return;
                }
            } else {
                return;
            }
        }
    }

    if (frame_.has_pixels) {
        if (same_target && prev_dirty_valid_ &&
            frame_.generation != 0 && frame_.generation == last_blitted_generation_) {
            return;
        }
        if (!same_target) {
            last_target_layer_ = native;
            last_target_width_ = lw;
            last_target_height_ = lh;
            prev_dirty_ = Rect{};
            prev_dirty_valid_ = false;
        }
        last_direct_texture_ = 0;
        const std::uint8_t* pixels = frame_.rgba.empty() ? nullptr : frame_.rgba.data();
        const bool effective_delta = same_target && frame_.is_delta;
        const Status status = LayerSurfaceSink::BlitRgbaRegionToLayer(
            native, pixels, frame_.width, frame_.height, frame_.dst_rect, frame_.bottom_up,
            &prev_dirty_, prev_dirty_valid_, effective_delta, frame_.is_bgra);
        if (status.ok()) {
            prev_dirty_valid_ = true;
            last_blitted_generation_ = frame_.generation;
        } else {
            KRKRNS_LOG("[native-emote] adaptor capture blit failed code=%d msg=%s",
                       static_cast<int>(status.code), status.message);
        }
    }
}

void TjsD3DAdaptor::unloadUnusedTextures() {
    // Legacy D3DAdaptor::unloadUnusedTextures() (emoteplayerclass.cpp:1233-1244)
    // is invoked by affinesourcemotion.tjs before each frame's draw() to clear
    // the offscreen surface. Defer the clear via MarkCleared() so a subsequent
    // draw() from the same owner can still reuse static frames or emit delta
    // updates instead of forcing a full 1920x1080 readback every frame.
    MarkCleared();
}

TjsSeparateLayerAdaptor::TjsSeparateLayerAdaptor(iTJSDispatch2* target_layer) {
    if (target_layer == nullptr) {
        TVPThrowExceptionMessage(TVPSpecifyLayer);
    }
    tTJSNI_BaseLayer* parent = nullptr;
    if (TJS_FAILED(target_layer->NativeInstanceSupport(
            TJS_NIS_GETINSTANCE, tTJSNC_Layer::ClassID,
            reinterpret_cast<iTJSNativeInstance**>(&parent))) ||
        parent == nullptr) {
        TVPThrowExceptionMessage(TVPSpecifyLayer);
    }

    iTVPLayerTreeOwner* lto = parent->GetLayerTreeOwner();
    iTJSDispatch2* window_dsp = lto != nullptr ? lto->GetOwnerNoAddRef() : nullptr;
    if (window_dsp == nullptr) {
        TVPThrowExceptionMessage(TVPSpecifyLayer);
    }

    iTJSDispatch2* global = TVPGetScriptDispatch();
    if (global == nullptr) {
        TVPThrowExceptionMessage(TVPSpecifyLayer);
    }
    tTJSVariant layer_class_var;
    const tjs_error get_err =
        global->PropGet(0, TJS_W("Layer"), nullptr, &layer_class_var, global);
    global->Release();
    if (TJS_FAILED(get_err) || layer_class_var.Type() != tvtObject ||
        layer_class_var.AsObjectNoAddRef() == nullptr) {
        TVPThrowExceptionMessage(TVPSpecifyLayer);
    }

    tTJSVariant window_var(window_dsp, window_dsp);
    tTJSVariant parent_var(target_layer, target_layer);
    tTJSVariant* params[] = {&window_var, &parent_var};
    iTJSDispatch2* created = nullptr;
    const tjs_error ctor_err = layer_class_var.AsObjectNoAddRef()->CreateNew(
        0, nullptr, nullptr, &created, 2, params, nullptr);
    if (TJS_FAILED(ctor_err) || created == nullptr) {
        TVPThrowExceptionMessage(TVPSpecifyLayer);
    }

    child_layer_obj_ = created;
    if (TJS_FAILED(child_layer_obj_->NativeInstanceSupport(
            TJS_NIS_GETINSTANCE, tTJSNC_Layer::ClassID,
            reinterpret_cast<iTJSNativeInstance**>(&child_layer_))) ||
        child_layer_ == nullptr) {
        clear();
        TVPThrowExceptionMessage(TVPSpecifyLayer);
    }

    child_layer_->SetType(ltAlpha);
    child_layer_->SetHitType(htProvince);
    const tjs_uint pw = parent->GetWidth();
    const tjs_uint ph = parent->GetHeight();
    if (pw > 0 && ph > 0) {
        child_layer_->SetSize(pw, ph);
        if (child_layer_->GetMainImage() != nullptr) {
            child_layer_->SetImageSize(pw, ph);
        }
    }
    child_layer_->SetVisible(true);
    KRKRNS_LOG("[native-emote] separate adaptor created parent=%p child=%p size=%ux%u",
               static_cast<void*>(parent), static_cast<void*>(child_layer_), pw, ph);
}

TjsSeparateLayerAdaptor::~TjsSeparateLayerAdaptor() {
    clear();
}

void TjsSeparateLayerAdaptor::assign(iTJSDispatch2*) {}

void TjsSeparateLayerAdaptor::clear() {
    child_layer_ = nullptr;
    if (child_layer_obj_ != nullptr) {
        if (child_layer_obj_->IsValid(0, nullptr, nullptr, child_layer_obj_) == TJS_S_TRUE) {
            child_layer_obj_->Invalidate(0, nullptr, nullptr, child_layer_obj_);
        }
        child_layer_obj_->Release();
        child_layer_obj_ = nullptr;
    }
}

tTJSNI_BaseLayer* TjsSeparateLayerAdaptor::GetValidLayer() const {
    if (child_layer_obj_ == nullptr || child_layer_ == nullptr) return nullptr;
    if (child_layer_obj_->IsValid(0, nullptr, nullptr, child_layer_obj_) != TJS_S_TRUE) {
        return nullptr;
    }
    return child_layer_;
}

tTJSNI_BaseLayer* TjsSeparateLayerAdaptor::SyncAndGetLayer() {
    tTJSNI_BaseLayer* layer = GetValidLayer();
    if (layer == nullptr) return nullptr;
    tTJSNI_BaseLayer* parent = layer->GetParent();
    if (parent != nullptr) {
        const tjs_uint pw = parent->GetWidth();
        const tjs_uint ph = parent->GetHeight();
        if (pw > 0 && ph > 0) {
            if (layer->GetWidth() != pw || layer->GetHeight() != ph) {
                layer->SetSize(pw, ph);
            }
            if (layer->GetMainImage() != nullptr &&
                (layer->GetImageWidth() != pw || layer->GetImageHeight() != ph)) {
                layer->SetImageSize(pw, ph);
            }
        }
    }
    return layer;
}

tjs_int TjsSeparateLayerAdaptor::get_absolute() {
    tTJSNI_BaseLayer* layer = GetValidLayer();
    return layer != nullptr ? layer->GetAbsoluteOrderIndex() : 0;
}

void TjsSeparateLayerAdaptor::set_absolute(tjs_int v) {
    tTJSNI_BaseLayer* layer = GetValidLayer();
    if (layer != nullptr) {
        layer->SetAbsoluteOrderIndex(v);
    }
}

bool TjsSeparateLayerAdaptor::get_isPrimary() {
    tTJSNI_BaseLayer* layer = GetValidLayer();
    return layer != nullptr ? layer->IsPrimary() : false;
}

void TjsSeparateLayerAdaptor::set_isPrimary(bool) {}

tTJSVariant TjsSeparateLayerAdaptor::get_parent() {
    tTJSNI_BaseLayer* layer = GetValidLayer();
    tTJSNI_BaseLayer* parent = layer != nullptr ? layer->GetParent() : nullptr;
    iTJSDispatch2* owner = parent != nullptr ? parent->GetOwnerNoAddRef() : nullptr;
    if (owner != nullptr) {
        return tTJSVariant(owner, owner);
    }
    return tTJSVariant();
}

void TjsSeparateLayerAdaptor::set_parent(tTJSVariant) {}

#endif // KRKRNS_EMOTE_ENGINE_HOST

} // namespace host
} // namespace emoteplayer
