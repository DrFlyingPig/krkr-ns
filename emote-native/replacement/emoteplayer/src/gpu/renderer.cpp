#include "renderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#if defined(KRKRNS_EMOTE_ENGINE_HOST)
#include <SDL.h>
#include "KrkrNSLog.h"
#include "KrkrNSProf.h"
#endif

namespace emoteplayer {
namespace gpu {

namespace {

// Vertex coordinates arrive in target pixels with the origin at the top-left
// and y pointing down, which is the space the mesh layer thinks in. The shader
// normalises with uViewport and flips y on the way to clip space, so a pixel
// row 0 lands on the top row of the framebuffer. The resulting texture is a
// bottom-up GL texture, which is what Surface::flipped = true advertises.
constexpr const char* kVertexShader = R"GLSL(
attribute vec2 aPos;
attribute vec2 aUv;
uniform vec2 uViewport;
varying vec2 vUv;
void main() {
    vec2 ndc = aPos / uViewport * 2.0 - 1.0;
    gl_Position = vec4(ndc.x, -ndc.y, 0.0, 1.0);
    vUv = aUv;
}
)GLSL";

// Straight alpha, matching the legacy backend: the caller's textures are not
// premultiplied. Multiply mode premultiplies RGB before blending because the
// legacy mix used GL_ZERO for the alpha factor there. Opacity scales alpha
// only, which is correct for straight-alpha source art.
constexpr const char* kFragmentShader = R"GLSL(
precision mediump float;
uniform sampler2D uTexture;
uniform float uOpacity;
uniform int uMode;
uniform vec4 uColor;
uniform int uBgra;
varying vec2 vUv;
void main() {
    vec4 color = texture2D(uTexture, vUv);
    if (uMode == 1) {
        // Match the alpha cutoff of the mask texture path. Its mask writes
        // combine alpha with GL_MAX, so the cutoff distributes over the union.
        if (color.a < 0.5) discard;
        gl_FragColor = vec4(1.0, 1.0, 1.0, 1.0);
        return;
    }
    if (uMode == 3) {
        color = vec4(uColor.rgb, uColor.a * color.a);
    }
    if (uMode == 2) {
        color.rgb *= color.a;
    }
    if (uBgra != 0) {
        gl_FragColor = vec4(color.b, color.g, color.r, color.a * uOpacity);
    } else {
        gl_FragColor = vec4(color.rgb, color.a * uOpacity);
    }
}
)GLSL";

constexpr GlUint kAttributePosition = 0;
constexpr GlUint kAttributeUv = 1;
constexpr GlUint kTextureUnit0 = 0;
constexpr std::uint32_t kMaxStencilRef = 255;

// Offsets into emoteplayer::Vertex, checked by the static_assert below.
constexpr std::uintptr_t kPositionOffset = 0;
constexpr std::uintptr_t kUvOffset = sizeof(float) * 2;

// Keeps the texture cache closed to uploads for exactly as long as a frame is
// being submitted, including every early return.
class FrameScope {
public:
    explicit FrameScope(TextureCache& cache) : cache_(cache) { cache_.BeginFrame(); }
    ~FrameScope() { cache_.EndFrame(); }
    FrameScope(const FrameScope&) = delete;
    FrameScope& operator=(const FrameScope&) = delete;

private:
    TextureCache& cache_;
};

GlInt ModeUniform(BlendMode mode) noexcept {
    if (mode == BlendMode::Multiply) return 2;
    if (mode == BlendMode::ColorFill) return 3;
    return 0;
}

Rect UnionRectBounds(const Rect& a, const Rect& b) noexcept {
    if (a.empty()) return b;
    if (b.empty()) return a;
    const int x0 = std::min(a.x, b.x);
    const int y0 = std::min(a.y, b.y);
    const int x1 = std::max(a.right(), b.right());
    const int y1 = std::max(a.bottom(), b.bottom());
    return Rect{x0, y0, x1 - x0, y1 - y0};
}

Rect ComputeDrawnBounds(const RenderList& list, const std::vector<Rect>& scissors,
                        int target_width, int target_height) noexcept {
    if (list.commands.empty() || list.vertices.empty() || list.indices.empty() ||
        target_width <= 0 || target_height <= 0) {
        return Rect{};
    }
    bool any = false;
    float min_x = 0.0f;
    float min_y = 0.0f;
    float max_x = 0.0f;
    float max_y = 0.0f;
    for (std::size_t i = 0; i < list.commands.size(); ++i) {
        const DrawCommand& command = list.commands[i];
        if (command.index_count == 0) continue;
        if (i < scissors.size() && scissors[i].empty()) continue;
        // Skip mask-write commands that do not touch the colour buffer.
        if (!command.has_stencil && command.stencil_ref != 0) continue;
        const std::uint32_t end = command.first_index + command.index_count;
        for (std::uint32_t k = command.first_index; k < end; ++k) {
            const std::size_t vi = static_cast<std::size_t>(command.first_vertex) + list.indices[k];
            if (vi >= list.vertices.size()) continue;
            const Vertex& v = list.vertices[vi];
            if (!std::isfinite(v.x) || !std::isfinite(v.y)) continue;
            if (!any) {
                min_x = max_x = v.x;
                min_y = max_y = v.y;
                any = true;
            } else {
                if (v.x < min_x) min_x = v.x;
                if (v.y < min_y) min_y = v.y;
                if (v.x > max_x) max_x = v.x;
                if (v.y > max_y) max_y = v.y;
            }
        }
    }
    if (!any) return Rect{};
    // Pad by 1 pixel on each edge for linear texture filtering / subpixel edges.
    const int x0 = std::max(0, static_cast<int>(std::floor(min_x)) - 1);
    const int y0 = std::max(0, static_cast<int>(std::floor(min_y)) - 1);
    const int x1 = std::min(target_width, static_cast<int>(std::ceil(max_x)) + 1);
    const int y1 = std::min(target_height, static_cast<int>(std::ceil(max_y)) + 1);
    if (x0 >= x1 || y0 >= y1) return Rect{};
    return Rect{x0, y0, x1 - x0, y1 - y0};
}

} // namespace

