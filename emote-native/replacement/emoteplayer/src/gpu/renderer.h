#pragma once

// GLES2 draw layer for the native E-mote replacement.
//
// Takes a finished RenderList and puts it on the GPU. No model types, no
// animation state, no readback: geometry arrives already transformed by
// src/core/mesh.cpp, pixels arrive already decoded by src/format, and the only
// output is a texture the compositor can draw as a layer.
//
// Three contracts the core layer has to target (render.h is frozen, so these
// live here):
//
// 1. VERTEX SPACE. Vertex coordinates are target pixels, origin at the
//    top-left of the target, y increasing downwards. The renderer turns them
//    into clip space with uniform uViewport = (target width, target height), so
//    no matrix is needed and a caller that wants a scaled character asks for a
//    differently sized target rather than a transform. Scissor rects use the
//    same space.
//
// 2. TEXTURE IDS. DrawCommand::texture is a TextureCache source id, not a GL
//    name. Core emits model source ids; this layer resolves them. A command
//    that references an evicted id fails the whole frame with Code::NotFound
//    before a single GL draw is issued.
//
// 3. STENCIL. E-mote's masks are stencil in this build:
//      ref != 0, has_stencil == false -> MASK WRITE. The command rasterises the
//          mask geometry with colour writes off and GL_REPLACE at ref, so later
//          commands can test against it. The mask layer is invisible by
//          construction.
//      has_stencil == true            -> MASKED DRAW. GL_EQUAL at ref, ops
//          KEEP, so only pixels the mask wrote are touched.
//      ref == 0, has_stencil == false -> UNCONSTRAINED. Stencil test disabled.
//    Refs are 1..255; 0 is reserved for "no stencil" and a masked command with
//    ref 0 is rejected. The stencil buffer is cleared once per frame before the
//    first command, so a ref never leaks into the next frame.
//
// Resource release order, all inside the owning context:
//    Renderer destructor: program, then buffers, then the target framebuffer
//      (renderbuffer, colour texture, framebuffer object — in that order so the
//      attachment set is empty before the FBO name dies).
//    TextureCache destructor: every resident texture.
//    Host: destroy Renderer, then TextureCache, then the GL context.

#include "gl_api.h"
#include "texture_cache.h"

#include "emoteplayer/render.h"
#include "emoteplayer/status.h"
#include "emoteplayer/surface.h"
#include "emoteplayer/types.h"

#include <cstdint>
#include <string>
#include <vector>

