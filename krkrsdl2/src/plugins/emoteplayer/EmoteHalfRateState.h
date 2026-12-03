#pragma once

// Per-player cadence. The first draw, and the first draw for a changed or
// invalidated target, must paint even when half-rate mode is enabled.
class EmoteHalfRateState
{
public:
    void Invalidate() { valid = false; }

    bool ShouldSkip(bool enabled, void* target, void* maskTarget,
                    int width, int height, bool targetRecreated)
    {
        if (!enabled || targetRecreated || !valid || target != lastTarget ||
            maskTarget != lastMaskTarget || width != lastWidth || height != lastHeight)
        {
            valid = true;
            lastTarget = target;
            lastMaskTarget = maskTarget;
            lastWidth = width;
            lastHeight = height;
            skipNext = enabled;
            return false;
        }
        const bool skip = skipNext;
        skipNext = !skipNext;
        return skip;
    }

private:
    bool valid = false;
    bool skipNext = false;
    void* lastTarget = nullptr;
    void* lastMaskTarget = nullptr;
    int lastWidth = 0;
    int lastHeight = 0;
};