const char* StencilFormatName(StencilFormat format) noexcept {
    switch (format) {
    case StencilFormat::None: return "none";
    case StencilFormat::Depth24Stencil8: return "depth24_stencil8";
    case StencilFormat::StencilIndex8: return "stencil_index8";
    }
    return "none";
}

BlendState BlendStateFor(BlendMode mode, bool max_alpha_equation) noexcept {
    BlendState state;
    switch (mode) {
    case BlendMode::Additive:
        // Legacy modes 1 and 4: source*1 + destination*colour.
        state.src_rgb = GL_DST_COLOR;
        state.dst_rgb = GL_ONE;
        state.src_alpha = GL_ZERO;
        state.dst_alpha = GL_ONE;
        break;
    case BlendMode::Multiply:
        // Legacy mode 19. The shader premultiplies RGB, and the alpha channel
        // is left alone so the layer keeps its coverage.
        state.src_rgb = GL_DST_COLOR;
        state.dst_rgb = GL_ONE_MINUS_SRC_ALPHA;
        state.src_alpha = GL_ZERO;
        state.dst_alpha = GL_ONE;
        break;
    case BlendMode::ColorFill:
        // Legacy mode 21 (EmoteGLRenderBackend.cpp:2017-2020).
        state.src_rgb = GL_SRC_ALPHA;
        state.dst_rgb = GL_ONE_MINUS_SRC_ALPHA;
        state.src_alpha = GL_SRC_ALPHA;
        state.dst_alpha = GL_ONE_MINUS_SRC_ALPHA;
        break;
    case BlendMode::Alpha:
    default:
        state.src_rgb = GL_SRC_ALPHA;
        state.dst_rgb = GL_ONE_MINUS_SRC_ALPHA;
        state.src_alpha = GL_ONE;
        state.dst_alpha = GL_ONE;
        break;
    }
    // The legacy alpha channel is max(src.a, dst.a): the target's alpha is the
    // layer's coverage mask, and a normal blend would let the second of two
    // overlapping parts darken the first. GL_MAX is EXT_blend_minmax, present
    // on the Switch driver; without it the fallback is a plain accumulate.
    state.equation_rgb = GL_FUNC_ADD;
    state.equation_alpha = (max_alpha_equation && mode == BlendMode::Alpha) ? GL_MAX : GL_FUNC_ADD;
    return state;
}

Renderer::Renderer(const GlApi& gl, TextureCache& textures, RendererConfig config)
    : gl_(gl), textures_(textures), config_(config) {}

Renderer::~Renderer() {
    DestroyProgram();
    DestroyBuffers();
    DestroyTarget();
}

