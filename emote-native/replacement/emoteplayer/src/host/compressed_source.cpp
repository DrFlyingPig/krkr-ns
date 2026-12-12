#include "compressed_source.h"
#include "../format/psb_details.h"

#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

#if defined(EMOTEPLAYER_HAVE_ZLIB)
#include <zlib.h>
#endif

namespace emoteplayer {
namespace host {
namespace {

constexpr std::size_t kMaxExpandedBytes = 256u * 1024u * 1024u;

bool ReadU32(const std::vector<std::uint8_t>& bytes, std::size_t& pos, std::uint32_t& value) {
    if (pos + 4 > bytes.size()) return false;
    value = static_cast<std::uint32_t>(bytes[pos]) | (static_cast<std::uint32_t>(bytes[pos + 1]) << 8) |
            (static_cast<std::uint32_t>(bytes[pos + 2]) << 16) |
            (static_cast<std::uint32_t>(bytes[pos + 3]) << 24);
    pos += 4;
    return true;
}

bool ReadU64(const std::vector<std::uint8_t>& bytes, std::size_t& pos, std::uint64_t& value) {
    if (pos + 8 > bytes.size()) return false;
    value = 0;
    for (int i = 0; i < 8; ++i) value |= static_cast<std::uint64_t>(bytes[pos + i]) << (8 * i);
    pos += 8;
    return true;
}

// LZ4 block format (not the frame): sequences of literal runs and
// back-references. The output buffer is the history window, so match copies
// may overlap their own destination.
bool DecompressLz4Block(const std::uint8_t* block, std::size_t block_size, std::vector<std::uint8_t>& out) {
    if (block == nullptr || block_size == 0) return false;
    std::size_t src = 0;
    while (src < block_size) {
        const std::uint8_t token = block[src++];
        std::size_t literal = token >> 4;
        if (literal == 15) {
            for (;;) {
                if (src >= block_size) return false;
                const std::uint8_t add = block[src++];
                if (literal > kMaxExpandedBytes - add) return false;
                literal += add;
                if (add != 255) break;
            }
        }
        if (literal > block_size - src) return false;
        if (literal > kMaxExpandedBytes - out.size()) return false;
        out.insert(out.end(), block + src, block + src + literal);
        src += literal;
        if (src == block_size) break;

        if (block_size - src < 2) return false;
        const std::uint32_t offset =
            static_cast<std::uint32_t>(block[src]) | (static_cast<std::uint32_t>(block[src + 1]) << 8);
        src += 2;
        if (offset == 0 || offset > out.size()) return false;

        std::size_t match = token & 0x0F;
        if (match == 15) {
            for (;;) {
                if (src >= block_size) return false;
                const std::uint8_t add = block[src++];
                if (match > kMaxExpandedBytes - add) return false;
                match += add;
                if (add != 255) break;
            }
        }
        match += 4;
        if (match > kMaxExpandedBytes - out.size()) return false;
        const std::size_t from = out.size() - offset;
        for (std::size_t i = 0; i < match; ++i) out.push_back(out[from + i]);
    }
    return true;
}

Result<std::vector<std::uint8_t>> ExpandLzfs(const std::vector<std::uint8_t>& bytes) {
    using ResultT = Result<std::vector<std::uint8_t>>;
    if (bytes.size() < 7) return ResultT::Error(Code::Parse, "lzfs header is truncated");

    std::size_t pos = 4; // 04 22 4d 18, then a standard LZ4 frame
    const std::uint8_t flags = bytes[pos++];
    if ((flags >> 6) != 1) return ResultT::Error(Code::Parse, "lzfs LZ4 frame version is not 1");
    const bool has_block_checksum = (flags & 0x10) != 0;
    const bool has_content_size = (flags & 0x08) != 0;
    const bool has_content_checksum = (flags & 0x04) != 0;
    const bool has_dictionary = (flags & 0x01) != 0;

    if (pos >= bytes.size()) return ResultT::Error(Code::Parse, "lzfs block descriptor is truncated");
    const std::uint8_t descriptor = bytes[pos++];
    std::size_t max_block = 0;
    switch ((descriptor >> 4) & 0x07) {
        case 4: max_block = 64u * 1024u; break;
        case 5: max_block = 256u * 1024u; break;
        case 6: max_block = 1024u * 1024u; break;
        case 7: max_block = 4096u * 1024u; break;
        default: return ResultT::Error(Code::Parse, "lzfs block size code is invalid");
    }

    std::uint64_t declared_size = 0;
    if (has_content_size && !ReadU64(bytes, pos, declared_size)) {
        return ResultT::Error(Code::Parse, "lzfs content size is truncated");
    }
    if (declared_size > kMaxExpandedBytes) {
        return ResultT::Error(Code::Parse, "lzfs content size exceeds the limit");
    }
    if (has_dictionary) {
        std::uint32_t dict = 0;
        if (!ReadU32(bytes, pos, dict)) return ResultT::Error(Code::Parse, "lzfs dictionary id is truncated");
    }
    if (pos >= bytes.size()) return ResultT::Error(Code::Parse, "lzfs header checksum is truncated");
    ++pos; // descriptor checksum; the frame parser does not need its value

    std::vector<std::uint8_t> out;
    out.reserve(declared_size != 0 ? static_cast<std::size_t>(declared_size) : 64u * 1024u);
    for (;;) {
        if (bytes.size() - pos < 4) return ResultT::Error(Code::Parse, "lzfs block length is truncated");
        const std::uint32_t raw_size = static_cast<std::uint32_t>(bytes[pos]) |
                                       (static_cast<std::uint32_t>(bytes[pos + 1]) << 8) |
                                       (static_cast<std::uint32_t>(bytes[pos + 2]) << 16) |
                                       (static_cast<std::uint32_t>(bytes[pos + 3]) << 24);
        pos += 4;
        if (raw_size == 0) break;
        const bool uncompressed = (raw_size & 0x80000000u) != 0;
        const std::size_t block_size = raw_size & 0x7FFFFFFFu;
        if (block_size == 0 || block_size > max_block || block_size > bytes.size() - pos) {
            return ResultT::Error(Code::Parse, "lzfs block exceeds its declared size");
        }
        if (uncompressed) {
            if (block_size > kMaxExpandedBytes - out.size()) {
                return ResultT::Error(Code::Parse, "lzfs output exceeds the limit");
            }
            out.insert(out.end(), bytes.begin() + static_cast<std::ptrdiff_t>(pos),
                       bytes.begin() + static_cast<std::ptrdiff_t>(pos + block_size));
        } else if (!DecompressLz4Block(bytes.data() + pos, block_size, out)) {
            return ResultT::Error(Code::Parse, "lzfs LZ4 block did not decompress");
        }
        pos += block_size;
        if (has_block_checksum) {
            if (bytes.size() - pos < 4) return ResultT::Error(Code::Parse, "lzfs block checksum is truncated");
            pos += 4;
        }
    }
    if (has_content_checksum) {
        if (bytes.size() - pos < 4) return ResultT::Error(Code::Parse, "lzfs content checksum is truncated");
        pos += 4;
    }
    if (declared_size != 0 && out.size() != declared_size) {
        return ResultT::Error(Code::Parse, "lzfs content size does not match the header");
    }
    return ResultT::Success(std::move(out));
}

} // namespace

Result<std::vector<std::uint8_t>> ExpandCompressed(std::vector<std::uint8_t> bytes) {
    using ResultT = Result<std::vector<std::uint8_t>>;
    if (bytes.size() >= 3 && bytes.size() < 8 && std::memcmp(bytes.data(), "MDF", 3) == 0) {
        return ResultT::Error(Code::Parse, "MDF header is truncated");
    }
    if (format_detail::HasMdfHeader({bytes.data(), bytes.size()})) {
#if defined(EMOTEPLAYER_HAVE_ZLIB)
        const std::uint32_t expected = static_cast<std::uint32_t>(bytes[4]) |
                                       (static_cast<std::uint32_t>(bytes[5]) << 8) |
                                       (static_cast<std::uint32_t>(bytes[6]) << 16) |
                                       (static_cast<std::uint32_t>(bytes[7]) << 24);
        if (expected == 0 || expected > kMaxExpandedBytes) {
            return ResultT::Error(Code::Parse, "MDF uncompressed size is invalid");
        }
        std::vector<std::uint8_t> out(expected);
        uLongf size = expected;
        const int rc = uncompress(out.data(), &size, bytes.data() + 8,
                                  static_cast<uLong>(bytes.size() - 8));
        if (rc != Z_OK || size != expected) {
            return ResultT::Error(Code::Parse, "MDF zlib payload did not decompress");
        }
        return ResultT::Success(std::move(out));
#else
        return ResultT::Error(Code::Unsupported,
                              "MDF payload requires zlib support in this build");
#endif
    }

    const std::uint8_t lzfs[4] = {0x04, 0x22, 0x4d, 0x18};
    if (bytes.size() >= 4 && std::memcmp(bytes.data(), lzfs, 4) == 0) {
        return ExpandLzfs(bytes);
    }

    return ResultT::Success(std::move(bytes));
}

} // namespace host
} // namespace emoteplayer
