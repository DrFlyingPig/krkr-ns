/* SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace krkrns {

// One opt-in bitmap storage generation. Bitmap views own this separately from
// the bitmap object, so retirement can be checked without dereferencing a dead
// storage pointer. No existing bitmap uses this unless explicitly enabled.
struct ExternalBitmapRevision {
    std::atomic<bool> locked{false};
    std::atomic<std::uint64_t> version{1};
    std::atomic<bool> alive{true};
    bool TryLock() noexcept {
        bool expected = false;
        return locked.compare_exchange_strong(expected, true,
            std::memory_order_acquire, std::memory_order_relaxed);
    }
    void Unlock() noexcept { locked.store(false, std::memory_order_release); }
};

// Non-blocking and safe even when called re-entrantly by the lock owner.
class ExternalBitmapExclusive {
    std::shared_ptr<ExternalBitmapRevision> revision_;
    bool acquired_ = false;
public:
    explicit ExternalBitmapExclusive(std::shared_ptr<ExternalBitmapRevision> revision) noexcept
        : revision_(std::move(revision)), acquired_(revision_ && revision_->TryLock()) {}
    ExternalBitmapExclusive(const ExternalBitmapExclusive&) = delete;
    ExternalBitmapExclusive& operator=(const ExternalBitmapExclusive&) = delete;
    ~ExternalBitmapExclusive() { Unlock(); }
    explicit operator bool() const noexcept { return acquired_; }
    void Unlock() noexcept { if (acquired_) { revision_->Unlock(); acquired_ = false; } }
};

// Preflight an entire batch before submitting pixels. Gates are deduplicated
// and acquired in a single global order with try-lock, avoiding lock inversions
// and re-entrant callbacks. Callers retain this object until submission ends.
class ExternalBitmapTransaction {
    struct Version {
        std::shared_ptr<ExternalBitmapRevision> revision;
        std::uint64_t captured;
    };
    std::vector<Version> requested_;
    // Old cached payloads stay alive until after all revision locks release;
    // an external frame destructor must not run while a gate is held.
    std::vector<std::shared_ptr<const void>> deferred_;
    std::vector<ExternalBitmapRevision*> locked_;
    bool acquired_ = false;
    void Release() noexcept {
        for (auto it = locked_.rbegin(); it != locked_.rend(); ++it) (*it)->Unlock();
        locked_.clear();
    }
public:
    ExternalBitmapTransaction() = default;
    ExternalBitmapTransaction(const ExternalBitmapTransaction&) = delete;
    ExternalBitmapTransaction& operator=(const ExternalBitmapTransaction&) = delete;
    ~ExternalBitmapTransaction() { Release(); }
    bool Add(std::shared_ptr<ExternalBitmapRevision> revision,
             std::uint64_t captured) noexcept {
        if (acquired_) return false;
        if (!revision) return true;
        try { requested_.push_back({std::move(revision), captured}); return true; }
        catch (...) { return false; }
    }
    bool Defer(std::shared_ptr<const void> payload) noexcept {
        if (!payload) return true;
        try { deferred_.push_back(std::move(payload)); return true; }
        catch (...) { return false; }
    }
    bool TryAcquire() noexcept {
        if (acquired_ || !locked_.empty()) return false;
        try {
            std::sort(requested_.begin(), requested_.end(), [](const Version& a, const Version& b) {
                return std::less<const ExternalBitmapRevision*>{}(a.revision.get(), b.revision.get());
            });
            locked_.reserve(requested_.size());
            const ExternalBitmapRevision* previous = nullptr;
            for (const auto& item : requested_) {
                if (item.revision.get() == previous) continue;
                if (!item.revision->TryLock()) { Release(); return false; }
                locked_.push_back(item.revision.get());
                previous = item.revision.get();
            }
            for (const auto& item : requested_) {
                if (!item.revision->alive.load(std::memory_order_acquire) ||
                    item.revision->version.load(std::memory_order_acquire) != item.captured) {
                    Release(); return false;
                }
            }
            acquired_ = true;
            return true;
        } catch (...) { Release(); return false; }
    }
};
} // namespace krkrns
