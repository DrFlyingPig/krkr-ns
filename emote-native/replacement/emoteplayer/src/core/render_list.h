#pragma once

#include "emoteplayer/animation.h"
#include "emoteplayer/render.h"
#include "emoteplayer/types.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace emoteplayer {
namespace core {

struct TextureBinding {
    std::uint32_t texture = 0;
    int tex_width = 0;
    int tex_height = 0;
};

// Maps LayerPose::source (a Model::icons index) to the uploaded texture.
class TextureMap {
public:
    void Set(int source, const TextureBinding& binding);
    void Set(int source, std::uint32_t texture, int tex_width, int tex_height);
    const TextureBinding* Find(int source) const noexcept;
    void Clear() noexcept;
    // Highest bound source + 1.
    std::size_t size() const noexcept { return bindings_.size(); }

private:
    std::vector<TextureBinding> bindings_;
    std::vector<std::uint8_t> valid_;
};

// Raw frame blend value to the three modes the renderer implements. Evidence:
// EmoteGLRenderBackend.cpp:1976-1991 — 1/4 use (DST_COLOR, ONE), 19 uses
// (DST_COLOR, 1-SRC_ALPHA), 21 uses SRC_ALPHA with a uniform color, everything
// else is the default compose. 6 is dropped before this point.
BlendMode MapBlend(int raw_blend) noexcept;

// One quad is 4 vertices, so 16383 quads (65532 vertices) fit in a batch and the
// next one flushes. Index values stay below 65535.
inline constexpr std::uint32_t kMaxBatchVertices = 65535u;

// Converts a resolved pose into quads and draw commands. Clears `out` first.
// Layers without a texture binding, without a source rect, or with a degenerate
// quad are skipped. Commands are sorted and adjacent identical states merged.
void BuildRenderList(const Pose& pose, const TextureMap& textures, RenderList& out);

} // namespace core
} // namespace emoteplayer
