#include "model_loader.h"
#include <charconv>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace emoteplayer {
namespace {

constexpr double kExpectedPsbVersion = 3.03;
constexpr double kExpectedMetadataVersion = 1.0;
constexpr double kVersionTolerance = 1.0e-3;

// IconSource::compress encoding, mirrored from the reference decoder branches:
// krkr reads a string ("none" / "RL"), win never reads one and crops the
// texture instead.
constexpr int kIconCompressNone = 0;
constexpr int kIconCompressRl = 1;
constexpr int kIconCompressCropped = 2;

// IconSource::type encoding: plain RGBA, palette indices, unsupported tag.
constexpr int kIconTypeDirect = 0;
constexpr int kIconTypePalette = 1;
constexpr int kIconTypeUnsupported = 2;

const PsbValue* FindKey(const PsbValue& dict, const char* key) {
    for (const auto& entry : dict.dict) {
        if (entry.first == key) return &entry.second;
    }
    return nullptr;
}

// Walks the value tree once and turns it into Model. Every failure latches the
// first Status and unwinds through `false`, so the caller always sees the
// deepest error message instead of a generic one.
class ModelLoader {
public:
    ModelLoader(const ModelLoadOptions& options, ModelLoadStats& stats)
        : options_(options), stats_(stats) {}

    Result<Model> Run(const PsbValue& root) {
        stats_ = ModelLoadStats();
        if (!CheckHeader(root)) return Error();

        Model model;
        if (!ParseMetadata(root, model)) return Error();
        if (!ParseSources(root, model)) return Error();
        CollectRemovedLayers(root);
        if (!ParseObjects(root, model)) return Error();
        return Result<Model>::Success(std::move(model));
    }

private:
    bool Fail(Code code, const char* message) {
        if (status_.ok()) status_ = Status::Error(code, message);
        return false;
    }

    Result<Model> Error() const { return Result<Model>::Error(status_.code, status_.message); }

    // Optional scalar fields: absent keeps the caller's default, present but of
    // the wrong type is corrupt data. A Null value counts as absent, matching
    // the reference readers which keep the default when parseNumber/parseReal
    // fail on a Null node.
    bool ReadReal(const PsbValue& dict, const char* key, float& out) {
        const PsbValue* value = FindKey(dict, key);
        if (value == nullptr || value->IsNull()) return true;
        if (!value->IsNumber()) return Fail(Code::Parse, "model: numeric field has wrong type");
        out = static_cast<float>(value->AsNumber());
        return true;
    }

    bool ReadInt(const PsbValue& dict, const char* key, int& out) {
        const PsbValue* value = FindKey(dict, key);
        if (value == nullptr || value->IsNull()) return true;
        if (!value->IsNumber()) return Fail(Code::Parse, "model: integer field has wrong type");
        const double number = value->AsNumber();
        if (number < -2147483648.0 || number > 2147483647.0) {
            return Fail(Code::Parse, "model: integer field is out of range");
        }
        out = static_cast<int>(number);
        return true;
    }

    bool ReadUint32(const PsbValue& dict, const char* key, std::uint32_t& out) {
        const PsbValue* value = FindKey(dict, key);
        if (value == nullptr || value->IsNull()) return true;
        if (!value->IsNumber()) return Fail(Code::Parse, "model: unsigned field has wrong type");
        const double number = value->AsNumber();
        // PSB stores 32-bit bitmasks/colors (e.g. 0xFFFFFFFF as -1) using signed
        // integer tags; legacy emotefile.cpp casts int64_t to uint32_t directly.
        if (number < -2147483648.0 || number > 4294967295.0) {
            return Fail(Code::Parse, "model: unsigned field is out of range");
        }
        out = number < 0.0
                  ? static_cast<std::uint32_t>(static_cast<std::int32_t>(number))
                  : static_cast<std::uint32_t>(number);
        return true;
    }

    bool ReadString(const PsbValue& dict, const char* key, std::string& out) {
        const PsbValue* value = FindKey(dict, key);
        if (value == nullptr || value->IsNull()) return true;
        if (value->type != PsbType::String) return Fail(Code::Parse, "model: string field has wrong type");
        out = value->text;
        return true;
    }

    bool ReadNumbers(const PsbValue& list, std::size_t expected, float* out) {
        if (list.type != PsbType::Array || list.array.size() != expected) {
            return Fail(Code::Parse, "model: numeric list has wrong length");
        }
        for (std::size_t i = 0; i < expected; ++i) {
            if (!list.array[i].IsNumber()) {
                return Fail(Code::Parse, "model: numeric list holds a non-number");
            }
            out[i] = static_cast<float>(list.array[i].AsNumber());
        }
        return true;
    }

