/* SPDX-License-Identifier: MIT */
#pragma once

#include <cstddef>
#include <cstdint>
#include <atomic>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>
#include "ExternalBitmapTransaction.h"

namespace krkrns {

// A published frame is an immutable GPU generation. Implementations must keep
// its underlying target and rendering context alive for the life of this
// object, and must order producer/consumer work before sampling or reading it.
// A raw GL texture name alone does not satisfy this contract.
// Readback must not dispatch scripts or destroy/re-enter its owning bitmap.
class ExternalBitmapFrame {
public:
    virtual ~ExternalBitmapFrame() = default;
    // The texture, if nonzero, belongs to the consumer's GL share group and
    // remains immutable and alive for this frame's entire shared lifetime.
    // Implementations must also make producer writes visible before returning.
    // A zero handle requests the lossless Readback fallback.
    virtual unsigned SharedTextureName() const noexcept { return 0; }
    virtual bool SharedTextureFlipped() const noexcept { return false; }
    // Writes logical top-to-bottom BGRA rows, respecting the signed pitch.
    virtual bool Readback(std::uint8_t* row0, std::ptrdiff_t pitch,
                          int width, int height) noexcept = 0;
};

// Optional, source-only snapshot metadata. A renderer locks every distinct
// gate in a scene, in pointer order, and validates the captured generation
// before submitting any draw. Producers use try_lock and never publish while
// an older scene is being submitted.
struct ExternalBitmapView {
    std::shared_ptr<ExternalBitmapRevision> revision;
    std::shared_ptr<ExternalBitmapFrame> frame;
    std::shared_ptr<const std::vector<std::uint8_t>> cpuPixels;
};

// Per bitmap storage, confined to its owning render thread. The caller must
// serialize operations and must not expose CPU pixels except after SyncCPU().
// This class does not implement GL, texture sharing, or compositor fallback.
class ExternalBitmapAuthority {
public:
    struct Destination {
        std::uint8_t* row0 = nullptr;
        std::ptrdiff_t pitch = 0;
        int width = 0, height = 0, bpp = 0;
        bool independent = false;
        bool readPointerEscaped = false;
        bool writePointerEscaped = false;
    };
    struct Snapshot {
        std::shared_ptr<ExternalBitmapFrame> frame;
        std::uint64_t generation = 0;
        explicit operator bool() const noexcept { return bool(frame); }
    };

    // A complete new frame supersedes the prior generation only when no
    // externally retained CPU pointer can observe stale pixels. The caller must
    // first perform bitmap COW and must supply a complete frame for these exact
    // dimensions, not a partial dirty rectangle.
    bool Publish(std::shared_ptr<ExternalBitmapFrame> frame, std::uint64_t generation,
                 const Destination& dest) noexcept
    {
        if (!frame || !generation || generation <= generation_ || !Valid(dest) ||
            !dest.independent || dest.readPointerEscaped || dest.writePointerEscaped)
            return false;
        frame_ = std::move(frame);
        generation_ = generation;
        width_ = dest.width;
        height_ = dest.height;
        cpuStale_ = true;
        return true;
    }

    // Snapshot ownership pins a generation across later Publish/Discard calls.
    // The provider must actually implement immutable target ownership.
    Snapshot Acquire() const noexcept { return {frame_, frame_ ? generation_ : 0}; }
    bool CPUStale() const noexcept { return cpuStale_; }
    bool HasFrame() const noexcept { return bool(frame_); }

    // A failed readback may have partially written the destination. It remains
    // inaccessible, GPU-authoritative, pinned, and retryable; a caller must not
    // silently continue with the partially updated CPU mirror.
    bool SyncCPU(const Destination& dest) noexcept
    {
        if (!cpuStale_) return true;
        if (!frame_ || !Valid(dest) || dest.width != width_ || dest.height != height_ ||
            dest.readPointerEscaped || dest.writePointerEscaped)
            return false;
        if (!frame_->Readback(dest.row0, dest.pitch, width_, height_)) return false;
        cpuStale_ = false;
        return true;
    }

    // Use before CPU mutation, unbinding, target reuse or context teardown when
    // the bitmap's contents must survive. Failure leaves authority unchanged.
    bool MaterializeAndDetach(const Destination& dest) noexcept
    {
        if (!SyncCPU(dest)) return false;
        frame_.reset();
        return true;
    }

    // Only for destruction of this bitmap storage or explicit complete discard;
    // never use merely because a GPU resource or renderer has failed.
    void Discard() noexcept { frame_.reset(); cpuStale_ = false; }

private:
    static bool Valid(const Destination& d) noexcept
    {
        if (!d.row0 || d.width <= 0 || d.height <= 0 || d.bpp != 32) return false;
        const std::uint64_t row = std::uint64_t(d.width) * 4;
        // Avoid negating PTRDIFF_MIN.
        return (d.pitch >= 0 && std::uint64_t(d.pitch) >= row) ||
               (d.pitch < 0 && std::uint64_t(-(d.pitch + 1)) + 1 >= row);
    }
    std::shared_ptr<ExternalBitmapFrame> frame_;
    std::uint64_t generation_ = 0;
    int width_ = 0, height_ = 0;
    bool cpuStale_ = false;
};
} // namespace krkrns
