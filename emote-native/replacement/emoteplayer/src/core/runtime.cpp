#include "emoteplayer/runtime.h"

#include "../gpu/gl_api.h"
#include "../gpu/renderer.h"
#include "../gpu/texture_cache.h"

#include "emoteplayer/animation.h"
#include "emoteplayer/model.h"
#include "emoteplayer/render.h"
#include "emoteplayer/status.h"
#include "emoteplayer/surface.h"

#include "render_list.h"
#include "texture_decode.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace emoteplayer {
namespace {

gpu::RendererConfig MakeRendererConfig(const RuntimeOptions& options) noexcept {
    gpu::RendererConfig config;
    config.read_tile_width = options.read_tile_width;
    config.bgra_output = options.bgra_output;
    return config;
}

class RuntimeImpl final : public EmoteRuntime {
public:
    RuntimeImpl(const Model& model, SurfaceSink& sink, const RuntimeOptions& options,
                const gpu::GlApi& gl)
        : model_(model),
          sink_(sink),
          options_(options),
          textures_(gl, static_cast<std::size_t>(options.max_texture_bytes)),
          renderer_(gl, textures_, MakeRendererConfig(options)) {}

    Status Initialize() { return renderer_.Initialize(); }

    Status PlayMotion(const std::string& object, const std::string& motion, bool loop,
                      float speed) override {
        const Object* selected_object = model_.FindObject(object);
        if (selected_object == nullptr && object.empty() && !model_.objects.empty()) {
            selected_object = &model_.objects.front();
        }
        if (selected_object == nullptr) return Status::Error(Code::NotFound, "E-mote object not found");

        const Motion* selected_motion = nullptr;
        for (const Motion& candidate : selected_object->motions) {
            if (motion.empty() || candidate.name == motion) {
                selected_motion = &candidate;
                break;
            }
        }
        if (selected_motion == nullptr) return Status::Error(Code::NotFound, "E-mote motion not found");
        if (!std::isfinite(speed) || speed < 0.0f) {
            return Status::Error(Code::InvalidArgument, "motion speed is invalid");
        }

        object_ = selected_object->name;
        motion_ = selected_motion->name;
        state_.object = object_;
        state_.motion = motion_;
        loop_ = loop;
        speed_ = speed;
        state_.time = 0.0f;
        playing_ = true;
        return Status::Success();
    }

    Status StopMotion() override {
        playing_ = false;
        return Status::Success();
    }

    void ClearVariables() override {
        state_.variables.clear();
        state_.named_variables.clear();
    }

    Status SetVariable(std::uint32_t id, float value) override {
        if (!std::isfinite(value)) return Status::Error(Code::InvalidArgument, "variable value is not finite");
        for (VariableValue& entry : state_.variables) {
            if (entry.id == id) {
                entry.value = value;
                return Status::Success();
            }
        }
        state_.variables.push_back(VariableValue{id, value});
        return Status::Success();
    }

    Status SetNamedVariable(const std::string& name, float value) override {
        if (name.empty()) return Status::Error(Code::InvalidArgument, "variable name is empty");
        if (!std::isfinite(value)) return Status::Error(Code::InvalidArgument, "variable value is not finite");
        for (NamedVariableValue& entry : state_.named_variables) {
            if (entry.name == name) {
                entry.value = value;
                return Status::Success();
            }
        }
        state_.named_variables.push_back(NamedVariableValue{name, value});
        return Status::Success();
    }

    Status SetStage(const Stage& stage) override {
        if (!std::isfinite(stage.x) || !std::isfinite(stage.y) ||
            !std::isfinite(stage.scale_x) || !std::isfinite(stage.scale_y) ||
            !std::isfinite(stage.angle) || !std::isfinite(stage.zoom_x) ||
            !std::isfinite(stage.zoom_y) || !std::isfinite(stage.slant_x) ||
            !std::isfinite(stage.slant_y)) {
            return Status::Error(Code::InvalidArgument, "stage value is not finite");
        }
        state_.stage = stage;
        return Status::Success();
    }

    Status SetTimeline(const std::string& name, float time) override {
        if (name.empty()) return Status::Error(Code::InvalidArgument, "timeline label is empty");
        if (!std::isfinite(time)) return Status::Error(Code::InvalidArgument, "timeline time is not finite");
        for (TimelineEntry& entry : timelines_) {
            if (entry.name == name) {
                entry.time = time;
                return Status::Success();
            }
        }
        timelines_.push_back(TimelineEntry{name, time});
        return Status::Success();
    }

    Status Tick(float delta_seconds) override {
        if (!std::isfinite(delta_seconds) || delta_seconds < 0.0f) {
            return Status::Error(Code::InvalidArgument, "delta time is invalid");
        }
        // E-mote frame times are expressed in 20 ms ticks (the legacy player's
        // default divisor), not seconds; Tick() takes wall-clock seconds.
        constexpr float kTicksPerSecond = 1000.0f / 20.0f;
        if (playing_) state_.time += delta_seconds * kTicksPerSecond * speed_;
        return Status::Success();
    }

    Status Seek(float time_seconds) override {
        if (!std::isfinite(time_seconds) || time_seconds < 0.0f) {
            return Status::Error(Code::InvalidArgument, "seek time is invalid");
        }
        constexpr float kTicksPerSecond = 1000.0f / 20.0f;
        state_.time = time_seconds * kTicksPerSecond;
        return Status::Success();
    }