Status Renderer::Initialize() {
    if (initialized_) return Status::Success();
    if (!gl_.Complete()) return Status::Error(Code::State, "GL function table is incomplete");
    if (target_.width < 0 || target_.height < 0) return Status::Error(Code::State, "invalid target size");

    static_assert(sizeof(Vertex) == sizeof(float) * 4, "Vertex must stay 2D position + 2D uv");
    static_assert(sizeof(std::uint16_t) == 2, "index buffers are 16-bit");

    if (config_.program != 0) {
        program_ = config_.program;
    } else {
        const GlUint vertex_shader = gl_.CreateShader(GL_VERTEX_SHADER);
        const GlUint fragment_shader = gl_.CreateShader(GL_FRAGMENT_SHADER);
        if (vertex_shader == 0 || fragment_shader == 0) {
            if (vertex_shader != 0) gl_.DeleteShader(vertex_shader);
            if (fragment_shader != 0) gl_.DeleteShader(fragment_shader);
            return Status::Error(Code::Gl, "glCreateShader failed");
        }

        const GlChar* sources[1] = {nullptr};
        GlInt lengths[1] = {0};
        auto compile = [&](GlUint shader, const char* source) -> Status {
            sources[0] = source;
            // Pass the real length. A length of 0 means "zero characters" in
            // GLES, not "NUL-terminated"; nullptr is valid per spec but the
            // Switch GL wrapper has been observed to fault on it.
            lengths[0] = static_cast<GlInt>(std::strlen(source));
            gl_.ShaderSource(shader, 1, sources, lengths);
            gl_.CompileShader(shader);
            GlInt compiled = 0;
            gl_.GetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
            if (compiled == GL_FALSE) {
                GlInt log_length = 0;
                gl_.GetShaderiv(shader, GL_INFO_LOG_LENGTH, &log_length);
                detail_.assign(static_cast<std::size_t>(log_length > 1 ? log_length : 1), '\0');
                GlSizei written = 0;
                gl_.GetShaderInfoLog(shader, static_cast<GlSizei>(detail_.size()), &written, &detail_[0]);
                detail_.resize(written > 0 ? static_cast<std::size_t>(written) : 0);
#if defined(KRKRNS_EMOTE_ENGINE_HOST)
                KRKRNS_LOG("[native-emote] shader compile failed stage=%s log=%s source=%s",
                           source == kVertexShader ? "vertex" : "fragment",
                           detail_.empty() ? "(empty)" : detail_.c_str(), source);
#endif
                return Status::Error(Code::Gl, "shader compilation failed");
            }
            return Status::Success();
        };

        Status status = compile(vertex_shader, kVertexShader);
        if (!status.ok()) {
            gl_.DeleteShader(vertex_shader);
            gl_.DeleteShader(fragment_shader);
            return status;
        }
        status = compile(fragment_shader, kFragmentShader);
        if (!status.ok()) {
            gl_.DeleteShader(vertex_shader);
            gl_.DeleteShader(fragment_shader);
            return status;
        }

        const GlUint program = gl_.CreateProgram();
        if (program == 0) {
            gl_.DeleteShader(vertex_shader);
            gl_.DeleteShader(fragment_shader);
            return Status::Error(Code::Gl, "glCreateProgram failed");
        }
        gl_.AttachShader(program, vertex_shader);
        gl_.AttachShader(program, fragment_shader);
        // Explicit locations: link-time optimisation can otherwise renumber
        // the attributes and the vertex layout stops matching the pointers.
        gl_.BindAttribLocation(program, kAttributePosition, "aPos");
        gl_.BindAttribLocation(program, kAttributeUv, "aUv");
        gl_.LinkProgram(program);
        GlInt linked = 0;
        gl_.GetProgramiv(program, GL_LINK_STATUS, &linked);
        gl_.DeleteShader(vertex_shader);
        gl_.DeleteShader(fragment_shader);
        if (linked == GL_FALSE) {
            GlInt log_length = 0;
            gl_.GetProgramiv(program, GL_INFO_LOG_LENGTH, &log_length);
            detail_.assign(static_cast<std::size_t>(log_length > 1 ? log_length : 1), '\0');
            GlSizei written = 0;
            gl_.GetProgramInfoLog(program, static_cast<GlSizei>(detail_.size()), &written, &detail_[0]);
            detail_.resize(written > 0 ? static_cast<std::size_t>(written) : 0);
            gl_.DeleteProgram(program);
            return Status::Error(Code::Gl, "program link failed");
        }
        program_ = program;
#if defined(KRKRNS_EMOTE_ENGINE_HOST)
        KRKRNS_LOG("[native-emote] shader program ready id=%u", program);
#endif
    }

    uniform_viewport_ = gl_.GetUniformLocation(program_, "uViewport");
    uniform_texture_ = gl_.GetUniformLocation(program_, "uTexture");
    uniform_opacity_ = gl_.GetUniformLocation(program_, "uOpacity");
    uniform_mode_ = gl_.GetUniformLocation(program_, "uMode");
    uniform_color_ = gl_.GetUniformLocation(program_, "uColor");
    uniform_bgra_ = gl_.GetUniformLocation(program_, "uBgra");
    if (uniform_viewport_ < 0 || uniform_texture_ < 0 || uniform_opacity_ < 0 || uniform_mode_ < 0) {
        detail_ = "missing uniform: uViewport/uTexture/uOpacity/uMode";
        if (config_.program == 0) gl_.DeleteProgram(program_);
        program_ = 0;
        return Status::Error(Code::Gl, "shader program is missing a uniform");
    }
    if (config_.program == 0) {
        const GlInt position = gl_.GetAttribLocation(program_, "aPos");
        const GlInt uv = gl_.GetAttribLocation(program_, "aUv");
        if (position != static_cast<GlInt>(kAttributePosition) || uv != static_cast<GlInt>(kAttributeUv)) {
            detail_ = "attribute aPos/aUv not bound to 0/1";
            gl_.DeleteProgram(program_);
            program_ = 0;
            return Status::Error(Code::Gl, "shader attribute layout is wrong");
        }
    }

    gl_.UseProgram(program_);
    gl_.Uniform1i(uniform_texture_, static_cast<GlInt>(kTextureUnit0));
    if (uniform_bgra_ >= 0) {
        gl_.Uniform1i(uniform_bgra_, config_.bgra_output ? 1 : 0);
    }
    gl_.ActiveTexture(GL_TEXTURE0 + kTextureUnit0);

    gl_.GenBuffers(1, &vertex_buffer_);
    gl_.GenBuffers(1, &index_buffer_);
    if (vertex_buffer_ == 0 || index_buffer_ == 0) {
        DestroyBuffers();
        return Status::Error(Code::Gl, "glGenBuffers failed");
    }

    // Establish the static layout once; UploadGeometry rebinds the same layout
    // after each stream upload. The pointer offsets are byte offsets into the
    // tightly packed Vertex struct (2 floats position, 2 floats uv).
    gl_.BindBuffer(GL_ARRAY_BUFFER, vertex_buffer_);
    gl_.EnableVertexAttribArray(kAttributePosition);
    gl_.VertexAttribPointer(kAttributePosition, 2, GL_FLOAT, GL_FALSE, static_cast<GlSizei>(sizeof(Vertex)),
                            reinterpret_cast<const void*>(kPositionOffset));
    gl_.EnableVertexAttribArray(kAttributeUv);
    gl_.VertexAttribPointer(kAttributeUv, 2, GL_FLOAT, GL_FALSE, static_cast<GlSizei>(sizeof(Vertex)),
                            reinterpret_cast<const void*>(kUvOffset));
    state_.attribs_bound = true;

    gl_.Disable(GL_DEPTH_TEST);
    gl_.Disable(GL_CULL_FACE);
    gl_.Disable(GL_SCISSOR_TEST);

    Status status = CheckGl("Initialize");
    if (!status.ok()) return status;
    initialized_ = true;
    return Status::Success();
}

Status Renderer::Resize(int width, int height) {
    if (!initialized_) return Status::Error(Code::State, "renderer not initialized");
    if (width <= 0 || height <= 0) return Status::Error(Code::InvalidArgument, "target size");
    if (width > 16384 || height > 16384) return Status::Error(Code::InvalidArgument, "target exceeds sane dimensions");
    if (target_.framebuffer != 0 && target_.width == width && target_.height == height) return Status::Success();

    DestroyTarget();

    std::uint32_t color_texture = 0;
    gl_.GenTextures(1, &color_texture);
    if (color_texture == 0) return Status::Error(Code::Gl, "target colour texture allocation failed");
    gl_.BindTexture(GL_TEXTURE_2D, color_texture);
    gl_.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    gl_.TexImage2D(GL_TEXTURE_2D, 0, static_cast<GlInt>(GL_RGBA), width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, static_cast<GlInt>(GL_CLAMP_TO_EDGE));
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, static_cast<GlInt>(GL_CLAMP_TO_EDGE));
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, static_cast<GlInt>(GL_LINEAR));
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, static_cast<GlInt>(GL_LINEAR));

    // Pass 1: packed depth-stencil. This is the fast path on the Switch driver
    // and the one the legacy backend used.
    std::uint32_t renderbuffer = 0;
    std::uint32_t framebuffer = 0;
    StencilFormat format = StencilFormat::None;
    if (TryTargetAttachments(color_texture, width, height, GL_DEPTH24_STENCIL8_OES, GL_DEPTH_STENCIL_ATTACHMENT,
                             &renderbuffer, &framebuffer)) {
        format = StencilFormat::Depth24Stencil8;
    } else {
        // Pass 2: stencil only. Drivers that expose OES_packed_depth_stencil
        // only as a texture format end up here, and the renderer does not need
        // depth for a 2D sprite pipeline.
        if (!TryTargetAttachments(color_texture, width, height, GL_STENCIL_INDEX8, GL_STENCIL_ATTACHMENT, &renderbuffer,
                                  &framebuffer)) {
            // Both attachment objects were already released by the failed
            // attempt; only the colour texture is still owned here.
            gl_.DeleteTextures(1, &color_texture);
            detail_ = "no complete framebuffer with depth24-stencil8 or stencil8";
            return Status::Error(Code::Gl, "framebuffer incomplete on both stencil formats");
        }
        format = StencilFormat::StencilIndex8;
    }

    target_.framebuffer = framebuffer;
    target_.color_texture = color_texture;
    target_.stencil_renderbuffer = renderbuffer;
    target_.width = width;
    target_.height = height;
    target_.stencil = format;
    InvalidateDeltaHistory();

    ResetState();
    return CheckGl("Resize");
}

