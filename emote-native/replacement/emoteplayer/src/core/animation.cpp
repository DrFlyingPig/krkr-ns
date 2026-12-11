#include "frame_select.h"
#include "variables.h"

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace emoteplayer {
namespace {

float FiniteOr(float value, float fallback = 0.0f) noexcept {
    return std::isfinite(value) ? value : fallback;
}

} // namespace

namespace core {


void VariableTable::Bind(const Model& model) {
    defs_ = model.metadata.variables;
    overrides_.assign(defs_.size(), Override{});
}

void VariableTable::ClearOverrides() noexcept {
    for (Override& entry : overrides_) {
        entry = Override{};
    }
}

Status VariableTable::Set(std::uint32_t id, float value) {
    if (id == kInvalidVariableId) return Status::Error(Code::InvalidArgument, "variable id is reserved");
    if (!std::isfinite(value)) return Status::Error(Code::InvalidArgument, "variable value is not finite");
    const std::size_t index = static_cast<std::size_t>(id);
    if (index >= overrides_.size()) overrides_.resize(index + 1);
    overrides_[index].set = true;
    overrides_[index].value = value;
    return Status::Success();
}

Status VariableTable::Clear(std::uint32_t id) {
    if (id == kInvalidVariableId) return Status::Error(Code::InvalidArgument, "variable id is reserved");
    const std::size_t index = static_cast<std::size_t>(id);
    if (index < overrides_.size()) overrides_[index] = Override{};
    return Status::Success();
}

bool VariableTable::HasOverride(std::uint32_t id) const noexcept {
    const std::size_t index = static_cast<std::size_t>(id);
    return index < overrides_.size() && overrides_[index].set;
}

float VariableTable::Base(std::uint32_t id) const noexcept {
    const VariableDef* def = Definition(id);
    return def != nullptr ? def->begin : 0.0f;
}

float VariableTable::Resolve(std::uint32_t id) const noexcept {
    const std::size_t index = static_cast<std::size_t>(id);
    if (index < overrides_.size() && overrides_[index].set) return overrides_[index].value;
    return Base(id);
}

float VariableTable::Normalize(std::uint32_t id) const noexcept {
    const VariableDef* def = Definition(id);
    if (def == nullptr) return 0.0f;
    const float span = def->end - def->begin;
    if (!(std::fabs(span) > 0.0f)) return 0.0f;
    return Clamp01((Resolve(id) - def->begin) / span);
}

float VariableTable::Denormalize(std::uint32_t id, float normalized) const noexcept {
    const VariableDef* def = Definition(id);
    if (def == nullptr) return normalized;
    return def->begin + normalized * (def->end - def->begin);
}

float VariableTable::TickFor(std::uint32_t id) const noexcept {
    const VariableDef* def = Definition(id);
    if (def == nullptr) return -1.0f;
    // TODO(variable): division is int and range is float in model.h while legacy
    // emotemotionref stored int32 range bounds. Truncation of non-integral ranges
    // is not exercised by any capture yet.
    return static_cast<float>(def->division) * Normalize(id);
}

float VariableTable::Combine(std::uint32_t id, float value, TimelineMode mode) const noexcept {
    if (mode == TimelineMode::Additive) return Resolve(id) + value;
    return value;
}

const VariableDef* VariableTable::Definition(std::uint32_t id) const noexcept {
    const std::size_t index = static_cast<std::size_t>(id);
    if (index >= defs_.size()) return nullptr;
    return &defs_[index];
}

Result<std::uint32_t> VariableTable::FindId(const std::string& name) const noexcept {
    for (std::size_t i = 0; i < defs_.size(); ++i) {
        if (defs_[i].name == name) return Result<std::uint32_t>::Success(static_cast<std::uint32_t>(i));
    }
    return Result<std::uint32_t>::Error(Code::NotFound, "variable name is not defined");
}

Status TimelineTable::Set(const std::string& label, float time) {
    if (label.empty()) return Status::Error(Code::InvalidArgument, "timeline label is empty");
    if (!std::isfinite(time)) return Status::Error(Code::InvalidArgument, "timeline time is not finite");
    for (Entry& entry : entries_) {
        if (entry.label == label) {
            entry.time = time;
            return Status::Success();
        }
    }
    entries_.push_back(Entry{label, time});
    return Status::Success();
}

Status TimelineTable::Clear(const std::string& label) {
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        if (entries_[i].label == label) {
            entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(i));
            return Status::Success();
        }
    }
    return Status::Error(Code::NotFound, "timeline label is not set");
}

