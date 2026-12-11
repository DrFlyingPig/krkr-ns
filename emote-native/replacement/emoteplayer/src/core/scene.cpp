#include "emoteplayer/animation.h"
#include "emoteplayer/model.h"
#include "emoteplayer/status.h"
#include "emoteplayer/types.h"

#include "frame_select.h"
#include "variables.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace emoteplayer {
namespace {

constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;

// Legacy normal pass skips frame->bm == 6 entirely (EmoteGLRenderBackend.cpp:1848).
constexpr int kBlendSkip = 6;
constexpr int kMaxNestedMotionDepth = 16;

Mat3 Multiply(const Mat3& left, const Mat3& right) noexcept {
    Mat3 out;
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
            out.m[row * 3 + col] = left.m[row * 3 + 0] * right.m[0 * 3 + col] +
                                   left.m[row * 3 + 1] * right.m[1 * 3 + col] +
                                   left.m[row * 3 + 2] * right.m[2 * 3 + col];
        }
    }
    return out;
}

Mat3 Translation(float x, float y) noexcept {
    Mat3 m;
    m.m[2] = x;
    m.m[5] = y;
    return m;
}

Mat3 Rotation(float degrees) noexcept {
    const float radians = degrees * kDegToRad;
    const float cosine = std::cos(radians);
    const float sine = std::sin(radians);
    Mat3 m;
    m.m[0] = cosine;
    m.m[1] = -sine;
    m.m[3] = sine;
    m.m[4] = cosine;
    return m;
}

Mat3 Scale(float x, float y) noexcept {
    Mat3 m;
    m.m[0] = x;
    m.m[4] = y;
    return m;
}

Mat3 Slant(float x, float y) noexcept {
    Mat3 m;
    m.m[1] = x;
    m.m[3] = y;
    return m;
}

Mat3 SlantX(float x) noexcept {
    Mat3 m;
    m.m[1] = x;
    return m;
}

Mat3 SlantY(float y) noexcept {
    Mat3 m;
    m.m[3] = y;
    return m;
}

// Mirror of prepareSurfaceChain (emoterunner.cpp:78-134): a node's local
// transform is T * R * Sx * Sy * K, with each inherited component gated by the
// AND of inheritMask from the node down to the drawable leaf.
Mat3 ComposeNodeMatrix(const core::FrameValues& values, bool full, std::uint32_t mask) noexcept {
    Mat3 matrix = Translation(values.coord_x, values.coord_y);
    if (full || (mask & 0x10u) != 0) matrix = Multiply(matrix, Rotation(values.angle));
    if (full || (mask & 0x20u) != 0) matrix = Multiply(matrix, Scale(values.scale_x, 1.0f));
    if (full || (mask & 0x40u) != 0) matrix = Multiply(matrix, Scale(1.0f, values.scale_y));
    if (full || (mask & 0x180u) == 0x180u) {
        matrix = Multiply(matrix, Slant(values.slant_x, values.slant_y));
    } else if ((mask & 0x80u) != 0) {
        matrix = Multiply(matrix, SlantX(values.slant_x));
    } else if ((mask & 0x100u) != 0) {
        matrix = Multiply(matrix, SlantY(values.slant_y));
    }
    return matrix;
}

std::array<float, 4> CubicWeights(float t) noexcept {
    const float s = 1.0f - t;
    return {s * s * s, 3 * s * s * t, 3 * s * t * t, t * t * t};
}

struct SurfacePatch {
    Point size;
    Point anchor;
    std::array<Point, 16> displacement;

    Point Apply(Point point) const noexcept {
        const auto x = CubicWeights((point.x + anchor.x) / size.x);
        const auto y = CubicWeights((point.y + anchor.y) / size.y);
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col) {
                const float weight = y[row] * x[col];
                const auto& offset = displacement[row * 4 + col];
                point.x += weight * offset.x;
                point.y += weight * offset.y;
            }
        }
        return point;
    }
};

