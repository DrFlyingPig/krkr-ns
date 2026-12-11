#pragma once

#include "emoteplayer/model.h"
#include "emoteplayer/types.h"

#include <cstddef>
#include <vector>

namespace emoteplayer {
namespace core {

// Wraps a motion tick the way the legacy runner does: loop_time < 0 plays once,
// == 0 loops on last_time, > 0 loops on loop_time (emoterunner.cpp:1137-1144).
// Negative input is folded into [0, span); the legacy runner relied on fmod and
// left negatives alone, which is not reachable from a non-negative clock.
float WrapLoopTime(float tick, const Motion& motion) noexcept;

// One frame selection. `next` is null when there is nothing to interpolate to or
// when the keyframe gate disallows it.
struct FrameSample {
    const Frame* frame = nullptr;
    const Frame* next = nullptr;
    float blend = 0.0f;
    bool interpolated = false;
};

// Last keyframe with time <= tick. A tick before the first keyframe selects
// nothing; the legacy runner could not draw a node whose animation had not
// started yet either.
FrameSample SelectFrame(const std::vector<Frame>& frames, float tick) noexcept;

// Interpolated transform values for a single node. Defaults match a no-content
// node: identity transform, full opacity.
struct FrameValues {
    float coord_x = 0.0f;
    float coord_y = 0.0f;
    float coord_z = 0.0f;
    float angle = 0.0f;
    float slant_x = 0.0f;
    float slant_y = 0.0f;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    float origin_x = 0.0f;
    float origin_y = 0.0f;
    float opacity = 1.0f;
    float time_offset = 0.0f;
};

FrameValues EvaluateFrameValues(const FrameSample& sample) noexcept;

// Shortest-arc interpolation for angles in degrees: 350 -> 10 passes through
// 360, not through 180.
float LerpAngle(float from, float to, float t) noexcept;

// Evaluates an E-mote 2D cubic Bezier timing curve (Frame::zcc / Frame::ccc).
// Layout: [c0, c1, x0, x1, x2, x3, y0, y1, y2, y3]. Returns linear `t` when
// c0 == 0 && c1 == 0 (inactive curve).
float EvaluateCurve(const std::array<float, 10>& curve, float t) noexcept;

} // namespace core
} // namespace emoteplayer
