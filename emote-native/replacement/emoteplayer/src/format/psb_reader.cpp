#include "emoteplayer/format.h"

#include "psb_details.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace emoteplayer {
namespace {

using format_detail::Buffer;
using format_detail::IntTable;

// PSBObjType values (krkrsdl2/src/plugins/psbfile/PSBData.h).
constexpr std::uint8_t kTypeNull = 0x01;
constexpr std::uint8_t kTypeFalse = 0x02;
constexpr std::uint8_t kTypeTrue = 0x03;
constexpr std::uint8_t kNumberFirst = 0x04;
constexpr std::uint8_t kNumberLast = 0x0c;
constexpr std::uint8_t kArrayFirst = 0x0d;
constexpr std::uint8_t kArrayLast = 0x14;
constexpr std::uint8_t kStringFirst = 0x15;
constexpr std::uint8_t kStringLast = 0x18;
constexpr std::uint8_t kResourceFirst = 0x19;
constexpr std::uint8_t kResourceLast = 0x1c;
constexpr std::uint8_t kFloat0 = 0x1d;
constexpr std::uint8_t kFloat = 0x1e;
constexpr std::uint8_t kDouble = 0x1f;
constexpr std::uint8_t kList = 0x20;
constexpr std::uint8_t kObjects = 0x21;
constexpr std::uint8_t kExtraResourceFirst = 0x22;
constexpr std::uint8_t kExtraResourceLast = 0x25;

// Reference bounds. PSBData.cpp rejects counts above INT32_MAX and the hardened
// host decoder at D:\KRKR-ns-tools\...\psb-entry-views\test.cpp caps at 1<<24;
// the tighter value is used here for both tables and value arrays. Counts also
// cannot exceed the file size, which keeps zero-width arrays from allocating.
constexpr std::uint64_t kMaxArrayEntries = 0x1000000u;
constexpr std::uint64_t kMaxNodes = std::uint64_t(1) << 20;

struct Header {
    std::uint32_t version = 0;
    std::uint32_t encrypt = 0;
    std::uint32_t offset_encrypt = 0;
    std::uint32_t offset_names = 0;
    std::uint32_t offset_strings = 0;
    std::uint32_t offset_strings_data = 0;
    std::uint32_t offset_chunk_offsets = 0;
    std::uint32_t offset_chunk_lengths = 0;
    std::uint32_t offset_chunk_data = 0;
    std::uint32_t offset_entries = 0;
    std::uint32_t offset_extra_offsets = 0;
    std::uint32_t offset_extra_lengths = 0;
    std::uint32_t offset_extra_data = 0;
};

struct Tables {
    std::vector<std::string> strings;
    std::vector<std::string> names;
    std::vector<PsbChunk> chunks;
    std::vector<PsbChunk> extra_chunks;
};

struct ParseContext {
    const Buffer* buffer = nullptr;
    const Tables* tables = nullptr;
    std::uint64_t nodes_left = kMaxNodes;
};

Status ReadOffset(const Buffer& buffer, std::uint64_t offset, std::uint32_t& out) {
    std::uint64_t value = 0;
    const Status status = format_detail::ReadUInt(buffer, offset, 4, value);
    out = static_cast<std::uint32_t>(value);
    return status;
}

Status ParseHeader(const Buffer& buffer, const PsbReadOptions& options, Header& header) {
    if (buffer.size < 40) {
        return Status::Error(Code::InvalidArgument, "PSB header is truncated");
    }
    if (buffer.data[0] != 'P' || buffer.data[1] != 'S' || buffer.data[2] != 'B' ||
        buffer.data[3] != 0) {
        return Status::Error(Code::Parse, "PSB signature missing");
    }

    std::uint64_t version = 0;
    std::uint64_t encrypt = 0;
    Status status = format_detail::ReadUInt(buffer, 4, 2, version);
    if (!status.ok()) return status;
    status = format_detail::ReadUInt(buffer, 6, 2, encrypt);
    if (!status.ok()) return status;
    header.version = static_cast<std::uint32_t>(version);
    header.encrypt = static_cast<std::uint32_t>(encrypt);

    if (header.version < 2 || header.version > 4) {
        return Status::Error(Code::Unsupported, "PSB version is not supported");
    }
    const std::uint32_t header_length = header.version == 2 ? 40u
        : header.version == 3 ? 44u : 56u;
    if (buffer.size < header_length) {
        return Status::Error(Code::InvalidArgument, "PSB header is truncated");
    }

    status = ReadOffset(buffer, 8, header.offset_encrypt);
    if (!status.ok()) return status;
    status = ReadOffset(buffer, 12, header.offset_names);
    if (!status.ok()) return status;
    status = ReadOffset(buffer, 16, header.offset_strings);
    if (!status.ok()) return status;
    status = ReadOffset(buffer, 20, header.offset_strings_data);
    if (!status.ok()) return status;
    status = ReadOffset(buffer, 24, header.offset_chunk_offsets);
    if (!status.ok()) return status;
    status = ReadOffset(buffer, 28, header.offset_chunk_lengths);
    if (!status.ok()) return status;
    status = ReadOffset(buffer, 32, header.offset_chunk_data);
    if (!status.ok()) return status;
    status = ReadOffset(buffer, 36, header.offset_entries);
    if (!status.ok()) return status;
    if (header.version >= 3) {
        std::uint32_t checksum = 0;
        status = ReadOffset(buffer, 40, checksum);
        if (!status.ok()) return status;
    }
    if (header.version >= 4) {
        status = ReadOffset(buffer, 44, header.offset_extra_offsets);
        if (!status.ok()) return status;
        status = ReadOffset(buffer, 48, header.offset_extra_lengths);
        if (!status.ok()) return status;
        status = ReadOffset(buffer, 52, header.offset_extra_data);
        if (!status.ok()) return status;
    }

    // Same signal emotefile.cpp:1746 uses: a seed is present or the encryption
    // offset no longer points at the names section, which is the plaintext
    // layout for v2+. Both mean the payload is ciphered; this reader has no
    // cipher implementation yet.
    if (options.cipher != nullptr) {
        return Status::Error(Code::Unsupported, "PSB cipher profiles are not implemented");
    }
    if (header.version >= 2 && header.offset_encrypt != 0 && header.offset_names != 0 &&
        header.offset_encrypt != header.offset_names) {
        return Status::Error(Code::Unsupported, "PSB is ciphered; EMote cipher is not implemented");
    }
    return Status::Success();
}

// Some script callbacks prepare the original PSB header through byte 43
// even on v4. The old reader skipped unavailable extra chunks. Only recover
// the two physically present, empty tables and keep normal range checks for
// every resource, including any unexpected reference to an extra chunk.
void ResolveEmptyExtraTables(const Buffer& buffer, ByteView before, Header& h) {
    if (before.size != 56 || !before.data || h.version != 4 || h.encrypt != 1 ||
        h.offset_extra_offsets <= buffer.size || h.offset_extra_lengths <= buffer.size ||
        h.offset_extra_data <= buffer.size) return;
    // ParseHeader has already checked the current v4 signature and length.
    if (std::memcmp(before.data, buffer.data, 8) != 0 ||
        std::memcmp(before.data + 8, buffer.data + 8, 32) == 0 ||
        std::memcmp(before.data + 44, buffer.data + 44, 12) != 0) return;

    constexpr std::uint8_t empty_tables[] = {0x0d, 0, 0x0d, 0x0d, 0, 0x0d};
    const auto offsets = h.offset_chunk_offsets;
    if (h.offset_encrypt != 56 || h.offset_names != 56 ||
        h.offset_entries <= h.offset_names || h.offset_strings <= h.offset_entries ||
        h.offset_strings_data <= h.offset_strings ||
        offsets <= std::uint64_t(h.offset_strings_data) + sizeof(empty_tables) ||
        h.offset_chunk_lengths <= offsets || h.offset_chunk_data <= h.offset_chunk_lengths ||
        h.offset_chunk_data >= buffer.size || buffer.data[h.offset_entries] != kObjects ||
        std::memcmp(buffer.data + offsets - sizeof(empty_tables), empty_tables, sizeof(empty_tables)) != 0)
        return;

    h.offset_extra_offsets = offsets - 6;
    h.offset_extra_lengths = offsets - 3;
    h.offset_extra_data = offsets;
}

Status VerifyHeaderOffsets(const Buffer& buffer, const Header& header) {
    const std::uint32_t offsets[] = {
        header.offset_names,
        header.offset_strings,
        header.offset_strings_data,
        header.offset_chunk_offsets,
        header.offset_chunk_lengths,
        header.offset_chunk_data,
        header.offset_extra_offsets,
        header.offset_extra_lengths,
        header.offset_extra_data,
    };
    for (const std::uint32_t offset : offsets) {
        if (offset != 0 && offset > buffer.size) {
            return Status::Error(Code::Parse, "PSB header offset is outside the buffer");
        }
    }
    if (header.offset_entries == 0 || header.offset_entries >= buffer.size) {
        return Status::Error(Code::Parse, "PSB entry tree offset is invalid");
    }
    return Status::Success();
}

std::uint64_t TableLimit(const Buffer& buffer) {
    return std::min<std::uint64_t>(kMaxArrayEntries, buffer.size);
}

Status DecodeName(const IntTable& charset, const IntTable& names_data, std::uint32_t index,
                  std::string& out) {
    if (index >= names_data.Count()) {
        return Status::Error(Code::Parse, "PSB name index is outside the names table");
    }
    out.clear();
    std::uint32_t chr = names_data.At(index);
    const std::uint64_t guard = names_data.Count();
    for (std::uint64_t step = 0; chr != 0; ++step) {
        if (step >= guard || chr >= names_data.Count()) {
            return Status::Error(Code::Parse, "PSB name tree is malformed");
        }
        const std::uint32_t code = names_data.At(chr);
        if (code >= charset.Count()) {
            return Status::Error(Code::Parse, "PSB name tree points outside the charset");
        }
        const std::uint32_t delta = charset.At(code);
        if (chr < delta || chr - delta > 0xffu) {
            return Status::Error(Code::Parse, "PSB name byte is outside the charset");
        }
        out.push_back(static_cast<char>(chr - delta));
        chr = code;
    }
    std::reverse(out.begin(), out.end());
    return Status::Success();
}

Status LoadNames(const Buffer& buffer, const Header& header, Tables& tables) {
    if (header.offset_names == 0) return Status::Success();
    const std::uint64_t limit = TableLimit(buffer);

    IntTable charset;
    Status status = charset.Read(buffer, header.offset_names, limit);
    if (!status.ok()) return status;
    IntTable names_data;
    status = names_data.Read(buffer, charset.Position(), limit);
    if (!status.ok()) return status;
    IntTable name_indexes;
    status = name_indexes.Read(buffer, names_data.Position(), limit);
    if (!status.ok()) return status;

    tables.names.reserve(name_indexes.Count());
    for (std::size_t i = 0; i < name_indexes.Count(); ++i) {
        std::string name;
        status = DecodeName(charset, names_data, name_indexes.At(i), name);
        if (!status.ok()) return status;
        tables.names.push_back(std::move(name));
    }
    return Status::Success();
}

Status LoadStrings(const Buffer& buffer, const Header& header, Tables& tables) {
    if (header.offset_strings == 0) return Status::Success();
    IntTable offsets;
    Status status = offsets.Read(buffer, header.offset_strings, TableLimit(buffer));
    if (!status.ok()) return status;
    if (offsets.Count() == 0) return Status::Success();
    if (header.offset_strings_data == 0 || header.offset_strings_data >= buffer.size) {
        return Status::Error(Code::Parse, "PSB string data section is invalid");
    }
    tables.strings.reserve(offsets.Count());
    for (std::size_t i = 0; i < offsets.Count(); ++i) {
        std::string text;
        status = format_detail::ReadString(
            buffer, static_cast<std::uint64_t>(header.offset_strings_data) + offsets.At(i), text);
        if (!status.ok()) return status;
        tables.strings.push_back(std::move(text));
    }
    return Status::Success();
}

Status LoadChunks(const Buffer& buffer, std::uint32_t offset_table, std::uint32_t length_table,
                  std::uint32_t data_offset, bool extra, std::vector<PsbChunk>& chunks) {
    if (offset_table == 0 && length_table == 0) return Status::Success();
    if (offset_table == 0 || length_table == 0) {
        return Status::Error(Code::Parse, "PSB chunk tables are incomplete");
    }
    IntTable offsets;
    Status status = offsets.Read(buffer, offset_table, TableLimit(buffer));
    if (!status.ok()) return status;
    IntTable lengths;
    status = lengths.Read(buffer, length_table, TableLimit(buffer));
    if (!status.ok()) return status;
    if (offsets.Count() != lengths.Count()) {
        return Status::Error(Code::Parse, "PSB chunk tables do not match");
    }
    if (offsets.Count() == 0) return Status::Success();
    if (data_offset == 0 || data_offset >= buffer.size) {
        return Status::Error(Code::Parse, "PSB chunk data section is invalid");
    }
    chunks.reserve(offsets.Count());
    for (std::size_t i = 0; i < offsets.Count(); ++i) {
        const std::uint64_t begin =
            static_cast<std::uint64_t>(data_offset) + offsets.At(i);
        const std::uint64_t length = lengths.At(i);
        if (!format_detail::CheckRange(buffer, begin, length)) {
            return Status::Error(Code::Parse, "PSB chunk points outside the buffer");
        }
        PsbChunk chunk;
        chunk.index = static_cast<std::uint32_t>(i);
        chunk.offset = begin;
        chunk.length = length;
        chunk.extra = extra;
        chunks.push_back(chunk);
    }
    return Status::Success();
}

Status LoadTables(const Buffer& buffer, const Header& header, Tables& tables) {
    Status status = LoadNames(buffer, header, tables);
    if (!status.ok()) return status;
    status = LoadStrings(buffer, header, tables);
    if (!status.ok()) return status;
    status = LoadChunks(buffer, header.offset_chunk_offsets, header.offset_chunk_lengths,
                        header.offset_chunk_data, false, tables.chunks);
    if (!status.ok()) return status;
    status = LoadChunks(buffer, header.offset_extra_offsets, header.offset_extra_lengths,
                        header.offset_extra_data, true, tables.extra_chunks);
    if (!status.ok()) return status;
    return Status::Success();
}

Status ParseValue(ParseContext& context, std::uint64_t offset, std::size_t depth,
                  PsbValue& out);

Status ParseNumber(const Buffer& buffer, std::uint8_t tag, std::uint64_t offset, PsbValue& out) {
    const std::uint32_t width = static_cast<std::uint32_t>(tag - kNumberFirst);
    if (width == 0) {
        out.type = PsbType::Int;
        out.integer = 0;
        return Status::Success();
    }
    std::uint64_t value = 0;
    const Status status = format_detail::ReadUInt(buffer, offset + 1, width, value);
    if (!status.ok()) return status;
    if (width < 8 && (value & (std::uint64_t(1) << (width * 8 - 1))) != 0) {
        value |= (~std::uint64_t(0)) << (width * 8);
    }
    out.type = PsbType::Int;
    out.integer = static_cast<std::int64_t>(value);
    return Status::Success();
}

Status ParseStringValue(ParseContext& context, std::uint8_t tag, std::uint64_t offset,
                        PsbValue& out) {
    const std::uint32_t width = static_cast<std::uint32_t>(tag - kStringFirst) + 1;
    std::uint64_t index = 0;
    Status status = format_detail::ReadUInt(*context.buffer, offset + 1, width, index);
    if (!status.ok()) return status;
    if (index >= context.tables->strings.size()) {
        return Status::Error(Code::Parse, "PSB string index is outside the string table");
    }
    out.type = PsbType::String;
    out.text = context.tables->strings[static_cast<std::size_t>(index)];
    return Status::Success();
}

Status ParseResourceValue(ParseContext& context, std::uint8_t tag, std::uint64_t offset,
                          PsbValue& out) {
    const bool extra = tag >= kExtraResourceFirst;
    const std::uint32_t base = extra ? 0x21u : 0x18u;
    const std::uint32_t width = static_cast<std::uint32_t>(tag) - base;
    std::uint64_t index = 0;
    const Status status = format_detail::ReadUInt(*context.buffer, offset + 1, width, index);
    if (!status.ok()) return status;

    const std::vector<PsbChunk>& chunks =
        extra ? context.tables->extra_chunks : context.tables->chunks;
    if (index >= chunks.size()) {
        return Status::Error(Code::Parse, "PSB resource index is outside the chunk tables");
    }
    const PsbChunk& chunk = chunks[static_cast<std::size_t>(index)];
    out.type = PsbType::Resource;
    out.resource.data =
        chunk.length == 0 ? nullptr : context.buffer->data + chunk.offset;
    out.resource.size = static_cast<std::size_t>(chunk.length);
    return Status::Success();
}

Status ParseValue(ParseContext& context, std::uint64_t offset, std::size_t depth,
                  PsbValue& out) {
    const Buffer& buffer = *context.buffer;
    if (depth > PsbReader::kMaxDepth) {
        return Status::Error(Code::Parse, "PSB tree is deeper than the limit");
    }
    if (!format_detail::CheckRange(buffer, offset, 1)) {
        return Status::Error(Code::Parse, "PSB value offset is outside the buffer");
    }
    if (context.nodes_left == 0) {
        return Status::Error(Code::Parse, "PSB node budget exceeded");
    }
    --context.nodes_left;

    const std::uint8_t tag = buffer.data[offset];
    out = PsbValue();

    if (tag == 0x00 || tag == kTypeNull) return Status::Success();
    if (tag == kTypeFalse || tag == kTypeTrue) {
        out.type = PsbType::Bool;
        out.boolean = tag == kTypeTrue;
        return Status::Success();
    }
    if (tag >= kNumberFirst && tag <= kNumberLast) {
        return ParseNumber(buffer, tag, offset, out);
    }
    if (tag >= kArrayFirst && tag <= kArrayLast) {
        // ArrayN carries raw numbers, not nested values. Reference:
        // PsbFilePlugin.cpp:802-836 and emotefile.cpp:2018-2041.
        IntTable values;
        Status status = values.Read(buffer, offset, TableLimit(buffer));
        if (!status.ok()) return status;
        if (values.Count() > context.nodes_left) {
            return Status::Error(Code::Parse, "PSB node budget exceeded");
        }
        context.nodes_left -= values.Count();
        out.type = PsbType::Array;
        out.array.reserve(values.Count());
        for (std::size_t i = 0; i < values.Count(); ++i) {
            PsbValue element;
            element.type = PsbType::Int;
            element.integer = static_cast<std::int64_t>(values.At(i));
            out.array.push_back(std::move(element));
        }
        return Status::Success();
    }
    if (tag >= kStringFirst && tag <= kStringLast) {
        return ParseStringValue(context, tag, offset, out);
    }
    if ((tag >= kResourceFirst && tag <= kResourceLast) ||
        (tag >= kExtraResourceFirst && tag <= kExtraResourceLast)) {
        return ParseResourceValue(context, tag, offset, out);
    }
    if (tag == kFloat0) {
        out.type = PsbType::Float;
        out.number = 0.0;
        return Status::Success();
    }
    if (tag == kFloat) {
        Status status = format_detail::ReadFloat32(buffer, offset + 1, out.number);
        if (!status.ok()) return status;
        out.type = PsbType::Float;
        return Status::Success();
    }
    if (tag == kDouble) {
        Status status = format_detail::ReadFloat64(buffer, offset + 1, out.number);
        if (!status.ok()) return status;
        out.type = PsbType::Float;
        return Status::Success();
    }
    if (tag == kList) {
        IntTable offsets;
        Status status = offsets.Read(buffer, offset + 1, TableLimit(buffer));
        if (!status.ok()) return status;
        const std::uint64_t base = offsets.Position();
        out.type = PsbType::Array;
        out.array.reserve(offsets.Count());
        for (std::size_t i = 0; i < offsets.Count(); ++i) {
            const std::uint64_t child = base + offsets.At(i);
            PsbValue element;
            status = ParseValue(context, child, depth + 1, element);
            if (!status.ok()) return status;
            out.array.push_back(std::move(element));
        }
        return Status::Success();
    }
    if (tag == kObjects) {
        IntTable name_indexes;
        Status status = name_indexes.Read(buffer, offset + 1, TableLimit(buffer));
        if (!status.ok()) return status;
        IntTable offsets;
        status = offsets.Read(buffer, name_indexes.Position(), TableLimit(buffer));
        if (!status.ok()) return status;
        if (name_indexes.Count() != offsets.Count()) {
            return Status::Error(Code::Parse, "PSB dictionary tables do not match");
        }
        const std::uint64_t base = offsets.Position();
        out.type = PsbType::Dict;
        out.dict.reserve(name_indexes.Count());
        for (std::size_t i = 0; i < name_indexes.Count(); ++i) {
            const std::uint32_t name_index = name_indexes.At(i);
            if (name_index >= context.tables->names.size()) {
                return Status::Error(Code::Parse,
                                     "PSB dictionary name is outside the names table");
            }
            PsbValue value;
            status = ParseValue(context, base + offsets.At(i), depth + 1, value);
            if (!status.ok()) return status;
            const std::string& key = context.tables->names[name_index];
            bool replaced = false;
            for (auto& entry : out.dict) {
                if (entry.first == key) {
                    entry.second = std::move(value);
                    replaced = true;
                    break;
                }
            }
            if (!replaced) out.dict.emplace_back(key, std::move(value));
        }
        return Status::Success();
    }
    return Status::Error(Code::Parse, "PSB value has an unknown type tag");
}

} // namespace