SurfacePatch SamplePatch(const core::FrameSample& sample, const IconSource* icon,
                         const core::FrameValues& values) {
    if (!sample.frame || (!sample.frame->has_patch && !(sample.next && sample.next->has_patch))) {
        return {};
    }
    Rect surface = sample.frame->blank_surface;
    if (icon) surface = {icon->origin_x, icon->origin_y, icon->width, icon->height};
    if (surface.empty()) return {};

    SurfacePatch patch;
    patch.size = {static_cast<float>(surface.w), static_cast<float>(surface.h)};
    patch.anchor = {surface.x + values.origin_x, surface.y + values.origin_y};
    bool deformed = false;
    for (int i = 0; i < 16; ++i) {
        // Missing control points on either key describe a straight surface.
        const auto offset = [&](int axis, float identity) {
            const int k = 2 * i + axis;
            const float a = sample.frame->has_patch ? sample.frame->bp[k] : identity;
            const float b = sample.next && sample.next->has_patch ? sample.next->bp[k] : identity;
            return Lerp(a, b, sample.blend) - identity;
        };
        const float dx = offset(0, (i % 4) / 3.0f);
        const float dy = offset(1, (i / 4) / 3.0f);
        if (!std::isfinite(dx) || !std::isfinite(dy)) return {};
        // Identity grids in PSB files can round thirds to six decimal places.
        if (std::fabs(dx) > 1e-6f || std::fabs(dy) > 1e-6f) deformed = true;
        patch.displacement[i] = {dx * patch.size.x, dy * patch.size.y};
    }
    return deformed ? patch : SurfacePatch{};
}

struct ChainEntry {
    const Node* node = nullptr;
    core::FrameValues values;
    SurfacePatch patch;
    float opacity = 1.0f;
};

struct MaskGroup {
    std::vector<LayerPose> writes;
    std::uint32_t assigned_ref = 0;
};

struct SurfaceStep {
    const SurfacePatch* patch = nullptr;
    Mat3 affine;
};

struct EvalState {
    const Model& model;
    const core::VariableTable& variables;
    const std::vector<NamedVariableValue>& named_variables;
    std::vector<ChainEntry> chain;
    std::vector<SurfaceStep> steps;
    Mat3 stage;
    int nested_depth = 0;
    // 1-based mask groups: index 0 is unused (unconstrained).
    std::vector<MaskGroup> mask_groups;
    std::uint32_t active_mask_group = 0;
};

// Mirror of EmotePlayer::updateTransMat (emoteplayerclass.cpp:2597-2610):
// projection origin offset * draw affine matrix * player stage transform.
Mat3 ComposeStageMatrix(const Stage& stage) noexcept {
    Mat3 local = Translation(stage.x, stage.y);
    local = Multiply(local, Rotation(stage.angle));
    local = Multiply(local, Scale(stage.scale_x * stage.zoom_x * (stage.flip_x ? -1.0f : 1.0f),
                                  stage.scale_y * stage.zoom_y * (stage.flip_y ? -1.0f : 1.0f)));
    local = Multiply(local, Slant(stage.slant_x, stage.slant_y));
    Mat3 target = Translation(stage.origin_x, stage.origin_y);
    target = Multiply(target, stage.affine);
    return Multiply(target, local);
}

float ChainOpacity(const std::vector<ChainEntry>& chain) noexcept {
    float opacity = 1.0f;
    for (const ChainEntry& entry : chain) opacity *= entry.opacity;
    return opacity;
}

// One motion per layer wins. Motion::layer is a plain layer index here; Motion::priority
// stays a raw node-index list (model.h), so its ordering semantics are unverified. Until
// they are: lexicographic vector comparison when both lists exist, declaration order on
// ties. TODO(R-CORE): confirm priority semantics against the legacy motion table.
std::vector<const Motion*> SelectLayeredMotions(const Object& object) {
    std::vector<const Motion*> selected;
    selected.reserve(object.motions.size());
    for (const Motion& motion : object.motions) {
        bool handled = false;
        for (const Motion*& slot : selected) {
            if (slot->layer == motion.layer) {
                if (motion.priority > slot->priority) slot = &motion;
                handled = true;
                break;
            }
        }
        if (!handled) selected.push_back(&motion);
    }
    std::stable_sort(selected.begin(), selected.end(),
                     [](const Motion* a, const Motion* b) { return a->layer < b->layer; });
    return selected;
}

