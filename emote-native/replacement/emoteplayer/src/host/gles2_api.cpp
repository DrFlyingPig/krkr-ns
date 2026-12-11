#include "gles2_api.h"

#if defined(__SWITCH__)
#include <GLES2/gl2.h>
#include <SDL.h>
#include <algorithm>
#include <cstring>
#include <vector>
#if defined(KRKRNS_EMOTE_ENGINE_HOST)
#include "KrkrNSLog.h"
#endif

namespace emoteplayer {
namespace host {

gpu::GlApi MakeGles2Api() {
    gpu::GlApi api;
    api.ActiveTexture = &glActiveTexture;
    api.AttachShader = &glAttachShader;
    api.BindAttribLocation = &glBindAttribLocation;
    api.BindBuffer = &glBindBuffer;
    api.BindFramebuffer = &glBindFramebuffer;
    api.BindRenderbuffer = &glBindRenderbuffer;
    api.BindTexture = &glBindTexture;
    api.BlendEquationSeparate = &glBlendEquationSeparate;
    api.BlendFuncSeparate = &glBlendFuncSeparate;
    api.BufferData = &glBufferData;
    api.CheckFramebufferStatus = &glCheckFramebufferStatus;
    api.Clear = &glClear;
    api.ClearColor = &glClearColor;
    api.ClearStencil = &glClearStencil;
    api.ColorMask = &glColorMask;
    api.CompileShader = &glCompileShader;
    api.CreateProgram = &glCreateProgram;
    api.CreateShader = &glCreateShader;
    api.DeleteBuffers = &glDeleteBuffers;
    api.DeleteFramebuffers = &glDeleteFramebuffers;
    api.DeleteProgram = &glDeleteProgram;
    api.DeleteRenderbuffers = &glDeleteRenderbuffers;
    api.DeleteShader = &glDeleteShader;
    api.DeleteTextures = &glDeleteTextures;
    api.Disable = &glDisable;
    api.DrawElements = &glDrawElements;
    api.Enable = &glEnable;
    api.EnableVertexAttribArray = &glEnableVertexAttribArray;
    api.Flush = &glFlush;
    api.FramebufferRenderbuffer = &glFramebufferRenderbuffer;
    api.FramebufferTexture2D = &glFramebufferTexture2D;
    api.GenBuffers = &glGenBuffers;
    api.GenFramebuffers = &glGenFramebuffers;
    api.GenRenderbuffers = &glGenRenderbuffers;
    api.GenTextures = &glGenTextures;
    api.GetAttribLocation = &glGetAttribLocation;
    api.GetError = &glGetError;
    api.GetProgramInfoLog = &glGetProgramInfoLog;
    api.GetProgramiv = &glGetProgramiv;
    api.GetShaderInfoLog = &glGetShaderInfoLog;
    api.GetShaderiv = &glGetShaderiv;
    api.GetUniformLocation = &glGetUniformLocation;
    api.LinkProgram = &glLinkProgram;
    api.PixelStorei = &glPixelStorei;
    api.ReadPixels = &glReadPixels;
    api.RenderbufferStorage = &glRenderbufferStorage;
    api.Scissor = &glScissor;
    api.ShaderSource = &glShaderSource;
    api.StencilFunc = &glStencilFunc;
    api.StencilMask = &glStencilMask;
    api.StencilOp = &glStencilOp;
    api.TexImage2D = &glTexImage2D;
    api.TexParameteri = &glTexParameteri;
    api.TexSubImage2D = &glTexSubImage2D;
    api.Uniform1f = &glUniform1f;
    api.Uniform1i = &glUniform1i;
    api.Uniform2f = &glUniform2f;
    api.Uniform4f = &glUniform4f;
    api.UseProgram = &glUseProgram;
    api.VertexAttribPointer = &glVertexAttribPointer;
    api.Viewport = &glViewport;
    return api;
}

int ProbeGles2ReadTileWidth() noexcept {
    static int cached_tile_width = -1;
    if (cached_tile_width >= 0) return cached_tile_width;
    if (SDL_GL_GetCurrentContext() == nullptr) return 0;

    // Mirror legacy EmoteGLRenderBackend::selfTest (EmoteGLRenderBackend.cpp:1618-1718):
    // some Switch compatibility renderers (e.g. Mesa NV120) rasterize the full FBO
    // accurately but truncate a single wide glReadPixels row to 25%. Probe at full
    // 1080p once per process so the selected tile width is verified at real size.
    constexpr int kProbeWidth = 1920;
    constexpr int kProbeHeight = 1080;

    GLuint texture = 0;
    GLuint fbo = 0;
    glGenTextures(1, &texture);
    glGenFramebuffers(1, &fbo);
    if (texture == 0 || fbo == 0) {
        if (fbo != 0) glDeleteFramebuffers(1, &fbo);
        if (texture != 0) glDeleteTextures(1, &texture);
        return 0;
    }

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, kProbeWidth, kProbeHeight, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    int chosen = 0;
    double best_pct = 0.0;
    if (status == GL_FRAMEBUFFER_COMPLETE) {
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_STENCIL_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glViewport(0, 0, kProbeWidth, kProbeHeight);
        glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);

        const int candidates[] = {kProbeWidth, 512, 320, 256, 128, 64};
        std::vector<std::uint8_t> full(static_cast<std::size_t>(kProbeWidth) * kProbeHeight * 4u);
        std::vector<std::uint8_t> scratch;
        const std::size_t row_bytes = static_cast<std::size_t>(kProbeWidth) * 4u;
        bool found = false;
        for (int candidate : candidates) {
            std::fill(full.begin(), full.end(), 0);
            if (candidate >= kProbeWidth) {
                glReadPixels(0, 0, kProbeWidth, kProbeHeight, GL_RGBA, GL_UNSIGNED_BYTE, full.data());
            } else {
                for (int x = 0; x < kProbeWidth; x += candidate) {
                    const int w = std::min(candidate, kProbeWidth - x);
                    const std::size_t tile_row = static_cast<std::size_t>(w) * 4u;
                    scratch.assign(tile_row * static_cast<std::size_t>(kProbeHeight), 0);
                    glReadPixels(x, 0, w, kProbeHeight, GL_RGBA, GL_UNSIGNED_BYTE, scratch.data());
                    for (int y = 0; y < kProbeHeight; ++y) {
                        std::memcpy(full.data() + static_cast<std::size_t>(y) * row_bytes +
                                        static_cast<std::size_t>(x) * 4u,
                                    scratch.data() + static_cast<std::size_t>(y) * tile_row,
                                    tile_row);
                    }
                }
            }
            std::size_t red_px = 0;
            const std::size_t total_px = static_cast<std::size_t>(kProbeWidth) * kProbeHeight;
            for (std::size_t i = 0; i < full.size(); i += 4) {
                if (full[i] > 200 && full[i + 3] > 200) ++red_px;
            }
            const double pct = static_cast<double>(red_px) * 100.0 / static_cast<double>(total_px);
            best_pct = pct;
#if defined(KRKRNS_EMOTE_ENGINE_HOST)
            KRKRNS_LOG("[native-emote] gl readback probe %s%d fullRed=%.1f%%",
                       candidate >= kProbeWidth ? "full=" : "tile=",
                       candidate >= kProbeWidth ? kProbeWidth : candidate, pct);
#endif
            if (pct >= 99.0) {
                chosen = (candidate >= kProbeWidth) ? 0 : candidate;
                found = true;
                break;
            }
        }
        if (!found) chosen = 256;
    }

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    glDeleteTextures(1, &texture);
    for (int i = 0; i < 8 && glGetError() != GL_NO_ERROR; ++i) {}

