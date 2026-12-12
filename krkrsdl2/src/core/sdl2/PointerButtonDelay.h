#pragma once

#include <cstdint>

namespace krkrns {

// The position of a jumping pointer must be visible to the game's hover
// pass before its button can run. A redraw alone can be unrelated to input.
class PointerButtonDelay {
    enum class Phase { Timed, AwaitCursor, Observed, Presented, DownSent };
    Phase phase_ = Phase::Timed;
    std::uint32_t start_ = 0;
    int x_ = 0, y_ = 0;

    bool elapsed(std::uint32_t now) const { return now - start_ >= 20u; }

public:
    void begin(std::uint32_t now, int x, int y, bool singlePress) {
        start_ = now;
        x_ = x;
        y_ = y;
        phase_ = singlePress ? Phase::AwaitCursor : Phase::Timed;
    }

    void cancelFastPath() {
        if (phase_ != Phase::DownSent) phase_ = Phase::Timed;
    }

    void observeCursor(int x, int y) {
        if (x != x_ || y != y_) cancelFastPath();
        else if (phase_ == Phase::AwaitCursor) phase_ = Phase::Observed;
    }

    void presentedContent() {
        if (phase_ == Phase::Observed) phase_ = Phase::Presented;
    }

    // Even after a verified hover, release (including the script click) and
    // later buttons retain the original deadline and FIFO order.
    bool holdingRelease(std::uint32_t now) const {
        return phase_ == Phase::DownSent && !elapsed(now);
    }

    bool ready(std::uint32_t now, int x, int y, bool singlePress) {
        if (elapsed(now)) {
            phase_ = Phase::Timed;
            return true;
        }
        if (!singlePress || x != x_ || y != y_) cancelFastPath();
        if (phase_ != Phase::Presented) return false;
        phase_ = Phase::DownSent;
        return true;
    }
};

} // namespace krkrns