// Parse "motion/<object>/<motion>" nested motion references.
const Motion* ResolveNestedMotion(const Model& model, const std::string& src,
                                  int* out_motion_index,
                                  std::string* out_object_name = nullptr) noexcept {
    constexpr const char kPrefix[] = "motion/";
    constexpr std::size_t kPrefixLen = sizeof(kPrefix) - 1;
    if (src.compare(0, kPrefixLen, kPrefix) != 0) return nullptr;
    const std::size_t slash = src.find('/', kPrefixLen);
    if (slash == std::string::npos || slash <= kPrefixLen || slash + 1 >= src.size()) {
        return nullptr;
    }
    const std::string object_name = src.substr(kPrefixLen, slash - kPrefixLen);
    const std::string motion_name = src.substr(slash + 1);
    const Object* object = model.FindObject(object_name);
    if (object == nullptr) return nullptr;
    for (std::size_t i = 0; i < object->motions.size(); ++i) {
        if (object->motions[i].name == motion_name) {
            if (out_motion_index != nullptr) *out_motion_index = static_cast<int>(i);
            if (out_object_name != nullptr) *out_object_name = object->name;
            return &object->motions[i];
        }
    }
    return nullptr;
}

float EvalParamTick(const VariableDef& param, float value) noexcept {
    const float span = param.end - param.begin;
    const float normalized =
        (std::fabs(span) > 0.0f) ? Clamp01((value - param.begin) / span) : 0.0f;
    return static_cast<float>(param.division) * normalized;
}

bool FindNamedVariable(const std::vector<NamedVariableValue>& vars, const std::string& name,
                       float& out) noexcept {
    for (const NamedVariableValue& entry : vars) {
        if (entry.name == name) {
            out = entry.value;
            return true;
        }
    }
    return false;
}

// Legacy standalone .mtn finite-motion hold rules (emoterunner.cpp:454-470):
// prevent finite .mtn animations from vanishing into their trailing empty
// type=0 frame once playback reaches lastTime / sync_time.
float ClampStandaloneMotionTick(const Motion& motion, const Node& node, float tick) noexcept {
    const auto& fl = node.frames;
    if (fl.size() > 1 && motion.sync_time > 0.0f && tick > motion.sync_time &&
        fl[fl.size() - 2].type == 2 && fl[fl.size() - 1].type == 0) {
        tick = motion.sync_time;
    }
    if (fl.size() == 2 && fl[0].type == 2 && fl[1].type == 0) {
        tick = fl[0].time;
    }
    if (fl.size() > 1 && fl[fl.size() - 1].type == 0 && fl[fl.size() - 2].type == 3) {
        tick = std::min(tick, fl[fl.size() - 2].time);
    }
    return tick;
}