bool Renderer::TryTargetAttachments(std::uint32_t color_texture, int width, int height, GlEnum stencil_format,
                                    GlEnum stencil_attachment, std::uint32_t* out_renderbuffer,
                                    std::uint32_t* out_framebuffer) {
    *out_renderbuffer = 0;
    *out_framebuffer = 0;

    std::uint32_t renderbuffer = 0;
    gl_.GenRenderbuffers(1, &renderbuffer);
    if (renderbuffer == 0) return false;
    gl_.BindRenderbuffer(GL_RENDERBUFFER, renderbuffer);
    gl_.RenderbufferStorage(GL_RENDERBUFFER, stencil_format, width, height);
    // A driver that rejects the format raises GL_INVALID_ENUM here and reports
    // an incomplete attachment below. Drain the flag so the failure is judged
    // by the framebuffer status alone, not by queue order.
    DrainErrors();

    std::uint32_t framebuffer = 0;
    gl_.GenFramebuffers(1, &framebuffer);
    if (framebuffer == 0) {
        gl_.DeleteRenderbuffers(1, &renderbuffer);
        return false;
    }
    gl_.BindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color_texture, 0);
    gl_.FramebufferRenderbuffer(GL_FRAMEBUFFER, stencil_attachment, GL_RENDERBUFFER, renderbuffer);
    const GlEnum status = gl_.CheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        gl_.BindFramebuffer(GL_FRAMEBUFFER, 0);
        gl_.DeleteFramebuffers(1, &framebuffer);
        gl_.DeleteRenderbuffers(1, &renderbuffer);
        return false;
    }

    *out_renderbuffer = renderbuffer;
    *out_framebuffer = framebuffer;
    return true;
}

void Renderer::DrainErrors() noexcept {
    for (int i = 0; i < 8; ++i) {
        if (gl_.GetError() == GL_NO_ERROR) return;
    }
}

