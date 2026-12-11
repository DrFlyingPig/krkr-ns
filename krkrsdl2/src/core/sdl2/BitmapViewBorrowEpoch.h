/* SPDX-License-Identifier: MIT */
#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>

namespace krkrns {

// Opt-in lifetime for CPU views. The non-null pin must own the *actual* pixel
// allocation, not merely a bitmap wrapper or GL name. No existing BitmapView
// uses this type yet. An epoch cannot protect a raw pointer issued before the
// bitmap opted into tracked borrowing.
class BitmapViewBorrowEpoch : public std::enable_shared_from_this<BitmapViewBorrowEpoch> {
    static constexpr std::uint64_t Writing = std::uint64_t(1) << 63;
    static constexpr std::uint64_t Retired = std::uint64_t(1) << 62;
    static constexpr std::uint64_t CountMask = Retired - 1;
    std::atomic<std::uint64_t> state_{0};
    std::shared_ptr<void> storagePin_;
    explicit BitmapViewBorrowEpoch(std::shared_ptr<void> pin) : storagePin_(std::move(pin)) {}
public:
    class ReadLease {
        friend class BitmapViewBorrowEpoch;
        std::shared_ptr<BitmapViewBorrowEpoch> epoch_;
        bool active_ = false;
        explicit ReadLease(std::shared_ptr<BitmapViewBorrowEpoch> e) : epoch_(std::move(e)) {}
    public:
        ReadLease(const ReadLease&) = delete;
        ReadLease& operator=(const ReadLease&) = delete;
        ~ReadLease() { if (active_) epoch_->state_.fetch_sub(1, std::memory_order_release); }
    };
    class WriteLease {
        friend class BitmapViewBorrowEpoch;
        std::shared_ptr<BitmapViewBorrowEpoch> epoch_;
        bool active_ = false;
        explicit WriteLease(std::shared_ptr<BitmapViewBorrowEpoch> e) : epoch_(std::move(e)) {}
    public:
        WriteLease(const WriteLease&) = delete;
        WriteLease& operator=(const WriteLease&) = delete;
        ~WriteLease() { if (active_) epoch_->state_.store(0, std::memory_order_release); }
    };

    static std::shared_ptr<BitmapViewBorrowEpoch> Create(std::shared_ptr<void> pin) noexcept
    {
        if (!pin) return {};
        try { return std::shared_ptr<BitmapViewBorrowEpoch>(new BitmapViewBorrowEpoch(std::move(pin))); }
        catch (...) { return {}; }
    }

    // Copies of the returned shared_ptr retain one borrowing group until its
    // final copy dies. An allocation failure leaves state untouched.
    std::shared_ptr<ReadLease> TryBorrow() noexcept
    {
        try {
            auto lease = std::shared_ptr<ReadLease>(new ReadLease(shared_from_this()));
            auto current = state_.load(std::memory_order_acquire);
            for (;;) {
                if ((current & (Writing | Retired)) || (current & CountMask) == CountMask) return {};
                if (state_.compare_exchange_weak(current, current + 1,
                    std::memory_order_acq_rel, std::memory_order_acquire)) {
                    lease->active_ = true;
                    return lease;
                }
            }
        } catch (...) { return {}; }
    }

    // Caller must first invalidate cached BitmapViews. A live in-flight view or
    // competing writer rejects publication; no use_count race is involved.
    std::shared_ptr<WriteLease> TryExclusive() noexcept
    {
        try {
            auto lease = std::shared_ptr<WriteLease>(new WriteLease(shared_from_this()));
            std::uint64_t expected = 0;
            if (!state_.compare_exchange_strong(expected, Writing,
                std::memory_order_acq_rel, std::memory_order_acquire)) return {};
            lease->active_ = true;
            return lease;
        } catch (...) { return {}; }
    }

    // Seal against new borrows; an existing reader keeps storagePin_ alive via
    // its lease. A write in progress must finish before retirement can succeed.
    bool Retire() noexcept
    {
        auto current = state_.load(std::memory_order_acquire);
        for (;;) {
            if (current & Writing) return false;
            if (current & Retired) return true;
            if (state_.compare_exchange_weak(current, current | Retired,
                std::memory_order_acq_rel, std::memory_order_acquire)) return true;
        }
    }
};
} // namespace krkrns