Result<PsbDocument> PsbReader::Parse(const ByteSource& source, const PsbReadOptions& options) {
    const Result<std::uint64_t> size = source.Size();
    if (!size.ok()) {
        return Result<PsbDocument>::Error(size.status.code, size.status.message);
    }
    if (size.value == 0) {
        return Result<PsbDocument>::Error(Code::InvalidArgument, "PSB source is empty");
    }
    if (size.value > MemoryByteSource::kMaxBytes) {
        return Result<PsbDocument>::Error(
            Code::Unsupported, "PSB larger than 1 GiB is not supported");
    }
    const Result<ByteView> view = source.View(0, size.value);
    if (!view.ok()) {
        return Result<PsbDocument>::Error(view.status.code, view.status.message);
    }
    if (view.value.size != size.value) {
        return Result<PsbDocument>::Error(Code::Io, "PSB source returned a short view");
    }

    const Buffer buffer{view.value.data, size.value};
    if (!buffer.Available()) {
        return Result<PsbDocument>::Error(Code::InvalidArgument, "PSB source has no data");
    }
    if (format_detail::HasMdfHeader(buffer)) {
        return Result<PsbDocument>::Error(
            Code::Unsupported, "PSB is MDF wrapped; expand it with format_detail::DecompressMdf");
    }

    Header header;
    Status status = ParseHeader(buffer, options, header);
    if (!status.ok()) return Result<PsbDocument>::Error(status.code, status.message);
    if (options.verify_structure) {
        ResolveEmptyExtraTables(buffer, options.header_before_callback, header);
        status = VerifyHeaderOffsets(buffer, header);
        if (!status.ok()) return Result<PsbDocument>::Error(status.code, status.message);
    }

    Tables tables;
    status = LoadTables(buffer, header, tables);
    if (!status.ok()) return Result<PsbDocument>::Error(status.code, status.message);

    PsbDocument document;
    document.version = header.version;
    document.encrypt = static_cast<std::uint16_t>(header.encrypt);
    document.encrypt_offset = header.offset_encrypt;

    ParseContext context;
    context.buffer = &buffer;
    context.tables = &tables;
    status = ParseValue(context, header.offset_entries, 0, document.root);
    if (!status.ok()) return Result<PsbDocument>::Error(status.code, status.message);

    document.chunks.reserve(tables.chunks.size() + tables.extra_chunks.size());
    document.chunks.insert(document.chunks.end(), tables.chunks.begin(), tables.chunks.end());
    document.chunks.insert(document.chunks.end(), tables.extra_chunks.begin(),
                           tables.extra_chunks.end());
    return Result<PsbDocument>::Success(std::move(document));
}

} // namespace emoteplayer