namespace emoteplayer {
namespace gpu {

// Which stencil attachment the target ended up with. Reported for tests and
// for the boot log; the renderer behaves identically either way.
enum class StencilFormat : std::uint8_t {
    None = 0,
    Depth24Stencil8, // GL_DEPTH24_STENCIL8_OES at GL_DEPTH_STENCIL_ATTACHMENT
    StencilIndex8,   // GL_STENCIL_INDEX8 at GL_STENCIL_ATTACHMENT
};

const char* StencilFormatName(StencilFormat format) noexcept;

// A framebuffer the renderer can draw into. For the renderer-owned target all
// fields are filled by Resize(); for a host-owned target the host fills them.
// A host target must have a stencil attachment: mask commands depend on it.
struct RenderTarget {
    std::uint32_t framebuffer = 0;
    std::uint32_t color_texture = 0;
    std::uint32_t stencil_renderbuffer = 0;
    int width = 0;
    int height = 0;
    StencilFormat stencil = StencilFormat::None;
};

// The four factors and two equations a blend mode maps to. Exposed as plain
// data so the table is testable without a GL context.
struct BlendState {
    GlEnum src_rgb = GL_ONE;
    GlEnum dst_rgb = GL_ZERO;
    GlEnum src_alpha = GL_ONE;
    GlEnum dst_alpha = GL_ZERO;
    GlEnum equation_rgb = GL_FUNC_ADD;
    GlEnum equation_alpha = GL_FUNC_ADD;
};

// BlendMode::Alpha matches the legacy backend: straight alpha on RGB, and
// alpha = max(src.a, dst.a) because the runtime uses the target's alpha as
// layer coverage. That MAX comes from EXT_blend_minmax (GL_MAX_EXT); pass
// max_alpha_equation = false for a strict core-GLES2 equation set.
BlendState BlendStateFor(BlendMode mode, bool max_alpha_equation) noexcept;

struct RendererConfig {
    // 0 uses the built-in shader program. A host that wants its own program
    // supplies one where attribute 0 is position, attribute 1 is UV, and the
    // uniforms are uViewport, uTexture, uOpacity, uMode.
    std::uint32_t program = 0;
    // Legacy parity for the alpha channel; see BlendStateFor.
    bool max_alpha_equation = true;
    // Rejects malformed index buffers before touching the GPU. Off only for a
    // build where the core layer is trusted and the per-frame walk is too slow.
    bool validate_indices = true;
    // Submitted work must be visible to the compositor's context in the shared
    // group; one flush at the end of a frame is enough.
    bool flush_after_submit = true;
    // Maximum width per glReadPixels call (0 = full-width single call).
    // Legacy parity (EmoteGLRenderBackend.cpp:258-261, 608-630) for drivers
    // whose single readback row is truncated at wide widths.
    int read_tile_width = 0;
    // Swizzle R<->B in the fragment shader so CPU readback lands directly in
    // BGRA8 order (all 4 E-mote blend modes are RGB-channel-symmetric).
    bool bgra_output = false;
};

// Per-renderer counters. Cheap enough to always maintain, and the only
// debugging the GPU layer offers on a Switch without a debugger.
struct RenderStats {
    std::uint64_t frames = 0;
    std::uint64_t draw_calls = 0;
    std::uint64_t mask_draws = 0;
    std::uint64_t masked_draws = 0;
    std::uint64_t skipped_commands = 0;
    std::uint64_t texture_binds = 0;
    std::uint64_t blend_changes = 0;
    std::uint64_t stencil_changes = 0;
    std::uint64_t scissor_changes = 0;
    std::uint64_t vertex_bytes = 0;
    std::uint64_t index_bytes = 0;
};

class Renderer {
public:
    Renderer(const GlApi& gl, TextureCache& textures, RendererConfig config = {});
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // Compiles the program (unless the config supplies one) and creates the
    // vertex/index buffers. Call once, with the context current.
    Status Initialize();

    // Creates or recreates the renderer-owned target. Same size is a no-op.
    Status Resize(int width, int height);

    // Draws into the renderer-owned target and returns it as a Surface. The
    // target is cleared to transparent black first, so the returned surface is
    // a complete frame rather than a composite over whatever was there.
    Result<Surface> Render(const RenderList& list, float opacity = 1.0f);

    // Draws into a host-owned framebuffer. `clip` bounds the whole list in
    // target pixels (empty = the full target). The stencil buffer is always
    // cleared; colour is cleared only when clear_color is set, so this can be
    // used to composite into a host target that already has content.
    Status RenderTo(const RenderList& list, const RenderTarget& target, const Rect& clip, float opacity,
                    bool clear_color);

    // Copies the target's colour into RGBA bytes, bottom row first (GL read
    // order). Only the hosts whose compositor needs CPU pixels call it.
    Status ReadTarget(std::vector<std::uint8_t>& rgba, int* width, int* height);
    // Copies only the top-down sub-rectangle `region` (clamped to target
    // bounds) into tightly packed RGBA8 bytes (GL bottom-up row order).
    // Pass out_tile_width to accept consecutive vertical strips instead of
    // requiring the renderer to reassemble wide rows. Zero means linear rows.
    Status ReadTargetRegion(const Rect& region, std::vector<std::uint8_t>& rgba, Rect* out_region,
                            int* out_tile_width = nullptr);

    // Top-down pixel bounding box of geometry submitted by the most recent Render().
    Rect LastDrawnBounds() const noexcept { return last_drawn_bounds_; }
    // Top-down pixel bounding box of pixels that could differ between the most
    // recent Render() and the previous Render() on the same target size.
    Rect LastChangedBounds() const noexcept { return last_changed_bounds_; }
    bool HasPreviousFrame() const noexcept { return has_prev_quads_; }
    void InvalidateDeltaHistory() noexcept {
        prev_quads_.clear();
        has_prev_quads_ = false;
    }

    const RenderTarget& Target() const noexcept { return target_; }
    const RendererConfig& Config() const noexcept { return config_; }
    const RenderStats& Stats() const noexcept { return stats_; }

