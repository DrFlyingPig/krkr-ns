#pragma once

#include "emoteplayer/animation.h"
#include "emoteplayer/runtime.h"
#include "emoteplayer/status.h"
#include "emoteplayer/types.h"

#include "model_file.h"

#include <memory>
#include <string>

namespace emoteplayer {
namespace gpu {
struct GlApi;
}
namespace host {

class LayerSurfaceSink;

// One PSB model plus one runtime, published straight into a KiriKiri layer.
// The caller owns the GL context; every method must run on its thread.
class LayerPlayer {
public:
    static Result<std::unique_ptr<LayerPlayer>> Create(const std::string& path,
                                                       const gpu::GlApi* gl,
                                                       SurfaceSink& sink,
                                                       const RuntimeOptions& options = {});

    ~LayerPlayer();
    LayerPlayer(const LayerPlayer&) = delete;
    LayerPlayer& operator=(const LayerPlayer&) = delete;

    const Model& model() const noexcept;
    EmoteRuntime& runtime() noexcept;

    Status Play(const std::string& object, const std::string& motion, bool loop, float speed);
    Status Tick(float delta_seconds);
    Status SetStage(const Stage& stage);
    Status SetVariable(std::uint32_t id, float value);
    Status Draw(const Rect& viewport, float opacity);

private:
    LayerPlayer(LoadedModel loaded, SurfaceSink& sink, const gpu::GlApi* gl,
                const RuntimeOptions& options);

    LoadedModel loaded_;
    std::unique_ptr<EmoteRuntime> runtime_;
};

} // namespace host
} // namespace emoteplayer