bool BuildLayerPose(const Frame& frame, int motion_index, int node_index, EvalState& state,
                    LayerPose& layer) {
    if (state.chain.back().node->removed || frame.source < 0) return false;
    const std::size_t source = static_cast<std::size_t>(frame.source);
    if (source >= state.model.icons.size()) return false;
    const IconSource& icon = state.model.icons[source];
    if (icon.width <= 0 || icon.height <= 0) return false;

    layer.motion_index = motion_index;
    layer.node_index = node_index;
    layer.source = frame.source;
    layer.source_rect = Rect{0, 0, icon.width, icon.height};

    // Work from the icon towards the root. Combine adjacent affine transforms
    // so each grid vertex only visits the surfaces that actually bend it.
    state.steps.clear();
    std::uint32_t mask = 0xFFFFFFFu;
    bool curved = false;
    for (std::size_t i = state.chain.size(); i-- > 0;) {
        const auto& entry = state.chain[i];
        layer.depth += entry.values.coord_z;
        const bool leaf = i + 1 == state.chain.size();
        if (!leaf && (entry.node->inherit_mask & 0x00400000u) != 0) continue;
        mask &= entry.node->inherit_mask;
        if (entry.patch.size.x > 0) {
            state.steps.push_back({&entry.patch, Mat3{}});
            curved = true;
        } else if (leaf) {
            state.steps.emplace_back();
        }
        auto& affine = state.steps.back().affine;
        affine = Multiply(ComposeNodeMatrix(entry.values, leaf, mask), affine);
    }

    const auto& leaf = state.chain.back();
    const auto transform = [&](float u, float v) {
        Point point{u * icon.width - icon.origin_x - leaf.values.origin_x,
                    v * icon.height - icon.origin_y - leaf.values.origin_y};
        for (const auto& step : state.steps) {
            if (step.patch) point = step.patch->Apply(point);
            point = step.affine.Apply(point);
        }
        return state.stage.Apply(point);
    };
    if (!curved) {
        layer.quad = {transform(0, 0), transform(1, 0), transform(0, 1), transform(1, 1)};
        return true;
    }

    // A whole grid must fit in one 16-bit vertex batch.
    const int requested = leaf.node->mesh_division;
    const int divisions = requested < 2 ? 8 : std::min(requested, 254);
    layer.subdivisions = divisions;
    layer.grid.reserve((divisions + 1) * (divisions + 1));
    for (int y = 0; y <= divisions; ++y) {
        for (int x = 0; x <= divisions; ++x) {
            layer.grid.push_back(transform(static_cast<float>(x) / divisions,
                                           static_cast<float>(y) / divisions));
        }
    }
    const std::size_t last = layer.grid.size() - 1;
    layer.quad = {layer.grid.front(), layer.grid[divisions],
                  layer.grid[last - divisions], layer.grid.back()};
    return true;
}

void EvaluateMotion(const Motion& motion, const std::string& object_name, int motion_index,
                    float base_tick, EvalState& state, std::vector<LayerPose>& out);

struct PendingNamedMaskGroup {
    std::uint32_t group_id = 0;
    std::vector<std::uint32_t> source_nodes;
};

struct MotionEvalContext {
    const Motion& motion;
    const std::string& object_name;
    int motion_index = -1;
    std::vector<std::vector<LayerPose>> slots;
    std::vector<LayerPose> node_mask_poses;
    std::vector<std::uint8_t> has_node_mask_pose;
    std::vector<PendingNamedMaskGroup> pending_named_groups;
    int next_node_index = 0;
};

// Mirror of legacy emotemotionref::getTickByIdx (emoterunner.cpp:1045-1095):
// resolve node.parameter_index against the current motion's parameter table
// first (looking up runtime values by parameter name), falling back to direct
// metadata variable indexing when the motion has no parameter table.
float ResolveParameterizedTick(const MotionEvalContext& ctx, int param_index,
                               const EvalState& state) {
    if (param_index < 0) return -1.0f;
    const std::size_t idx = static_cast<std::size_t>(param_index);
    if (idx < ctx.motion.parameters.size()) {
        const VariableDef& param = ctx.motion.parameters[idx];
        const Result<std::uint32_t> meta_id = state.variables.FindId(param.name);
        if (meta_id.ok()) {
            return EvalParamTick(param, state.variables.Resolve(meta_id.value));
        }

        float value = 0.0f;
        bool matched_direct = false;
        if (!ctx.object_name.empty()) {
            matched_direct = FindNamedVariable(state.named_variables,
                                               ctx.object_name + "/" + param.name, value);
        }
        if (!matched_direct) {
            matched_direct = FindNamedVariable(state.named_variables, param.name, value);
        }
        if (matched_direct) {
            if (state.model.metadata.standalone_motion) {
                if (ctx.motion.last_time < 0.0f) return value;
                const float buckets = param.end + 1.0f - param.begin;
                if (buckets > 0.0f) {
                    return (value - param.begin) * ctx.motion.last_time / buckets;
                }
            }
            return EvalParamTick(param, value);
        }

        // Legacy standalone .mtn parent-label fallback (emoterunner.cpp:1067-1091).
        if (state.model.metadata.standalone_motion && state.chain.size() >= 2) {
            const std::string& p1 = state.chain.back().node->label;
            const std::string& p2 = state.chain[state.chain.size() - 2].node->label;
            if (FindNamedVariable(state.named_variables, p2 + "/" + p1 + "/" + param.name, value) ||
                FindNamedVariable(state.named_variables, p2 + "/" + param.name, value)) {
                return value;
            }
        }

        // Default unset parameter value is 0 (emoterunner.cpp:1049, 1094).
        return EvalParamTick(param, 0.0f);
    }

    if (ctx.motion.parameters.empty()) {
        return state.variables.TickFor(static_cast<std::uint32_t>(param_index));
    }
    return -1.0f;
}

