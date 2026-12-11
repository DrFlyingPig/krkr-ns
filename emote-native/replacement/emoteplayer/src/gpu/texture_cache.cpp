#include "texture_cache.h"

#include <cstring>

namespace emoteplayer {
namespace gpu {

namespace {

bool TightPitch(int width, std::size_t* out) noexcept {
    if (width <= 0) return false;
    *out = std::size_t(width) * 4u;
    return true;
}

bool PixelBytes(int width, int height, std::size_t* out) noexcept {
    if (width <= 0 || height <= 0) return false;
    const std::size_t w = std::size_t(width);
    const std::size_t h = std::size_t(height);
    if (w > (static_cast<std::size_t>(-1) / 4u) / h) return false;
    *out = w * h * 4u;
    return true;
}

} // namespace

TextureCache::TextureCache(const GlApi& gl, std::size_t byte_limit)
    : gl_(gl), byte_limit_(byte_limit) {}

TextureCache::~TextureCache() { ReleaseAll(); }

TextureCache::Entry* TextureCache::Find(std::uint32_t source_id) noexcept {
    for (Entry& entry : entries_) {
        if (entry.source_id == source_id) return &entry;
    }
    return nullptr;
}

const TextureCache::Entry* TextureCache::Find(std::uint32_t source_id) const noexcept {
    for (const Entry& entry : entries_) {
        if (entry.source_id == source_id) return &entry;
    }
    return nullptr;
}

std::size_t TextureCache::FindIndex(std::uint32_t source_id) const noexcept {
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        if (entries_[i].source_id == source_id) return i;
    }
    return entries_.size();
}

bool TextureCache::Contains(std::uint32_t source_id) const noexcept { return Find(source_id) != nullptr; }

std::uint32_t TextureCache::CreateTexture(const std::uint8_t* pixels, int width, int height) noexcept {
    std::uint32_t texture = 0;
    gl_.GenTextures(1, &texture);
    if (texture == 0) return 0;
    gl_.BindTexture(GL_TEXTURE_2D, texture);
    gl_.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    gl_.TexImage2D(GL_TEXTURE_2D, 0, static_cast<GlInt>(GL_RGBA), width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, static_cast<GlInt>(GL_CLAMP_TO_EDGE));
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, static_cast<GlInt>(GL_CLAMP_TO_EDGE));
    // No mip chain: the atlas is sampled at 1:1 or magnified on a 720p target,
    // and a chain would cost 33 % more resident bytes for no visible gain. The
    // min filter therefore stays GL_LINEAR; GL_LINEAR_MIPMAP_* without a chain
    // reads black.
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, static_cast<GlInt>(GL_LINEAR));
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, static_cast<GlInt>(GL_LINEAR));
    return texture;
}

void TextureCache::DestroyAt(std::size_t index, bool eviction) noexcept {
    if (index >= entries_.size()) return;
    Entry& entry = entries_[index];
    if (entry.texture != 0) gl_.DeleteTextures(1, &entry.texture);
    bytes_ -= entry.bytes;
    if (eviction) {
        stats_.evictions += 1;
        stats_.evicted_bytes += entry.bytes;
    }
    entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(index));
}

bool TextureCache::MakeRoom(std::size_t incoming, std::uint32_t keep) noexcept {
    while (bytes_ + incoming > byte_limit_) {
        std::size_t victim = entries_.size();
        std::uint64_t oldest = 0;
        for (std::size_t i = 0; i < entries_.size(); ++i) {
            if (entries_[i].source_id == keep) continue;
            if (victim == entries_.size() || entries_[i].last_use < oldest) {
                victim = i;
                oldest = entries_[i].last_use;
            }
        }
        if (victim == entries_.size()) return false;
        DestroyAt(victim, true);
    }
    return true;
}

Status TextureCache::RepackRows(int width, int height, const std::uint8_t* pixels, std::size_t pitch_bytes,
                                const std::uint8_t** out_tight) {
    std::size_t tight = 0;
    if (!TightPitch(width, &tight)) return Status::Error(Code::InvalidArgument, "texture width");
    if (pitch_bytes == tight) {
        *out_tight = pixels;
        return Status::Success();
    }
    std::size_t bytes = 0;
    if (!PixelBytes(width, height, &bytes)) return Status::Error(Code::InvalidArgument, "texture size");
    scratch_.resize(bytes);
    for (int y = 0; y < height; ++y) {
        std::memcpy(scratch_.data() + std::size_t(y) * tight, pixels + std::size_t(y) * pitch_bytes, tight);
    }
    *out_tight = scratch_.data();
    return Status::Success();
}

