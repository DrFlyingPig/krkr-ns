#pragma once

// Ownership of GL textures keyed by E-mote source id.
//
// The cache knows nothing about the model layer: an id is any stable
// std::uint32_t the loader can produce (source index, packed (chara, source)
// key, whatever the format layer settles on). Everything it uploads is RGBA8;
// DXT5/RL decoding stays in src/format/texture_decode.cpp and hands this class
// finished pixels.
//
// Lifetime rules:
//   * The cache issues GL calls. It must be destroyed, or ReleaseAll() must be
//     called, while the owning context is still current, before the context
//     dies.
//   * Destroy the Renderer before the cache. The renderer's program, buffers
//     and target belong to the same context; tearing the cache down first
//     leaves the renderer pointing at a half-released context.
//   * Uploads, releases and trimming are rejected with Code::State while a
//     frame is open (BeginFrame()/EndFrame()), because evicting a texture the
//     frame still references would delete a live GL object out from under
//     queued draw calls. Stream texture updates inside a frame are not
//     implemented; a title that needs them needs a staging path, not a looser
//     cache.

#include "gl_api.h"

#include "emoteplayer/status.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace emoteplayer {
namespace gpu {

struct TextureCacheStats {
    std::uint64_t uploads = 0;
    std::uint64_t upload_bytes = 0;
    std::uint64_t updates = 0;
    std::uint64_t evictions = 0;
    std::uint64_t evicted_bytes = 0;
    std::uint64_t hits = 0;
    std::uint64_t misses = 0;
};

class TextureCache {
public:
    // 128 MB matches the resident-texture ceiling in PLAN.md section 1.3.
    static constexpr std::size_t kDefaultByteLimit = std::size_t(128) * 1024 * 1024;

    TextureCache(const GlApi& gl, std::size_t byte_limit = kDefaultByteLimit);
    ~TextureCache();

    TextureCache(const TextureCache&) = delete;
    TextureCache& operator=(const TextureCache&) = delete;

    // Uploads RGBA8 pixels. pitch_bytes is the source row stride; it may exceed
    // width * 4 (the cache repacks into a tight scratch row buffer) but never
    // be smaller. Re-uploading an existing id keeps its GL name when the size
    // is unchanged and grows the storage via TexImage2D when it is not.
    Status UploadRgba8(std::uint32_t source_id, int width, int height, const std::uint8_t* pixels,
                       std::size_t pitch_bytes);

    // Resolves an id to its GL texture name (0 when absent) and marks it most
    // recently used. NotFound when the id was never uploaded or was evicted.
    Status TextureName(std::uint32_t source_id, std::uint32_t* out_name);

    // Non-touching lookup used by the renderer's validation pass.
    bool Contains(std::uint32_t source_id) const noexcept;

    Status Release(std::uint32_t source_id);
    void ReleaseAll();

    // Hands the current budget to a new value and evicts immediately.
    Status SetByteLimit(std::size_t byte_limit);

    // Marks a frame as in progress. Uploads and eviction are refused until
    // EndFrame(), which keeps a frame's texture set stable while it submits.
    void BeginFrame() noexcept;
    void EndFrame() noexcept;
    bool FrameOpen() const noexcept { return frame_open_; }

    std::size_t ResidentBytes() const noexcept { return bytes_; }
    std::size_t EntryCount() const noexcept { return entries_.size(); }
    std::size_t ByteLimit() const noexcept { return byte_limit_; }
    const TextureCacheStats& Stats() const noexcept { return stats_; }

private:
    struct Entry {
        std::uint32_t source_id = 0;
        std::uint32_t texture = 0;
        int width = 0;
        int height = 0;
        std::size_t bytes = 0;
        std::uint64_t last_use = 0;
    };

    Entry* Find(std::uint32_t source_id) noexcept;
    const Entry* Find(std::uint32_t source_id) const noexcept;
    std::size_t FindIndex(std::uint32_t source_id) const noexcept;

    // Evicts least-recently-used entries, never touching `keep`, until
    // bytes_ + incoming <= byte_limit_. Returns false when the budget cannot be
    // met without evicting a live frame's textures.
    bool MakeRoom(std::size_t incoming, std::uint32_t keep) noexcept;
    void DestroyAt(std::size_t index, bool eviction) noexcept;
    std::uint32_t CreateTexture(const std::uint8_t* tight_pixels, int width, int height) noexcept;
    Status RepackRows(int width, int height, const std::uint8_t* pixels, std::size_t pitch_bytes,
                      const std::uint8_t** out_tight);

    const GlApi& gl_;
    std::size_t byte_limit_;
    std::size_t bytes_ = 0;
    std::uint64_t use_clock_ = 0;
    bool frame_open_ = false;
    std::vector<Entry> entries_;
    std::vector<std::uint8_t> scratch_;
    TextureCacheStats stats_{};
};

} // namespace gpu
} // namespace emoteplayer