std::uint32_t AllocateMaskGroup(EvalState& state) {
    if (state.mask_groups.empty()) state.mask_groups.emplace_back(); // slot 0 = none
    const std::uint32_t id = static_cast<std::uint32_t>(state.mask_groups.size());
    state.mask_groups.emplace_back();
    return id;
}

int CountSubtreeNodes(const Node& node) noexcept {
    int count = 1;
    for (const Node& child : node.children) count += CountSubtreeNodes(child);
    return count;
}

void EvaluateNode(const Node& node, float tick, EvalState& state, MotionEvalContext& ctx) {
    const int node_index = ctx.next_node_index++;
    const std::size_t slot_index = static_cast<std::size_t>(node_index);
    if (slot_index >= ctx.slots.size()) {
        ctx.slots.resize(slot_index + 1u);
        ctx.node_mask_poses.resize(slot_index + 1u);
        ctx.has_node_mask_pose.resize(slot_index + 1u, 0);
    }

    float node_tick = tick;
    bool draw_self = true;
    const bool is_parameterized = node.parameterized || ctx.motion.parameter >= 0;
    const int param_index = node.parameterized ? node.parameter_index : ctx.motion.parameter;
    if (is_parameterized) {
        node_tick = ResolveParameterizedTick(ctx, param_index, state);
        // A parameterized node without a resolvable parameter draws nothing but
        // still passes its transform down (emoterunner.cpp:488-503).
        if (!(node_tick >= 0.0f)) draw_self = false;
    } else if (state.model.metadata.standalone_motion) {
        node_tick = ClampStandaloneMotionTick(ctx.motion, node, node_tick);
    }

    const core::FrameSample sample = core::SelectFrame(node.frames, node_tick);
    // A node with keyframes whose active frame is absent or has no content
    // (before start or after an empty end frame) suppresses both itself and
    // its subtree (emoterunner.cpp:335, 358-362). Advance next_node_index past
    // the skipped children so sibling flat indices still match Motion::priority.
    if (!node.frames.empty() && sample.frame == nullptr && !is_parameterized) {
        for (const Node& child : node.children) {
            ctx.next_node_index += CountSubtreeNodes(child);
        }
        return;
    }

    const core::FrameValues values = core::EvaluateFrameValues(sample);

    const IconSource* icon = nullptr;
    if (sample.frame != nullptr && sample.frame->source >= 0) {
        const std::size_t source = static_cast<std::size_t>(sample.frame->source);
        if (source < state.model.icons.size()) icon = &state.model.icons[source];
    }
    ChainEntry entry;
    entry.node = &node;
    entry.values = values;
    entry.patch = SamplePatch(sample, icon, values);
    entry.opacity = values.opacity;
    state.chain.push_back(entry);

    // Record this node's mask-pass geometry in case it is either a self-mask
    // (type==12 && stencil_type==1) or referenced by stencilCompositeMaskLayerList.
    if (draw_self && sample.frame != nullptr && sample.frame->source >= 0) {
        LayerPose mask_pose;
        if (BuildLayerPose(*sample.frame, ctx.motion_index, node_index, state, mask_pose)) {
            ctx.node_mask_poses[slot_index] = std::move(mask_pose);
            ctx.has_node_mask_pose[slot_index] = 1;
        }
    }

    // Legacy stencil group propagation (emoterunner.cpp:649-673):
    // - Named stencil group (type==12 && !stencil_composite_layers.empty())
    //   replaces any outer named mask group with the innermost group.
    // - Self-mask stencil (type==12 && stencil_type==1) uses its own texture
    //   alpha to clip descendants without drawing its own RGB into the scene.
    const std::uint32_t saved_mask_group = state.active_mask_group;
    std::uint32_t child_mask_group = saved_mask_group;
    if (node.type == 12 && !node.stencil_composite_layers.empty()) {
        const std::uint32_t group_id = AllocateMaskGroup(state);
        ctx.pending_named_groups.push_back(
            PendingNamedMaskGroup{group_id, node.stencil_composite_layers});
        child_mask_group = group_id;
    }
    if (node.type == 12 && node.stencil_type == 1 && ctx.has_node_mask_pose[slot_index] != 0) {
        const std::uint32_t group_id = AllocateMaskGroup(state);
        state.mask_groups[group_id].writes.push_back(ctx.node_mask_poses[slot_index]);
        child_mask_group = group_id;
    }

    if (draw_self && sample.frame != nullptr) {
        int nested_motion_index = -1;
        std::string nested_object_name;
        const Motion* nested =
            sample.frame->source < 0 && state.nested_depth < kMaxNestedMotionDepth
                ? ResolveNestedMotion(state.model, sample.frame->src, &nested_motion_index,
                                      &nested_object_name)
                : nullptr;
        if (nested != nullptr) {
            state.active_mask_group = child_mask_group;
            ++state.nested_depth;
            EvaluateMotion(*nested, nested_object_name, nested_motion_index,
                           tick + values.time_offset, state, ctx.slots[slot_index]);
            --state.nested_depth;
            state.active_mask_group = saved_mask_group;
        } else if (ctx.has_node_mask_pose[slot_index] && node.stencil_type == 0 &&
                   sample.frame->blend != kBlendSkip) {
            // Mask coverage and color use the same geometry. Only color inherits
            // opacity, blend mode and the enclosing stencil group.
            LayerPose layer = ctx.node_mask_poses[slot_index];
            layer.opacity = ChainOpacity(state.chain);
            layer.blend = sample.frame->blend;
            layer.color = sample.frame->color;
            layer.stencil_ref = child_mask_group;
            layer.has_stencil = child_mask_group != 0;
            ctx.slots[slot_index].push_back(std::move(layer));
        }
    }

    state.active_mask_group = child_mask_group;
    for (const Node& child : node.children) {
        EvaluateNode(child, tick, state, ctx);
    }
    state.active_mask_group = saved_mask_group;
    state.chain.pop_back();
}

