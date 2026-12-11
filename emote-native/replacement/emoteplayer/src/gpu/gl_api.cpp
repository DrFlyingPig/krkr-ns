#include "gl_api.h"

namespace emoteplayer {
namespace gpu {

// Keep this list in sync with the GlApi declaration in gl_api.h. A missing
// entry makes Complete() lie, so the two lists are checked against each other
// by reading the header: every member appears here exactly once.
bool GlApi::Complete() const noexcept {
#define EMOTEPLAYER_GL_REQUIRED(name) \
    if (name == nullptr) return false;
    EMOTEPLAYER_GL_REQUIRED(ActiveTexture)
    EMOTEPLAYER_GL_REQUIRED(AttachShader)
    EMOTEPLAYER_GL_REQUIRED(BindAttribLocation)
    EMOTEPLAYER_GL_REQUIRED(BindBuffer)
    EMOTEPLAYER_GL_REQUIRED(BindFramebuffer)
    EMOTEPLAYER_GL_REQUIRED(BindRenderbuffer)
    EMOTEPLAYER_GL_REQUIRED(BindTexture)
    EMOTEPLAYER_GL_REQUIRED(BlendEquationSeparate)
    EMOTEPLAYER_GL_REQUIRED(BlendFuncSeparate)
    EMOTEPLAYER_GL_REQUIRED(BufferData)
    EMOTEPLAYER_GL_REQUIRED(CheckFramebufferStatus)
    EMOTEPLAYER_GL_REQUIRED(Clear)
    EMOTEPLAYER_GL_REQUIRED(ClearColor)
    EMOTEPLAYER_GL_REQUIRED(ClearStencil)
    EMOTEPLAYER_GL_REQUIRED(ColorMask)
    EMOTEPLAYER_GL_REQUIRED(CompileShader)
    EMOTEPLAYER_GL_REQUIRED(CreateProgram)
    EMOTEPLAYER_GL_REQUIRED(CreateShader)
    EMOTEPLAYER_GL_REQUIRED(DeleteBuffers)
    EMOTEPLAYER_GL_REQUIRED(DeleteFramebuffers)
    EMOTEPLAYER_GL_REQUIRED(DeleteProgram)
    EMOTEPLAYER_GL_REQUIRED(DeleteRenderbuffers)
    EMOTEPLAYER_GL_REQUIRED(DeleteShader)
    EMOTEPLAYER_GL_REQUIRED(DeleteTextures)
    EMOTEPLAYER_GL_REQUIRED(Disable)
    EMOTEPLAYER_GL_REQUIRED(DrawElements)
    EMOTEPLAYER_GL_REQUIRED(Enable)
    EMOTEPLAYER_GL_REQUIRED(EnableVertexAttribArray)
    EMOTEPLAYER_GL_REQUIRED(Flush)
    EMOTEPLAYER_GL_REQUIRED(FramebufferRenderbuffer)
    EMOTEPLAYER_GL_REQUIRED(FramebufferTexture2D)
    EMOTEPLAYER_GL_REQUIRED(GenBuffers)
    EMOTEPLAYER_GL_REQUIRED(GenFramebuffers)
    EMOTEPLAYER_GL_REQUIRED(GenRenderbuffers)
    EMOTEPLAYER_GL_REQUIRED(GenTextures)
    EMOTEPLAYER_GL_REQUIRED(GetAttribLocation)
    EMOTEPLAYER_GL_REQUIRED(GetError)
    EMOTEPLAYER_GL_REQUIRED(GetProgramInfoLog)
    EMOTEPLAYER_GL_REQUIRED(GetProgramiv)
    EMOTEPLAYER_GL_REQUIRED(GetShaderInfoLog)
    EMOTEPLAYER_GL_REQUIRED(GetShaderiv)
    EMOTEPLAYER_GL_REQUIRED(GetUniformLocation)
    EMOTEPLAYER_GL_REQUIRED(LinkProgram)
    EMOTEPLAYER_GL_REQUIRED(PixelStorei)
    EMOTEPLAYER_GL_REQUIRED(RenderbufferStorage)
    EMOTEPLAYER_GL_REQUIRED(Scissor)
    EMOTEPLAYER_GL_REQUIRED(ShaderSource)
    EMOTEPLAYER_GL_REQUIRED(StencilFunc)
    EMOTEPLAYER_GL_REQUIRED(StencilMask)
    EMOTEPLAYER_GL_REQUIRED(StencilOp)
    EMOTEPLAYER_GL_REQUIRED(TexImage2D)
    EMOTEPLAYER_GL_REQUIRED(TexParameteri)
    EMOTEPLAYER_GL_REQUIRED(TexSubImage2D)
    EMOTEPLAYER_GL_REQUIRED(Uniform1f)
    EMOTEPLAYER_GL_REQUIRED(Uniform1i)
    EMOTEPLAYER_GL_REQUIRED(Uniform2f)
    EMOTEPLAYER_GL_REQUIRED(Uniform4f)
    EMOTEPLAYER_GL_REQUIRED(UseProgram)
    EMOTEPLAYER_GL_REQUIRED(VertexAttribPointer)
    EMOTEPLAYER_GL_REQUIRED(Viewport)
#undef EMOTEPLAYER_GL_REQUIRED
    return true;
}

const char* GlErrorName(GlEnum error) noexcept {
    switch (error) {
    case GL_NO_ERROR: return "GL_NO_ERROR";
    case GL_INVALID_ENUM: return "GL_INVALID_ENUM";
    case GL_INVALID_VALUE: return "GL_INVALID_VALUE";
    case GL_INVALID_OPERATION: return "GL_INVALID_OPERATION";
    case GL_INVALID_FRAMEBUFFER_OPERATION: return "GL_INVALID_FRAMEBUFFER_OPERATION";
    case GL_OUT_OF_MEMORY: return "GL_OUT_OF_MEMORY";
    default: return "GL_ERROR";
    }
}

} // namespace gpu
} // namespace emoteplayer
