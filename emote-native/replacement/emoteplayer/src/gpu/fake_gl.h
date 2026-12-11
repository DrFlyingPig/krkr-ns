#pragma once

// Recording OpenGL ES 2.0 double used by the GPU-layer tests.
//
// Not part of the shipping build: nothing under src/gpu/*.cpp includes this
// file, so the static library never carries it. It exists to assert the two
// things a GL renderer gets wrong without a GPU in the loop:
//
//   * the ORDER of the call sequence (an FBO bound before the clear, a clear
//     before any draw, a flush before the frame is handed out), and
//   * the STATE at each draw (blend factors and equations, stencil func/ref/
//     ops, scissor box, texture, colour mask).
//
// Every entry point in gl_api.h is implemented; the ones that only need to
// exist record a trace line and return a plausible name.

#include "gl_api.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace emoteplayer {
namespace gpu {

class FakeGlApi;

// One glDrawElements, frozen with the GL state that was live at the moment it
// was issued.
struct FakeDraw {
    GlEnum mode = 0;
    GlSizei count = 0;
    GlEnum type = 0;
    std::uintptr_t offset = 0;

    GlUint texture = 0;

    bool blend_enabled = false;
    GlEnum src_rgb = 0;
    GlEnum dst_rgb = 0;
    GlEnum src_alpha = 0;
    GlEnum dst_alpha = 0;
    GlEnum equation_rgb = 0;
    GlEnum equation_alpha = 0;

    bool stencil_enabled = false;
    GlEnum stencil_func = 0;
    GlInt stencil_ref = 0;
    GlUint stencil_value_mask = 0;
    GlEnum stencil_sfail = 0;
    GlEnum stencil_dpfail = 0;
    GlEnum stencil_dppass = 0;
    GlUint stencil_write_mask = 0;

    bool scissor_enabled = false;
    GlInt scissor_x = 0;
    GlInt scissor_y = 0;
    GlInt scissor_w = 0;
    GlInt scissor_h = 0;

    GlBoolean color_r = 1;
    GlBoolean color_g = 1;
    GlBoolean color_b = 1;
    GlBoolean color_a = 1;
};

inline FakeGlApi*& FakeActive() {
    static FakeGlApi* active = nullptr;
    return active;
}

class FakeGlApi {
public:
    // Scripted driver behaviour. Defaults are a perfect driver.
    bool fail_packed_depth_stencil = false; // DEPTH24_STENCIL8_OES -> incomplete FBO
    bool fail_stencil_only = false;         // STENCIL_INDEX8 -> incomplete FBO
    GlInt shader_compile_status = 1;
    GlInt program_link_status = 1;
    GlUint forced_error = GL_NO_ERROR; // returned once by GetError, then cleared

    FakeGlApi();
    ~FakeGlApi();
    FakeGlApi(const FakeGlApi&) = delete;
    FakeGlApi& operator=(const FakeGlApi&) = delete;

    const GlApi& Api() const { return api_; }

    // ---- observation ---------------------------------------------------
    std::vector<std::string> trace;
    std::vector<FakeDraw> draws;

    std::size_t clear_calls = 0;
    GlBitfield last_clear_mask = 0;
    std::size_t flush_calls = 0;
    std::size_t viewport_calls = 0;
    GlInt viewport_width = 0;
    GlInt viewport_height = 0;
    std::size_t uniform1f_calls = 0;
    std::size_t uniform1i_calls = 0;
    std::size_t uniform2f_calls = 0;
    std::size_t uniform4f_calls = 0;
    GlFloat last_uniform1f = 0.0f;
    GlInt last_uniform1i = 0;
    GlFloat last_uniform4f[4] = {0.0f, 0.0f, 0.0f, 0.0f};

    std::size_t gen_texture_calls = 0;
    std::size_t tex_image_calls = 0;
    std::size_t tex_sub_image_calls = 0;
    std::vector<GlUint> live_textures;
    std::vector<GlUint> deleted_textures;
    std::vector<GlUint> live_framebuffers;
    std::vector<GlUint> deleted_framebuffers;
    std::vector<GlUint> live_renderbuffers;
    std::vector<GlUint> deleted_renderbuffers;
    std::vector<GlUint> live_buffers;
    std::vector<GlUint> deleted_buffers;
    std::vector<GlUint> live_shaders;
    std::vector<GlUint> live_programs;

    // Last uploaded texture payload, tightly packed RGBA8. Empty when the last
    // TexImage2D carried no pixels.
    std::vector<std::uint8_t> last_texture_pixels;
    GlSizei last_texture_width = 0;
    GlSizei last_texture_height = 0;
    GlInt last_texture_internal_format = 0;

