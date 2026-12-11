#pragma once

// Internal helpers shared by the PSB reader and its tests. Not installed.
// The PSB layout implemented here is the one used by KRKR's psbfile plugin
// (krkrsdl2/src/plugins/psbfile/PSBData.cpp and PsbFilePlugin.cpp:432-508)
// and by the E-mote loader (krkrsdl2/src/plugins/emoteplayer/emotefile.cpp).

#include "emoteplayer/format.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace emoteplayer {
namespace format_detail {

// Bounds-checked window over the caller-owned source buffer.
struct Buffer {
    const std::uint8_t* data = nullptr;
    std::uint64_t size = 0;

    bool Available() const noexcept { return data != nullptr; }
};

// True when [offset, offset + length) is inside the buffer. Overflow-safe.
bool CheckRange(const Buffer& buffer, std::uint64_t offset, std::uint64_t length) noexcept;

// Little-endian unsigned read of 0..8 bytes. Width 0 yields zero.
Status ReadUInt(const Buffer& buffer, std::uint64_t offset, std::uint32_t width,
                std::uint64_t& out);

// IEEE-754 reads; values are kept as double like the reference loader.
Status ReadFloat32(const Buffer& buffer, std::uint64_t offset, double& out);
Status ReadFloat64(const Buffer& buffer, std::uint64_t offset, double& out);

// NUL-terminated UTF-8 string starting at offset. Unterminated input is a
// parse error: the reference loader silently stops at EOF, this reader does not.
Status ReadString(const Buffer& buffer, std::uint64_t offset, std::string& out);

// "mdf\0" + u32 uncompressed size at [4..8) + zlib stream at 8. The reference
// MDF expander is case-insensitive on the three letters and requires the NUL
// (PsbFilePlugin.cpp:1342-1381).
bool HasMdfHeader(const Buffer& buffer) noexcept;

// zlib-backed MDF expansion. Compiled only when EMOTEPLAYER_HAVE_ZLIB is
// defined; without it the function reports Unsupported. The returned ByteView
// points into `storage`, which the caller must keep alive.
Status DecompressMdf(const Buffer& buffer, std::vector<std::uint8_t>& storage, ByteView& out);

// PSB array reader: [0x0d + widthTagOffset][count LE][0x0c + entryWidth][entries].
// The count tag is ArrayN1..ArrayN8 (0x0d..0x14); the entry width tag is
// NumberN0..ArrayN8 (0x0c..0x14) and may be zero, meaning every entry is 0.
class IntTable {
public:
    Status Read(const Buffer& buffer, std::uint64_t offset, std::uint64_t max_count);

    std::uint64_t Position() const noexcept { return end_; }
    std::size_t Count() const noexcept { return static_cast<std::size_t>(count_); }
    std::uint32_t At(std::size_t index) const noexcept {
        return width_ == 0 ? 0 : values_[index];
    }

private:
    std::vector<std::uint32_t> values_;
    std::uint32_t width_ = 0;
    std::uint64_t count_ = 0;
    std::uint64_t end_ = 0;
};

} // namespace format_detail
} // namespace emoteplayer
