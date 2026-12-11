#include "texture_decode.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>
#if defined(__SWITCH__) || defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace emoteplayer {
namespace core {
namespace {

constexpr int kCompressNone = 0;
constexpr int kCompressRl = 1;
constexpr int kCompressCropped = 2;

constexpr int kTypeDirect = 0;
constexpr int kTypePalette = 1;

bool MulSize(std::size_t a, std::size_t b, std::size_t& out) noexcept {
    if (a != 0 && b > std::numeric_limits<std::size_t>::max() / a) return false;
    out = a * b;
    return true;
}

Status ParseError(const char* message) {
    return Status::Error(Code::Parse, message);
}

void CopyColor(std::uint8_t* dst, const std::uint8_t* src) noexcept {
    std::memcpy(dst, src, 4);
}

void CopyPaletteColor(std::uint8_t* dst, const ByteView& palette, std::uint8_t index) noexcept {
    const std::size_t offset = static_cast<std::size_t>(index) * 4;
    if (palette.data != nullptr && offset + 4 <= palette.size) {
        std::memcpy(dst, palette.data + offset, 4);
    } else {
        std::memset(dst, 0, 4);
    }
}

// RL is a byte-oriented run length codec:
//   token & 0x80: repeat the next pixel/index (token ^ 0x80) + 3 times.
//   otherwise:    copy token + 1 literal pixels/indices.
// The legacy decoder clamps a run to the output buffer and stops at the input
// end; a short stream is rejected here instead of leaving a partial icon.
Status DecodeRl(const ByteView& source, bool indexed, const ByteView& palette,
                std::size_t pixel_count, std::vector<std::uint8_t>& out) {
    out.assign(pixel_count * 4, 0);
    std::size_t in = 0;
    std::size_t produced = 0;
    while (in < source.size && produced < pixel_count) {
        const std::uint8_t token = source.data[in++];
        if ((token & 0x80u) != 0) {
            const std::size_t count = static_cast<std::size_t>(token ^ 0x80u) + 3u;
            if (indexed) {
                if (in + 1 > source.size) return ParseError("RL palette run is truncated");
                const std::uint8_t index = source.data[in++];
                for (std::size_t i = 0; i < count && produced < pixel_count; ++i) {
                    CopyPaletteColor(out.data() + produced * 4, palette, index);
                    ++produced;
                }
            } else {
                if (in + 4 > source.size) return ParseError("RL pixel run is truncated");
                std::uint8_t color[4];
                std::memcpy(color, source.data + in, 4);
                in += 4;
                for (std::size_t i = 0; i < count && produced < pixel_count; ++i) {
                    CopyColor(out.data() + produced * 4, color);
                    ++produced;
                }
            }
        } else {
            const std::size_t count = static_cast<std::size_t>(token) + 1u;
            const std::size_t bytes = indexed ? count : count * 4u;
            if (in + bytes > source.size) return ParseError("RL literal run is truncated");
            if (indexed) {
                for (std::size_t i = 0; i < count && produced < pixel_count; ++i) {
                    CopyPaletteColor(out.data() + produced * 4, palette, source.data[in + i]);
                    ++produced;
                }
            } else {
                const std::size_t pixels = count < pixel_count - produced ? count : pixel_count - produced;
                std::memcpy(out.data() + produced * 4, source.data + in, pixels * 4u);
                produced += pixels;
            }
            in += bytes;
        }
    }
    if (produced != pixel_count) return ParseError("RL stream ended before the icon was complete");
    return Status::Success();
}

Status DecodePalette(const ByteView& source, const ByteView& palette, std::size_t pixel_count,
                     std::vector<std::uint8_t>& out) {
    if (source.size < pixel_count) return ParseError("palette pixel data is truncated");
    if (palette.empty()) return ParseError("palette chunk is empty");
    out.assign(pixel_count * 4, 0);
    for (std::size_t i = 0; i < pixel_count; ++i) {
        CopyPaletteColor(out.data() + i * 4, palette, source.data[i]);
    }
    return Status::Success();
}

Status DecodeCropped(const IconSource& icon, std::size_t pixel_count, std::vector<std::uint8_t>& out) {
    if (icon.tex_width <= 0 || icon.tex_height <= 0) return ParseError("cropped icon has no source texture size");
    if (icon.left < 0 || icon.top < 0 || icon.width <= 0 || icon.height <= 0) {
        return ParseError("cropped icon rectangle is invalid");
    }
    if (icon.left > icon.tex_width - icon.width || icon.top > icon.tex_height - icon.height) {
        return ParseError("cropped icon rectangle is outside the source texture");
    }
    std::size_t source_bytes = 0;
    std::size_t atlas_bytes = 0;
    if (!MulSize(static_cast<std::size_t>(icon.tex_width), static_cast<std::size_t>(icon.tex_height),
                 source_bytes) ||
        !MulSize(source_bytes, 4u, atlas_bytes)) {
        return ParseError("cropped icon size overflows");
    }
    if (icon.pixel.size < atlas_bytes) return ParseError("cropped source texture is truncated");

    out.assign(pixel_count * 4, 0);
    const std::size_t source_pitch = static_cast<std::size_t>(icon.tex_width) * 4u;
    const std::size_t row_bytes = static_cast<std::size_t>(icon.width) * 4u;
    for (int y = 0; y < icon.height; ++y) {
        const std::size_t source_row = static_cast<std::size_t>(icon.top + y) * source_pitch +
                                       static_cast<std::size_t>(icon.left) * 4u;
        std::memcpy(out.data() + static_cast<std::size_t>(y) * row_bytes,
                    icon.pixel.data + source_row, row_bytes);
    }
    return Status::Success();
}

} // namespace

Result<DecodedImage> DecodeIcon(const IconSource& icon) {
    if (icon.width <= 0 || icon.height <= 0) {
        return Result<DecodedImage>::Error(Code::InvalidArgument, "icon has no dimensions");
    }
    std::size_t pixel_count = 0;
    if (!MulSize(static_cast<std::size_t>(icon.width), static_cast<std::size_t>(icon.height), pixel_count) ||
        pixel_count > (std::numeric_limits<std::size_t>::max() / 4u)) {
        return Result<DecodedImage>::Error(Code::InvalidArgument, "icon is too large");
    }
    if (icon.pixel.empty()) {
        return Result<DecodedImage>::Error(Code::Unsupported, "icon has no pixel data");
    }
    if (icon.type != kTypeDirect && icon.type != kTypePalette) {
        return Result<DecodedImage>::Error(Code::Unsupported, "icon texture format is not supported");
    }

    DecodedImage image;
    image.width = icon.width;
    image.height = icon.height;

    Status status = Status::Success();
    if (icon.compress == kCompressRl) {
        const bool indexed = icon.type == kTypePalette;
        status = DecodeRl(icon.pixel, indexed, icon.palette, pixel_count, image.rgba);
    } else if (icon.compress == kCompressNone) {
        if (icon.type == kTypePalette) {
            status = DecodePalette(icon.pixel, icon.palette, pixel_count, image.rgba);
        } else {
            std::size_t bytes = 0;
            if (!MulSize(pixel_count, 4u, bytes)) {
                return Result<DecodedImage>::Error(Code::InvalidArgument, "icon byte size overflows");
            }
            if (icon.pixel.size < bytes) return Result<DecodedImage>::Error(Code::Parse, "icon pixel data is truncated");
            image.rgba.assign(icon.pixel.data, icon.pixel.data + bytes);
        }
    } else if (icon.compress == kCompressCropped) {
        if (icon.type != kTypeDirect) {
            return Result<DecodedImage>::Error(Code::Unsupported, "cropped icon is not RGBA8");
        }
        status = DecodeCropped(icon, pixel_count, image.rgba);
    } else {
        return Result<DecodedImage>::Error(Code::Unsupported, "icon compression is not supported");
    }

    if (!status.ok()) return Result<DecodedImage>::Error(status.code, status.message);
    if (icon.bgra_source && !image.rgba.empty()) {
        // krkr PSB icons store pixels/palettes in BGRA order (emotefile.cpp:1522).
        // Normalize to RGBA8 once at decode time so the GPU pipeline is uniform.
        std::size_t i = 0;
        std::uint8_t* data = image.rgba.data();
#if defined(__SWITCH__) || defined(__aarch64__)
        static const uint8_t kSwapRb[16] = {
            2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15};
        const uint8x16_t mask = vld1q_u8(kSwapRb);
        for (; i + 4 <= pixel_count; i += 4) {
            uint8_t* px = data + i * 4;
            vst1q_u8(px, vqtbl1q_u8(vld1q_u8(px), mask));
        }
#endif
        for (; i < pixel_count; ++i) {
            std::swap(data[i * 4 + 0], data[i * 4 + 2]);
        }
    }
    return Result<DecodedImage>::Success(std::move(image));
}

} // namespace core
} // namespace emoteplayer