    GlEnum renderbuffer_format = 0;
    std::size_t renderbuffer_storage_calls = 0;
    std::vector<GlEnum> stencil_attachments; // FramebufferRenderbuffer attachment enums

    // Live state.
    GlUint bound_texture = 0;
    GlUint bound_framebuffer = 0;
    GlUint bound_renderbuffer = 0;
    GlUint bound_array_buffer = 0;
    GlUint bound_element_buffer = 0;
    GlInt unpack_alignment = 4;
    bool blend_enabled = false;
    bool stencil_enabled = false;
    bool scissor_enabled = false;
    bool depth_test_enabled = false;
    bool cull_face_enabled = false;
    GlEnum src_rgb = 0, dst_rgb = 0, src_alpha = 0, dst_alpha = 0;
    GlEnum equation_rgb = 0, equation_alpha = 0;
    GlEnum stencil_func = 0;
    GlInt stencil_ref = 0;
    GlUint stencil_value_mask = 0;
    GlEnum stencil_sfail = 0, stencil_dpfail = 0, stencil_dppass = 0;
    GlUint stencil_write_mask = 0;
    GlBoolean color_r = 1, color_g = 1, color_b = 1, color_a = 1;
    GlInt scissor_x = 0, scissor_y = 0, scissor_w = 0, scissor_h = 0;
    GlUint current_program = 0;
    GlFloat clear_color[4] = {0, 0, 0, 0};
    GlInt clear_stencil = 0;

    bool SawCall(const char* name) const {
        for (const std::string& entry : trace) {
            if (entry == name) return true;
        }
        return false;
    }

    // Index of the first traced call with this name, or trace.size().
    std::size_t FirstCall(const char* name) const {
        for (std::size_t i = 0; i < trace.size(); ++i) {
            if (trace[i] == name) return i;
        }
        return trace.size();
    }

    std::size_t CallCount(const char* name) const {
        std::size_t count = 0;
        for (const std::string& entry : trace) {
            if (entry == name) ++count;
        }
        return count;
    }

private:
    void Note(const char* name) { trace.emplace_back(name); }

    GlUint NextTexture() {
        const GlUint name = ++texture_serial_;
        live_textures.push_back(name);
        return name;
    }
    GlUint NextFramebuffer() {
        const GlUint name = ++framebuffer_serial_;
        live_framebuffers.push_back(name);
        return name;
    }
    GlUint NextRenderbuffer() {
        const GlUint name = ++renderbuffer_serial_;
        live_renderbuffers.push_back(name);
        return name;
    }
    GlUint NextBuffer() {
        const GlUint name = ++buffer_serial_;
        live_buffers.push_back(name);
        return name;
    }
    static void Erase(std::vector<GlUint>& names, GlUint name) {
        for (std::size_t i = 0; i < names.size(); ++i) {
            if (names[i] == name) {
                names.erase(names.begin() + static_cast<std::ptrdiff_t>(i));
                return;
            }
        }
    }

