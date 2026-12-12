#pragma once

// TJS-facing adapter for the native player. It translates the legacy
// Motion.Player surface into EmoteRuntime calls and publishes each rendered
// frame through LayerSurfaceSink. No PSB parsing or animation semantics live
// here.

#include "emoteplayer/runtime.h"
#include "emoteplayer/status.h"

#include "layer_sink.h"
#include "layer_player.h"
#include "../gpu/gl_api.h"

#include <array>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(KRKRNS_EMOTE_ENGINE_HOST)
#include "tjs.h"
#endif

namespace emoteplayer {
namespace host {

#if defined(KRKRNS_EMOTE_ENGINE_HOST)

class TjsResourceManager {
public:
    struct LoadedMatch {
        std::shared_ptr<LoadedModel> loaded;
        const Object* object = nullptr;
        const Motion* motion = nullptr;
    };

    TjsResourceManager(iTJSDispatch2* window, tjs_int seed);
    ~TjsResourceManager();

    TjsResourceManager(const TjsResourceManager&) = delete;
    TjsResourceManager& operator=(const TjsResourceManager&) = delete;

    tTJSVariant load(tTJSString path);
    void unload(tTJSString path);
    void unloadAll();
    void clearCache();
    void setEmotePSBDecryptSeed(tjs_int seed);
    static void setEmotePSBDecryptFunc(tTJSVariant closure);

    static void ClearGlobalCache();

    const Model* model() const;
    LoadedMatch FindMotion(const std::string& chara, const std::string& motion) const;

private:
    struct Entry {
        std::string path;
        std::shared_ptr<LoadedModel> loaded;
    };

    iTJSDispatch2* window_ = nullptr;
    tjs_int seed_ = 0;
    std::vector<Entry> entries_;
};

class TjsPlayer {
public:
    explicit TjsPlayer(TjsResourceManager* manager);
    ~TjsPlayer();

    TjsPlayer(const TjsPlayer&) = delete;
    TjsPlayer& operator=(const TjsPlayer&) = delete;

    void play(tTJSString name, int flag);
    void stop();
    void progress(tjs_real milliseconds);
    void draw(iTJSDispatch2* layer);
    void clear(iTJSDispatch2* layer, tjs_uint32 clear_color);
    bool ReadbackIntoCapture(CapturedFrame& capture, bool allow_delta);

    void setCoord(tjs_real x, tjs_real y);
    void setScale(tjs_real scale);
    void setRotate(tjs_real rotate);
    void setColor(tjs_uint32 color);
    void setVariable(tTJSString name, tjs_real value);
    tjs_real getVariable(tTJSString name);

    void setFlip(bool flip);
    void setSlant(tjs_real x, tjs_real y);
    void setZoom(tjs_real x, tjs_real y);
    void setCameraOffset(tjs_int x, tjs_int y);
    void setDrawAffineTranslateMatrix(tjs_real a, tjs_real b, tjs_real c,
                                      tjs_real d, tjs_int tx, tjs_int ty);
    void setOuterForce(tTJSString name, tjs_real x, tjs_real y);
    void startWind(tjs_real start, tjs_real goal, tjs_real speed,
                   tjs_real min_power, tjs_real max_power);
    void stopWind();
    bool contains(tjs_real x, tjs_real y);

    bool get_playing() { return playing_; }
    void set_playing(bool playing) {
        playing_ = playing;
        if (playing) allplaying_ = true;
    }
    bool get_allplaying() { return allplaying_; }
    void set_allplaying(bool playing) {
        allplaying_ = playing;
        if (!playing) playing_ = false;
    }
    bool get_animating() { return playing_; }
    void set_animating(bool playing) {
        playing_ = playing;
        if (playing) allplaying_ = true;
    }
    tjs_real get_tickCount() { return tick_ms_; }
    void set_tickCount(tjs_real ms);
    tjs_real get_speed() { return speed_; }
    void set_speed(tjs_real speed);
    tTJSString get_motionKey();
    void set_motionKey(tTJSString key);
    tTJSString get_motion();
    void set_motion(tTJSString motion);
    tTJSString get_chara();
    void set_chara(tTJSString chara);
    int get_loopTime();
    void set_loopTime(int) {}
    tTJSVariant get_variableKeys();
    void set_variableKeys(tTJSVariant) {}
    tTJSVariant get_tags() { return tTJSVariant(); }
    void set_tags(tTJSVariant) {}
    // Legacy option slots. Scripts copy them between player instances while
    // building the draw options, so the property has to exist even though the
    // native renderer has no separate outline pass.
    tTJSVariant get_outline() { return tTJSVariant(); }
    void set_outline(tTJSVariant) {}
    tTJSVariant serialize() { return tTJSVariant(); }
    void unserialize(tTJSVariant) {}