Result<Surface> Renderer::Render(const RenderList& list, float opacity) {
    if (!initialized_) return Result<Surface>::Error(Code::State, "renderer not initialized");
    if (target_.framebuffer == 0) return Result<Surface>::Error(Code::State, "renderer target not allocated");

    std::vector<Rect> scissors;
    std::vector<std::uint32_t> textures;
    FrameScope frame(textures_);
    Status status = Validate(list, target_.width, target_.height, scissors, textures);
    if (!status.ok()) return Result<Surface>::Error(status.code, status.message);

    // An empty clip means "no host clip": every command carries its own rect.
    status = BeginPass(target_, Rect{}, opacity, true);
    if (!status.ok()) return Result<Surface>::Error(status.code, status.message);
    status = Submit(list, target_.width, target_.height, opacity, scissors, textures);
    if (!status.ok()) return Result<Surface>::Error(status.code, status.message);
    status = EndPass();
    if (!status.ok()) return Result<Surface>::Error(status.code, status.message);

    const Rect prev_drawn = last_drawn_bounds_;
    last_drawn_bounds_ = ComputeDrawnBounds(list, scissors, target_.width, target_.height);

    // Build per-quad signatures to compute the exact frame-to-frame changed pixel
    // bounds. Any static background/border quads that match prefix/suffix between
    // frame N-1 and frame N do not contribute to last_changed_bounds_.
    curr_quads_.clear();
    bool delta_ok = true;
    for (std::size_t i = 0; i < list.commands.size(); ++i) {
        const DrawCommand& cmd = list.commands[i];
        if (cmd.index_count == 0) continue;
        if (i < scissors.size() && scissors[i].empty()) continue;
        if (cmd.has_stencil || cmd.stencil_ref != 0) {
            delta_ok = false;
            break;
        }
        if ((cmd.index_count % 6u) != 0) {
            delta_ok = false;
            break;
        }
        const Rect& sc = i < scissors.size() ? scissors[i] : Rect{0, 0, target_.width, target_.height};
        for (std::uint32_t k = 0; k < cmd.index_count; k += 6u) {
            const std::uint32_t base_idx = cmd.first_index + k;
            const std::uint16_t i0 = list.indices[base_idx + 0];
            const std::uint16_t i1 = list.indices[base_idx + 1];
            const std::uint16_t i2 = list.indices[base_idx + 2];
            const std::uint16_t i3 = list.indices[base_idx + 3];
            const std::uint16_t i4 = list.indices[base_idx + 4];
            const std::uint16_t i5 = list.indices[base_idx + 5];
            // Standard quad order emitted by BuildRenderList: (0, 1, 2, 1, 3, 2)
            // or (0, 1, 2, 0, 2, 3).
            std::uint16_t v_idx[4];
            if (i3 == i1 && i5 == i2) {
                v_idx[0] = i0; v_idx[1] = i1; v_idx[2] = i2; v_idx[3] = i4;
            } else if (i3 == i0 && i4 == i2) {
                v_idx[0] = i0; v_idx[1] = i1; v_idx[2] = i2; v_idx[3] = i5;
            } else {
                delta_ok = false;
                break;
            }
            QuadSignature q;
            q.texture = i < textures.size() ? textures[i] : cmd.texture;
            q.blend = cmd.blend;
            q.opacity = cmd.opacity * opacity;
            q.color = cmd.color;
            q.stencil_ref = cmd.stencil_ref;
            q.has_stencil = cmd.has_stencil;
            q.scissor = sc;
            float min_x = 0.0f, min_y = 0.0f, max_x = 0.0f, max_y = 0.0f;
            bool finite = true;
            for (int c = 0; c < 4; ++c) {
                const std::size_t vi = static_cast<std::size_t>(cmd.first_vertex) + v_idx[c];
                if (vi >= list.vertices.size()) { finite = false; break; }
                q.verts[c] = list.vertices[vi];
                if (!std::isfinite(q.verts[c].x) || !std::isfinite(q.verts[c].y)) {
                    finite = false;
                    break;
                }
                if (c == 0) {
                    min_x = max_x = q.verts[c].x;
                    min_y = max_y = q.verts[c].y;
                } else {
                    min_x = std::min(min_x, q.verts[c].x);
                    min_y = std::min(min_y, q.verts[c].y);
                    max_x = std::max(max_x, q.verts[c].x);
                    max_y = std::max(max_y, q.verts[c].y);
                }
            }
            if (!finite) {
                delta_ok = false;
                break;
            }
            const int x0 = std::max(0, static_cast<int>(std::floor(min_x)) - 1);
            const int y0 = std::max(0, static_cast<int>(std::floor(min_y)) - 1);
            const int x1 = std::min(target_.width, static_cast<int>(std::ceil(max_x)) + 1);
            const int y1 = std::min(target_.height, static_cast<int>(std::ceil(max_y)) + 1);
            if (x0 < x1 && y0 < y1) {
                q.bounds = Rect::Intersect(Rect{x0, y0, x1 - x0, y1 - y0}, sc);
            }
            curr_quads_.push_back(q);
        }
        if (!delta_ok) break;
    }

    if (!delta_ok) {
        last_changed_bounds_ = has_prev_quads_ ? UnionRectBounds(prev_drawn, last_drawn_bounds_)
                                               : last_drawn_bounds_;
        InvalidateDeltaHistory();
    } else if (!has_prev_quads_) {
        last_changed_bounds_ = last_drawn_bounds_;
        prev_quads_.swap(curr_quads_);
        has_prev_quads_ = true;
    } else {
        // Match identical prefix (e.g. static full-screen sky/white backgrounds)
        // and identical suffix (e.g. static foreground border frame).
        const std::size_t prev_n = prev_quads_.size();
        const std::size_t curr_n = curr_quads_.size();
        std::size_t prefix = 0;
        while (prefix < prev_n && prefix < curr_n &&
               prev_quads_[prefix].SameDraw(curr_quads_[prefix])) {
            ++prefix;
        }
        std::size_t suffix = 0;
        while (suffix < (prev_n - prefix) && suffix < (curr_n - prefix) &&
               prev_quads_[prev_n - 1 - suffix].SameDraw(curr_quads_[curr_n - 1 - suffix])) {
            ++suffix;
        }
        Rect changed{};
        const std::size_t prev_end = prev_n - suffix;
        const std::size_t curr_end = curr_n - suffix;
        if (prev_end == curr_end) {
            for (std::size_t idx = prefix; idx < curr_end; ++idx) {
                if (!prev_quads_[idx].SameDraw(curr_quads_[idx])) {
                    changed = UnionRectBounds(changed, prev_quads_[idx].bounds);
                    changed = UnionRectBounds(changed, curr_quads_[idx].bounds);
                }
            }
        } else {
            for (std::size_t idx = prefix; idx < prev_end; ++idx) {
                changed = UnionRectBounds(changed, prev_quads_[idx].bounds);
            }
            for (std::size_t idx = prefix; idx < curr_end; ++idx) {
                changed = UnionRectBounds(changed, curr_quads_[idx].bounds);
            }
        }
        last_changed_bounds_ = changed;
        prev_quads_.swap(curr_quads_);
        has_prev_quads_ = true;
    }

    Surface surface;
    surface.texture = target_.color_texture;
    surface.width = target_.width;
    surface.height = target_.height;
    surface.generation = ++generation_;
    surface.flipped = true;
    surface.damage = Rect{0, 0, target_.width, target_.height};
    return Result<Surface>::Success(surface);
}


Status Renderer::ReadTarget(std::vector<std::uint8_t>& rgba, int* width, int* height) {
    Rect out_region{};
    Status status = ReadTargetRegion(Rect{0, 0, target_.width, target_.height}, rgba, &out_region);
    if (!status.ok()) return status;
    if (width != nullptr) *width = out_region.w;
    if (height != nullptr) *height = out_region.h;
    return Status::Success();
}

