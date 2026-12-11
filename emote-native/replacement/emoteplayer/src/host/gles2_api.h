#pragma once

#include "../gpu/gl_api.h"

#include <cstdint>

namespace emoteplayer {
namespace host {

// Fills the closed GlApi table from the platform GLES2 entry points. The
// caller owns the current context; this function neither creates nor binds one.
// Off Switch the table is empty and Complete() is false.
gpu::GlApi MakeGles2Api();

// Probes the active GLES2 driver once per process to find the largest vertical
// tile width that glReadPixels returns intact across a 1920px-wide FBO
// (0 = single full-width call works; >0 = tile width in pixels).
// Caller must hold an active GL context (and ScopedGles2State).
int ProbeGles2ReadTileWidth() noexcept;

// Saves and restores all GLES2 state mutated by emoteplayer::gpu::Renderer so
// drawing on SDL2's shared GLES2 context never invalidates SDL2's internal
// state cache (program, FBO, VBO/IBO, vertex attribute pointers 0..1, active
// texture, texture bindings, blend/stencil/scissor/viewport/color mask).
class ScopedGles2State {
public:
    ScopedGles2State() noexcept;
    ~ScopedGles2State() noexcept;

    ScopedGles2State(const ScopedGles2State&) = delete;
    ScopedGles2State& operator=(const ScopedGles2State&) = delete;

    bool active() const noexcept { return active_; }

private:
    struct AttribState {
        std::int32_t enabled = 0;
        std::int32_t size = 4;
        std::int32_t type = 0;
        std::int32_t normalized = 0;
        std::int32_t stride = 0;
        std::int32_t buffer_binding = 0;
        void* pointer = nullptr;
    };

    bool active_ = false;
    std::int32_t framebuffer_ = 0;
    std::int32_t program_ = 0;
    std::int32_t active_texture_ = 0;
    std::int32_t texture0_ = 0;
    std::int32_t texture_active_ = 0;
    std::int32_t array_buffer_ = 0;
    std::int32_t element_buffer_ = 0;
    AttribState attribs_[2]{};
    std::int32_t viewport_[4]{0, 0, 0, 0};
    bool scissor_enabled_ = false;
    std::int32_t scissor_box_[4]{0, 0, 0, 0};
    bool blend_enabled_ = false;
    std::int32_t blend_src_rgb_ = 0;
    std::int32_t blend_dst_rgb_ = 0;
    std::int32_t blend_src_alpha_ = 0;
    std::int32_t blend_dst_alpha_ = 0;
    std::int32_t blend_eq_rgb_ = 0;
    std::int32_t blend_eq_alpha_ = 0;
    std::int32_t unpack_alignment_ = 4;
    std::int32_t pack_alignment_ = 4;
};

} // namespace host
} // namespace emoteplayer