void TimelineTable::ClearAll() noexcept { entries_.clear(); }

bool TimelineTable::Contains(const std::string& label) const noexcept {
    for (const Entry& entry : entries_) {
        if (entry.label == label) return true;
    }
    return false;
}

Result<float> TimelineTable::Get(const std::string& label) const noexcept {
    for (const Entry& entry : entries_) {
        if (entry.label == label) return Result<float>::Success(entry.time);
    }
    return Result<float>::Error(Code::NotFound, "timeline label is not set");
}



float WrapLoopTime(float tick, const Motion& motion) noexcept {
    if (motion.loop_time < 0.0f) return tick;
    if (!std::isfinite(tick)) return 0.0f;
    if (motion.loop_time == 0.0f) {
        if (!(motion.last_time > 0.0f)) return tick;
        float wrapped = std::fmod(tick, motion.last_time);
        if (wrapped < 0.0f) wrapped += motion.last_time;
        return wrapped;
    }
    // Positive loop_time marks the loop-start tick within [0, last_time):
    // intro plays [0, loop_time) once, then [loop_time, last_time) repeats
    // (verified on sd001.mtn DHef/CBef/EKef: intro 0..30, loop 30..90).
    if (motion.last_time > motion.loop_time) {
        if (tick < motion.last_time) return tick;
        const float span = motion.last_time - motion.loop_time;
        float wrapped = std::fmod(tick - motion.loop_time, span);
        if (wrapped < 0.0f) wrapped += span;
        return motion.loop_time + wrapped;
    }
    float wrapped = std::fmod(tick, motion.loop_time);
    if (wrapped < 0.0f) wrapped += motion.loop_time;
    return wrapped;
}

FrameSample SelectFrame(const std::vector<Frame>& frames, float tick) noexcept {
    FrameSample sample;
    if (frames.empty() || !std::isfinite(tick)) return sample;

    std::size_t selected = frames.size();
    for (std::size_t i = 0; i < frames.size(); ++i) {
        if (frames[i].time <= tick) {
            selected = i;
        } else {
            // Frames are expected to be sorted by time; one out-of-order entry
            // stops the scan rather than picking a later keyframe.
            break;
        }
    }
    if (selected == frames.size()) return sample;
    if (!frames[selected].has_content) return sample;

    sample.frame = &frames[selected];
    if (selected + 1 >= frames.size()) return sample;

    const Frame& next = frames[selected + 1];
    if (!next.has_content) return sample;
    const float span = next.time - sample.frame->time;
    if (!(span > 0.0f)) return sample;

    // Keyframe gate copied from the legacy runner (emoterunner.cpp:523-525):
    // type 2 frames only interpolate towards another type 2 frame.
    if (sample.frame->type == 2 && next.type != 2) return sample;

    sample.next = &next;
    sample.blend = Clamp01((tick - sample.frame->time) / span);
    sample.interpolated = true;
    return sample;
}

float LerpAngle(float from, float to, float t) noexcept {
    from = FiniteOr(from);
    to = FiniteOr(to);
    float adjusted = to;
    if (to < 180.0f && from > 180.0f) {
        adjusted = to + 360.0f;
    } else if (to > 180.0f && from < 180.0f) {
        adjusted = to - 360.0f;
    }
    return from + (adjusted - from) * t;
}

