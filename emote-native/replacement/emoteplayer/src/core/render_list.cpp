#include "render_list.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace emoteplayer {
namespace core {
namespace {

struct StagedLayer {
    DrawCommand command;
    std::array<Point, 4> quad{};
    std::array<Point, 4> uv{};
    const std::vector<Point>* grid = nullptr;
    std::uint32_t grid_width = 0;
};

bool LessForDraw(const DrawCommand& a, const DrawCommand& b) noexcept {
    if (a.layer != b.layer) return a.layer < b.layer;
    if (a.stencil_ref != b.stencil_ref) return a.stencil_ref < b.stencil_ref;
    if (a.blend != b.blend) return static_cast<int>(a.blend) < static_cast<int>(b.blend);
    if (a.texture != b.texture) return a.texture < b.texture;
    if (a.scissor.x != b.scissor.x) return a.scissor.x < b.scissor.x;
    if (a.scissor.y != b.scissor.y) return a.scissor.y < b.scissor.y;
    if (a.scissor.w != b.scissor.w) return a.scissor.w < b.scissor.w;
    if (a.scissor.h != b.scissor.h) return a.scissor.h < b.scissor.h;
    return a.has_stencil < b.has_stencil;
}

bool SameDrawState(const DrawCommand& a, const DrawCommand& b) noexcept {
    return a.layer == b.layer && a.stencil_ref == b.stencil_ref && a.blend == b.blend &&
           a.texture == b.texture && a.has_stencil == b.has_stencil && a.opacity == b.opacity &&
           a.color == b.color &&
           a.scissor.x == b.scissor.x && a.scissor.y == b.scissor.y && a.scissor.w == b.scissor.w &&
           a.scissor.h == b.scissor.h;
}

void ComputeUv(const Rect& rect, const TextureBinding& binding, std::array<Point, 4>& uv) noexcept {
    float u0 = 0.0f;
    float u1 = 1.0f;
    float v0 = 0.0f;
    float v1 = 1.0f;
    if (binding.tex_width > 0 && binding.tex_height > 0) {
        const float width = static_cast<float>(binding.tex_width);
        const float height = static_cast<float>(binding.tex_height);
        u0 = static_cast<float>(rect.x) / width;
        u1 = static_cast<float>(rect.right()) / width;
        v0 = static_cast<float>(rect.y) / height;
        v1 = static_cast<float>(rect.bottom()) / height;
    }
    // Corner order matches Scene's quad order: TL, TR, BL, BR.
    uv[0] = Point{u0, v0};
    uv[1] = Point{u1, v0};
    uv[2] = Point{u0, v1};
    uv[3] = Point{u1, v1};
}

} // namespace

void TextureMap::Set(int source, const TextureBinding& binding) {
    if (source < 0) return;
    const std::size_t index = static_cast<std::size_t>(source);
    if (index >= bindings_.size()) {
        bindings_.resize(index + 1);
        valid_.resize(index + 1, 0);
    }
    bindings_[index] = binding;
    valid_[index] = 1;
}

void TextureMap::Set(int source, std::uint32_t texture, int tex_width, int tex_height) {
    TextureBinding binding;
    binding.texture = texture;
    binding.tex_width = tex_width;
    binding.tex_height = tex_height;
    Set(source, binding);
}

const TextureBinding* TextureMap::Find(int source) const noexcept {
    if (source < 0) return nullptr;
    const std::size_t index = static_cast<std::size_t>(source);
    if (index >= bindings_.size() || valid_[index] == 0) return nullptr;
    return &bindings_[index];
}

void TextureMap::Clear() noexcept {
    bindings_.clear();
    valid_.clear();
}

BlendMode MapBlend(int raw_blend) noexcept {
    // EmoteGLRenderBackend.cpp:2007-2024.
    switch (raw_blend) {
        case 1:
        case 4:
            return BlendMode::Additive;
        case 19:
            return BlendMode::Multiply;
        case 21:
            return BlendMode::ColorFill;
        default:
            return BlendMode::Alpha;
    }
}

void BuildRenderList(const Pose& pose, const TextureMap& textures, RenderList& out) {
    out.Clear();

    std::vector<StagedLayer> staged;
    staged.reserve(pose.layers.size());

    for (const LayerPose& layer : pose.layers) {
        if (layer.source < 0) continue;
        const TextureBinding* binding = textures.Find(layer.source);
        if (binding == nullptr) continue;
        if (layer.source_rect.empty()) continue;

        StagedLayer entry;
        entry.command.texture = binding->texture;
        entry.command.blend = MapBlend(layer.blend);
        entry.command.opacity = layer.opacity;
        entry.command.color = layer.color;
        entry.command.stencil_ref = layer.stencil_ref;
        entry.command.has_stencil = layer.has_stencil;
        entry.command.scissor = Rect{};
        entry.command.layer = layer.layer;
        entry.quad = layer.quad;
        if (layer.subdivisions > 1 && layer.subdivisions <= 254) {
            const auto width = static_cast<std::uint32_t>(layer.subdivisions) + 1;
            if (layer.grid.size() == width * width) {
                entry.grid = &layer.grid;
                entry.grid_width = width;
            }
        }
        ComputeUv(layer.source_rect, *binding, entry.uv);
        staged.push_back(entry);
    }

    if (staged.empty()) return;

    std::stable_sort(staged.begin(), staged.end(),
                     [](const StagedLayer& a, const StagedLayer& b) {
                         return LessForDraw(a.command, b.command);
                     });

    static constexpr std::uint16_t kQuadIndices[6] = {0, 1, 2, 1, 3, 2};
    // 65532 is the largest multiple of four below the 16-bit index limit. A
    // batch's indices are local to the batch, so every command must stay inside
    // one 65536-vertex window.
    static constexpr std::uint32_t kMaxBatchVertices = 65532;

    std::uint32_t batch_first_vertex = 0;
    std::uint32_t batch_vertices = 0;

    for (const StagedLayer& entry : staged) {
        const std::uint32_t width = entry.grid_width;
        const std::uint32_t vertex_count = entry.grid ? width * width : 4;
        if (batch_vertices + vertex_count > kMaxBatchVertices) {
            batch_first_vertex = static_cast<std::uint32_t>(out.vertices.size());
            batch_vertices = 0;
        }

        DrawCommand command = entry.command;
        // The renderer offsets the vertex attribute pointers by first_vertex,
        // which is the base of this batch. Indices are batch-local and
        // therefore fit in 16 bits.
        command.first_vertex = batch_first_vertex;
        command.first_index = static_cast<std::uint32_t>(out.indices.size());
        if (entry.grid) {
            const std::uint32_t divisions = width - 1;
            const float uv_step = 1.0f / static_cast<float>(divisions);
            const float u0 = entry.uv[0].x;
            const float v0 = entry.uv[0].y;
            const float u_span = entry.uv[3].x - u0;
            const float v_span = entry.uv[3].y - v0;
            for (std::uint32_t y = 0; y < width; ++y) {
                const float v = v0 + v_span * (static_cast<float>(y) * uv_step);
                for (std::uint32_t x = 0; x < width; ++x) {
                    const Point& point = (*entry.grid)[y * width + x];
                    const float u = u0 + u_span * (static_cast<float>(x) * uv_step);
                    out.vertices.push_back(Vertex{point.x, point.y, u, v});
                }
            }
            for (std::uint32_t y = 0; y < divisions; ++y) {
                for (std::uint32_t x = 0; x < divisions; ++x) {
                    const auto tl = static_cast<std::uint16_t>(batch_vertices + y * width + x);
                    const auto tr = static_cast<std::uint16_t>(tl + 1);
                    const auto bl = static_cast<std::uint16_t>(tl + width);
                    const auto br = static_cast<std::uint16_t>(bl + 1);
                    out.indices.insert(out.indices.end(), {tl, tr, bl, tr, br, bl});
                }
            }
            command.index_count = divisions * divisions * 6;
        } else {
            for (std::size_t i = 0; i < 4; ++i) {
                out.vertices.push_back(Vertex{entry.quad[i].x, entry.quad[i].y,
                                              entry.uv[i].x, entry.uv[i].y});
            }
            for (std::uint16_t offset : kQuadIndices) {
                out.indices.push_back(static_cast<std::uint16_t>(batch_vertices + offset));
            }
            command.index_count = 6;
        }
        batch_vertices += vertex_count;

        // Merge contiguous geometry with identical draw state in the same batch.
        if (!out.commands.empty()) {
            DrawCommand& previous = out.commands.back();
            if (previous.first_index + previous.index_count == command.first_index &&
                previous.first_vertex == command.first_vertex &&
                SameDrawState(previous, command)) {
                previous.index_count += command.index_count;
                continue;
            }
        }
        out.commands.push_back(command);
    }
}

} // namespace core
} // namespace emoteplayer