    // Implementations, called from the static entry points below.
    void gen_textures(GlSizei n, GlUint* out) {
        Note("GenTextures");
        gen_texture_calls += 1;
        for (GlSizei i = 0; i < n; ++i) out[i] = NextTexture();
    }
    void delete_textures(GlSizei n, const GlUint* names) {
        Note("DeleteTextures");
        for (GlSizei i = 0; i < n; ++i) {
            Erase(live_textures, names[i]);
            deleted_textures.push_back(names[i]);
        }
    }
    void bind_texture(GlEnum target, GlUint name) {
        (void)target;
        Note("BindTexture");
        bound_texture = name;
    }
    void active_texture(GlEnum unit) {
        (void)unit;
        Note("ActiveTexture");
    }
    void tex_image_2d(GlEnum target, GlInt level, GlInt internalformat, GlSizei width, GlSizei height, GlInt border,
                      GlEnum format, GlEnum type, const void* pixels) {
        (void)target;
        (void)level;
        (void)border;
        (void)format;
        (void)type;
        Note("TexImage2D");
        tex_image_calls += 1;
        last_texture_internal_format = internalformat;
        last_texture_width = width;
        last_texture_height = height;
        last_texture_pixels.clear();
        if (pixels != nullptr && width > 0 && height > 0) {
            const std::size_t bytes = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u;
            last_texture_pixels.assign(static_cast<const std::uint8_t*>(pixels),
                                       static_cast<const std::uint8_t*>(pixels) + bytes);
        }
    }
    void tex_sub_image_2d(GlEnum target, GlInt level, GlInt xoffset, GlInt yoffset, GlSizei width, GlSizei height,
                          GlEnum format, GlEnum type, const void* pixels) {
        (void)target;
        (void)level;
        (void)xoffset;
        (void)yoffset;
        (void)format;
        (void)type;
        Note("TexSubImage2D");
        tex_sub_image_calls += 1;
        last_texture_width = width;
        last_texture_height = height;
        last_texture_pixels.clear();
        if (pixels != nullptr && width > 0 && height > 0) {
            const std::size_t bytes = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u;
            last_texture_pixels.assign(static_cast<const std::uint8_t*>(pixels),
                                       static_cast<const std::uint8_t*>(pixels) + bytes);
        }
    }
    void tex_parameteri(GlEnum target, GlEnum pname, GlInt param) {
        (void)target;
        (void)pname;
        (void)param;
        Note("TexParameteri");
    }
    void pixel_storei(GlEnum pname, GlInt param) {
        Note("PixelStorei");
        if (pname == GL_UNPACK_ALIGNMENT) unpack_alignment = param;
    }
    void gen_framebuffers(GlSizei n, GlUint* out) {
        Note("GenFramebuffers");
        for (GlSizei i = 0; i < n; ++i) out[i] = NextFramebuffer();
    }
    void delete_framebuffers(GlSizei n, const GlUint* names) {
        Note("DeleteFramebuffers");
        for (GlSizei i = 0; i < n; ++i) {
            Erase(live_framebuffers, names[i]);
            deleted_framebuffers.push_back(names[i]);
            if (bound_framebuffer == names[i]) bound_framebuffer = 0;
        }
    }
    void bind_framebuffer(GlEnum target, GlUint name) {
        (void)target;
        Note("BindFramebuffer");
        bound_framebuffer = name;
    }
    void framebuffer_texture_2d(GlEnum target, GlEnum attachment, GlEnum textarget, GlUint texture, GlInt level) {
        (void)target;
        (void)textarget;
        (void)level;
        Note("FramebufferTexture2D");
        if (attachment == GL_COLOR_ATTACHMENT0) color_attachment = texture;
    }
    void framebuffer_renderbuffer(GlEnum target, GlEnum attachment, GlEnum renderbuffertarget, GlUint renderbuffer) {
        (void)target;
        (void)renderbuffertarget;
        Note("FramebufferRenderbuffer");
        stencil_attachments.push_back(attachment);
        stencil_attachment = renderbuffer;
    }
    GlEnum check_framebuffer_status(GlEnum target) {
        (void)target;
        Note("CheckFramebufferStatus");
        if (fail_packed_depth_stencil && renderbuffer_format == GL_DEPTH24_STENCIL8_OES) {
            return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
        }
        if (fail_stencil_only && renderbuffer_format == GL_STENCIL_INDEX8) {
            return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
        }
        return GL_FRAMEBUFFER_COMPLETE;
    }
    void gen_renderbuffers(GlSizei n, GlUint* out) {
        Note("GenRenderbuffers");
        for (GlSizei i = 0; i < n; ++i) out[i] = NextRenderbuffer();
    }
    void delete_renderbuffers(GlSizei n, const GlUint* names) {
        Note("DeleteRenderbuffers");
        for (GlSizei i = 0; i < n; ++i) {
            Erase(live_renderbuffers, names[i]);
            deleted_renderbuffers.push_back(names[i]);
        }
    }
    void bind_renderbuffer(GlEnum target, GlUint name) {
        (void)target;
        Note("BindRenderbuffer");
        bound_renderbuffer = name;
    }
    void renderbuffer_storage(GlEnum target, GlEnum internalformat, GlSizei width, GlSizei height) {
        (void)target;
        (void)width;
        (void)height;
        Note("RenderbufferStorage");
        renderbuffer_storage_calls += 1;
        renderbuffer_format = internalformat;
    }
    void viewport(GlInt x, GlInt y, GlSizei width, GlSizei height) {
        (void)x;
        (void)y;
        Note("Viewport");
        viewport_calls += 1;
        viewport_width = width;
        viewport_height = height;
    }
    void scissor(GlInt x, GlInt y, GlSizei width, GlSizei height) {
        Note("Scissor");
        scissor_x = x;
        scissor_y = y;
        scissor_w = width;
        scissor_h = height;
    }
    void enable(GlEnum cap) {
        Note("Enable");
        if (cap == GL_BLEND) blend_enabled = true;
        if (cap == GL_STENCIL_TEST) stencil_enabled = true;
        if (cap == GL_SCISSOR_TEST) scissor_enabled = true;
        if (cap == GL_DEPTH_TEST) depth_test_enabled = true;
        if (cap == GL_CULL_FACE) cull_face_enabled = true;
    }
    void disable(GlEnum cap) {
        Note("Disable");
        if (cap == GL_BLEND) blend_enabled = false;
        if (cap == GL_STENCIL_TEST) stencil_enabled = false;
        if (cap == GL_SCISSOR_TEST) scissor_enabled = false;
        if (cap == GL_DEPTH_TEST) depth_test_enabled = false;
        if (cap == GL_CULL_FACE) cull_face_enabled = false;
    }
    void blend_func_separate(GlEnum sfactor_rgb, GlEnum dfactor_rgb, GlEnum sfactor_alpha, GlEnum dfactor_alpha) {
        Note("BlendFuncSeparate");
        src_rgb = sfactor_rgb;
        dst_rgb = dfactor_rgb;
        src_alpha = sfactor_alpha;
        dst_alpha = dfactor_alpha;
    }
    void blend_equation_separate(GlEnum mode_rgb, GlEnum mode_alpha) {
        Note("BlendEquationSeparate");
        equation_rgb = mode_rgb;
        equation_alpha = mode_alpha;
    }
    void impl_stencil_func(GlEnum func, GlInt ref, GlUint mask) {
        Note("StencilFunc");
        stencil_func = func;
        stencil_ref = ref;
        stencil_value_mask = mask;
    }
    void stencil_op(GlEnum sfail, GlEnum dpfail, GlEnum dppass) {
        Note("StencilOp");
        stencil_sfail = sfail;
        stencil_dpfail = dpfail;
        stencil_dppass = dppass;
    }
    void stencil_mask(GlUint mask) {
        Note("StencilMask");
        stencil_write_mask = mask;
    }
    void color_mask(GlBoolean r, GlBoolean g, GlBoolean b, GlBoolean a) {
        Note("ColorMask");
        color_r = r;
        color_g = g;
        color_b = b;
        color_a = a;
    }
    void impl_clear_color(GlFloat r, GlFloat g, GlFloat b, GlFloat a) {
        Note("ClearColor");
        clear_color[0] = r;
        clear_color[1] = g;
        clear_color[2] = b;
        clear_color[3] = a;
    }
    void impl_clear_stencil(GlInt s) {
        Note("ClearStencil");
        clear_stencil = s;
    }
    void clear(GlBitfield mask) {
        Note("Clear");
        clear_calls += 1;
        last_clear_mask = mask;
    }
    void gen_buffers(GlSizei n, GlUint* out) {
        Note("GenBuffers");
        for (GlSizei i = 0; i < n; ++i) out[i] = NextBuffer();
    }
    void delete_buffers(GlSizei n, const GlUint* names) {
        Note("DeleteBuffers");
        for (GlSizei i = 0; i < n; ++i) {
            Erase(live_buffers, names[i]);
            deleted_buffers.push_back(names[i]);
        }
    }
    void bind_buffer(GlEnum target, GlUint name) {
        Note("BindBuffer");
        if (target == GL_ARRAY_BUFFER) bound_array_buffer = name;
        if (target == GL_ELEMENT_ARRAY_BUFFER) bound_element_buffer = name;
    }
    void buffer_data(GlEnum target, GlSizeiptr size, const void* data, GlEnum usage) {
        (void)usage;
        Note("BufferData");
        if (target == GL_ARRAY_BUFFER) {
            vertex_buffer_bytes += static_cast<std::uint64_t>(size);
            vertex_buffer_uploads += 1;
        } else {
            index_buffer_bytes += static_cast<std::uint64_t>(size);
            index_buffer_uploads += 1;
        }
        last_upload_size = size;
        last_upload_data = data;
    }
    void enable_vertex_attrib_array(GlUint index) {
        (void)index;
        Note("EnableVertexAttribArray");
    }
    void vertex_attrib_pointer(GlUint index, GlInt size, GlEnum type, GlBoolean normalized, GlSizei stride,
                               const void* pointer) {
        (void)normalized;
        if (index == 0) {
            attrib_position_size = size;
            attrib_position_type = type;
            attrib_position_stride = stride;
            attrib_position_offset = reinterpret_cast<std::uintptr_t>(pointer);
        } else if (index == 1) {
            attrib_uv_size = size;
            attrib_uv_type = type;
            attrib_uv_stride = stride;
            attrib_uv_offset = reinterpret_cast<std::uintptr_t>(pointer);
        }
        Note("VertexAttribPointer");
    }
    void use_program(GlUint program) {
        Note("UseProgram");
        current_program = program;
    }
    void uniform_1f(GlInt location, GlFloat value) {
        (void)location;
        Note("Uniform1f");
        uniform1f_calls += 1;
        last_uniform1f = value;
    }
    void uniform_1i(GlInt location, GlInt value) {
        (void)location;
        Note("Uniform1i");
        uniform1i_calls += 1;
        last_uniform1i = value;
    }
    void uniform_2f(GlInt location, GlFloat a, GlFloat b) {
        (void)location;
        (void)a;
        (void)b;
        Note("Uniform2f");
        uniform2f_calls += 1;
    }
    void uniform_4f(GlInt location, GlFloat a, GlFloat b, GlFloat c, GlFloat d) {
        (void)location;
        Note("Uniform4f");
        uniform4f_calls += 1;
        last_uniform4f[0] = a;
        last_uniform4f[1] = b;
        last_uniform4f[2] = c;
        last_uniform4f[3] = d;
    }
    GlUint create_shader(GlEnum type) {
        (void)type;
        Note("CreateShader");
        const GlUint name = ++shader_serial_;
        live_shaders.push_back(name);
        return name;
    }
    void delete_shader(GlUint shader) {
        Note("DeleteShader");
        Erase(live_shaders, shader);
    }
    void shader_source(GlUint shader, GlSizei count, const GlChar* const* string, const GlInt* length) {
        (void)shader;
        (void)count;
        (void)length;
        Note("ShaderSource");
        last_shader_source = (string != nullptr && string[0] != nullptr) ? string[0] : "";
    }
    void compile_shader(GlUint shader) {
        (void)shader;
        Note("CompileShader");
    }
    void get_shader_iv(GlUint shader, GlEnum pname, GlInt* params) {
        (void)shader;
        if (pname == GL_COMPILE_STATUS) *params = shader_compile_status;
        else if (pname == GL_INFO_LOG_LENGTH) *params = 1;
        else *params = 0;
    }
    void get_shader_info_log(GlUint shader, GlSizei buf_size, GlSizei* length, GlChar* info_log) {
        (void)shader;
        if (length != nullptr) *length = 0;
        if (info_log != nullptr && buf_size > 0) info_log[0] = '\0';
    }
    GlUint create_program() {
        Note("CreateProgram");
        const GlUint name = ++program_serial_;
        live_programs.push_back(name);
        return name;
    }
    void delete_program(GlUint program) {
        Note("DeleteProgram");
        Erase(live_programs, program);
    }
    void attach_shader(GlUint program, GlUint shader) {
        (void)program;
        (void)shader;
        Note("AttachShader");
    }
    void bind_attrib_location(GlUint program, GlUint index, const GlChar* name) {
        (void)program;
        (void)name;
        Note("BindAttribLocation");
        if (index == 0) attrib_bound_position = true;
        if (index == 1) attrib_bound_uv = true;
    }
    void link_program(GlUint program) {
        (void)program;
        Note("LinkProgram");
    }
    void get_program_iv(GlUint program, GlEnum pname, GlInt* params) {
        (void)program;
        if (pname == GL_LINK_STATUS) *params = program_link_status;
        else if (pname == GL_INFO_LOG_LENGTH) *params = 1;
        else *params = 0;
    }
    void get_program_info_log(GlUint program, GlSizei buf_size, GlSizei* length, GlChar* info_log) {
        (void)program;
        if (length != nullptr) *length = 0;
        if (info_log != nullptr && buf_size > 0) info_log[0] = '\0';
    }
    GlInt get_attrib_location(GlUint program, const GlChar* name) {
        (void)program;
        if (name == nullptr) return -1;
        if (std::strcmp(name, "aPos") == 0) return 0;
        if (std::strcmp(name, "aUv") == 0) return 1;
        return -1;
    }
    GlInt get_uniform_location(GlUint program, const GlChar* name) {
        (void)program;
        if (name == nullptr) return -1;
        if (std::strcmp(name, "uViewport") == 0) return 10;
        if (std::strcmp(name, "uTexture") == 0) return 11;
        if (std::strcmp(name, "uOpacity") == 0) return 12;
        if (std::strcmp(name, "uMode") == 0) return 13;
        return -1;
    }
    void draw_elements(GlEnum mode, GlSizei count, GlEnum type, const void* indices) {
        Note("DrawElements");
        FakeDraw draw;
        draw.mode = mode;
        draw.count = count;
        draw.type = type;
        draw.offset = reinterpret_cast<std::uintptr_t>(indices);
        draw.texture = bound_texture;
        draw.blend_enabled = blend_enabled;
        draw.src_rgb = src_rgb;
        draw.dst_rgb = dst_rgb;
        draw.src_alpha = src_alpha;
        draw.dst_alpha = dst_alpha;
        draw.equation_rgb = equation_rgb;
        draw.equation_alpha = equation_alpha;
        draw.stencil_enabled = stencil_enabled;
        draw.stencil_func = stencil_func;
        draw.stencil_ref = stencil_ref;
        draw.stencil_value_mask = stencil_value_mask;
        draw.stencil_sfail = stencil_sfail;
        draw.stencil_dpfail = stencil_dpfail;
        draw.stencil_dppass = stencil_dppass;
        draw.stencil_write_mask = stencil_write_mask;
        draw.scissor_enabled = scissor_enabled;
        draw.scissor_x = scissor_x;
        draw.scissor_y = scissor_y;
        draw.scissor_w = scissor_w;
        draw.scissor_h = scissor_h;
        draw.color_r = color_r;
        draw.color_g = color_g;
        draw.color_b = color_b;
        draw.color_a = color_a;
        draws.push_back(draw);
    }
    void flush() {
        Note("Flush");
        flush_calls += 1;
    }
    GlEnum get_error() {
        Note("GetError");
        if (forced_error != GL_NO_ERROR) {
            const GlUint error = forced_error;
            forced_error = GL_NO_ERROR;
            return error;
        }
        return GL_NO_ERROR;
    }

