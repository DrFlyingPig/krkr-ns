#pragma once

#include "emoteplayer/status.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace emoteplayer {

struct ByteView {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;

    constexpr bool empty() const noexcept { return data == nullptr || size == 0; }
};

class ByteSource {
public:
    virtual ~ByteSource() = default;
    virtual Result<std::uint64_t> Size() const = 0;
    virtual Result<ByteView> View(std::uint64_t offset, std::uint64_t size) const = 0;

    Status Read(std::uint64_t offset, void* dst, std::size_t size) const {
        const Result<ByteView> view = View(offset, size);
        if (!view.ok()) return view.status;
        if (view.value.size != size) return Status::Error(Code::Io, "short read");
        std::memcpy(dst, view.value.data, size);
        return Status::Success();
    }
};

// Read-only view over a contiguous buffer owned by the caller. The buffer must
// outlive the source; PsbReader keeps ByteView handles into it inside the
// returned document, so the lifetime rules are the same as any ByteSource.
class MemoryByteSource final : public ByteSource {
public:
    // 1 GiB cap. A bigger PSB is rejected instead of being truncated by the
    // size_t cast on 32-bit targets such as the Switch.
    static constexpr std::uint64_t kMaxBytes = std::uint64_t(1) << 30;

    MemoryByteSource() noexcept = default;
    MemoryByteSource(const std::uint8_t* data, std::size_t size) noexcept
        : data_(data), size_(data != nullptr ? size : 0) {}
    MemoryByteSource(ByteView view) noexcept : MemoryByteSource(view.data, view.size) {}

    Result<std::uint64_t> Size() const override { return Result<std::uint64_t>::Success(size_); }

    Result<ByteView> View(std::uint64_t offset, std::uint64_t size) const override {
        if (offset > size_ || size > size_ - offset) {
            return Result<ByteView>::Error(Code::InvalidArgument, "view out of range");
        }
        if (size > kMaxBytes) {
            return Result<ByteView>::Error(Code::InvalidArgument, "view size exceeds limit");
        }
        ByteView view;
        view.data = offset == 0 ? data_ : data_ + static_cast<std::size_t>(offset);
        view.size = static_cast<std::size_t>(size);
        return Result<ByteView>::Success(view);
    }

private:
    const std::uint8_t* data_ = nullptr;
    std::uint64_t size_ = 0;
};

enum class PsbType : std::uint8_t {
    Null = 0,
    Bool,
    Int,
    Float,
    String,
    Array,
    Dict,
    Resource,
};

struct PsbValue {
    PsbType type = PsbType::Null;
    bool boolean = false;
    std::int64_t integer = 0;
    double number = 0.0;
    std::string text;
    ByteView resource;
    std::vector<PsbValue> array;
    std::vector<std::pair<std::string, PsbValue>> dict;

    bool IsNull() const noexcept { return type == PsbType::Null; }
    bool IsNumber() const noexcept { return type == PsbType::Int || type == PsbType::Float; }

    double AsNumber() const noexcept {
        return type == PsbType::Int ? static_cast<double>(integer) : number;
    }

    const PsbValue* Find(const std::string& key) const noexcept {
        for (const auto& entry : dict) {
            if (entry.first == key) return &entry.second;
        }
        return nullptr;
    }
};

struct CipherProfile {
    std::string name;
    std::uint32_t seed = 0;
    std::uint8_t key[16] = {};
    std::uint32_t key_size = 0;
};

// One entry of the PSB chunk index. Offsets are absolute in the file and point
// into the chunk data section; both are already validated against the source.
struct PsbChunk {
    std::uint32_t index = 0;
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
    bool extra = false;
};

struct PsbDocument {
    PsbValue root;
    std::uint32_t version = 0;
    // Raw header fields. Non-zero EncryptOffset means the reference decoder
    // applies the EMote cipher; PsbReader rejects those files until the
    // algorithm is confirmed (see emote-native/notes/format.md).
    std::uint16_t encrypt = 0;
    std::uint32_t encrypt_offset = 0;
    std::vector<PsbChunk> chunks;
};

struct PsbReadOptions {
    const CipherProfile* cipher = nullptr;
    bool verify_structure = true;
    // Borrowed for Parse only. Supplied by the host after a successful
    // application callback, empty for normal file and memory reads.
    ByteView header_before_callback;
};

class PsbReader {
public:
    // Hard recursion limit for the object tree. The reference decoder rejects
    // depth > 256 (PsbFilePlugin.cpp:781); the same value is used here.
    static constexpr std::size_t kMaxDepth = 256;

    static Result<PsbDocument> Parse(const ByteSource& source,
                                     const PsbReadOptions& options = PsbReadOptions());
};

} // namespace emoteplayer
