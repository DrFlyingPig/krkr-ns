#pragma once

// E-mote 3.03 model loader.
//
// Input is the PsbValue tree produced by the format layer; no bytes, no I/O and
// no engine state are touched here. The loader is deliberately strict about
// structure (types, list lengths, reference indices, nesting depth) because the
// core evaluator indexes these tables directly afterwards. Values that the
// reference implementation never interpreted stay raw: nothing in this file
// assigns meaning to Frame::blend, Frame::bp, Frame::zcc/ccc,
// Node::inherit_mask, Node::stencil_type or Node::stencil_composite_layers
// beyond keeping them.
//
// The returned Model borrows ByteView handles for icon pixel/palette chunks, so
// whatever owns the PSB payload must outlive the Model.

#include "emoteplayer/format.h"
#include "emoteplayer/model.h"
#include "emoteplayer/status.h"

#include <cstddef>
#include <cstdint>

namespace emoteplayer {

// Bounds applied while walking the value tree. Defaults are larger than any
// shipped E-mote model seen so far and small enough that a corrupt file cannot
// exhaust memory or the stack.
struct ModelLoadOptions {
    std::size_t max_node_depth = 64;
    std::size_t max_nodes = 65536;
    std::size_t max_frames = 262144;
};

// Optional load counters, filled only when the load succeeds.
struct ModelLoadStats {
    std::uint32_t objects = 0;
    std::uint32_t motions = 0;
    std::uint32_t nodes = 0;
    std::uint32_t frames = 0;
    std::uint32_t icons = 0;
    std::uint32_t unresolved_mask_layers = 0;
};

// Gate: root.version ~= 3.03, spec in {"krkr","win"}, metadata.format ==
// "emote", metadata.version == 1. A mismatch is Unsupported; structural damage
// is Parse.
Result<Model> LoadModel(const PsbValue& root);

Result<Model> LoadModel(const PsbValue& root, const ModelLoadOptions& options, ModelLoadStats* stats);

} // namespace emoteplayer