    cached_tile_width = chosen;
#if defined(KRKRNS_EMOTE_ENGINE_HOST)
    const char* rend = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    const char* ver = reinterpret_cast<const char*>(glGetString(GL_VERSION));
    KRKRNS_LOG("[native-emote] gl readback selected=%s%d fullRed=%.1f%% renderer=%s version=%s",
               chosen > 0 ? "tile=" : "full=", chosen > 0 ? chosen : kProbeWidth, best_pct,
               rend ? rend : "?", ver ? ver : "?");
#endif
    return cached_tile_width;
}

ScopedGles2State::ScopedGles2State() noexcept {
    if (SDL_GL_GetCurrentContext() == nullptr) {
        return;
    }
    active_ = true;

    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer_);
    glGetIntegerv(GL_CURRENT_PROGRAM, &program_);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active_texture_);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture0_);
    if (active_texture_ != GL_TEXTURE0) {
        glActiveTexture(static_cast<GLenum>(active_texture_));
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture_active_);
    } else {
        texture_active_ = texture0_;
    }
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &array_buffer_);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &element_buffer_);

    for (GLuint i = 0; i < 2; ++i) {
        glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &attribs_[i].enabled);
        glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_SIZE, &attribs_[i].size);
        glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_TYPE, &attribs_[i].type);
        glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &attribs_[i].normalized);
        glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &attribs_[i].stride);
        glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &attribs_[i].buffer_binding);
        glGetVertexAttribPointerv(i, GL_VERTEX_ATTRIB_ARRAY_POINTER, &attribs_[i].pointer);
    }

    glGetIntegerv(GL_VIEWPORT, viewport_);
    scissor_enabled_ = glIsEnabled(GL_SCISSOR_TEST) == GL_TRUE;
    glGetIntegerv(GL_SCISSOR_BOX, scissor_box_);

    blend_enabled_ = glIsEnabled(GL_BLEND) == GL_TRUE;
    glGetIntegerv(GL_BLEND_SRC_RGB, &blend_src_rgb_);
    glGetIntegerv(GL_BLEND_DST_RGB, &blend_dst_rgb_);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &blend_src_alpha_);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &blend_dst_alpha_);
    glGetIntegerv(GL_BLEND_EQUATION_RGB, &blend_eq_rgb_);
    glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &blend_eq_alpha_);

    glGetIntegerv(GL_UNPACK_ALIGNMENT, &unpack_alignment_);
    glGetIntegerv(GL_PACK_ALIGNMENT, &pack_alignment_);
}

