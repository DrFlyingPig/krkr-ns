#include "psb_details.h"

#include <cstring>

#if defined(EMOTEPLAYER_HAVE_ZLIB)
#include <zlib.h>
#endif

namespace emoteplayer {
namespace format_detail {

bool CheckRange(const Buffer& buffer, std::uint64_t offset, std::uint64_t length) noexcept {
    return offset <= buffer.size && length <= buffer.size - offset;
}

Status ReadUInt(const Buffer& buffer, std::uint64_t offset, std::uint32_t width,
                std::uint64_t& out) {
    if (width > 8) return Status::Error(Code::Parse, "PSB integer width above 8");
    if (!CheckRange(buffer, offset, width)) {
        return Status::Error(Code::Parse, "PSB field outside the buffer");
    }
    std::uint64_t value = 0;
    for (std::uint32_t i = 0; i < width; ++i) {
        value |= static_cast<std::uint64_t>(buffer.data[offset + i]) << (i * 8);
    }
    out = value;
    return Status::Success();
}

Status ReadFloat32(const Buffer& buffer, std::uint64_t offset, double& out) {
    std::uint64_t bits = 0;
    const Status status = ReadUInt(buffer, offset, 4, bits);
    if (!status.ok()) return status;
    const std::uint32_t bits32 = static_cast<std::uint32_t>(bits);
    float value = 0.0f;
    std::memcpy(&value, &bits32, sizeof(value));
    out = static_cast<double>(value);
    return Status::Success();
}

Status ReadFloat64(const Buffer& buffer, std::uint64_t offset, double& out) {
    std::uint64_t bits = 0;
    const Status status = ReadUInt(buffer, offset, 8, bits);
    if (!status.ok()) return status;
    double value = 0.0;
    std::memcpy(&value, &bits, sizeof(value));
    out = value;
    return Status::Success();
}

Status ReadString(const Buffer& buffer, std::uint64_t offset, std::string& out) {
    out.clear();
    if (!CheckRange(buffer, offset, 0)) {
        return Status::Error(Code::Parse, "PSB string offset outside the buffer");
    }
    for (std::uint64_t i = offset; i < buffer.size; ++i) {
        const std::uint8_t byte = buffer.data[i];
        if (byte == 0) return Status::Success();
        out.push_back(static_cast<char>(byte));
    }
    return Status::Error(Code::Parse, "PSB string is not NUL terminated");
}

bool HasMdfHeader(const Buffer& buffer) noexcept {
    if (buffer.size < 8) return false;
    const std::uint8_t m = static_cast<std::uint8_t>(buffer.data[0] | 0x20u);
    const std::uint8_t d = static_cast<std::uint8_t>(buffer.data[1] | 0x20u);
    const std::uint8_t f = static_cast<std::uint8_t>(buffer.data[2] | 0x20u);
    return m == 'm' && d == 'd' && f == 'f' && buffer.data[3] == 0;
}

Status IntTable::Read(const Buffer& buffer, std::uint64_t offset, std::uint64_t max_count) {
    values_.clear();
    width_ = 0;
    count_ = 0;
    end_ = 0;

    if (!CheckRange(buffer, offset, 1)) {
        return Status::Error(Code::Parse, "PSB array tag outside the buffer");
    }
    const std::uint8_t count_tag = buffer.data[offset];
    if (count_tag < 0x0d || count_tag > 0x14) {
        return Status::Error(Code::Parse, "PSB array has an invalid count tag");
    }
    const std::uint32_t count_width = static_cast<std::uint32_t>(count_tag - 0x0d) + 1;

    std::uint64_t count = 0;
    Status status = ReadUInt(buffer, offset + 1, count_width, count);
    if (!status.ok()) return status;
    std::uint64_t cursor = offset + 1 + count_width;

    if (count > max_count) {
        return Status::Error(Code::Parse, "PSB array is larger than the limit");
    }
    if (!CheckRange(buffer, cursor, 1)) {
        return Status::Error(Code::Parse, "PSB array entry tag outside the buffer");
    }
    const std::uint8_t width_tag = buffer.data[cursor];
    if (width_tag < 0x0c || width_tag > 0x14) {
        return Status::Error(Code::Parse, "PSB array has an invalid entry tag");
    }
    const std::uint32_t entry_width = static_cast<std::uint32_t>(width_tag - 0x0c);
    ++cursor;

    if (count == 0) {
        end_ = cursor;
        return Status::Success();
    }
    if (entry_width == 0) {
        // Every entry is zero. Keep the count without materialising the vector;
        // At() returns 0 for every index in that case.
        count_ = count;
        end_ = cursor;
        return Status::Success();
    }
    if (entry_width > 8) {
        return Status::Error(Code::Parse, "PSB array entries are wider than 8 bytes");
    }
    const std::uint64_t bytes = count * entry_width;
    if (!CheckRange(buffer, cursor, bytes)) {
        return Status::Error(Code::Parse, "PSB array entries outside the buffer");
    }
    values_.reserve(static_cast<std::size_t>(count));
    for (std::uint64_t i = 0; i < count; ++i) {
        std::uint64_t value = 0;
        status = ReadUInt(buffer, cursor + i * entry_width, entry_width, value);
        if (!status.ok()) return status;
        if (value > 0xffffffffu) {
            return Status::Error(Code::Parse, "PSB array entry does not fit 32 bits");
        }
        values_.push_back(static_cast<std::uint32_t>(value));
    }
    width_ = entry_width;
    count_ = count;
    end_ = cursor + bytes;
    return Status::Success();
}

Status DecompressMdf(const Buffer& buffer, std::vector<std::uint8_t>& storage, ByteView& out) {
    storage.clear();
    out = ByteView{};
#if defined(EMOTEPLAYER_HAVE_ZLIB)
    if (!HasMdfHeader(buffer)) {
        return Status::Error(Code::InvalidArgument, "buffer is not MDF wrapped");
    }
    std::uint64_t declared = 0;
    const Status status = ReadUInt(buffer, 4, 4, declared);
    if (!status.ok()) return status;
    if (declared == 0 || declared > (std::uint64_t(512) << 20)) {
        return Status::Error(Code::Parse, "MDF uncompressed size is out of range");
    }
    storage.resize(static_cast<std::size_t>(declared));
    uLongf produced = static_cast<uLongf>(storage.size());
    const int result = ::uncompress(
        reinterpret_cast<Bytef*>(storage.data()), &produced,
        reinterpret_cast<const Bytef*>(buffer.data + 8),
        static_cast<uLong>(buffer.size - 8));
    if (result != Z_OK) {
        storage.clear();
        return Status::Error(Code::Parse, "MDF zlib stream is invalid");
    }
    storage.resize(static_cast<std::size_t>(produced));
    out.data = storage.data();
    out.size = storage.size();
    return Status::Success();
#else
    (void)buffer;
    (void)storage;
    (void)out;
    return Status::Error(Code::Unsupported,
                         "MDF expansion needs EMOTEPLAYER_HAVE_ZLIB and zlib");
#endif
}

} // namespace format_detail
} // namespace emoteplayer
