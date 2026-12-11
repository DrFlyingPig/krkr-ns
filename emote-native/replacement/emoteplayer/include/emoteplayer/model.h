#pragma once

#include "emoteplayer/format.h"
#include "emoteplayer/types.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace emoteplayer {

struct VariableDef {
    std::string name;
    float begin = 0.0f;
    float end = 0.0f;
    int division = 1;
};

// Raw per-frame values. Curves are kept unresolved until the core evaluator
// knows the interpolation semantics; do not assume smoothstep here.
struct Frame {
    float time = 0.0f;
    std::uint16_t type = 0;

    // The PSB frame carried a "content" dict. Frames without content keep their
    // keyframe slot (the legacy frame list is positional and type-checked near
    // its tail) but carry no transform, so the evaluator must skip them.
    // Defaults to true so synthetic unit-test frames are active unless cleared.
    bool has_content = true;

    float coord_x = 0.0f;
    float coord_y = 0.0f;
    float coord_z = 0.0f;
    float angle = 0.0f;
    // Legacy names: sx/sy are shear, zx/zy are scale.
    float slant_x = 0.0f;
    float slant_y = 0.0f;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    float origin_x = 0.0f;
    float origin_y = 0.0f;
    float opacity = 1.0f;
    float time_offset = 0.0f;

    std::uint32_t mask = 0;
    int blend = 0;
    std::uint32_t color = 0xFFFFFFFFu;
    int source = -1;

    // Raw content src path: "src/<source>/<icon>" (also resolved into
    // `source`), "motion/<object>/<motion>" for nested motions, "shape/..." for
    // shape nodes. Empty when the frame references nothing.
    std::string src;

    std::array<float, 32> bp{};
    bool has_patch = false;
    Rect blank_surface{}; // Anchor x/y and dimensions of a blank parent surface.

    // Raw curve descriptors (zcc/ccc). Interpreted by core, never by loader.
    // Layout: [0,1] = c, [2,5] = x, [6,9] = y.
    std::array<float, 10> zcc{};
    std::array<float, 10> ccc{};
};

struct Node {
    int type = 0;
    int mesh_combine = 0;
    int mesh_division = 10;
    int mesh_transform = 0;
    std::uint32_t inherit_mask = 0x20007FCu;
    std::uint32_t sync_child_mask = 0;
    int stencil_type = 0;
    bool parameterized = false;
    bool removed = false;
    int parameter_index = -1;
    std::string label;

    std::vector<std::uint32_t> stencil_composite_layers;
    std::vector<Frame> frames;
    std::vector<Node> children;
};

struct Motion {
    std::string name;
    float last_time = 0.0f;
    int layer = 0;
    float loop_time = 0.0f;
    float self_sync_time = 0.0f;
    float sync_time = 0.0f;

    // Legacy draw-order permutation: indices into this motion's depth-first
    // node list (the same index space Node::stencil_composite_layers uses).
    // Empty keeps the tree order.
    std::vector<int> priority;

    // Legacy parameterIdx into `parameters`; -1 when the motion is not
    // parameterized.
    int parameter = -1;

    // Legacy per-motion parameter table: id / rangeBegin / rangeEnd / division.
    std::vector<VariableDef> parameters;

    std::vector<Node> nodes;
};

struct Object {
    std::string name;
    std::vector<Motion> motions;
};

struct IconSource {
    std::uint32_t source_id = 0;
    int left = 0;
    int top = 0;
    int origin_x = 0;
    int origin_y = 0;
    int width = 0;
    int height = 0;
    int tex_width = 0;
    int tex_height = 0;

    // 0 = direct RGBA (krkr plain, or win "RGBA8"), 1 = palette indices
    // (krkr with a `pal` chunk), 2 = unsupported/unknown tag.
    int type = 0;

    // 0 = uncompressed, 1 = RL, 2 = cropped texture region (win).
    int compress = 0;

    // True for spec=="krkr" icons whose raw PSB pixels/palette are BGRA
    // (legacy emotefile.cpp:1522 colorType==0); false for spec=="win" RGBA8.
    bool bgra_source = false;

    // Pixel and palette chunk bytes. These borrow the PSB payload: the caller
    // must keep the source buffer alive for as long as the Model is used.
    ByteView pixel;
    ByteView palette;
};

struct Metadata {
    std::string chara;
    std::string motion;
    float scale = 1.0f;
    int width = 0;
    int height = 0;
    // True when the PSB had no metadata dict (standalone .mtn file; legacy
    // emotefile::isMotion). Controls 0..255 opacity scaling and finite motion
    // end-frame hold semantics.
    bool standalone_motion = false;
    std::vector<VariableDef> variables;
};

struct Model {
    Metadata metadata;
    std::vector<Object> objects;
    std::vector<IconSource> icons;

    const Object* FindObject(const std::string& name) const noexcept {
        for (const auto& object : objects) {
            if (object.name == name) return &object;
        }
        return nullptr;
    }

    const Motion* FindMotion(const std::string& object_name, const std::string& motion_name) const noexcept {
        const Object* object = FindObject(object_name);
        if (object == nullptr) return nullptr;
        for (const auto& motion : object->motions) {
            if (motion.name == motion_name) return &motion;
        }
        return nullptr;
    }
};

} // namespace emoteplayer
