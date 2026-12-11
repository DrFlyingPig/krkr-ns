#pragma once

#include "emoteplayer/types.h"

#include <cstdint>
#include <vector>

namespace emoteplayer {

enum class BlendMode : std::uint8_t {
    Alpha = 0,
    Additive,
    Multiply,
    ColorFill,
};

struct Vertex {
    float x = 0.0f;
    float y = 0.0f;
    float u = 0.0f;
    float v = 0.0f;
};

struct DrawCommand {
    std::uint32_t texture = 0;
    BlendMode blend = BlendMode::Alpha;
    float opacity = 1.0f;
    std::uint32_t color = 0xFFFFFFFFu;
    std::uint32_t stencil_ref = 0;
    bool has_stencil = false;
    Rect scissor{};
    std::uint32_t first_index = 0;
    std::uint32_t index_count = 0;
    int layer = 0;
    // Base of this command's 16-bit index space inside RenderList::vertices; set
    // when BuildRenderList splits a batch at the 65535-vertex limit.
    std::uint32_t first_vertex = 0;
};

// Indices are 16-bit because GLES2 core has no 32-bit element index. The
// renderer splits batches before 65535 vertices.
struct RenderList {
    std::vector<Vertex> vertices;
    std::vector<std::uint16_t> indices;
    std::vector<DrawCommand> commands;

    void Clear() noexcept {
        vertices.clear();
        indices.clear();
        commands.clear();
    }

    bool Empty() const noexcept { return commands.empty(); }
};

} // namespace emoteplayer