    GlApi api_{};
    GlUint texture_serial_ = 0;
    GlUint framebuffer_serial_ = 0;
    GlUint renderbuffer_serial_ = 0;
    GlUint buffer_serial_ = 0;
    GlUint shader_serial_ = 0;
    GlUint program_serial_ = 0;

public:
    // Recorded attachment and vertex-layout facts, read by tests.
    GlUint color_attachment = 0;
    GlUint stencil_attachment = 0;
    bool attrib_bound_position = false;
    bool attrib_bound_uv = false;
    std::string last_shader_source;
    GlInt attrib_position_size = 0;
    GlEnum attrib_position_type = 0;
    GlSizei attrib_position_stride = 0;
    std::uintptr_t attrib_position_offset = 0;
    GlInt attrib_uv_size = 0;
    GlEnum attrib_uv_type = 0;
    GlSizei attrib_uv_stride = 0;
    std::uintptr_t attrib_uv_offset = 0;
    std::uint64_t vertex_buffer_bytes = 0;
    std::uint64_t index_buffer_bytes = 0;
    std::size_t vertex_buffer_uploads = 0;
    std::size_t index_buffer_uploads = 0;
    GlSizeiptr last_upload_size = 0;
    const void* last_upload_data = nullptr;
};

inline FakeGlApi::FakeGlApi() {
    FakeActive() = this;

#define EP_FAKE_ASSIGN(name, lambda) api_.name = lambda;
    EP_FAKE_ASSIGN(ActiveTexture, [](GlEnum unit) { FakeActive()->active_texture(unit); })
    EP_FAKE_ASSIGN(AttachShader, [](GlUint p, GlUint s) { FakeActive()->attach_shader(p, s); })
    EP_FAKE_ASSIGN(BindAttribLocation,
                   [](GlUint p, GlUint i, const GlChar* n) { FakeActive()->bind_attrib_location(p, i, n); })
    EP_FAKE_ASSIGN(BindBuffer, [](GlEnum t, GlUint b) { FakeActive()->bind_buffer(t, b); })
    EP_FAKE_ASSIGN(BindFramebuffer, [](GlEnum t, GlUint f) { FakeActive()->bind_framebuffer(t, f); })
    EP_FAKE_ASSIGN(BindRenderbuffer, [](GlEnum t, GlUint r) { FakeActive()->bind_renderbuffer(t, r); })
    EP_FAKE_ASSIGN(BindTexture, [](GlEnum t, GlUint n) { FakeActive()->bind_texture(t, n); })
    EP_FAKE_ASSIGN(BlendEquationSeparate, [](GlEnum r, GlEnum a) { FakeActive()->blend_equation_separate(r, a); })
    EP_FAKE_ASSIGN(BlendFuncSeparate,
                   [](GlEnum sr, GlEnum dr, GlEnum sa, GlEnum da) { FakeActive()->blend_func_separate(sr, dr, sa, da); })
    EP_FAKE_ASSIGN(BufferData,
                   [](GlEnum t, GlSizeiptr s, const void* d, GlEnum u) { FakeActive()->buffer_data(t, s, d, u); })
    EP_FAKE_ASSIGN(CheckFramebufferStatus, [](GlEnum t) { return FakeActive()->check_framebuffer_status(t); })
    EP_FAKE_ASSIGN(Clear, [](GlBitfield m) { FakeActive()->clear(m); })
    EP_FAKE_ASSIGN(ClearColor,
                   [](GlFloat r, GlFloat g, GlFloat b, GlFloat a) { FakeActive()->impl_clear_color(r, g, b, a); })
    EP_FAKE_ASSIGN(ClearStencil, [](GlInt s) { FakeActive()->impl_clear_stencil(s); })
    EP_FAKE_ASSIGN(ColorMask,
                   [](GlBoolean r, GlBoolean g, GlBoolean b, GlBoolean a) { FakeActive()->color_mask(r, g, b, a); })
    EP_FAKE_ASSIGN(CompileShader, [](GlUint s) { FakeActive()->compile_shader(s); })
    EP_FAKE_ASSIGN(CreateProgram, []() { return FakeActive()->create_program(); })
    EP_FAKE_ASSIGN(CreateShader, [](GlEnum t) { return FakeActive()->create_shader(t); })
    EP_FAKE_ASSIGN(DeleteBuffers, [](GlSizei n, const GlUint* b) { FakeActive()->delete_buffers(n, b); })
    EP_FAKE_ASSIGN(DeleteFramebuffers,
                   [](GlSizei n, const GlUint* f) { FakeActive()->delete_framebuffers(n, f); })
    EP_FAKE_ASSIGN(DeleteProgram, [](GlUint p) { FakeActive()->delete_program(p); })
    EP_FAKE_ASSIGN(DeleteRenderbuffers,
                   [](GlSizei n, const GlUint* r) { FakeActive()->delete_renderbuffers(n, r); })
    EP_FAKE_ASSIGN(DeleteShader, [](GlUint s) { FakeActive()->delete_shader(s); })
    EP_FAKE_ASSIGN(DeleteTextures, [](GlSizei n, const GlUint* t) { FakeActive()->delete_textures(n, t); })
    EP_FAKE_ASSIGN(Disable, [](GlEnum c) { FakeActive()->disable(c); })
    EP_FAKE_ASSIGN(DrawElements,
                   [](GlEnum m, GlSizei c, GlEnum t, const void* i) { FakeActive()->draw_elements(m, c, t, i); })
    EP_FAKE_ASSIGN(Enable, [](GlEnum c) { FakeActive()->enable(c); })
    EP_FAKE_ASSIGN(EnableVertexAttribArray, [](GlUint i) { FakeActive()->enable_vertex_attrib_array(i); })
    EP_FAKE_ASSIGN(Flush, []() { FakeActive()->flush(); })
    EP_FAKE_ASSIGN(FramebufferRenderbuffer, [](GlEnum t, GlEnum a, GlEnum rt, GlUint r) {
        FakeActive()->framebuffer_renderbuffer(t, a, rt, r);
    })
    EP_FAKE_ASSIGN(FramebufferTexture2D, [](GlEnum t, GlEnum a, GlEnum tt, GlUint x, GlInt l) {
        FakeActive()->framebuffer_texture_2d(t, a, tt, x, l);
    })
    EP_FAKE_ASSIGN(GenBuffers, [](GlSizei n, GlUint* b) { FakeActive()->gen_buffers(n, b); })
    EP_FAKE_ASSIGN(GenFramebuffers, [](GlSizei n, GlUint* f) { FakeActive()->gen_framebuffers(n, f); })
    EP_FAKE_ASSIGN(GenRenderbuffers, [](GlSizei n, GlUint* r) { FakeActive()->gen_renderbuffers(n, r); })
    EP_FAKE_ASSIGN(GenTextures, [](GlSizei n, GlUint* t) { FakeActive()->gen_textures(n, t); })
    EP_FAKE_ASSIGN(GetAttribLocation, [](GlUint p, const GlChar* n) { return FakeActive()->get_attrib_location(p, n); })
    EP_FAKE_ASSIGN(GetError, []() { return FakeActive()->get_error(); })
    EP_FAKE_ASSIGN(GetProgramInfoLog, [](GlUint p, GlSizei s, GlSizei* l, GlChar* i) {
        FakeActive()->get_program_info_log(p, s, l, i);
    })
    EP_FAKE_ASSIGN(GetProgramiv,
                   [](GlUint p, GlEnum pn, GlInt* out) { FakeActive()->get_program_iv(p, pn, out); })
    EP_FAKE_ASSIGN(GetShaderInfoLog, [](GlUint s, GlSizei b, GlSizei* l, GlChar* i) {
        FakeActive()->get_shader_info_log(s, b, l, i);
    })
    EP_FAKE_ASSIGN(GetShaderiv, [](GlUint s, GlEnum pn, GlInt* out) { FakeActive()->get_shader_iv(s, pn, out); })
    EP_FAKE_ASSIGN(GetUniformLocation,
                   [](GlUint p, const GlChar* n) { return FakeActive()->get_uniform_location(p, n); })
    EP_FAKE_ASSIGN(LinkProgram, [](GlUint p) { FakeActive()->link_program(p); })
    EP_FAKE_ASSIGN(PixelStorei, [](GlEnum pn, GlInt p) { FakeActive()->pixel_storei(pn, p); })
    EP_FAKE_ASSIGN(RenderbufferStorage, [](GlEnum t, GlEnum f, GlSizei w, GlSizei h) {
        FakeActive()->renderbuffer_storage(t, f, w, h);
    })
    EP_FAKE_ASSIGN(Scissor, [](GlInt x, GlInt y, GlSizei w, GlSizei h) { FakeActive()->scissor(x, y, w, h); })
    EP_FAKE_ASSIGN(ShaderSource, [](GlUint s, GlSizei c, const GlChar* const* str, const GlInt* l) {
        FakeActive()->shader_source(s, c, str, l);
    })
    EP_FAKE_ASSIGN(StencilFunc,
                   [](GlEnum f, GlInt r, GlUint m) { FakeActive()->impl_stencil_func(f, r, m); })
    EP_FAKE_ASSIGN(StencilMask, [](GlUint m) { FakeActive()->stencil_mask(m); })
    EP_FAKE_ASSIGN(StencilOp,
                   [](GlEnum a, GlEnum b, GlEnum c) { FakeActive()->stencil_op(a, b, c); })
    EP_FAKE_ASSIGN(TexImage2D, [](GlEnum t, GlInt l, GlInt if_, GlSizei w, GlSizei h, GlInt b, GlEnum f, GlEnum ty,
                                  const void* p) { FakeActive()->tex_image_2d(t, l, if_, w, h, b, f, ty, p); })
    EP_FAKE_ASSIGN(TexParameteri, [](GlEnum t, GlEnum pn, GlInt p) { FakeActive()->tex_parameteri(t, pn, p); })
    EP_FAKE_ASSIGN(TexSubImage2D, [](GlEnum t, GlInt l, GlInt x, GlInt y, GlSizei w, GlSizei h, GlEnum f, GlEnum ty,
                                     const void* p) { FakeActive()->tex_sub_image_2d(t, l, x, y, w, h, f, ty, p); })
    EP_FAKE_ASSIGN(Uniform1f, [](GlInt l, GlFloat v) { FakeActive()->uniform_1f(l, v); })
    EP_FAKE_ASSIGN(Uniform1i, [](GlInt l, GlInt v) { FakeActive()->uniform_1i(l, v); })
    EP_FAKE_ASSIGN(Uniform2f, [](GlInt l, GlFloat a, GlFloat b) { FakeActive()->uniform_2f(l, a, b); })
    EP_FAKE_ASSIGN(Uniform4f, [](GlInt l, GlFloat a, GlFloat b, GlFloat c, GlFloat d) {
        FakeActive()->uniform_4f(l, a, b, c, d);
    })
    EP_FAKE_ASSIGN(UseProgram, [](GlUint p) { FakeActive()->use_program(p); })
    EP_FAKE_ASSIGN(VertexAttribPointer, [](GlUint i, GlInt s, GlEnum t, GlBoolean n, GlSizei st, const void* p) {
        FakeActive()->vertex_attrib_pointer(i, s, t, n, st, p);
    })
    EP_FAKE_ASSIGN(Viewport, [](GlInt x, GlInt y, GlSizei w, GlSizei h) { FakeActive()->viewport(x, y, w, h); })
#undef EP_FAKE_ASSIGN
}

inline FakeGlApi::~FakeGlApi() {
    if (FakeActive() == this) FakeActive() = nullptr;
}

} // namespace gpu
} // namespace emoteplayer