void EvaluateMotion(const Motion& motion, const std::string& object_name, int motion_index,
                    float base_tick, EvalState& state, std::vector<LayerPose>& out) {
    const float tick = core::WrapLoopTime(base_tick, motion);
    MotionEvalContext ctx{motion, object_name, motion_index, {}, {}, {}, {}, 0};
    for (const Node& node : motion.nodes) {
        EvaluateNode(node, tick, state, ctx);
    }

    // Resolve named stencil groups now that every node in this motion has been evaluated.
    for (const PendingNamedMaskGroup& pending : ctx.pending_named_groups) {
        if (pending.group_id == 0 || pending.group_id >= state.mask_groups.size()) continue;
        MaskGroup& group = state.mask_groups[pending.group_id];
        for (const std::uint32_t src_idx : pending.source_nodes) {
            if (src_idx < ctx.has_node_mask_pose.size() && ctx.has_node_mask_pose[src_idx] != 0) {
                group.writes.push_back(ctx.node_mask_poses[src_idx]);
            }
        }
    }

    // Legacy draw order (emotefile.cpp:715-722, emoterunner.cpp:1164-1207):
    // Motion::priority lists flat node indices front-to-back, and the draw
    // stack pops them back-to-front (reversed priority order) with nested
    // motions expanding in place at their parent's slot.
    std::vector<LayerPose> ordered;
    std::vector<std::uint8_t> emitted(ctx.slots.size(), 0);
    for (std::size_t k = motion.priority.size(); k-- > 0;) {
        const int idx = motion.priority[k];
        if (idx < 0 || static_cast<std::size_t>(idx) >= ctx.slots.size()) continue;
        if (emitted[static_cast<std::size_t>(idx)] != 0) continue;
        emitted[static_cast<std::size_t>(idx)] = 1;
        auto& slot = ctx.slots[static_cast<std::size_t>(idx)];
        for (LayerPose& layer : slot) ordered.push_back(std::move(layer));
    }
    for (std::size_t i = 0; i < ctx.slots.size(); ++i) {
        if (emitted[i] != 0) continue;
        for (LayerPose& layer : ctx.slots[i]) ordered.push_back(std::move(layer));
    }

    if (state.nested_depth > 0) {
        for (LayerPose& layer : ordered) out.push_back(std::move(layer));
        return;
    }

    // Depth spans nested motions. Preserve priority order at equal depth,
    // and insert stencil writes only after the final color order is known.
    std::stable_sort(ordered.begin(), ordered.end(),
                     [](const LayerPose& a, const LayerPose& b) {
                         return a.depth < b.depth;
                     });

    // Top-level motion: emit mask-write passes right before each masked group
    // so overlapping or interleaved mask groups never overwrite each other in
    // the stencil buffer, and unresolved mask groups fall back to unconstrained.
    std::uint32_t next_ref = 1;
    std::uint32_t active_written_group = 0;
    for (LayerPose& layer : ordered) {
        if (layer.has_stencil) {
            const std::uint32_t group_id = layer.stencil_ref;
            if (group_id == 0 || group_id >= state.mask_groups.size()) {
                layer.stencil_ref = 0;
                layer.has_stencil = false;
            } else {
                MaskGroup& group = state.mask_groups[group_id];
                // A resolved source can have no drawable frame at this tick
                // (e.g. the white of a closed eye). Its mask covers nothing.
                if (group.writes.empty()) continue;
                if (group.assigned_ref == 0) {
                    if (next_ref <= 255u) {
                        group.assigned_ref = next_ref++;
                    }
                }
                if (group.assigned_ref == 0) {
                    layer.stencil_ref = 0;
                    layer.has_stencil = false;
                } else {
                    if (active_written_group != group_id) {
                        for (LayerPose write_pose : group.writes) {
                            write_pose.stencil_ref = group.assigned_ref;
                            write_pose.has_stencil = false;
                            out.push_back(std::move(write_pose));
                        }
                        active_written_group = group_id;
                    }
                    layer.stencil_ref = group.assigned_ref;
                    layer.has_stencil = true;
                }
            }
        }
        out.push_back(std::move(layer));
    }
}

} // namespace