    void assign(iTJSDispatch2* other);
    void skip();
    void skipToSync();

    // Legacy no-ops kept so existing scripts keep resolving their calls.
    void initPhysics(tTJSVariant) {}
    void pass() {}
    bool getTimelinePlaying(tTJSString) { return false; }
    bool getLoopTimeline(tTJSString) { return false; }
    tjs_real getTimelineTotalFrameCount(tTJSString) { return 0; }
    tTJSVariant getMainTimelineLabelList() { return tTJSVariant(); }
    tTJSVariant getDiffTimelineLabelList() { return tTJSVariant(); }
    tTJSVariant getPlayingTimelineInfoList();
    tTJSVariant getVariableFrameList(tTJSString name);
    tTJSVariant getCommandList() { return tTJSVariant(); }
    tTJSVariant getLayerGetter(tTJSString) { return tTJSVariant(); }
    tTJSVariant getLayerMotion(tTJSString) { return tTJSVariant(); }
    void playTimeline(tTJSString, tjs_int = 0) {}
    void stopTimeline(tTJSString = tTJSString()) {}
    void setTimelineBlendRatio(tTJSString, tjs_real, tjs_real = 0, tjs_real = 0) {}
    void fadeInTimeline(tTJSString, tjs_real = 0, tjs_real = 0) {}
    void fadeOutTimeline(tTJSString, tjs_real = 0, tjs_real = 0) {}

protected:
    tTJSVariant GetTimelineLabels(bool difference) const;

private:
    Status EnsureRuntime(const std::shared_ptr<LoadedModel>& target_model);
    void DestroyRuntime() noexcept;
    void RestoreVariables();
    bool ApplyVariable(const std::string& key, float value);
    bool SelectOption(const PsbValue& selector, float value);
    void SetResolvedVariable(const std::string& key, float value);
    void ApplyStage();
    std::uint64_t ComputeRenderStateHash(int width, int height) const noexcept;

    TjsResourceManager* manager_ = nullptr;
    LayerSurfaceSink sink_;
    gpu::GlApi gl_api_{};
    std::shared_ptr<LoadedModel> loaded_model_;
    std::unique_ptr<EmoteRuntime> runtime_;
    const Model* model_ = nullptr;

    std::string object_;
    std::string motion_;
    std::string chara_;
    std::string motion_key_;
    bool playing_ = false;
    bool allplaying_ = false;
    bool finite_graph_ = true;
    // Loop start in motion ticks. A negative value denotes a one-shot root.
    float loop_time_ = 0.0f;
    bool loop_time_reported_ = false;
    double duration_ms_ = 0.0;
    float speed_ = 1.0f;
    float opacity_ = 1.0f;
    double tick_ms_ = 0.0;
    float coord_x_ = 0.0f;
    float coord_y_ = 0.0f;
    float camera_x_ = 0.0f;
    float camera_y_ = 0.0f;
    Stage stage_{};
    std::array<float, 4> color_{{1.0f, 1.0f, 1.0f, 1.0f}};
    std::unordered_map<std::string, float> variables_;
    std::vector<NamedVariableValue> variable_writes_;
    std::uint64_t state_revision_ = 1;
    std::shared_ptr<bool> alive_token_ = std::make_shared<bool>(true);
};

// A separate native type lets ncbind register Motion.EmotePlayer alongside
// Motion.Player. Older game scripts enumerate its two timeline label lists.
class TjsEmotePlayer final : public TjsPlayer {
public:
    using TjsPlayer::TjsPlayer;

    tTJSVariant getMainTimelineLabelList() { return GetTimelineLabels(false); }
    tTJSVariant getDiffTimelineLabelList() { return GetTimelineLabels(true); }
};

#endif // KRKRNS_EMOTE_ENGINE_HOST

} // namespace host
} // namespace emoteplayer