Status TextureCache::UploadRgba8(std::uint32_t source_id, int width, int height, const std::uint8_t* pixels,
                                 std::size_t pitch_bytes) {
    if (frame_open_) return Status::Error(Code::State, "texture upload during an open frame");
    if (source_id == 0) return Status::Error(Code::InvalidArgument, "texture source id");
    if (width <= 0 || height <= 0) return Status::Error(Code::InvalidArgument, "texture size");
    if (pixels == nullptr) return Status::Error(Code::InvalidArgument, "texture pixels");
    std::size_t tight = 0;
    if (!TightPitch(width, &tight)) return Status::Error(Code::InvalidArgument, "texture width");
    if (pitch_bytes < tight) return Status::Error(Code::InvalidArgument, "texture pitch");
    std::size_t bytes = 0;
    if (!PixelBytes(width, height, &bytes)) return Status::Error(Code::InvalidArgument, "texture size");
    if (bytes > byte_limit_) return Status::Error(Code::OutOfMemory, "texture larger than the cache budget");

    const std::uint8_t* tight_pixels = nullptr;
    Status repack = RepackRows(width, height, pixels, pitch_bytes, &tight_pixels);
    if (!repack.ok()) return repack;

    const std::size_t index = FindIndex(source_id);
    Entry* existing = index < entries_.size() ? &entries_[index] : nullptr;
    const std::size_t replaced = existing ? existing->bytes : 0;
    const std::size_t incoming = bytes > replaced ? bytes - replaced : 0;
    if (!MakeRoom(incoming, source_id)) {
        return Status::Error(Code::OutOfMemory, "texture cache budget exhausted");
    }

    use_clock_ += 1;

    if (existing != nullptr) {
        if (existing->width == width && existing->height == height) {
            gl_.BindTexture(GL_TEXTURE_2D, existing->texture);
            gl_.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
            gl_.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, tight_pixels);
            stats_.updates += 1;
        } else {
            std::uint32_t doomed = existing->texture;
            gl_.DeleteTextures(1, &doomed);
            existing->texture = 0;
            std::uint32_t texture = CreateTexture(tight_pixels, width, height);
            if (texture == 0) {
                DestroyAt(index, false);
                return Status::Error(Code::Gl, "texture reallocation failed");
            }
            existing = Find(source_id);
            existing->texture = texture;
        }
        existing->width = width;
        existing->height = height;
        bytes_ = bytes_ - existing->bytes + bytes;
        existing->bytes = bytes;
        existing->last_use = use_clock_;
        stats_.uploads += 1;
        stats_.upload_bytes += bytes;
        const GlEnum error = gl_.GetError();
        if (error != GL_NO_ERROR) return Status::Error(Code::Gl, GlErrorName(error));
        return Status::Success();
    }

    std::uint32_t texture = CreateTexture(tight_pixels, width, height);
    if (texture == 0) return Status::Error(Code::Gl, "texture allocation failed");
    const GlEnum error = gl_.GetError();
    if (error != GL_NO_ERROR) {
        gl_.DeleteTextures(1, &texture);
        return Status::Error(Code::Gl, GlErrorName(error));
    }

    Entry entry;
    entry.source_id = source_id;
    entry.texture = texture;
    entry.width = width;
    entry.height = height;
    entry.bytes = bytes;
    entry.last_use = use_clock_;
    entries_.push_back(entry);
    bytes_ += bytes;
    stats_.uploads += 1;
    stats_.upload_bytes += bytes;
    return Status::Success();
}

Status TextureCache::TextureName(std::uint32_t source_id, std::uint32_t* out_name) {
    if (out_name == nullptr) return Status::Error(Code::InvalidArgument, "out_name");
    Entry* entry = Find(source_id);
    if (entry == nullptr) {
        stats_.misses += 1;
        *out_name = 0;
        return Status::Error(Code::NotFound, "texture not resident");
    }
    use_clock_ += 1;
    entry->last_use = use_clock_;
    stats_.hits += 1;
    *out_name = entry->texture;
    return Status::Success();
}

Status TextureCache::Release(std::uint32_t source_id) {
    if (frame_open_) return Status::Error(Code::State, "texture release during an open frame");
    const std::size_t index = FindIndex(source_id);
    if (index >= entries_.size()) return Status::Error(Code::NotFound, "texture not resident");
    DestroyAt(index, false);
    return Status::Success();
}

void TextureCache::ReleaseAll() {
    for (Entry& entry : entries_) {
        if (entry.texture != 0) gl_.DeleteTextures(1, &entry.texture);
    }
    entries_.clear();
    bytes_ = 0;
    scratch_.clear();
}

Status TextureCache::SetByteLimit(std::size_t byte_limit) {
    if (frame_open_) return Status::Error(Code::State, "budget change during an open frame");
    byte_limit_ = byte_limit;
    if (!MakeRoom(0, 0)) return Status::Error(Code::OutOfMemory, "texture cache budget exhausted");
    return Status::Success();
}

void TextureCache::BeginFrame() noexcept { frame_open_ = true; }
void TextureCache::EndFrame() noexcept { frame_open_ = false; }

} // namespace gpu
} // namespace emoteplayer