    Status Draw(const Rect& viewport, float opacity) override {
        if (viewport.empty()) return Status::Error(Code::InvalidArgument, "viewport is empty");
        if (!std::isfinite(opacity)) return Status::Error(Code::InvalidArgument, "opacity is not finite");
        opacity = Clamp01(opacity);

        Result<Pose> pose = Evaluator::Evaluate(model_, state_);
        if (!pose.ok()) return pose.status;

        for (const LayerPose& layer : pose.value.layers) {
            if (layer.source < 0) continue;
            const Status status = EnsureTexture(static_cast<std::uint32_t>(layer.source));
            if (!status.ok() && status.code == Code::Gl) return status;
        }

        RenderList list;
        core::BuildRenderList(pose.value, texture_map_, list);

        Status status = renderer_.Resize(viewport.w, viewport.h);
        if (!status.ok()) return status;
        const bool can_delta = sink_.supports_delta_pixels() && renderer_.HasPreviousFrame();
        if (!can_delta) {
            renderer_.InvalidateDeltaHistory();
        }
        Result<Surface> rendered = renderer_.Render(list, opacity);
        if (!rendered.ok()) return rendered.status;
        last_surface_flipped_ = rendered.value.flipped;
        last_delta_valid_ = can_delta;

        if (sink_.needs_cpu_pixels()) {
            const Rect target_region = can_delta ? renderer_.LastChangedBounds()
                                                 : renderer_.LastDrawnBounds();
            Rect read_rect{};
            if (CapturedFrame* capture = sink_.cpu_capture()) {
                int tile_width = 0;
                Status read = renderer_.ReadTargetRegion(target_region, capture->rgba,
                                                         &read_rect, &tile_width);
                if (!read.ok()) return read;
                capture->PublishPixels(read_rect, rendered.value.flipped, can_delta,
                                       options_.bgra_output, tile_width);
                return Status::Success();
            }
            Status read = renderer_.ReadTargetRegion(target_region, readback_rgba_, &read_rect);
            if (!read.ok()) return read;
            const std::uint8_t* pixels = read_rect.empty() ? nullptr : readback_rgba_.data();
            return sink_.PresentPixelsDelta(pixels, read_rect.w, read_rect.h,
                                            rendered.value.flipped, read_rect, opacity,
                                            can_delta, options_.bgra_output);
        }
        return sink_.Present(rendered.value, viewport, opacity, rendered.value.generation);
    }

    Status ReadbackLastFrame(bool allow_delta, std::vector<std::uint8_t>& out_pixels,
                             Rect* out_rect, bool* out_bottom_up, bool* out_is_delta,
                             bool* out_is_bgra) override {
        const bool use_delta = allow_delta && last_delta_valid_;
        const Rect target_region = use_delta ? renderer_.LastChangedBounds()
                                             : renderer_.LastDrawnBounds();
        Rect read_rect{};
        Status read = renderer_.ReadTargetRegion(target_region, out_pixels, &read_rect);
        if (!read.ok()) return read;
        if (out_rect != nullptr) *out_rect = read_rect;
        if (out_bottom_up != nullptr) *out_bottom_up = last_surface_flipped_;
        if (out_is_delta != nullptr) *out_is_delta = use_delta;
        if (out_is_bgra != nullptr) *out_is_bgra = options_.bgra_output;
        return Status::Success();
    }

private:
    struct TimelineEntry {
        std::string name;
        float time = 0.0f;
    };

    Status EnsureTexture(std::uint32_t source) {
        if (texture_map_.Find(static_cast<int>(source)) != nullptr) return Status::Success();
        if (source >= model_.icons.size()) {
            return Status::Error(Code::NotFound, "E-mote icon source is out of range");
        }

        Result<core::DecodedImage> decoded = core::DecodeIcon(model_.icons[source]);
        if (!decoded.ok()) {
            // Unsupported icon forms are a model gap, not a frame failure; the
            // layer is skipped until the decoder for that form lands.
            return decoded.status;
        }

        const std::uint32_t texture_key = source + 1u;
        const ByteView& pixels = ByteView{decoded.value.rgba.data(), decoded.value.rgba.size()};
        Status status = textures_.UploadRgba8(texture_key, decoded.value.width, decoded.value.height,
                                              pixels.data, static_cast<std::size_t>(decoded.value.width) * 4u);
        if (!status.ok()) return status;

        texture_map_.Set(static_cast<int>(source), texture_key, decoded.value.width, decoded.value.height);
        return Status::Success();
    }

    Model model_;
    SurfaceSink& sink_;
    RuntimeOptions options_;
    gpu::TextureCache textures_;
    gpu::Renderer renderer_;
    core::TextureMap texture_map_;
    AnimationState state_;
    std::vector<TimelineEntry> timelines_;
    std::string object_;
    std::string motion_;
    float speed_ = 1.0f;
    bool loop_ = true;
    bool playing_ = false;
    bool last_surface_flipped_ = true;
    bool last_delta_valid_ = false;
    std::vector<std::uint8_t> readback_rgba_;
};

} // namespace

Result<std::unique_ptr<EmoteRuntime>> EmoteRuntime::Create(const Model& model, SurfaceSink& sink,
                                                           const RuntimeOptions& options) {
    if (options.gl_api == nullptr) {
        return Result<std::unique_ptr<EmoteRuntime>>::Error(Code::InvalidArgument,
                                                            "runtime needs a GL API table");
    }
    if (options.max_texture_bytes <= 0) {
        return Result<std::unique_ptr<EmoteRuntime>>::Error(Code::InvalidArgument,
                                                            "texture budget must be positive");
    }

    std::unique_ptr<RuntimeImpl> runtime(
        new RuntimeImpl(model, sink, options, *options.gl_api));
    Status status = runtime->Initialize();
    if (!status.ok()) return Result<std::unique_ptr<EmoteRuntime>>::Error(status.code, status.message);
    return Result<std::unique_ptr<EmoteRuntime>>::Success(std::move(runtime));
}

} // namespace emoteplayer