Result<Pose> Evaluator::Evaluate(const Model& model, const AnimationState& state) {
    core::VariableTable variables;
    variables.Bind(model);
    for (const VariableValue& value : state.variables) {
        if (!std::isfinite(value.value)) continue;
        // TODO(variable): a state value masks the model default for the whole
        // frame; per-frame timeline overrides are not wired in yet.
        variables.Set(value.id, value.value);
    }

    Pose pose;
    const float playback_time = std::isfinite(state.time) ? state.time : 0.0f;

    for (const Object& object : model.objects) {
        if (!state.object.empty() && object.name != state.object) continue;
        std::vector<const Motion*> motions = SelectLayeredMotions(object);
        if (!state.motion.empty()) {
            motions.clear();
            for (const Motion& motion : object.motions) {
                if (motion.name == state.motion) {
                    motions.push_back(&motion);
                    break;
                }
            }
        }
        for (const Motion* motion : motions) {
            EvalState eval{model, variables, state.named_variables, {}, {},
                           ComposeStageMatrix(state.stage), 0, {}, 0};
            const int motion_index = static_cast<int>(motion - object.motions.data());
            // Variable-driven characters store their pose tree at tick zero of
            // metadata.base. Advancing into its empty end key hides the tree.
            // Parameterized nodes still sample the current variable values.
            const bool base_pose = !model.metadata.variables.empty() &&
                                   object.name == model.metadata.chara &&
                                   motion->name == model.metadata.motion;
            EvaluateMotion(*motion, object.name, motion_index,
                           base_pose ? 0.0f : playback_time, eval, pose.layers);
        }
    }

    for (std::size_t i = 0; i < pose.layers.size(); ++i) {
        pose.layers[i].layer = static_cast<int>(i);
    }

    return Result<Pose>::Success(std::move(pose));
}

} // namespace emoteplayer
