#pragma once

// E-mote icon decoding. The loader keeps the raw pixel/palette chunks on
// IconSource; this layer turns one icon into the tight RGBA8 image the texture
// cache uploads. It has no GL calls and no model evaluation.

#include "emoteplayer/model.h"
#include "emoteplayer/status.h"

#include <cstdint>
#include <vector>

namespace emoteplayer {
namespace core {

struct DecodedImage {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;
};

// Decodes one icon. Supported forms, matching the reference decoder:
//   * krkr "none" + palette: one index byte per pixel, expanded through pal.
//   * krkr "none" without palette: raw RGBA8 pixels.
//   * krkr "RL" + palette: run-length indices, expanded through pal.
//   * krkr "RL" without palette: run-length RGBA8 pixels.
//   * win "cropped" + RGBA8: a rectangle cut from the source texture.
// Unsupported combinations (DXT5/BC3, unknown palettes, truncated input) return
// Code::Unsupported or Code::Parse; they never produce a partially filled image.
Result<DecodedImage> DecodeIcon(const IconSource& icon);

} // namespace core
} // namespace emoteplayer