    // Detail for the last failed call: the shader info log, the GL enum, the
    // offending command index. Empty when the last call succeeded.
    const char* LastErrorDetail() const noexcept { return detail_.c_str(); }

private:
    // Validates the whole list against the renderer and the texture cache
    // before a single GL call. `textures` receives one resolved GL name per
    // command index so submission never touches the cache again.
    Status Validate(const RenderList& list, int width, int height, std::vector<Rect>& scissors,
                    std::vector<std::uint32_t>& textures) const;

    Status Submit(const RenderList& list, int width, int height, float opacity, const std::vector<Rect>& scissors,
                  const std::vector<std::uint32_t>& textures);

    // Binds the target, sets the fixed pipeline state and issues the clear.
    Status BeginPass(const RenderTarget& target, const Rect& clip, float opacity, bool clear_color);
    Status EndPass();

    // Creates one renderbuffer/FBO pair for `stencil_format` at
    // `stencil_attachment` and reports whether it came out complete. Releases
    // both objects itself when it does not.
    bool TryTargetAttachments(std::uint32_t color_texture, int width, int height, GlEnum stencil_format,
                              GlEnum stencil_attachment, std::uint32_t* out_renderbuffer,
                              std::uint32_t* out_framebuffer);
    void DrainErrors() noexcept;

    void ApplyScissor(const Rect& rect, int height);
    void DisableScissor();
    void ApplyStencil(std::uint32_t stencil_ref, bool masked);
    void ApplyBlend(BlendMode mode);
    void ApplyTexture(std::uint32_t name);
    void ApplyViewport(int width, int height);
    void UploadGeometry(const RenderList& list);
    Status CheckGl(const char* what);
    void ResetState() noexcept;
    void DestroyTarget() noexcept;
    void DestroyProgram() noexcept;
    void DestroyBuffers() noexcept;

    const GlApi& gl_;
    TextureCache& textures_;
    RendererConfig config_;
    RenderTarget target_;
    RenderStats stats_{};
    // Diagnostic text for the most recent returned Status. Written from const
    // validation paths as well, so a failed Render can be inspected afterwards.
    mutable std::string detail_;

    std::uint32_t program_ = 0;
    std::uint32_t vertex_buffer_ = 0;
    std::uint32_t index_buffer_ = 0;
    std::uint64_t generation_ = 0;
    struct QuadSignature {
        std::uint32_t texture = 0;
        BlendMode blend = BlendMode::Alpha;
        float opacity = 1.0f;
        std::uint32_t color = 0;
        std::uint32_t stencil_ref = 0;
        bool has_stencil = false;
        Rect scissor{};
        Vertex verts[4]{};
        Rect bounds{};

        bool SameDraw(const QuadSignature& other) const noexcept;
    };

    bool initialized_ = false;
    Rect last_drawn_bounds_{};
    Rect last_changed_bounds_{};
    bool has_prev_quads_ = false;
    std::vector<QuadSignature> prev_quads_;
    std::vector<QuadSignature> curr_quads_;
    std::vector<std::uint8_t> readback_;
    std::vector<std::uint8_t> read_scratch_;

    std::int32_t uniform_viewport_ = -1;
    std::int32_t uniform_texture_ = -1;
    std::int32_t uniform_opacity_ = -1;
    std::int32_t uniform_mode_ = -1;
    std::int32_t uniform_color_ = -1;
    std::int32_t uniform_bgra_ = -1;

    // Shadow of the state the renderer owns. Reset at the start of every
    // frame so external code that borrowed the context cannot leave a stale
    // value here.
    struct State {
        std::uint32_t framebuffer = 0;
        std::uint32_t program = 0;
        std::uint32_t texture = 0;
        int blend_mode = -1;
        int stencil_mode = -1; // 0 off, 1 write, 2 test
        std::uint32_t stencil_ref = 0;
        bool scissor_enabled = false;
        Rect scissor{};
        bool blend_enabled = false;
        int viewport_width = 0;
        int viewport_height = 0;
        float opacity = -1.0f;
        int mode_uniform = -1;
        std::uint32_t color_uniform = 0;
        bool color_uniform_valid = false;
        bool color_write = true;
        bool attribs_bound = false;
        bool buffers_bound = false;
        std::uint32_t vertex_base = 0;
    } state_;
};

} // namespace gpu
} // namespace emoteplayer