float EvaluateCurve(const std::array<float, 10>& curve, float t) noexcept {
    t = Clamp01(FiniteOr(t));
    // Inactive / default zero-initialized curve stays linear.
    if (curve[0] == 0.0f && curve[1] == 0.0f) return t;
    for (float v : curve) {
        if (!std::isfinite(v)) return t;
    }
    const float x0 = curve[2];
    const float x1 = curve[3];
    const float x2 = curve[4];
    const float x3 = curve[5];
    const float y0 = curve[6];
    const float y1 = curve[7];
    const float y2 = curve[8];
    const float y3 = curve[9];
    if (t <= x0) return y0;
    if (t >= x3) return y3;

    auto eval_cubic = [](float p0, float p1, float p2, float p3, float u) noexcept {
        const float m = 1.0f - u;
        return m * m * m * p0 + 3.0f * m * m * u * p1 + 3.0f * m * u * u * p2 + u * u * u * p3;
    };
    auto eval_deriv = [](float p0, float p1, float p2, float p3, float u) noexcept {
        const float m = 1.0f - u;
        return 3.0f * m * m * (p1 - p0) + 6.0f * m * u * (p2 - p1) + 3.0f * u * u * (p3 - p2);
    };

    // Solve B_x(u) = t on [0, 1] using safeguarded Newton-Raphson with bisection.
    float lo = 0.0f;
    float hi = 1.0f;
    float u = t;
    for (int iter = 0; iter < 12; ++iter) {
        const float err = eval_cubic(x0, x1, x2, x3, u) - t;
        if (std::fabs(err) < 1e-6f) break;
        if (err < 0.0f) {
            lo = u;
        } else {
            hi = u;
        }
        const float d = eval_deriv(x0, x1, x2, x3, u);
        const float candidate = (std::fabs(d) > 1e-6f) ? (u - err / d) : (0.5f * (lo + hi));
        if (candidate > lo && candidate < hi) {
            u = candidate;
        } else {
            u = 0.5f * (lo + hi);
        }
    }
    return eval_cubic(y0, y1, y2, y3, u);
}

FrameValues EvaluateFrameValues(const FrameSample& sample) noexcept {
    FrameValues values;
    if (sample.frame == nullptr) return values;

    const Frame& current = *sample.frame;
    if (sample.next == nullptr || !(sample.blend > 0.0f)) {
        values.coord_x = FiniteOr(current.coord_x);
        values.coord_y = FiniteOr(current.coord_y);
        values.coord_z = FiniteOr(current.coord_z);
        values.angle = FiniteOr(current.angle);
        values.slant_x = FiniteOr(current.slant_x);
        values.slant_y = FiniteOr(current.slant_y);
        values.scale_x = FiniteOr(current.scale_x, 1.0f);
        values.scale_y = FiniteOr(current.scale_y, 1.0f);
        values.origin_x = FiniteOr(current.origin_x);
        values.origin_y = FiniteOr(current.origin_y);
        values.opacity = FiniteOr(current.opacity, 1.0f);
        values.time_offset = FiniteOr(current.time_offset);
        return values;
    }

    const Frame& next = *sample.next;
    const float t = sample.blend;
    const float t_coord = EvaluateCurve(current.ccc, t);
    const float t_scale = EvaluateCurve(current.zcc, t);
    values.coord_x = Lerp(FiniteOr(current.coord_x), FiniteOr(next.coord_x), t_coord);
    values.coord_y = Lerp(FiniteOr(current.coord_y), FiniteOr(next.coord_y), t_coord);
    values.coord_z = Lerp(FiniteOr(current.coord_z), FiniteOr(next.coord_z), t_coord);
    values.angle = LerpAngle(current.angle, next.angle, t);
    values.slant_x = Lerp(FiniteOr(current.slant_x), FiniteOr(next.slant_x), t);
    values.slant_y = Lerp(FiniteOr(current.slant_y), FiniteOr(next.slant_y), t);
    values.scale_x = Lerp(FiniteOr(current.scale_x, 1.0f), FiniteOr(next.scale_x, 1.0f), t_scale);
    values.scale_y = Lerp(FiniteOr(current.scale_y, 1.0f), FiniteOr(next.scale_y, 1.0f), t_scale);
    values.origin_x = Lerp(FiniteOr(current.origin_x), FiniteOr(next.origin_x), t);
    values.origin_y = Lerp(FiniteOr(current.origin_y), FiniteOr(next.origin_y), t);
    values.opacity = Lerp(FiniteOr(current.opacity, 1.0f), FiniteOr(next.opacity, 1.0f), t);
    values.time_offset = Lerp(FiniteOr(current.time_offset), FiniteOr(next.time_offset), t);
    return values;
}


} // namespace core
} // namespace emoteplayer