Status Renderer::ReadTargetRegion(const Rect& region, std::vector<std::uint8_t>& rgba, Rect* out_region,
                                  int* out_tile_width) {
    if (!initialized_ || target_.framebuffer == 0 || target_.width <= 0 || target_.height <= 0) {
        return Status::Error(Code::State, "renderer target not allocated");
    }
    if (gl_.ReadPixels == nullptr) {
        return Status::Error(Code::State, "GL table has no glReadPixels");
    }
    const Rect clipped = Rect::Intersect(region, Rect{0, 0, target_.width, target_.height});
    if (clipped.empty()) {
        rgba.clear();
        if (out_region != nullptr) *out_region = Rect{};
        if (out_tile_width != nullptr) *out_tile_width = 0;
        return Status::Success();
    }

    const int gl_x = clipped.x;
    const int gl_y = target_.height - (clipped.y + clipped.h);
    const int gl_w = clipped.w;
    const int gl_h = clipped.h;

    const std::size_t bytes =
        static_cast<std::size_t>(gl_w) * static_cast<std::size_t>(gl_h) * 4u;
    readback_.resize(bytes);
    gl_.BindFramebuffer(GL_FRAMEBUFFER, target_.framebuffer);
    gl_.PixelStorei(GL_PACK_ALIGNMENT, 1);

    auto timed_read = [&](GlInt x, GlInt y, GlSizei w, GlSizei h, void* dst) {
#if defined(KRKRNS_EMOTE_ENGINE_HOST)
        const Uint64 t0 = SDL_GetPerformanceCounter();
#endif
        gl_.ReadPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, dst);
#if defined(KRKRNS_EMOTE_ENGINE_HOST)
        const Uint64 freq = SDL_GetPerformanceFrequency();
        if (freq != 0) {
            krkrsdl2_prof_emote_pixel_read(
                static_cast<double>(SDL_GetPerformanceCounter() - t0) * 1000.0 /
                static_cast<double>(freq));
        }
#endif
    };

    const bool tiled = config_.read_tile_width > 0 && config_.read_tile_width < gl_w;
    if (!tiled) {
        timed_read(gl_x, gl_y, gl_w, gl_h, readback_.data());
    } else {
        // Vertical-strip tiled readback (EmoteGLRenderBackend.cpp:608-630) without
        // relying on GLES3 GL_PACK_ROW_LENGTH. Avoids row truncation on Switch
        // compatibility renderers (e.g. Mesa NV120 caps wide single calls at 25%).
        const int tile_width = config_.read_tile_width;
        const std::size_t row_bytes = static_cast<std::size_t>(gl_w) * 4u;
        if (out_tile_width == nullptr) {
            read_scratch_.resize(static_cast<std::size_t>(tile_width) * gl_h * 4u);
        }
        for (int tx = 0; tx < gl_w; tx += tile_width) {
            const int tw = std::min(tile_width, gl_w - tx);
            if (out_tile_width != nullptr) {
                // The adaptor copies these rows straight into the final bitmap.
                const std::size_t offset = static_cast<std::size_t>(tx) * gl_h * 4u;
                timed_read(gl_x + tx, gl_y, tw, gl_h, readback_.data() + offset);
                continue;
            }
            const std::size_t tile_row_bytes = static_cast<std::size_t>(tw) * 4u;
            timed_read(gl_x + tx, gl_y, tw, gl_h, read_scratch_.data());
            for (int row = 0; row < gl_h; ++row) {
                std::memcpy(readback_.data() + static_cast<std::size_t>(row) * row_bytes +
                                static_cast<std::size_t>(tx) * 4u,
                            read_scratch_.data() + static_cast<std::size_t>(row) * tile_row_bytes,
                            tile_row_bytes);
            }
        }
    }
    gl_.BindFramebuffer(GL_FRAMEBUFFER, 0);
    Status status = CheckGl("read target");
    if (!status.ok()) return status;
    rgba.swap(readback_);
    if (out_region != nullptr) *out_region = clipped;
    if (out_tile_width != nullptr) *out_tile_width = tiled ? config_.read_tile_width : 0;
    return Status::Success();
}
Status Renderer::RenderTo(const RenderList& list, const RenderTarget& target, const Rect& clip, float opacity,
                          bool clear_color) {
    if (!initialized_) return Status::Error(Code::State, "renderer not initialized");
    if (target.framebuffer == 0) return Status::Error(Code::InvalidArgument, "host framebuffer");
    if (target.width <= 0 || target.height <= 0) return Status::Error(Code::InvalidArgument, "host target size");
    if (target.stencil == StencilFormat::None) return Status::Error(Code::InvalidArgument, "host target has no stencil");

    std::vector<Rect> scissors;
    std::vector<std::uint32_t> textures;
    FrameScope frame(textures_);
    Status status = Validate(list, target.width, target.height, scissors, textures);
    if (!status.ok()) return status;

    status = BeginPass(target, clip, opacity, clear_color);
    if (!status.ok()) return status;
    status = Submit(list, target.width, target.height, opacity, scissors, textures);
    if (!status.ok()) return status;
    return EndPass();
}

Status Renderer::BeginPass(const RenderTarget& target, const Rect& clip, float opacity, bool clear_color) {
    (void)opacity;
    ResetState();
    gl_.BindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
    state_.framebuffer = target.framebuffer;
    ApplyViewport(target.width, target.height);

    gl_.Disable(GL_DEPTH_TEST);
    gl_.Disable(GL_CULL_FACE);
    gl_.Disable(GL_SCISSOR_TEST);
    gl_.Disable(GL_STENCIL_TEST);
    gl_.ActiveTexture(GL_TEXTURE0);
    if (!state_.blend_enabled) {
        gl_.Enable(GL_BLEND);
        state_.blend_enabled = true;
    }

    gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    state_.color_write = true;
    gl_.StencilMask(0xFF);
    gl_.ClearStencil(0);
    GlBitfield mask = GL_STENCIL_BUFFER_BIT;
    if (clear_color) {
        gl_.ClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        mask |= GL_COLOR_BUFFER_BIT;
    }
    gl_.Clear(mask);

    // A host-supplied clip bounds the list; an empty clip means the whole
    // target. A clip that misses the target entirely leaves the scissor off and
    // lets the per-command rects do the work.
    if (!clip.empty()) {
        const Rect clipped = Rect::Intersect(clip, Rect{0, 0, target.width, target.height});
        if (!clipped.empty()) ApplyScissor(clipped, target.height);
    }
    // Leave state_.opacity at the last uploaded value. The first command of
    // this pass compares its effective opacity against that value and uploads
    // when it differs; assigning here would suppress the upload while the GL
    // uniform still holds the previous frame's value.
    return CheckGl("begin pass");
}

Status Renderer::EndPass() {
    if (config_.flush_after_submit) gl_.Flush();
    stats_.frames += 1;
    // Detach the target so a later context user cannot draw into a frame the
    // compositor now owns.
    gl_.BindFramebuffer(GL_FRAMEBUFFER, 0);
    state_.framebuffer = 0;
    return CheckGl("end pass");
}