ScopedGles2State::~ScopedGles2State() noexcept {
    if (!active_ || SDL_GL_GetCurrentContext() == nullptr) {
        return;
    }

    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(framebuffer_));
    glUseProgram(static_cast<GLuint>(program_));

    for (GLuint i = 0; i < 2; ++i) {
        glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(attribs_[i].buffer_binding));
        if (attribs_[i].size >= 1 && attribs_[i].size <= 4 && attribs_[i].type != 0) {
            glVertexAttribPointer(i, attribs_[i].size, static_cast<GLenum>(attribs_[i].type),
                                  attribs_[i].normalized ? GL_TRUE : GL_FALSE,
                                  attribs_[i].stride, attribs_[i].pointer);
        }
        if (attribs_[i].enabled) {
            glEnableVertexAttribArray(i);
        } else {
            glDisableVertexAttribArray(i);
        }
    }
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(array_buffer_));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(element_buffer_));

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(texture0_));
    if (active_texture_ != GL_TEXTURE0) {
        glActiveTexture(static_cast<GLenum>(active_texture_));
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(texture_active_));
    }

    glViewport(viewport_[0], viewport_[1], viewport_[2], viewport_[3]);
    glScissor(scissor_box_[0], scissor_box_[1], scissor_box_[2], scissor_box_[3]);
    if (scissor_enabled_) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);

    if (blend_enabled_) glEnable(GL_BLEND); else glDisable(GL_BLEND);
    glBlendFuncSeparate(static_cast<GLenum>(blend_src_rgb_), static_cast<GLenum>(blend_dst_rgb_),
                        static_cast<GLenum>(blend_src_alpha_), static_cast<GLenum>(blend_dst_alpha_));
    glBlendEquationSeparate(static_cast<GLenum>(blend_eq_rgb_), static_cast<GLenum>(blend_eq_alpha_));

    glDisable(GL_STENCIL_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, unpack_alignment_);
    glPixelStorei(GL_PACK_ALIGNMENT, pack_alignment_);
}

} // namespace host
} // namespace emoteplayer

#else

namespace emoteplayer {
namespace host {

gpu::GlApi MakeGles2Api() { return {}; }
int ProbeGles2ReadTileWidth() noexcept { return 0; }
ScopedGles2State::ScopedGles2State() noexcept = default;
ScopedGles2State::~ScopedGles2State() noexcept = default;

} // namespace host
} // namespace emoteplayer

#endif
