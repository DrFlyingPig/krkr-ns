#pragma once

// Minimal OpenGL ES 2.0 surface used by the GPU layer.
//
// Deliberately free of SDL and real GL headers: the renderer is compiled on the
// host for tests and on devkitA64 for the Switch build, and neither tree should
// drag a platform GL loader into the core. The host adapter fills this table
// from SDL_GL_GetProcAddress once and hands it over.
//
// The table is closed except for one entry: ReadPixels() exists solely for a
// host whose compositor lives on the CPU and needs the finished frame as
// bytes. The GPU-direct paths never call it, so a renderer that only publishes
// textures still cannot read pixels back by accident.

#include <cstddef>
#include <cstdint>

namespace emoteplayer {
namespace gpu {

using GlBitfield = std::uint32_t;
using GlBoolean = std::uint8_t;
using GlEnum = std::uint32_t;
using GlFloat = float;
using GlInt = std::int32_t;
using GlSizei = std::int32_t;
using GlSizeiptr = std::ptrdiff_t;
using GlUint = std::uint32_t;
using GlChar = char;

constexpr GlBoolean GL_FALSE = 0;
constexpr GlBoolean GL_TRUE = 1;

// Errors
constexpr GlEnum GL_NO_ERROR = 0x0000;
constexpr GlEnum GL_INVALID_ENUM = 0x0500;
constexpr GlEnum GL_INVALID_VALUE = 0x0501;
constexpr GlEnum GL_INVALID_OPERATION = 0x0502;
constexpr GlEnum GL_OUT_OF_MEMORY = 0x0505;
constexpr GlEnum GL_INVALID_FRAMEBUFFER_OPERATION = 0x0506;

// Buffers and clears
constexpr GlBitfield GL_DEPTH_BUFFER_BIT = 0x00000100;
constexpr GlBitfield GL_STENCIL_BUFFER_BIT = 0x00000400;
constexpr GlBitfield GL_COLOR_BUFFER_BIT = 0x00004000;

// Primitives / types
constexpr GlEnum GL_POINTS = 0x0000;
constexpr GlEnum GL_TRIANGLES = 0x0004;
constexpr GlEnum GL_UNSIGNED_BYTE = 0x1401;
constexpr GlEnum GL_UNSIGNED_SHORT = 0x1403;
constexpr GlEnum GL_FLOAT = 0x1406;

// Caps
constexpr GlEnum GL_BLEND = 0x0BE2;
constexpr GlEnum GL_DEPTH_TEST = 0x0B71;
constexpr GlEnum GL_STENCIL_TEST = 0x0B90;
constexpr GlEnum GL_SCISSOR_TEST = 0x0C11;
constexpr GlEnum GL_CULL_FACE = 0x0B44;
constexpr GlEnum GL_DITHER = 0x0BD0;

// Blend factors
constexpr GlEnum GL_ZERO = 0x0000;
constexpr GlEnum GL_ONE = 0x0001;
constexpr GlEnum GL_SRC_COLOR = 0x0300;
constexpr GlEnum GL_ONE_MINUS_SRC_COLOR = 0x0301;
constexpr GlEnum GL_SRC_ALPHA = 0x0302;
constexpr GlEnum GL_ONE_MINUS_SRC_ALPHA = 0x0303;
constexpr GlEnum GL_DST_ALPHA = 0x0304;
constexpr GlEnum GL_ONE_MINUS_DST_ALPHA = 0x0305;
constexpr GlEnum GL_DST_COLOR = 0x0306;
constexpr GlEnum GL_ONE_MINUS_DST_COLOR = 0x0307;

// Blend equations. GL_MIN/GL_MAX come from EXT_blend_minmax; the Switch driver
// provides them and the legacy backend relies on GL_MAX for its alpha channel.
constexpr GlEnum GL_FUNC_ADD = 0x8006;
constexpr GlEnum GL_FUNC_SUBTRACT = 0x800A;
constexpr GlEnum GL_FUNC_REVERSE_SUBTRACT = 0x800B;
constexpr GlEnum GL_MIN = 0x8007;
constexpr GlEnum GL_MAX = 0x8008;

// Stencil
constexpr GlEnum GL_NEVER = 0x0200;
constexpr GlEnum GL_LESS = 0x0201;
constexpr GlEnum GL_EQUAL = 0x0202;
constexpr GlEnum GL_LEQUAL = 0x0203;
constexpr GlEnum GL_GREATER = 0x0204;
constexpr GlEnum GL_NOTEQUAL = 0x0205;
constexpr GlEnum GL_GEQUAL = 0x0206;
constexpr GlEnum GL_ALWAYS = 0x0207;
constexpr GlEnum GL_KEEP = 0x1E00;
constexpr GlEnum GL_REPLACE = 0x1E01;
constexpr GlEnum GL_INCR = 0x1E02;
constexpr GlEnum GL_DECR = 0x1E03;
constexpr GlEnum GL_INVERT = 0x150A;
constexpr GlEnum GL_INCR_WRAP = 0x8507;
constexpr GlEnum GL_DECR_WRAP = 0x8508;

// Textures
constexpr GlEnum GL_TEXTURE_2D = 0x0DE1;
constexpr GlEnum GL_TEXTURE0 = 0x84C0;
constexpr GlEnum GL_TEXTURE_MIN_FILTER = 0x2801;
constexpr GlEnum GL_TEXTURE_MAG_FILTER = 0x2800;
constexpr GlEnum GL_TEXTURE_WRAP_S = 0x2802;
constexpr GlEnum GL_TEXTURE_WRAP_T = 0x2803;
constexpr GlEnum GL_LINEAR = 0x2601;
constexpr GlEnum GL_NEAREST = 0x2600;
constexpr GlEnum GL_CLAMP_TO_EDGE = 0x812F;
constexpr GlEnum GL_RGBA = 0x1908;
constexpr GlEnum GL_UNPACK_ALIGNMENT = 0x0CF5;
constexpr GlEnum GL_PACK_ALIGNMENT = 0x0D05;

// Framebuffer / renderbuffer
constexpr GlEnum GL_FRAMEBUFFER = 0x8D40;
constexpr GlEnum GL_RENDERBUFFER = 0x8D41;
constexpr GlEnum GL_COLOR_ATTACHMENT0 = 0x8CE0;
constexpr GlEnum GL_DEPTH_ATTACHMENT = 0x8D00;
constexpr GlEnum GL_STENCIL_ATTACHMENT = 0x8D20;
constexpr GlEnum GL_DEPTH_STENCIL_ATTACHMENT = 0x821A;
constexpr GlEnum GL_DEPTH24_STENCIL8_OES = 0x88F0;
constexpr GlEnum GL_DEPTH_STENCIL_OES = 0x84F9;
constexpr GlEnum GL_STENCIL_INDEX8 = 0x8D48;

constexpr GlEnum GL_FRAMEBUFFER_COMPLETE = 0x8CD5;
constexpr GlEnum GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT = 0x8CD6;
constexpr GlEnum GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT = 0x8CD7;
constexpr GlEnum GL_FRAMEBUFFER_UNSUPPORTED = 0x8CDD;

// Shaders and programs
constexpr GlEnum GL_FRAGMENT_SHADER = 0x8B30;
constexpr GlEnum GL_VERTEX_SHADER = 0x8B31;
constexpr GlEnum GL_COMPILE_STATUS = 0x8B81;
constexpr GlEnum GL_LINK_STATUS = 0x8B82;
constexpr GlEnum GL_INFO_LOG_LENGTH = 0x8B84;

// Buffer objects
constexpr GlEnum GL_ARRAY_BUFFER = 0x8892;
constexpr GlEnum GL_ELEMENT_ARRAY_BUFFER = 0x8893;
constexpr GlEnum GL_STREAM_DRAW = 0x88E0;
constexpr GlEnum GL_STATIC_DRAW = 0x88E4;

// Function pointer types, named after the GL entry points they carry.
using PfnActiveTexture = void (*)(GlEnum texture);
using PfnAttachShader = void (*)(GlUint program, GlUint shader);
using PfnBindAttribLocation = void (*)(GlUint program, GlUint index, const GlChar* name);
using PfnBindBuffer = void (*)(GlEnum target, GlUint buffer);
using PfnBindFramebuffer = void (*)(GlEnum target, GlUint framebuffer);
using PfnBindRenderbuffer = void (*)(GlEnum target, GlUint renderbuffer);
using PfnBindTexture = void (*)(GlEnum target, GlUint texture);
using PfnBlendEquationSeparate = void (*)(GlEnum mode_rgb, GlEnum mode_alpha);
using PfnBlendFuncSeparate = void (*)(GlEnum src_rgb, GlEnum dst_rgb, GlEnum src_alpha, GlEnum dst_alpha);
using PfnBufferData = void (*)(GlEnum target, GlSizeiptr size, const void* data, GlEnum usage);
using PfnCheckFramebufferStatus = GlEnum (*)(GlEnum target);
using PfnClear = void (*)(GlBitfield mask);
using PfnClearColor = void (*)(GlFloat r, GlFloat g, GlFloat b, GlFloat a);
using PfnClearStencil = void (*)(GlInt s);
using PfnColorMask = void (*)(GlBoolean r, GlBoolean g, GlBoolean b, GlBoolean a);
using PfnCompileShader = void (*)(GlUint shader);
using PfnCreateProgram = GlUint (*)();
using PfnCreateShader = GlUint (*)(GlEnum type);
using PfnDeleteBuffers = void (*)(GlSizei n, const GlUint* buffers);
using PfnDeleteFramebuffers = void (*)(GlSizei n, const GlUint* framebuffers);
using PfnDeleteProgram = void (*)(GlUint program);
using PfnDeleteRenderbuffers = void (*)(GlSizei n, const GlUint* renderbuffers);
using PfnDeleteShader = void (*)(GlUint shader);
using PfnDeleteTextures = void (*)(GlSizei n, const GlUint* textures);
using PfnDisable = void (*)(GlEnum cap);
using PfnDrawElements = void (*)(GlEnum mode, GlSizei count, GlEnum type, const void* indices);
using PfnEnable = void (*)(GlEnum cap);
using PfnEnableVertexAttribArray = void (*)(GlUint index);
using PfnFlush = void (*)();
using PfnFramebufferRenderbuffer = void (*)(GlEnum target, GlEnum attachment, GlEnum renderbuffertarget, GlUint renderbuffer);
using PfnFramebufferTexture2D = void (*)(GlEnum target, GlEnum attachment, GlEnum textarget, GlUint texture, GlInt level);
using PfnGenBuffers = void (*)(GlSizei n, GlUint* buffers);
using PfnGenFramebuffers = void (*)(GlSizei n, GlUint* framebuffers);
using PfnGenRenderbuffers = void (*)(GlSizei n, GlUint* renderbuffers);
using PfnGenTextures = void (*)(GlSizei n, GlUint* textures);
using PfnGetAttribLocation = GlInt (*)(GlUint program, const GlChar* name);
using PfnGetError = GlEnum (*)();
using PfnGetProgramInfoLog = void (*)(GlUint program, GlSizei buf_size, GlSizei* length, GlChar* info_log);
using PfnGetProgramiv = void (*)(GlUint program, GlEnum pname, GlInt* params);
using PfnGetShaderInfoLog = void (*)(GlUint shader, GlSizei buf_size, GlSizei* length, GlChar* info_log);
using PfnGetShaderiv = void (*)(GlUint shader, GlEnum pname, GlInt* params);
using PfnGetUniformLocation = GlInt (*)(GlUint program, const GlChar* name);
using PfnLinkProgram = void (*)(GlUint program);
using PfnPixelStorei = void (*)(GlEnum pname, GlInt param);
using PfnReadPixels = void (*)(GlInt x, GlInt y, GlSizei width, GlSizei height, GlEnum format, GlEnum type,
                                  void* pixels);
using PfnRenderbufferStorage = void (*)(GlEnum target, GlEnum internalformat, GlSizei width, GlSizei height);
using PfnScissor = void (*)(GlInt x, GlInt y, GlSizei width, GlSizei height);
using PfnShaderSource = void (*)(GlUint shader, GlSizei count, const GlChar* const* string, const GlInt* length);
using PfnStencilFunc = void (*)(GlEnum func, GlInt ref, GlUint mask);
using PfnStencilMask = void (*)(GlUint mask);
using PfnStencilOp = void (*)(GlEnum sfail, GlEnum dpfail, GlEnum dppass);
using PfnTexImage2D = void (*)(GlEnum target, GlInt level, GlInt internalformat, GlSizei width, GlSizei height,
                               GlInt border, GlEnum format, GlEnum type, const void* pixels);
using PfnTexParameteri = void (*)(GlEnum target, GlEnum pname, GlInt param);
using PfnTexSubImage2D = void (*)(GlEnum target, GlInt level, GlInt xoffset, GlInt yoffset, GlSizei width, GlSizei height,
                                  GlEnum format, GlEnum type, const void* pixels);
using PfnUniform1f = void (*)(GlInt location, GlFloat v0);
using PfnUniform1i = void (*)(GlInt location, GlInt v0);
using PfnUniform2f = void (*)(GlInt location, GlFloat v0, GlFloat v1);
using PfnUniform4f = void (*)(GlInt location, GlFloat v0, GlFloat v1, GlFloat v2, GlFloat v3);
using PfnUseProgram = void (*)(GlUint program);
using PfnVertexAttribPointer = void (*)(GlUint index, GlInt size, GlEnum type, GlBoolean normalized, GlSizei stride,
                                        const void* pointer);
using PfnViewport = void (*)(GlInt x, GlInt y, GlSizei width, GlSizei height);

struct GlApi {
    PfnActiveTexture ActiveTexture = nullptr;
    PfnAttachShader AttachShader = nullptr;
    PfnBindAttribLocation BindAttribLocation = nullptr;
    PfnBindBuffer BindBuffer = nullptr;
    PfnBindFramebuffer BindFramebuffer = nullptr;
    PfnBindRenderbuffer BindRenderbuffer = nullptr;
    PfnBindTexture BindTexture = nullptr;
    PfnBlendEquationSeparate BlendEquationSeparate = nullptr;
    PfnBlendFuncSeparate BlendFuncSeparate = nullptr;
    PfnBufferData BufferData = nullptr;
    PfnCheckFramebufferStatus CheckFramebufferStatus = nullptr;
    PfnClear Clear = nullptr;
    PfnClearColor ClearColor = nullptr;
    PfnClearStencil ClearStencil = nullptr;
    PfnColorMask ColorMask = nullptr;
    PfnCompileShader CompileShader = nullptr;
    PfnCreateProgram CreateProgram = nullptr;
    PfnCreateShader CreateShader = nullptr;
    PfnDeleteBuffers DeleteBuffers = nullptr;
    PfnDeleteFramebuffers DeleteFramebuffers = nullptr;
    PfnDeleteProgram DeleteProgram = nullptr;
    PfnDeleteRenderbuffers DeleteRenderbuffers = nullptr;
    PfnDeleteShader DeleteShader = nullptr;
    PfnDeleteTextures DeleteTextures = nullptr;
    PfnDisable Disable = nullptr;
    PfnDrawElements DrawElements = nullptr;
    PfnEnable Enable = nullptr;
    PfnEnableVertexAttribArray EnableVertexAttribArray = nullptr;
    PfnFlush Flush = nullptr;
    PfnFramebufferRenderbuffer FramebufferRenderbuffer = nullptr;
    PfnFramebufferTexture2D FramebufferTexture2D = nullptr;
    PfnGenBuffers GenBuffers = nullptr;
    PfnGenFramebuffers GenFramebuffers = nullptr;
    PfnGenRenderbuffers GenRenderbuffers = nullptr;
    PfnGenTextures GenTextures = nullptr;
    PfnGetAttribLocation GetAttribLocation = nullptr;
    PfnGetError GetError = nullptr;
    PfnGetProgramInfoLog GetProgramInfoLog = nullptr;
    PfnGetProgramiv GetProgramiv = nullptr;
    PfnGetShaderInfoLog GetShaderInfoLog = nullptr;
    PfnGetShaderiv GetShaderiv = nullptr;
    PfnGetUniformLocation GetUniformLocation = nullptr;
    PfnLinkProgram LinkProgram = nullptr;
    PfnPixelStorei PixelStorei = nullptr;
    // The one readback entry. Added when the Switch host had to publish into a
    // KiriKiri layer bitmap that this engine composites on the CPU; that copy
    // cannot be done without reading target pixels back. No other consumer
    // calls it, and the GPU-direct path stays readback-free.
    PfnReadPixels ReadPixels = nullptr;
    PfnRenderbufferStorage RenderbufferStorage = nullptr;
    PfnScissor Scissor = nullptr;
    PfnShaderSource ShaderSource = nullptr;
    PfnStencilFunc StencilFunc = nullptr;
    PfnStencilMask StencilMask = nullptr;
    PfnStencilOp StencilOp = nullptr;
    PfnTexImage2D TexImage2D = nullptr;
    PfnTexParameteri TexParameteri = nullptr;
    PfnTexSubImage2D TexSubImage2D = nullptr;
    PfnUniform1f Uniform1f = nullptr;
    PfnUniform1i Uniform1i = nullptr;
    PfnUniform2f Uniform2f = nullptr;
    PfnUniform4f Uniform4f = nullptr;
    PfnUseProgram UseProgram = nullptr;
    PfnVertexAttribPointer VertexAttribPointer = nullptr;
    PfnViewport Viewport = nullptr;

    // True when every entry point above is populated. Call before Initialize():
    // a null pointer found later is a crash, not a Status.
    bool Complete() const noexcept;
};

// Human-readable name for the error codes in this header. Returns "GL_ERROR"
// for anything unrecognised.
const char* GlErrorName(GlEnum error) noexcept;

} // namespace gpu
} // namespace emoteplayer
