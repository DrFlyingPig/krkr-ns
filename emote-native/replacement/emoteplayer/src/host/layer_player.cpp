#include "layer_player.h"

#include "../gpu/gl_api.h"

#include <utility>

namespace emoteplayer {
namespace host {

LayerPlayer::LayerPlayer(LoadedModel loaded, SurfaceSink& sink, const gpu::GlApi* gl,
                         const RuntimeOptions& options)
    : loaded_(std::move(loaded)) {
    RuntimeOptions runtime_options = options;
    runtime_options.gl_api = gl;
    Result<std::unique_ptr<EmoteRuntime>> created =
        EmoteRuntime::Create(loaded_.model, sink, runtime_options);
    if (created.ok()) runtime_ = std::move(created.value);
}

LayerPlayer::~LayerPlayer() = default;

Result<std::unique_ptr<LayerPlayer>> LayerPlayer::Create(const std::string& path,
                                                         const gpu::GlApi* gl,
                                                         SurfaceSink& sink,
                                                         const RuntimeOptions& options) {
    using ResultT = Result<std::unique_ptr<LayerPlayer>>;
    if (path.empty()) {
        return ResultT::Error(Code::InvalidArgument, "model path is empty");
    }
    if (gl == nullptr) {
        return ResultT::Error(Code::InvalidArgument, "GL entry table is null");
    }

    Result<LoadedModel> loaded = LoadModelFile(path);
    if (!loaded.ok()) {
        return ResultT::Error(loaded.status.code, loaded.status.message);
    }

    std::unique_ptr<LayerPlayer> player(
        new LayerPlayer(std::move(loaded.value), sink, gl, options));
    if (!player->runtime_) {
        return ResultT::Error(Code::State, "runtime creation failed");
    }
    return ResultT::Success(std::move(player));
}

const Model& LayerPlayer::model() const noexcept {
    return loaded_.model;
}

EmoteRuntime& LayerPlayer::runtime() noexcept {
    return *runtime_;
}

Status LayerPlayer::Play(const std::string& object, const std::string& motion, bool loop,
                         float speed) {
    return runtime_->PlayMotion(object, motion, loop, speed);
}

Status LayerPlayer::Tick(float delta_seconds) {
    return runtime_->Tick(delta_seconds);
}

Status LayerPlayer::SetStage(const Stage& stage) {
    return runtime_->SetStage(stage);
}

Status LayerPlayer::SetVariable(std::uint32_t id, float value) {
    return runtime_->SetVariable(id, value);
}

Status LayerPlayer::Draw(const Rect& viewport, float opacity) {
    return runtime_->Draw(viewport, opacity);
}

} // namespace host
} // namespace emoteplayer