    bool CheckHeader(const PsbValue& root);
    bool ParseMetadata(const PsbValue& root, Model& model);
    bool ParseSources(const PsbValue& root, Model& model);
    void CollectRemovedLayers(const PsbValue& root);
    bool ParseObjects(const PsbValue& root, Model& model);
    bool ParseObject(const PsbValue& value, Object& out);
    bool ParseMotion(const PsbValue& value, const std::string& object_name, Motion& out);
    bool ParseNode(const PsbValue& value, int depth, Node& out);
    bool ParseFrame(const PsbValue& value, Frame& out);
    bool ParseFrameContent(const PsbValue& content, Frame& out);
    bool ParseFrameSource(const PsbValue& content, Frame& out);
    bool ParseCurve(const PsbValue& content, const char* key, std::array<float, 10>& out);
    bool FinishMotion(const PsbValue& value, const std::string& object_name, Motion& out);
    bool ResolveMaskLayers(const PsbValue& values,
                           std::vector<Node>& nodes,
                           const std::unordered_map<std::string, std::uint32_t>& labels);

    const ModelLoadOptions& options_;
    ModelLoadStats& stats_;
    Status status_ = Status::Success();
    bool is_krkr_ = true;
    bool standalone_motion_ = false;
    std::unordered_map<std::string, int> icon_index_;
    struct RemovedLayer {
        std::string object;
        std::string motion;
        std::string label;
    };
    std::vector<RemovedLayer> removed_layers_;
};

bool ModelLoader::CheckHeader(const PsbValue& root) {
    if (root.type != PsbType::Dict) return Fail(Code::Parse, "model: root is not a dict");

    const PsbValue* version = FindKey(root, "version");
    if (version == nullptr) return Fail(Code::Unsupported, "model: missing version");
    if (!version->IsNumber()) return Fail(Code::Parse, "model: version is not numeric");
    if (std::fabs(version->AsNumber() - kExpectedPsbVersion) > kVersionTolerance) {
        return Fail(Code::Unsupported, "model: unsupported version");
    }

    const PsbValue* spec = FindKey(root, "spec");
    if (spec == nullptr) return Fail(Code::Unsupported, "model: missing spec");
    if (spec->type != PsbType::String) return Fail(Code::Parse, "model: spec is not a string");
    if (spec->text != "krkr" && spec->text != "win") {
        return Fail(Code::Unsupported, "model: unsupported spec");
    }
    is_krkr_ = spec->text == "krkr";

    // A file without metadata is a stand-alone motion file; it carries the
    // same objects/sources/motions as an emote file but no character metadata.
    // The original plugin accepts this shape (root id "motion"), so treat it
    // as a supported variant rather than a different format.
    const PsbValue* metadata = FindKey(root, "metadata");
    if (metadata == nullptr || metadata->IsNull()) {
        standalone_motion_ = true;
        return true;
    }
    if (metadata->type != PsbType::Dict) return Fail(Code::Parse, "model: metadata is not a dict");

    const PsbValue* format = FindKey(*metadata, "format");
    if (format == nullptr) return Fail(Code::Unsupported, "model: missing metadata.format");
    if (format->type != PsbType::String) return Fail(Code::Parse, "model: metadata.format is not a string");
    if (format->text != "emote") return Fail(Code::Unsupported, "model: metadata.format is not emote");

    const PsbValue* metadata_version = FindKey(*metadata, "version");
    if (metadata_version == nullptr) return Fail(Code::Unsupported, "model: missing metadata.version");
    if (!metadata_version->IsNumber()) return Fail(Code::Parse, "model: metadata.version is not numeric");
    if (std::fabs(metadata_version->AsNumber() - kExpectedMetadataVersion) > kVersionTolerance) {
        return Fail(Code::Unsupported, "model: unsupported metadata.version");
    }
    return true;
}

bool ModelLoader::ParseMetadata(const PsbValue& root, Model& model) {
    const PsbValue* metadata = FindKey(root, "metadata");
    if (metadata == nullptr || metadata->IsNull()) {
        model.metadata.standalone_motion = true;
        // Stand-alone motion files still carry the screen rectangle used by
        // layout/blank layers; everything else keeps its defaults.
        const PsbValue* screen = FindKey(root, "screenSize");
        if (screen != nullptr) {
            if (screen->type != PsbType::Dict) return Fail(Code::Parse, "model: screenSize is not a dict");
            if (!ReadInt(*screen, "width", model.metadata.width)) return false;
            if (!ReadInt(*screen, "height", model.metadata.height)) return false;
        }
        return true;
    }
    if (metadata->type != PsbType::Dict) return Fail(Code::Parse, "model: metadata is not a dict");

    const PsbValue* base = FindKey(*metadata, "base");
    if (base != nullptr) {
        if (base->type != PsbType::Dict) return Fail(Code::Parse, "model: metadata.base is not a dict");
        if (!ReadString(*base, "chara", model.metadata.chara)) return false;
        if (!ReadString(*base, "motion", model.metadata.motion)) return false;
        if (!ReadReal(*base, "scale", model.metadata.scale)) return false;
    }
    // metadata.scale wins over base.scale when both exist; the reference
    // implementation never assigned this field, so the key is unverified.
    if (!ReadReal(*metadata, "scale", model.metadata.scale)) return false;

    const PsbValue* screen = FindKey(root, "screenSize");
    if (screen != nullptr) {
        if (screen->type != PsbType::Dict) return Fail(Code::Parse, "model: screenSize is not a dict");
        if (!ReadInt(*screen, "width", model.metadata.width)) return false;
        if (!ReadInt(*screen, "height", model.metadata.height)) return false;
    }

    const PsbValue* variables = FindKey(*metadata, "variableList");
    if (variables == nullptr) return true;
    if (variables->type != PsbType::Array) return Fail(Code::Parse, "model: variableList is not a list");
    model.metadata.variables.reserve(variables->array.size());
    for (const PsbValue& item : variables->array) {
        if (item.type != PsbType::Dict) return Fail(Code::Parse, "model: variable entry is not a dict");
        VariableDef def;
        // emoteVar member defaults in the reference header.
        def.begin = 0.0f;
        def.end = 1.0f;
        def.division = 0;
        if (!ReadString(item, "label", def.name)) return false;
        if (!ReadReal(item, "rangeBegin", def.begin)) return false;
        if (!ReadReal(item, "rangeEnd", def.end)) return false;
        if (!ReadInt(item, "division", def.division)) return false;
        model.metadata.variables.push_back(std::move(def));
    }
    return true;
}

bool ModelLoader::ParseSources(const PsbValue& root, Model& model) {
    const PsbValue* sources = FindKey(root, "source");
    if (sources == nullptr) return true;
    if (sources->type != PsbType::Dict) return Fail(Code::Parse, "model: source table is not a dict");

    std::uint32_t source_id = 0;
    for (const auto& entry : sources->dict) {
        if (entry.second.type != PsbType::Dict) {
            return Fail(Code::Parse, "model: source entry is not a dict");
        }

        int tex_width = 0;
        int tex_height = 0;
        // krkr has no texture table at all; only win files crop a region.
        bool texture_is_rgba8 = false;
        bool has_texture = false;
        const PsbValue* texture = FindKey(entry.second, "texture");
        if (texture != nullptr) {
            if (texture->type != PsbType::Dict) {
                return Fail(Code::Parse, "model: source texture is not a dict");
            }
            has_texture = true;
            if (!ReadInt(*texture, "width", tex_width)) return false;
            if (!ReadInt(*texture, "height", tex_height)) return false;
            std::string texture_type;
            if (!ReadString(*texture, "type", texture_type)) return false;
            texture_is_rgba8 = texture_type == "RGBA8";
        }

        const PsbValue* icons = FindKey(entry.second, "icon");
        if (icons != nullptr) {
            if (icons->type != PsbType::Dict) {
                return Fail(Code::Parse, "model: source icon table is not a dict");
            }
            const std::string prefix = "src/" + entry.first + "/";
            for (const auto& icon_entry : icons->dict) {
                if (icon_entry.second.type != PsbType::Dict) {
                    return Fail(Code::Parse, "model: icon is not a dict");
                }

                IconSource icon;
                icon.source_id = source_id;
                icon.bgra_source = is_krkr_;
                icon.tex_width = tex_width;
                icon.tex_height = tex_height;

                int number = 0;
                if (!ReadInt(icon_entry.second, "originX", number)) return false;
                icon.origin_x = number;
                if (!ReadInt(icon_entry.second, "originY", number)) return false;
                icon.origin_y = number;
                if (!ReadInt(icon_entry.second, "width", number)) return false;
                icon.width = number;
                if (!ReadInt(icon_entry.second, "height", number)) return false;
                icon.height = number;
                if (!ReadInt(icon_entry.second, "left", number)) return false;
                icon.left = number;
                if (!ReadInt(icon_entry.second, "top", number)) return false;
                icon.top = number;

                if (is_krkr_) {
                    std::string compress;
                    if (!ReadString(icon_entry.second, "compress", compress)) return false;
                    if (compress.empty() || compress == "none") {
                        icon.compress = kIconCompressNone;
                    } else if (compress == "RL") {
                        icon.compress = kIconCompressRl;
                    } else {
                        icon.compress = kIconCompressCropped;
                    }
                    icon.type = FindKey(icon_entry.second, "pal") != nullptr
                                    ? kIconTypePalette
                                    : kIconTypeDirect;
                } else {
                    icon.compress = kIconCompressCropped;
                    icon.type = texture_is_rgba8 ? kIconTypeDirect : kIconTypeUnsupported;
                    if (!has_texture) icon.type = kIconTypeUnsupported;
                }

                const PsbValue* pixel = FindKey(icon_entry.second, "pixel");
                if (pixel != nullptr) {
                    if (pixel->type != PsbType::Resource) {
                        return Fail(Code::Parse, "model: icon pixel is not a resource");
                    }
                    icon.pixel = pixel->resource;
                }
                const PsbValue* palette = FindKey(icon_entry.second, "pal");
                if (palette != nullptr) {
                    if (palette->type != PsbType::Resource) {
                        return Fail(Code::Parse, "model: icon palette is not a resource");
                    }
                    icon.palette = palette->resource;
                }

                // Duplicate keys keep the first occurrence, matching a map insert
                // in the reference implementation.
                icon_index_.emplace(prefix + icon_entry.first, static_cast<int>(model.icons.size()));
                model.icons.push_back(std::move(icon));
                ++stats_.icons;
            }
        }
        ++source_id;
    }
    return true;
}

void ModelLoader::CollectRemovedLayers(const PsbValue& root) {
    const PsbValue* metadata = FindKey(root, "metadata");
    if (metadata == nullptr) return;
    const PsbValue* attrcomp = FindKey(*metadata, "attrcomp");
    if (attrcomp == nullptr || attrcomp->type != PsbType::Array) return;

    // Legacy emotefile marks matching layers for all nonpositive removal entries.
    for (const PsbValue& attribute : attrcomp->array) {
        const PsbValue* data = FindKey(attribute, "data");
        if (data == nullptr) continue;
        const PsbValue* remove = FindKey(*data, "remove");
        if (remove == nullptr || remove->type != PsbType::Array) continue;
        for (const PsbValue& entry : remove->array) {
            const PsbValue* value = FindKey(entry, "value");
            if (!value || !value->IsNumber() || !(value->AsNumber() <= 0.0)) continue;
            const PsbValue* id = FindKey(entry, "id");
            if (id == nullptr) continue;
            const PsbValue* object = FindKey(*id, "chara");
            const PsbValue* motion = FindKey(*id, "motion");
            const PsbValue* layer = FindKey(*id, "layer");
            if (object == nullptr || object->type != PsbType::String ||
                motion == nullptr || motion->type != PsbType::String ||
                layer == nullptr || layer->type != PsbType::String) continue;
            removed_layers_.push_back({object->text, motion->text, layer->text});
        }
    }
}

bool ModelLoader::ParseObjects(const PsbValue& root, Model& model) {
    const PsbValue* objects = FindKey(root, "object");
    if (objects == nullptr) return Fail(Code::Parse, "model: missing object table");
    if (objects->type != PsbType::Dict) return Fail(Code::Parse, "model: object table is not a dict");

    model.objects.reserve(objects->dict.size());
    for (const auto& entry : objects->dict) {
        Object object;
        object.name = entry.first;
        if (!ParseObject(entry.second, object)) return false;
        model.objects.push_back(std::move(object));
        ++stats_.objects;
    }
    return true;
}

bool ModelLoader::ParseObject(const PsbValue& value, Object& out) {
    if (value.type != PsbType::Dict) return Fail(Code::Parse, "model: object is not a dict");

    const PsbValue* motions = FindKey(value, "motion");
    if (motions == nullptr) return true;
    if (motions->type != PsbType::Dict) return Fail(Code::Parse, "model: object motion table is not a dict");

    out.motions.reserve(motions->dict.size());
    for (const auto& entry : motions->dict) {
        Motion motion;
        motion.name = entry.first;
        if (!ParseMotion(entry.second, out.name, motion)) return false;
        out.motions.push_back(std::move(motion));
        ++stats_.motions;
    }
    return true;
}

bool ModelLoader::ParseMotion(const PsbValue& value, const std::string& object_name,
                              Motion& out) {
    if (value.type != PsbType::Dict) return Fail(Code::Parse, "model: motion is not a dict");

    if (!ReadReal(value, "lastTime", out.last_time)) return false;
    if (!ReadReal(value, "loopTime", out.loop_time)) return false;

    const PsbValue* layer = FindKey(value, "layer");
    if (layer != nullptr && !layer->IsNull()) {
        if (layer->type != PsbType::Array) return Fail(Code::Parse, "model: motion layer is not a list");
        out.nodes.reserve(layer->array.size());
        for (const PsbValue& node : layer->array) {
            out.nodes.emplace_back();
            if (!ParseNode(node, 0, out.nodes.back())) return false;
        }
    }

    const PsbValue* parameters = FindKey(value, "parameter");
    if (parameters != nullptr && !parameters->IsNull()) {
        if (parameters->type != PsbType::Array) {
            return Fail(Code::Parse, "model: motion parameter table is not a list");
        }
        for (const PsbValue& item : parameters->array) {
            if (item.type != PsbType::Dict) return Fail(Code::Parse, "model: parameter entry is not a dict");
            VariableDef def;
            def.begin = 0.0f;
            def.end = 1.0f;
            def.division = 0;
            if (!ReadString(item, "id", def.name)) return false;
            if (!ReadReal(item, "rangeBegin", def.begin)) return false;
            if (!ReadReal(item, "rangeEnd", def.end)) return false;
            if (!ReadInt(item, "division", def.division)) return false;
            out.parameters.push_back(std::move(def));
        }
    }

    const PsbValue* parameterize = FindKey(value, "parameterize");
    if (parameterize != nullptr && !parameterize->IsNull()) {
        if (parameterize->IsNumber()) {
            const double number = parameterize->AsNumber();
            if (number < 0.0 || number > 2147483647.0) {
                return Fail(Code::Parse, "model: motion parameterize is out of range");
            }
            out.parameter = static_cast<int>(number);
        } else if (parameterize->type == PsbType::Dict) {
            // Reference motion files carry the range inline; keep it as entry 0.
            VariableDef def;
            def.begin = 0.0f;
            def.end = 1.0f;
            def.division = 0;
            if (!ReadString(*parameterize, "id", def.name)) return false;
            if (!ReadReal(*parameterize, "rangeBegin", def.begin)) return false;
            if (!ReadReal(*parameterize, "rangeEnd", def.end)) return false;
            if (!ReadInt(*parameterize, "discretization", def.division)) return false;
            out.parameters.push_back(std::move(def));
            out.parameter = 0;
        } else {
            return Fail(Code::Parse, "model: motion parameterize has an unusable type");
        }
    }

    // Only the head entry of the priority list is used, matching the reference
    // implementation which reads priority[0].content.
    const PsbValue* priority = FindKey(value, "priority");
    if (priority != nullptr && !priority->IsNull()) {
        if (priority->type != PsbType::Array) {
            return Fail(Code::Parse, "model: motion priority is not a list");
        }
        if (!priority->array.empty()) {
            const PsbValue& head = priority->array.front();
            if (head.type != PsbType::Dict) {
                return Fail(Code::Parse, "model: motion priority entry is not a dict");
            }
            const PsbValue* content = FindKey(head, "content");
            if (content != nullptr) {
                if (content->type != PsbType::Array) {
                    return Fail(Code::Parse, "model: motion priority content is not a list");
                }
                out.priority.reserve(content->array.size());
                for (const PsbValue& item : content->array) {
                    if (!item.IsNumber()) {
                        return Fail(Code::Parse, "model: motion priority holds a non-number");
                    }
                    const double number = item.AsNumber();
                    if (number < 0.0 || number > 2147483647.0) {
                        return Fail(Code::Parse, "model: motion priority index is out of range");
                    }
                    out.priority.push_back(static_cast<int>(number));
                }
            }
        }
    }

    return FinishMotion(value, object_name, out);
}

bool ModelLoader::ParseNode(const PsbValue& value, int depth, Node& out) {
    if (value.type != PsbType::Dict) return Fail(Code::Parse, "model: node is not a dict");
    if (static_cast<std::size_t>(depth) > options_.max_node_depth) {
        return Fail(Code::Parse, "model: node depth limit exceeded");
    }
    if (static_cast<std::size_t>(++stats_.nodes) > options_.max_nodes) {
        return Fail(Code::Parse, "model: node count limit exceeded");
    }

    if (!ReadInt(value, "type", out.type)) return false;
    if (!ReadInt(value, "meshCombine", out.mesh_combine)) return false;
    if (!ReadInt(value, "meshDivision", out.mesh_division)) return false;
    if (!ReadInt(value, "meshTransform", out.mesh_transform)) return false;
    if (!ReadInt(value, "stencilType", out.stencil_type)) return false;
    if (!ReadUint32(value, "meshSyncChildMask", out.sync_child_mask)) return false;
    if (!ReadUint32(value, "inheritMask", out.inherit_mask)) return false;

    const PsbValue* parameterize = FindKey(value, "parameterize");
    if (parameterize != nullptr && !parameterize->IsNull()) {
        if (!parameterize->IsNumber()) {
            return Fail(Code::Parse, "model: node parameterize is not a number");
        }
        const double number = parameterize->AsNumber();
        if (number < 0.0 || number > 2147483647.0) {
            return Fail(Code::Parse, "model: node parameterize is out of range");
        }
        out.parameterized = true;
        out.parameter_index = static_cast<int>(number);
    }

    if (!ReadString(value, "label", out.label)) return false;

    const PsbValue* frames = FindKey(value, "frameList");
    if (frames != nullptr && !frames->IsNull()) {
        if (frames->type != PsbType::Array) {
            return Fail(Code::Parse, "model: node frameList is not a list");
        }
        out.frames.reserve(frames->array.size());
        for (const PsbValue& frame : frames->array) {
            out.frames.emplace_back();
            if (!ParseFrame(frame, out.frames.back())) return false;
        }
    }

    const PsbValue* children = FindKey(value, "children");
    if (children != nullptr && !children->IsNull()) {
        if (children->type != PsbType::Array) {
            return Fail(Code::Parse, "model: node children is not a list");
        }
        out.children.reserve(children->array.size());
        for (const PsbValue& child : children->array) {
            out.children.emplace_back();
            if (!ParseNode(child, depth + 1, out.children.back())) return false;
        }
    }
    return true;
}

bool ModelLoader::ParseFrame(const PsbValue& value, Frame& out) {
    if (value.type != PsbType::Dict) return Fail(Code::Parse, "model: frame is not a dict");
    if (static_cast<std::size_t>(++stats_.frames) > options_.max_frames) {
        return Fail(Code::Parse, "model: frame count limit exceeded");
    }

    if (!ReadReal(value, "time", out.time)) return false;

    int type = 0;
    if (!ReadInt(value, "type", type)) return false;
    if (type < 0 || type > 65535) return Fail(Code::Parse, "model: frame type is out of range");
    out.type = static_cast<std::uint16_t>(type);

    const PsbValue* content = FindKey(value, "content");
    if (content == nullptr || content->IsNull()) {
        out.has_content = false;
        return true;
    }
    if (content->type != PsbType::Dict) return Fail(Code::Parse, "model: frame content is not a dict");
    out.has_content = true;
    return ParseFrameContent(*content, out);
}

bool ModelLoader::ParseFrameContent(const PsbValue& content, Frame& out) {
    const PsbValue* coord = FindKey(content, "coord");
    if (coord != nullptr && !coord->IsNull()) {
        float values[3] = {0.0f, 0.0f, 0.0f};
        if (!ReadNumbers(*coord, 3, values)) return false;
        out.coord_x = values[0];
        out.coord_y = values[1];
        out.coord_z = values[2];
    }

    if (!ReadReal(content, "angle", out.angle)) return false;
    if (!ReadReal(content, "sx", out.slant_x)) return false;
    if (!ReadReal(content, "sy", out.slant_y)) return false;
    if (!ReadReal(content, "zx", out.scale_x)) return false;
    if (!ReadReal(content, "zy", out.scale_y)) return false;
    if (!ReadReal(content, "ox", out.origin_x)) return false;
    if (!ReadReal(content, "oy", out.origin_y)) return false;
    if (FindKey(content, "opa") != nullptr) {
        if (!ReadReal(content, "opa", out.opacity)) return false;
        // Standalone .mtn files store opa in 0..255 (legacy emotefile.cpp:508-509).
        if (standalone_motion_) out.opacity /= 255.0f;
    }
    if (!ReadUint32(content, "mask", out.mask)) return false;
    if (!ReadInt(content, "bm", out.blend)) return false;
    if (!ReadUint32(content, "color", out.color)) return false;

    const PsbValue* mesh = FindKey(content, "mesh");
    if (mesh != nullptr && !mesh->IsNull()) {
        if (mesh->type != PsbType::Dict) return Fail(Code::Parse, "model: frame mesh is not a dict");
        const PsbValue* bp = FindKey(*mesh, "bp");
        if (bp != nullptr && !bp->IsNull()) {
            if (!ReadNumbers(*bp, 32, out.bp.data())) return false;
            out.has_patch = true;
        }
    }

    if (!ParseCurve(content, "zcc", out.zcc)) return false;
    if (!ParseCurve(content, "ccc", out.ccc)) return false;
    return ParseFrameSource(content, out);
}

bool ModelLoader::ParseCurve(const PsbValue& content, const char* key, std::array<float, 10>& out) {
    const PsbValue* curve = FindKey(content, key);
    if (curve == nullptr || curve->IsNull()) return true;
    if (curve->type != PsbType::Dict) return Fail(Code::Parse, "model: frame curve is not a dict");

    const PsbValue* c = FindKey(*curve, "c");
    const PsbValue* x = FindKey(*curve, "x");
    const PsbValue* y = FindKey(*curve, "y");

    // Multi-segment piecewise cubic Bezier curves (e.g. yuzusourlogo.mtn:
    // c.size() = N > 2 knots, x/y.size() = 3*(N-1)+1 control points). Legacy
    // Kirikiroid2 emotefile.cpp:389-409 only fills single-segment curves
    // (2/4/4) and leaves multi-segment curves as linear fallback.
    if (c != nullptr && !c->IsNull() && c->type == PsbType::Array && c->array.size() > 2) {
        const std::size_t expected_pts = 3 * (c->array.size() - 1) + 1;
        for (const PsbValue& item : c->array) {
            if (!item.IsNumber()) return Fail(Code::Parse, "model: numeric list holds a non-number");
        }
        auto validate_axis = [&](const PsbValue* axis) -> bool {
            if (axis == nullptr || axis->IsNull()) return true;
            if (axis->type != PsbType::Array || axis->array.size() != expected_pts) {
                return Fail(Code::Parse, "model: numeric list has wrong length");
            }
            for (const PsbValue& item : axis->array) {
                if (!item.IsNumber()) return Fail(Code::Parse, "model: numeric list holds a non-number");
            }
            return true;
        };
        if (!validate_axis(x) || !validate_axis(y)) return false;
        return true;
    }

    if (c != nullptr && !c->IsNull() && !ReadNumbers(*c, 2, out.data())) return false;
    if (x != nullptr && !x->IsNull() && !ReadNumbers(*x, 4, out.data() + 2)) return false;
    if (y != nullptr && !y->IsNull() && !ReadNumbers(*y, 4, out.data() + 6)) return false;
    return true;
}

bool ModelLoader::ParseFrameSource(const PsbValue& content, Frame& out) {
    std::string src;
    const PsbValue* src_value = FindKey(content, "src");
    if (src_value != nullptr && !src_value->IsNull()) {
        if (src_value->type != PsbType::String) {
            return Fail(Code::Parse, "model: frame src is not a string");
        }
        src = src_value->text;
    }

    if (is_krkr_) {
        out.src = src;
    } else {
        std::string icon;
        if (!ReadString(content, "icon", icon)) return false;
        const PsbValue* motion = FindKey(content, "motion");
        if (motion != nullptr && motion->type != PsbType::Dict) {
            return Fail(Code::Parse, "model: frame motion is not a dict");
        }
        if (src_value == nullptr) {
            // A win frame without a src key is a layout frame; the reference
            // implementation stores the literal "layout" and the evaluator keys
            // off it.
            out.src = "layout";
        } else if (src.empty()) {
            out.src.clear();
        } else if (src == "blank") {
            out.src = icon.empty() ? "blank" : "blank/" + icon;
        } else if (motion != nullptr) {
            if (!icon.empty()) out.src = "motion/" + src + "/" + icon;
            if (!ReadReal(*motion, "timeOffset", out.time_offset)) return false;
        } else if (!icon.empty()) {
            out.src = "src/" + src + "/" + icon;
        }
    }

    if (out.src.empty()) {
        out.source = -1;
        return true;
    }
    if (out.src.compare(0, 6, "blank/") == 0) {
        // A blank node can deform children in its own pixel coordinate system.
        Rect surface;
        const char* cursor = out.src.data() + 6;
        const char* end = out.src.data() + out.src.size();
        for (int* field : {&surface.w, &surface.h, &surface.x, &surface.y}) {
            const auto parsed = std::from_chars(cursor, end, *field);
            if (parsed.ec != std::errc{}) return true;
            cursor = parsed.ptr;
            if (field != &surface.y) {
                if (cursor == end || *cursor != ':') return true;
                ++cursor;
            }
        }
        if (cursor == end) out.blank_surface = surface;
    }
    if (out.src.compare(0, 4, "src/") == 0) {
        const auto found = icon_index_.find(out.src);
        if (found == icon_index_.end()) {
            // Real .mtn files can reference a shared source that lives in a
            // different model file (for example SD002 parts inside SD010's
            // motion). Keep the frame and let the runtime skip the layer
            // instead of rejecting the whole model.
            out.source = -1;
            return true;
        }
        out.source = found->second;
    }
    // "motion/", "shape/", "blank" and "layout" references stay raw; the
    // evaluator resolves them when it needs them.
    return true;
}

bool ModelLoader::FinishMotion(const PsbValue& value, const std::string& object_name,
                               Motion& out) {
    // Depth-first pre-order flatten: the legacy node list before the priority
    // permutation, and the index space priority/stencil references use.
    std::vector<Node*> flat;
    flat.reserve(out.nodes.size());
    std::vector<Node*> stack;
    for (auto it = out.nodes.rbegin(); it != out.nodes.rend(); ++it) stack.push_back(&*it);
    while (!stack.empty()) {
        Node* node = stack.back();
        stack.pop_back();
        flat.push_back(node);
        for (auto it = node->children.rbegin(); it != node->children.rend(); ++it) {
            stack.push_back(&*it);
        }
    }

    const int parameter_count = static_cast<int>(out.parameters.size());
    if (out.parameter >= 0) {
        if (parameter_count == 0) {
            return Fail(Code::Parse, "model: motion parameterize without a parameter table");
        }
        if (out.parameter >= parameter_count) {
            return Fail(Code::Parse, "model: motion parameter index out of range");
        }
        // The reference implementation pushes the motion index down to every
        // node that has no parameterize of its own.
        for (Node* node : flat) {
            if (!node->parameterized) {
                node->parameterized = true;
                node->parameter_index = out.parameter;
            }
        }
    }
    for (const Node* node : flat) {
        if (!node->parameterized) continue;
        if (node->parameter_index < 0 || node->parameter_index >= parameter_count) {
            return Fail(Code::Parse, "model: node parameter index out of range");
        }
    }

    for (const int index : out.priority) {
        if (index < 0 || static_cast<std::size_t>(index) >= flat.size()) {
            return Fail(Code::Parse, "model: motion priority index does not name a node");
        }
    }

    for (const RemovedLayer& rule : removed_layers_) {
        if (rule.object != object_name || rule.motion != out.name) continue;
        // Legacy getNodeByName searches the priority-reordered node list.
        for (const int index : out.priority) {
            Node& node = *flat[static_cast<std::size_t>(index)];
            if (node.label != rule.label) continue;
            node.removed = true;
            break;
        }
    }

    std::unordered_map<std::string, std::uint32_t> labels;
    labels.reserve(flat.size());
    for (std::size_t i = 0; i < flat.size(); ++i) {
        // First node wins, matching the reference lookup by name.
        labels.emplace(flat[i]->label, static_cast<std::uint32_t>(i));
    }

    const PsbValue* layer = FindKey(value, "layer");
    if (layer != nullptr && !out.nodes.empty()) {
        if (!ResolveMaskLayers(*layer, out.nodes, labels)) return false;
    }

    // The reference implementation keeps a file-wide maximum of content frame
    // times, skipping parameterized nodes. Here it is local to the motion; see
    // emote-native/notes/model.md.
    float sync_time = 0.0f;
    for (const Node* node : flat) {
        if (node->parameterized) continue;
        for (const Frame& frame : node->frames) {
            if (frame.has_content && frame.time > sync_time) sync_time = frame.time;
        }
    }
    out.sync_time = sync_time;
    return true;
}

bool ModelLoader::ResolveMaskLayers(const PsbValue& values,
                                    std::vector<Node>& nodes,
                                    const std::unordered_map<std::string, std::uint32_t>& labels) {
    if (values.type != PsbType::Array || values.array.size() != nodes.size()) {
        return Fail(Code::Parse, "model: node table does not match its value tree");
    }
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const PsbValue& node_value = values.array[i];
        const PsbValue* names = FindKey(node_value, "stencilCompositeMaskLayerList");
        if (names != nullptr && !names->IsNull()) {
            if (names->type != PsbType::Array) {
                return Fail(Code::Parse, "model: stencil mask list is not a list");
            }
            for (const PsbValue& name : names->array) {
                if (name.type != PsbType::String) {
                    return Fail(Code::Parse, "model: stencil mask name is not a string");
                }
                const auto found = labels.find(name.text);
                if (found == labels.end()) {
                    // Not fatal: the reference implementation silently drops
                    // names it cannot resolve.
                    ++stats_.unresolved_mask_layers;
                    continue;
                }
                nodes[i].stencil_composite_layers.push_back(found->second);
            }
        }
        const PsbValue* children_value = FindKey(node_value, "children");
        if (!nodes[i].children.empty()) {
            if (children_value == nullptr) {
                return Fail(Code::Parse, "model: node children table does not match its value tree");
            }
            if (!ResolveMaskLayers(*children_value, nodes[i].children, labels)) return false;
        }
    }
    return true;
}

} // namespace

Result<Model> LoadModel(const PsbValue& root) {
    ModelLoadOptions options;
    return LoadModel(root, options, nullptr);
}

Result<Model> LoadModel(const PsbValue& root, const ModelLoadOptions& options, ModelLoadStats* stats) {
    ModelLoadStats local;
    ModelLoadStats& sink = stats != nullptr ? *stats : local;
    ModelLoader loader(options, sink);
    return loader.Run(root);
}

} // namespace emoteplayer
