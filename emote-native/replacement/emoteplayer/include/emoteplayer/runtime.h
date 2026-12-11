#pragma once

#include "emoteplayer/animation.h"
#include "emoteplayer/model.h"
#include "emoteplayer/status.h"
#include "emoteplayer/surface.h"

#include <memory>
#include <string>
#include <vector>

namespace emoteplayer {

namespace gpu {
struct GlApi;
}

struct RuntimeOptions {
    // The host fills the GL entry points once and keeps them alive. This is the
    // internal gpu::GlApi table (src/gpu/gl_api.h); the runtime never loads GL
    // itself. The table carries glReadPixels only for hosts that publish into
    // a CPU-composited layer (see SurfaceSink::PresentPixels).
    const gpu::GlApi* gl_api = nullptr;
    int max_texture_bytes = 128 * 1024 * 1024;
    int max_surface_width = 4096;
    int max_surface_height = 4096;
    // Maximum width per glReadPixels call when reading back to CPU (0 = full width).
    // Set by the host after probing drivers that truncate wide readback rows.
    int read_tile_width = 0;
    // Output BGRA channel order directly from the fragment shader so CPU readback
    // to BGRA32 KiriKiri layers needs only memcpy instead of CPU channel swizzling.
    bool bgra_output = false;
    bool enable_physics = true;
    bool strict_unknown_fields = false;
};

// The runtime owns no GL context. All GL work happens on the thread that owns
// the surface sink's share group, inside Draw().
class EmoteRuntime {
public:
    virtual ~EmoteRuntime() = default;

    static Result<std::unique_ptr<EmoteRuntime>> Create(const Model& model, SurfaceSink& sink,
                                                        const RuntimeOptions& options = {});

    virtual Status PlayMotion(const std::string& object, const std::string& motion, bool loop,
                              float speed) = 0;
    virtual Status StopMotion() = 0;
    virtual void ClearVariables() = 0;
    virtual Status SetVariable(std::uint32_t id, float value) = 0;
    virtual Status SetNamedVariable(const std::string& name, float value) = 0;
    virtual Status SetStage(const Stage& stage) = 0;
    virtual Status SetTimeline(const std::string& name, float time) = 0;
    virtual Status Tick(float delta_seconds) = 0;
    virtual Status Seek(float time_seconds) = 0;
    virtual Status Draw(const Rect& viewport, float opacity) = 0;
    // Lazy readback of the most recently rendered target when a host initially
    // rendered in GPU-direct mode but later needs CPU pixels (e.g. an invisible
    // D3DAdaptor work layer sampled by CPU Layer.operateAffine/copyRect).
    virtual Status ReadbackLastFrame(bool allow_delta, std::vector<std::uint8_t>& out_pixels,
                                     Rect* out_rect, bool* out_bottom_up, bool* out_is_delta,
                                     bool* out_is_bgra) = 0;
};

} // namespace emoteplayer