Status Renderer::Validate(const RenderList& list, int width, int height, std::vector<Rect>& scissors,
                          std::vector<std::uint32_t>& textures) const {
    scissors.clear();
    textures.clear();
    scissors.reserve(list.commands.size());
    textures.reserve(list.commands.size());

    const Rect full{0, 0, width, height};
    for (std::size_t i = 0; i < list.commands.size(); ++i) {
        const DrawCommand& command = list.commands[i];
        if (command.index_count == 0) {
            scissors.push_back(Rect{0, 0, 0, 0});
            textures.push_back(0);
            continue;
        }
        if (command.index_count % 3 != 0) {
            detail_ = "command " + std::to_string(i) + ": index_count is not a multiple of 3";
            return Status::Error(Code::InvalidArgument, "index_count");
        }
        if (command.first_index > list.indices.size() ||
            command.index_count > list.indices.size() - command.first_index) {
            detail_ = "command " + std::to_string(i) + ": index range outside the index buffer";
            return Status::Error(Code::InvalidArgument, "index range");
        }
        if (config_.validate_indices) {
            const std::uint32_t end = command.first_index + command.index_count;
            for (std::uint32_t k = command.first_index; k < end; ++k) {
                if (list.indices[k] >= list.vertices.size()) {
                    detail_ = "command " + std::to_string(i) + ": index " + std::to_string(list.indices[k]) +
                              " outside the vertex buffer";
                    return Status::Error(Code::InvalidArgument, "index outside vertex buffer");
                }
            }
        }
        if (command.texture == 0) {
            detail_ = "command " + std::to_string(i) + ": texture id 0";
            return Status::Error(Code::InvalidArgument, "texture id");
        }
        if (command.stencil_ref > kMaxStencilRef) {
            detail_ = "command " + std::to_string(i) + ": stencil ref above 255";
            return Status::Error(Code::InvalidArgument, "stencil ref");
        }
        if (command.has_stencil && command.stencil_ref == 0) {
            detail_ = "command " + std::to_string(i) + ": masked draw with stencil ref 0";
            return Status::Error(Code::InvalidArgument, "stencil ref 0");
        }
        std::uint32_t name = 0;
        const Status resolved = textures_.TextureName(command.texture, &name);
        if (!resolved.ok()) {
            detail_ = "command " + std::to_string(i) + ": texture " + std::to_string(command.texture) +
                      " is not resident";
            return Status::Error(Code::NotFound, "texture not resident");
        }
        textures.push_back(name);

        const Rect clipped = command.scissor.empty() ? full : Rect::Intersect(command.scissor, full);
        scissors.push_back(clipped);
    }
    return Status::Success();
}

Status Renderer::Submit(const RenderList& list, int width, int height, float opacity,
                        const std::vector<Rect>& scissors, const std::vector<std::uint32_t>& textures) {
    if (list.commands.empty() || list.indices.empty() || list.vertices.empty()) return Status::Success();

    UploadGeometry(list);

    for (std::size_t i = 0; i < list.commands.size(); ++i) {
        const DrawCommand& command = list.commands[i];
        if (i >= scissors.size() || i >= textures.size()) break;
        if (scissors[i].empty()) {
            stats_.skipped_commands += 1;
            continue;
        }

        ApplyTexture(textures[i]);
        const Rect& box = scissors[i];
        if (box.x == 0 && box.y == 0 && box.w == width && box.h == height) {
            // A command that covers the whole target needs no scissor test; the
            // viewport already bounds the rasteriser.
            DisableScissor();
        } else {
            ApplyScissor(box, height);
        }
        ApplyStencil(command.stencil_ref, command.has_stencil);

        const float effective_opacity = command.opacity * opacity;
        if (state_.opacity != effective_opacity) {
            gl_.Uniform1f(uniform_opacity_, effective_opacity);
            state_.opacity = effective_opacity;
        }
        const bool is_mask_write = (!command.has_stencil && command.stencil_ref != 0);
        const GlInt mode = is_mask_write ? 1 : ModeUniform(command.blend);
        if (state_.mode_uniform != mode) {
            gl_.Uniform1i(uniform_mode_, mode);
            state_.mode_uniform = mode;
        }
        if (mode == 3 && uniform_color_ >= 0 &&
            (!state_.color_uniform_valid || state_.color_uniform != command.color)) {
            const float r = static_cast<float>(command.color & 0xFFu) / 255.0f;
            const float g = static_cast<float>((command.color >> 8) & 0xFFu) / 255.0f;
            const float b = static_cast<float>((command.color >> 16) & 0xFFu) / 255.0f;
            const float a = static_cast<float>((command.color >> 24) & 0xFFu) / 255.0f;
            gl_.Uniform4f(uniform_color_, r, g, b, a);
            state_.color_uniform = command.color;
            state_.color_uniform_valid = true;
        }
        ApplyBlend(command.blend);

        if (command.has_stencil) {
            stats_.masked_draws += 1;
        } else if (command.stencil_ref != 0) {
            stats_.mask_draws += 1;
        }
        stats_.draw_calls += 1;

        // Indices are local to the command's batch. Move the vertex attribute
        // base to this command's first vertex; the pointer offsets remain
        // byte offsets into the tightly packed Vertex struct.
        if (state_.vertex_base != command.first_vertex) {
            const std::uintptr_t base =
                static_cast<std::uintptr_t>(command.first_vertex) * sizeof(Vertex);
            gl_.VertexAttribPointer(kAttributePosition, 2, GL_FLOAT, GL_FALSE,
                                    static_cast<GlSizei>(sizeof(Vertex)),
                                    reinterpret_cast<const void*>(base + kPositionOffset));
            gl_.VertexAttribPointer(kAttributeUv, 2, GL_FLOAT, GL_FALSE,
                                    static_cast<GlSizei>(sizeof(Vertex)),
                                    reinterpret_cast<const void*>(base + kUvOffset));
            state_.vertex_base = command.first_vertex;
        }

        const void* offset = reinterpret_cast<const void*>(static_cast<std::uintptr_t>(command.first_index) *
                                                          sizeof(std::uint16_t));
        gl_.DrawElements(GL_TRIANGLES, static_cast<GlSizei>(command.index_count), GL_UNSIGNED_SHORT, offset);
    }
    return CheckGl("submit");
}

void Renderer::UploadGeometry(const RenderList& list) {
    if (state_.program != program_) {
        gl_.UseProgram(program_);
        state_.program = program_;
        gl_.Uniform2f(uniform_viewport_, static_cast<GlFloat>(state_.viewport_width),
                      static_cast<GlFloat>(state_.viewport_height));
    }

    const GlSizei vertex_bytes = static_cast<GlSizei>(list.vertices.size() * sizeof(Vertex));
    const GlSizei index_bytes = static_cast<GlSizei>(list.indices.size() * sizeof(std::uint16_t));
    gl_.BindBuffer(GL_ARRAY_BUFFER, vertex_buffer_);
    gl_.BufferData(GL_ARRAY_BUFFER, vertex_bytes, list.vertices.data(), GL_STREAM_DRAW);
    gl_.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, index_buffer_);
    gl_.BufferData(GL_ELEMENT_ARRAY_BUFFER, index_bytes, list.indices.data(), GL_STREAM_DRAW);
    stats_.vertex_bytes += static_cast<std::uint64_t>(vertex_bytes);
    stats_.index_bytes += static_cast<std::uint64_t>(index_bytes);

    gl_.EnableVertexAttribArray(kAttributePosition);
    gl_.VertexAttribPointer(kAttributePosition, 2, GL_FLOAT, GL_FALSE, static_cast<GlSizei>(sizeof(Vertex)),
                            reinterpret_cast<const void*>(kPositionOffset));
    gl_.EnableVertexAttribArray(kAttributeUv);
    gl_.VertexAttribPointer(kAttributeUv, 2, GL_FLOAT, GL_FALSE, static_cast<GlSizei>(sizeof(Vertex)),
                            reinterpret_cast<const void*>(kUvOffset));
    state_.attribs_bound = true;
}

