#pragma once

#include "emoteplayer/model.h"
#include "emoteplayer/status.h"

#include <cstdint>
#include <string>
#include <vector>

namespace emoteplayer {

// Per-player placement in model pixels. The legacy player applies these to the
// root render method, not to the projection: coordinates and scale are part of
// the model transform, while the surface size stays the host's viewport.
struct Stage {
    float x = 0.0f;
    float y = 0.0f;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    float angle = 0.0f;
    float zoom_x = 1.0f;
    float zoom_y = 1.0f;
    float slant_x = 0.0f;
    float slant_y = 0.0f;
    bool flip_x = false;
    bool flip_y = false;
    // Optional draw affine matrix set via setDrawAffineTranslateMatrix(a,b,c,d,tx,ty)
    // and target projection origin offset (orgX - width/2, orgY - height/2).
    Mat3 affine{};
    float origin_x = 0.0f;
    float origin_y = 0.0f;
};

struct VariableValue {
    std::uint32_t id = 0;
    float value = 0.0f;
};

struct NamedVariableValue {
    std::string name;
    float value = 0.0f;
};

struct AnimationState {
    float time = 0.0f;
    std::vector<VariableValue> variables;
    std::vector<NamedVariableValue> named_variables;
    // Empty means "evaluate every object/motion" (the composition form used by
    // the reference motion table). A runtime that plays a single motion sets
    // both names so unrelated motions in the same object stay silent.
    std::string object;
    std::string motion;
    Stage stage;
};

// A resolved quad for one layer. Vertices are in the surface's pixel space;
// the GPU backend owns orientation, stencil and blending.
struct LayerPose {
    int layer = 0;
    int motion_index = -1;
    int node_index = -1;
    int source = -1;
    Rect source_rect{};
    std::array<Point, 4> quad{};
    float opacity = 1.0f;
    int blend = 0;
    std::uint32_t color = 0xFFFFFFFFu;
    std::uint32_t stencil_ref = 0;
    bool has_stencil = false;
    float depth = 0.0f;
    int subdivisions = 1;
    std::vector<Point> grid;
};

struct Pose {
    std::vector<LayerPose> layers;
};

class Evaluator {
public:
    static Result<Pose> Evaluate(const Model& model, const AnimationState& state);
};

} // namespace emoteplayer