void Renderer::ApplyScissor(const Rect& rect, int height) {
    const int y = height - (rect.y + rect.h);
    if (state_.scissor_enabled && state_.scissor.x == rect.x && state_.scissor.y == y && state_.scissor.w == rect.w &&
        state_.scissor.h == rect.h) {
        return;
    }
    gl_.Scissor(rect.x, y, rect.w, rect.h);
    if (!state_.scissor_enabled) {
        gl_.Enable(GL_SCISSOR_TEST);
        state_.scissor_enabled = true;
    }
    state_.scissor = Rect{rect.x, y, rect.w, rect.h};
    stats_.scissor_changes += 1;
}

void Renderer::DisableScissor() {
    if (!state_.scissor_enabled) return;
    gl_.Disable(GL_SCISSOR_TEST);
    state_.scissor_enabled = false;
    state_.scissor = Rect{0, 0, 0, 0};
    stats_.scissor_changes += 1;
}

void Renderer::ApplyStencil(std::uint32_t stencil_ref, bool masked) {
    const int mode = masked ? 2 : (stencil_ref != 0 ? 1 : 0);
    if (state_.stencil_mode == mode && (mode == 0 || state_.stencil_ref == stencil_ref)) {
        if (mode == 0 && !state_.color_write) {
            gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            state_.color_write = true;
        }
        return;
    }
    if (mode == 0) {
        gl_.Disable(GL_STENCIL_TEST);
        if (!state_.color_write) {
            gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            state_.color_write = true;
        }
    } else if (mode == 1) {
        gl_.Enable(GL_STENCIL_TEST);
        gl_.StencilFunc(GL_ALWAYS, static_cast<GlInt>(stencil_ref), 0xFF);
        gl_.StencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
        gl_.StencilMask(0xFF);
        if (state_.color_write) {
            gl_.ColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
            state_.color_write = false;
        }
    } else {
        gl_.Enable(GL_STENCIL_TEST);
        gl_.StencilFunc(GL_EQUAL, static_cast<GlInt>(stencil_ref), 0xFF);
        gl_.StencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
        if (!state_.color_write) {
            gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            state_.color_write = true;
        }
    }
    state_.stencil_mode = mode;
    state_.stencil_ref = stencil_ref;
    stats_.stencil_changes += 1;
}

void Renderer::ApplyBlend(BlendMode mode) {
    const int value = static_cast<int>(mode);
    if (state_.blend_mode == value) return;
    const BlendState blend = BlendStateFor(mode, config_.max_alpha_equation);
    gl_.BlendFuncSeparate(blend.src_rgb, blend.dst_rgb, blend.src_alpha, blend.dst_alpha);
    gl_.BlendEquationSeparate(blend.equation_rgb, blend.equation_alpha);
    state_.blend_mode = value;
    stats_.blend_changes += 1;
}

void Renderer::ApplyTexture(std::uint32_t name) {
    if (state_.texture == name) return;
    gl_.BindTexture(GL_TEXTURE_2D, name);
    state_.texture = name;
    stats_.texture_binds += 1;
}

void Renderer::ApplyViewport(int width, int height) {
    if (state_.viewport_width == width && state_.viewport_height == height && state_.program == program_) return;
    gl_.Viewport(0, 0, width, height);
    state_.viewport_width = width;
    state_.viewport_height = height;
    if (state_.program == program_) {
        gl_.Uniform2f(uniform_viewport_, static_cast<GlFloat>(width), static_cast<GlFloat>(height));
    }
}

void Renderer::ResetState() noexcept { state_ = State{}; }

Status Renderer::CheckGl(const char* what) {
    const GlEnum error = gl_.GetError();
    if (error == GL_NO_ERROR) return Status::Success();
    detail_ = std::string(what) + ": " + GlErrorName(error);
    return Status::Error(Code::Gl, what);
}

void Renderer::DestroyBuffers() noexcept {
    if (vertex_buffer_ != 0) gl_.DeleteBuffers(1, &vertex_buffer_);
    if (index_buffer_ != 0) gl_.DeleteBuffers(1, &index_buffer_);
    vertex_buffer_ = 0;
    index_buffer_ = 0;
}

void Renderer::DestroyProgram() noexcept {
    if (program_ != 0 && config_.program == 0) gl_.DeleteProgram(program_);
    program_ = 0;
}

void Renderer::DestroyTarget() noexcept {
    // Attachments first, framebuffer last: the attachment set is empty before
    // the FBO name dies, so no driver keeps a reference to a released name.
    if (target_.stencil_renderbuffer != 0) gl_.DeleteRenderbuffers(1, &target_.stencil_renderbuffer);
    if (target_.color_texture != 0) gl_.DeleteTextures(1, &target_.color_texture);
    if (target_.framebuffer != 0) gl_.DeleteFramebuffers(1, &target_.framebuffer);
    target_ = RenderTarget{};
    InvalidateDeltaHistory();
}

bool Renderer::QuadSignature::SameDraw(const QuadSignature& o) const noexcept {
    if (texture != o.texture || blend != o.blend || opacity != o.opacity || color != o.color ||
        stencil_ref != o.stencil_ref || has_stencil != o.has_stencil ||
        scissor.x != o.scissor.x || scissor.y != o.scissor.y ||
        scissor.w != o.scissor.w || scissor.h != o.scissor.h) {
        return false;
    }
    for (int i = 0; i < 4; ++i) {
        if (verts[i].x != o.verts[i].x || verts[i].y != o.verts[i].y ||
            verts[i].u != o.verts[i].u || verts[i].v != o.verts[i].v) {
            return false;
        }
    }
    return true;
}

} // namespace gpu
} // namespace emoteplayer
