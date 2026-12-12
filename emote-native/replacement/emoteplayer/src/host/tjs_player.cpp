#include "tjs_player.h"

#include "gles2_api.h"
#include "tjs_model_file.h"

#if defined(KRKRNS_EMOTE_ENGINE_HOST)
#include "ncbind/ncbind.hpp"

#include <SDL.h>
#include "CharacterSet.h"
#include "LayerIntf.h"
#include "KrkrNSLog.h"
#include "KrkrNSPerf.h"
#include "KrkrNSProf.h"
#include "KrkrNSResourcePolicy.h"
#include "MsgIntf.h"
#include "ScriptMgnIntf.h"
#include "tjs_adaptor.h"

// Defined in SDLApplication.cpp: true once the SDL window and its GL context
// have been destroyed during engine teardown.
extern volatile bool krkrsdl2_engine_teardown_active;
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <unordered_set>
#include <utility>
#include <vector>

namespace emoteplayer {
namespace host {

#if defined(KRKRNS_EMOTE_ENGINE_HOST)
namespace {

std::string Utf8(const tTJSString& value) {
    std::string out;
    if (!TVPUtf16ToUtf8(out, value.AsStdString())) return {};
    return out;
}

tTJSString FromUtf8(const std::string& value) {
    tjs_string out;
    if (!TVPUtf8ToUtf16(out, value)) return {};
    return tTJSString(out);
}

tTJSString NormalizePath(const tTJSString& path) {
    constexpr tjs_char prefix[] = TJS_W("lzfs://./");
    constexpr tjs_int prefix_length = sizeof(prefix) / sizeof(prefix[0]) - 1;
    if (path.StartsWith(prefix)) {
        return tTJSString(path.c_str() + prefix_length, path.GetLen() - prefix_length);
    }
    return path;
}

// Small process-level LRU cache of parsed LoadedModel objects so back-to-back
// probe + playback ResourceManager::load() calls for the same .mtn/.psb avoid
// parsing and decompressing the same archive twice.
struct GlobalModelCache {
    static constexpr std::size_t kMaxEntries = 8;
    struct Item {
        std::string path;
        std::shared_ptr<LoadedModel> loaded;
    };
    std::vector<Item> items;

    std::shared_ptr<LoadedModel> Find(const std::string& path) {
        for (auto it = items.begin(); it != items.end(); ++it) {
            if (it->path == path) {
                Item hit = std::move(*it);
                items.erase(it);
                items.push_back(std::move(hit));
                return items.back().loaded;
            }
        }
        return nullptr;
    }

    void Put(const std::string& path, const std::shared_ptr<LoadedModel>& loaded) {
        for (auto it = items.begin(); it != items.end(); ++it) {
            if (it->path == path) {
                items.erase(it);
                break;
            }
        }
        if (items.size() >= kMaxEntries) items.erase(items.begin());
        items.push_back(Item{path, loaded});
    }

    void Clear() { items.clear(); }
};

GlobalModelCache& ModelCache() {
    static GlobalModelCache cache;
    return cache;
}

constexpr const tjs_char* ModelCallbackMember = TJS_W("_krkrnsModelCallback");
std::uint64_t ModelCallbackGeneration = 0;

tTJSVariant ResourceManagerClass() {
    const auto release = [](iTJSDispatch2* dispatch) { if (dispatch) dispatch->Release(); };
    const std::unique_ptr<iTJSDispatch2, decltype(release)> global(TVPGetScriptDispatch(), release);
    tTJSVariant motion;
    tTJSVariant manager;
    if (global && TJS_SUCCEEDED(global->PropGet(TJS_IGNOREPROP, TJS_W("Motion"), nullptr,
                                                &motion, global.get())) && motion.Type() == tvtObject) {
        if (auto* klass = motion.AsObjectNoAddRef()) {
            klass->PropGet(TJS_IGNOREPROP, TJS_W("ResourceManager"), nullptr, &manager, klass);
        }
    }
    return manager;
}

tTJSVariant ModelCallback() {
    const auto manager = ResourceManagerClass();
    tTJSVariant callback;
    if (manager.Type() == tvtObject) {
        if (auto* klass = manager.AsObjectNoAddRef()) {
            klass->PropGet(TJS_IGNOREPROP, ModelCallbackMember, nullptr, &callback, klass);
        }
    }
    return callback;
}

void HashCombine(std::uint64_t& seed, std::uint64_t value) noexcept {
    seed ^= value + 0x9e3779b97f4a7c15ull + (seed << 6) + (seed >> 2);
}

std::uint64_t FloatBits(float v) noexcept {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    return bits;
}

std::uint64_t DoubleBits(double v) noexcept {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    return bits;
}

tTJSVariant PsbValueToTjsVariant(const PsbValue& value, int depth = 0) {
    if (depth > 64) return tTJSVariant();
    switch (value.type) {
        case PsbType::Null:
        case PsbType::Resource:
            return tTJSVariant();
        case PsbType::Bool:
            return tTJSVariant(value.boolean);
        case PsbType::Int:
            return tTJSVariant(static_cast<tjs_int64>(value.integer));
        case PsbType::Float:
            return tTJSVariant(static_cast<tjs_real>(value.number));
        case PsbType::String: {
            tjs_string utf16;
            if (!TVPUtf8ToUtf16(utf16, value.text)) return tTJSVariant();
            return tTJSVariant(ttstr(utf16));
        }
        case PsbType::Array: {
            iTJSDispatch2* array = TJSCreateArrayObject();
            if (array == nullptr) return tTJSVariant();
            tTJSVariant result(array, array);
            array->Release();
            static tjs_uint add_hint = 0;
            for (const PsbValue& elem : value.array) {
                tTJSVariant item = PsbValueToTjsVariant(elem, depth + 1);
                tTJSVariant* args[] = {&item};
                array->FuncCall(0, TJS_W("add"), &add_hint, nullptr, 1, args, array);
            }
            return result;
        }
        case PsbType::Dict: {
            iTJSDispatch2* dict = TJSCreateDictionaryObject();
            if (dict == nullptr) return tTJSVariant();
            tTJSVariant result(dict, dict);
            dict->Release();
            for (const auto& kv : value.dict) {
                tjs_string key_utf16;
                if (!TVPUtf8ToUtf16(key_utf16, kv.first)) continue;
                tTJSVariant val = PsbValueToTjsVariant(kv.second, depth + 1);
                dict->PropSet(TJS_MEMBERENSURE, key_utf16.c_str(), nullptr, &val, dict);
            }
            return result;
        }
    }
    return tTJSVariant();
}

} // namespace

TjsResourceManager::TjsResourceManager(iTJSDispatch2* window, tjs_int seed)
    : window_(window), seed_(seed) {}

TjsResourceManager::~TjsResourceManager() = default;

tTJSVariant TjsResourceManager::load(tTJSString path) {
    // A cache hit still constructs a fresh script-visible tree.
    const auto scriptRoot = [](const PsbValue& root) {
        KrkrNSPerfScope perf(KrkrNSPerfOp::EmoteScriptRoot);
        return PsbValueToTjsVariant(root);
    };
    const tTJSString storage_path = NormalizePath(path);
    const std::string raw = Utf8(storage_path);
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
        if (it->path == raw) {
            // Move to back so most-recently-loaded wins ambiguous lookups.
            Entry existing = std::move(*it);
            entries_.erase(it);
            entries_.push_back(std::move(existing));
            return scriptRoot(entries_.back().loaded->root);
        }
    }

    if (std::shared_ptr<LoadedModel> cached = ModelCache().Find(raw)) {
        entries_.push_back(Entry{raw, cached});
        return scriptRoot(cached->root);
    }

    const auto callback_generation = ModelCallbackGeneration;
    KrkrNSPerfScope fileLoad(KrkrNSPerfOp::EmoteFileLoad);
    Result<LoadedModel> loaded = LoadModelFromTjs(storage_path, ModelCallback());
    fileLoad.Finish();
    if (!loaded.ok()) {
        KRKRNS_LOG("[native-emote] load failed path=%s code=%d msg=%s",
                   raw.c_str(), static_cast<int>(loaded.status.code), loaded.status.message);
        return tTJSVariant();
    }
    auto shared = std::make_shared<LoadedModel>(std::move(loaded.value));
    std::size_t motion_count = 0;
    for (const Object& object : shared->model.objects) motion_count += object.motions.size();
    KRKRNS_LOG("[native-emote] load ok path=%s objects=%zu motions=%zu icons=%zu",
               raw.c_str(), shared->model.objects.size(), motion_count,
               shared->model.icons.size());
    if (callback_generation == ModelCallbackGeneration) ModelCache().Put(raw, shared);
    entries_.push_back(Entry{raw, shared});
    return scriptRoot(shared->root);
}

void TjsResourceManager::unload(tTJSString path) {
    const std::string raw = Utf8(NormalizePath(path));
    entries_.erase(
        std::remove_if(entries_.begin(), entries_.end(),
                       [&](const Entry& entry) { return entry.path == raw; }),
        entries_.end());
}

void TjsResourceManager::unloadAll() {
    entries_.clear();
}

void TjsResourceManager::clearCache() {
    entries_.clear();
    ModelCache().Clear();
}

void TjsResourceManager::ClearGlobalCache() {
    ModelCache().Clear();
}

void TjsResourceManager::setEmotePSBDecryptSeed(tjs_int seed) {
    seed_ = seed;
}

void TjsResourceManager::setEmotePSBDecryptFunc(tTJSVariant closure) {
    if (closure.Type() != tvtVoid && closure.Type() != tvtObject) {
        TVPThrowExceptionMessage(TJS_W("Expected a model resource callback"));
    }
    const auto manager = ResourceManagerClass();
    auto* klass = manager.Type() == tvtObject ? manager.AsObjectNoAddRef() : nullptr;
    // Let the TJS class own the closure so its receiver dies with this session.
    if (!klass || TJS_FAILED(klass->PropSet(TJS_IGNOREPROP | TJS_MEMBERENSURE |
                                           TJS_STATICMEMBER | TJS_HIDDENMEMBER,
                                           ModelCallbackMember, nullptr, &closure, klass))) {
        TVPThrowExceptionMessage(TJS_W("Cannot register model resource callback"));
    }
    ++ModelCallbackGeneration;
    ClearGlobalCache();
}

const Model* TjsResourceManager::model() const {
    return entries_.empty() ? nullptr : &entries_.back().loaded->model;
}

TjsResourceManager::LoadedMatch TjsResourceManager::FindMotion(const std::string& chara,
                                                               const std::string& motion) const {
    // Search most recently loaded models first (matches legacy ResourceManager).
    for (auto it = entries_.rbegin(); it != entries_.rend(); ++it) {
        const Model& m = it->loaded->model;
        if (!chara.empty()) {
            const Object* obj = m.FindObject(chara);
            if (obj != nullptr) {
                for (const Motion& candidate : obj->motions) {
                    if (candidate.name == motion) {
                        return LoadedMatch{it->loaded, obj, &candidate};
                    }
                }
            }
        }
        for (const Object& obj : m.objects) {
            for (const Motion& candidate : obj.motions) {
                if (candidate.name == motion) {
                    return LoadedMatch{it->loaded, &obj, &candidate};
                }
            }
        }
    }
    return LoadedMatch{};
}

TjsPlayer::TjsPlayer(TjsResourceManager* manager) : manager_(manager) {}

TjsPlayer::~TjsPlayer() {
    DestroyRuntime();
}

void TjsPlayer::DestroyRuntime() noexcept {
    if (!runtime_) return;
    if (krkrsdl2_engine_teardown_active) {
        // GL context is already gone; leaking small host wrappers on process/session
        // exit avoids calling glDelete* without a current context.
        (void)runtime_.release();
        return;
    }
    ScopedGles2State gl_guard;
    runtime_.reset();
}

Status TjsPlayer::EnsureRuntime(const std::shared_ptr<LoadedModel>& target_model) {
    if (!target_model) {
        return Status::Error(Code::InvalidArgument, "player has no loaded model");
    }
    if (runtime_ && loaded_model_.get() == target_model.get()) {
        return Status::Success();
    }
    KrkrNSPerfScope init(KrkrNSPerfOp::EmoteRuntimeInit);
    DestroyRuntime();
    loaded_model_ = target_model;
    model_ = &loaded_model_->model;
    gl_api_ = MakeGles2Api();
    ScopedGles2State gl_guard;
    if (!gl_guard.active()) {
        return Status::Error(Code::State, "no active GL context for E-mote");
    }
    RuntimeOptions options;
    options.gl_api = &gl_api_;
    options.read_tile_width = ProbeGles2ReadTileWidth();
    // Both CPU-readback (KiriKiri tTVPBitmap is BGRA8) and GPU-direct
    // (SDLBitmapCompositor copies into SDL_PIXELFORMAT_ARGB8888 = BGRA8,
    // matching legacy EmoteGLRenderBackend.cpp:488) expect BGRA output.
    options.bgra_output = true;
    Result<std::unique_ptr<EmoteRuntime>> runtime =
        EmoteRuntime::Create(*model_, sink_, options);
    if (!runtime.ok()) return runtime.status;
    runtime_ = std::move(runtime.value);
    ApplyStage();
    return Status::Success();
}

void TjsPlayer::ApplyStage() {
    stage_.x = coord_x_ + camera_x_;
    stage_.y = coord_y_ + camera_y_;
    if (runtime_) runtime_->SetStage(stage_);
}

std::uint64_t TjsPlayer::ComputeRenderStateHash(int width, int height) const noexcept {
    std::uint64_t h = 0xcbf29ce484222325ull;
    HashCombine(h, reinterpret_cast<std::uintptr_t>(model_));
    HashCombine(h, state_revision_);
    HashCombine(h, DoubleBits(tick_ms_));
    HashCombine(h, FloatBits(opacity_));
    HashCombine(h, FloatBits(stage_.x));
    HashCombine(h, FloatBits(stage_.y));
    HashCombine(h, FloatBits(stage_.origin_x));
    HashCombine(h, FloatBits(stage_.origin_y));
    HashCombine(h, FloatBits(stage_.scale_x));
    HashCombine(h, FloatBits(stage_.scale_y));
    HashCombine(h, FloatBits(stage_.zoom_x));
    HashCombine(h, FloatBits(stage_.zoom_y));
    HashCombine(h, FloatBits(stage_.angle));
    HashCombine(h, FloatBits(stage_.slant_x));
    HashCombine(h, FloatBits(stage_.slant_y));
    HashCombine(h, stage_.flip_x ? 1u : 0u);
    HashCombine(h, stage_.flip_y ? 2u : 0u);
    for (float v : stage_.affine.m) HashCombine(h, FloatBits(v));
    HashCombine(h, static_cast<std::uint64_t>(width) << 32 | static_cast<std::uint32_t>(height));
    for (unsigned char ch : object_) HashCombine(h, ch);
    for (unsigned char ch : motion_) HashCombine(h, ch);
    return h == 0 ? 1 : h;
}

// Mirror of legacy EmotePlaybackCompletion.h: a finite root motion (loop_time < 0)
// does not complete overall playback if any nested "motion/<obj>/<mtn>" child
// motion loops (e.g. sd001.mtn SD001DE -> bg/riku2/DHef) or is parameterized.
bool NodeSubtreeHasParameterized(const Node& node) noexcept {
    if (node.parameterized) return true;
    for (const Node& child : node.children) {
        if (NodeSubtreeHasParameterized(child)) return true;
    }
    return false;
}

void CollectNestedMotions(const Model& model, const Node& node,
                          std::vector<const Motion*>& out, bool& unresolved) {
    constexpr char kPrefix[] = "motion/";
    constexpr std::size_t kPrefixLen = sizeof(kPrefix) - 1;
    for (const Frame& frame : node.frames) {
        if (frame.source >= 0 || frame.src.compare(0, kPrefixLen, kPrefix) != 0) continue;
        const std::size_t slash = frame.src.find('/', kPrefixLen);
        if (slash == std::string::npos || slash <= kPrefixLen || slash + 1 >= frame.src.size()) {
            unresolved = true;
            continue;
        }
        const std::string obj_name = frame.src.substr(kPrefixLen, slash - kPrefixLen);
        const std::string mtn_name = frame.src.substr(slash + 1);
        const Object* obj = model.FindObject(obj_name);
        const Motion* found = nullptr;
        if (obj != nullptr) {
            for (const Motion& candidate : obj->motions) {
                if (candidate.name == mtn_name) {
                    found = &candidate;
                    break;
                }
            }
        }
        if (found == nullptr) unresolved = true;
        else out.push_back(found);
    }
    for (const Node& child : node.children) {
        CollectNestedMotions(model, child, out, unresolved);
    }
}

bool IsFiniteMotionGraph(const Model& model, const Motion& root) {
    if (!model.metadata.variables.empty()) return false;
    struct Entry {
        const Motion* motion;
        bool leaving;
    };
    std::vector<Entry> stack{{&root, false}};
    std::unordered_set<const Motion*> visiting;
    std::unordered_set<const Motion*> visited;
    std::vector<const Motion*> children;
    while (!stack.empty()) {
        const Entry entry = stack.back();
        stack.pop_back();
        if (entry.leaving) {
            visiting.erase(entry.motion);
            visited.insert(entry.motion);
            continue;
        }
        if (visited.count(entry.motion) != 0) continue;
        if (!visiting.insert(entry.motion).second) return false;
        if (entry.motion->loop_time >= 0.0f || entry.motion->last_time < 0.0f) return false;
        for (const Node& node : entry.motion->nodes) {
            if (NodeSubtreeHasParameterized(node)) return false;
        }
        stack.push_back({entry.motion, true});
        children.clear();
        bool unresolved = false;
        for (const Node& node : entry.motion->nodes) {
            CollectNestedMotions(model, node, children, unresolved);
        }
        if (unresolved) return false;
        for (const Motion* child : children) {
            stack.push_back({child, false});
        }
    }
    return true;
}

void TjsPlayer::play(tTJSString name, int flag) {
    const std::string requested = Utf8(name);
    KRKRNS_LOG("[native-emote] play requested=%s flag=%d chara=%s",
               requested.c_str(), flag, chara_.c_str());
    if (manager_ == nullptr) return;
    TjsResourceManager::LoadedMatch match = manager_->FindMotion(chara_, requested);
    if (!match.loaded || match.object == nullptr || match.motion == nullptr) {
        KRKRNS_LOG("[native-emote] play motion missing chara=%s requested=%s",
                   chara_.c_str(), requested.c_str());
        return;
    }

    // loop_time < 0 plays the root motion once; loop_time >= 0 loops it.
    // Even when root loop_time < 0, nested looping child motions (e.g. sd001 bg/riku2)
    // keep allplaying_ true and must keep ticking past root duration_ms_.
    float end_ticks = match.motion->sync_time;
    if (end_ticks <= 0.0f) end_ticks = match.motion->self_sync_time;
    if (end_ticks <= 0.0f) end_ticks = match.motion->last_time;
    const Status ensure = EnsureRuntime(match.loaded);
    if (!ensure.ok()) {
        KRKRNS_LOG("[native-emote] play runtime failed code=%d msg=%s",
                   static_cast<int>(ensure.code), ensure.message);
        return;
    }
    object_ = match.object->name;
    motion_ = requested;
    RestoreVariables();
    const Status started = runtime_->PlayMotion(object_, motion_, match.motion->loop_time >= 0.0f, speed_);
    if (!started.ok()) {
        KRKRNS_LOG("[native-emote] play motion failed object=%s motion=%s code=%d msg=%s",
                   object_.c_str(), motion_.c_str(), static_cast<int>(started.code),
                   started.message);
        playing_ = false;
        allplaying_ = false;
        return;
    }
    loop_time_ = match.motion->loop_time;
    loop_time_reported_ = false;
    finite_graph_ = IsFiniteMotionGraph(match.loaded->model, *match.motion);
    duration_ms_ = static_cast<double>(end_ticks) * 20.0;
    playing_ = true;
    allplaying_ = true;
    tick_ms_ = 0.0;
    ApplyStage();
    KRKRNS_LOG("[native-emote] play ok object=%s motion=%s loop=%d finite=%d dur=%.0fms",
               object_.c_str(), motion_.c_str(), loop_time_ >= 0.0f ? 1 : 0, finite_graph_ ? 1 : 0,
               duration_ms_);
}

int TjsPlayer::get_loopTime() {
    // KAG's canSync() checks loopTime < 0 before waiting for a one-shot.
    // Keep the integer property and the selected motion's loop start.
    int value = 0;
    if (loop_time_ < 0.0f) value = -1;
    else if (loop_time_ > 0.0f)
        value = static_cast<int>((std::min)(double(loop_time_), double((std::numeric_limits<int>::max)())));
    if (!loop_time_reported_ && krkrsdl2_perf_enabled()) {
        loop_time_reported_ = true;
        KRKRNS_LOG_DEFERRED("[native-emote] loopTime motion=%s value=%d playing=%d tick=%.0f",
                            motion_.c_str(), value, int(playing_), tick_ms_);
    }
    return value;
}

void TjsPlayer::stop() {
    if (runtime_) runtime_->StopMotion();
    playing_ = false;
    allplaying_ = false;
}

void TjsPlayer::skip() {
    // The same completion target as normal playback. A single progress()
    // would truncate any remaining interval longer than one second.
    skipToSync();
}

void TjsPlayer::skipToSync() {
    if (!runtime_ || !playing_ || loop_time_ >= 0.0f || !(duration_ms_ > tick_ms_)) return;
    // KAG can stop after just one more millisecond. Seek to the selected
    // motion's sync pose now, before any trailing empty frames. The tick
    // setter also invalidates draw reuse and keeps looping children active.
    const double previous = tick_ms_;
    set_tickCount(duration_ms_);
    KRKRNS_LOG("[native-emote] skip to sync motion=%s from=%.0f ms=%.0f finite=%d allplaying=%d",
               motion_.c_str(), previous, tick_ms_, finite_graph_ ? 1 : 0, allplaying_ ? 1 : 0);
}

void TjsPlayer::progress(tjs_real milliseconds) {
    krkrsdl2_prof_emote_prog_call();
    if (!allplaying_ || !runtime_) return;
    if (!std::isfinite(milliseconds) || milliseconds < 0.0) return;
    const Uint64 t0 = SDL_GetPerformanceCounter();
    if (milliseconds > 1000.0) milliseconds = 1000.0;
    tick_ms_ += milliseconds;
    runtime_->Tick(static_cast<float>(milliseconds / 1000.0));
    if (playing_ && loop_time_ < 0.0f && duration_ms_ > 0.0 && tick_ms_ >= duration_ms_) {
        playing_ = false;
        if (finite_graph_) {
            allplaying_ = false;
        }
        KRKRNS_LOG("[native-emote] motion finished motion=%s ms=%.0f finite=%d allplaying=%d",
                   motion_.c_str(), tick_ms_, finite_graph_ ? 1 : 0, allplaying_ ? 1 : 0);
    }
    const Uint64 freq = SDL_GetPerformanceFrequency();
    if (freq != 0) {
        krkrsdl2_prof_emote_progress(
            static_cast<double>(SDL_GetPerformanceCounter() - t0) * 1000.0 /
            static_cast<double>(freq));
    }
}

void TjsPlayer::set_tickCount(tjs_real ms) {
    if (!std::isfinite(ms) || ms < 0.0) return;
    tick_ms_ = static_cast<double>(ms);
    ++state_revision_;
    if (runtime_) {
        runtime_->Seek(static_cast<float>(tick_ms_ / 1000.0));
    }
    if (loop_time_ < 0.0f && duration_ms_ > 0.0 && tick_ms_ >= duration_ms_) {
        playing_ = false;
        if (finite_graph_) {
            allplaying_ = false;
        }
    }
}

void TjsPlayer::assign(iTJSDispatch2* other_dispatch) {
    if (other_dispatch == nullptr) return;
    TjsPlayer* other = ncbInstanceAdaptor<TjsPlayer>::GetNativeInstance(other_dispatch);
    if (other == nullptr) {
        other = ncbInstanceAdaptor<TjsEmotePlayer>::GetNativeInstance(other_dispatch);
    }
    if (other == nullptr || other == this) return;

    chara_ = other->chara_;
    motion_key_ = other->motion_key_;
    speed_ = other->speed_;
    opacity_ = other->opacity_;
    coord_x_ = other->coord_x_;
    coord_y_ = other->coord_y_;
    camera_x_ = other->camera_x_;
    camera_y_ = other->camera_y_;
    stage_ = other->stage_;
    color_ = other->color_;
    variables_ = other->variables_;
    variable_writes_ = other->variable_writes_;
    ++state_revision_;

    if (other->loaded_model_ && !other->motion_.empty()) {
        if (EnsureRuntime(other->loaded_model_).ok()) {
            RestoreVariables();
            object_ = other->object_;
            motion_ = other->motion_;
            loop_time_ = other->loop_time_;
            loop_time_reported_ = false;
            finite_graph_ = other->finite_graph_;
            duration_ms_ = other->duration_ms_;
            runtime_->PlayMotion(object_, motion_, loop_time_ >= 0.0f, speed_);
            tick_ms_ = other->tick_ms_;
            runtime_->Seek(static_cast<float>(tick_ms_ / 1000.0));
            playing_ = other->playing_;
            allplaying_ = other->allplaying_;
            ApplyStage();
        }
    } else {
        object_ = other->object_;
        motion_ = other->motion_;
        loop_time_ = other->loop_time_;
        loop_time_reported_ = false;
        finite_graph_ = other->finite_graph_;
        duration_ms_ = other->duration_ms_;
        tick_ms_ = other->tick_ms_;
        playing_ = other->playing_;
        allplaying_ = other->allplaying_;
    }
}

void TjsPlayer::draw(iTJSDispatch2* layer) {
    krkrsdl2_prof_emote_draw_call();
    static unsigned draw_calls = 0;
    ++draw_calls;
    const bool log_this = draw_calls <= 5 || (draw_calls % 240) == 0;
    if (!runtime_ || layer == nullptr || !std::isfinite(tick_ms_)) {
        if (log_this) {
            KRKRNS_LOG("[native-emote] draw skipped call=%u runtime=%d layer=%p",
                       draw_calls, runtime_ != nullptr, static_cast<void*>(layer));
        }
        return;
    }

    int width = 0;
    int height = 0;
    float origin_x = 0.0f;
    float origin_y = 0.0f;

    TjsD3DAdaptor* adaptor =
        ncbInstanceAdaptor<TjsD3DAdaptor>::GetNativeInstance(layer);
    TjsSeparateLayerAdaptor* separate =
        adaptor == nullptr
            ? ncbInstanceAdaptor<TjsSeparateLayerAdaptor>::GetNativeInstance(layer)
            : nullptr;
    tTJSNI_BaseLayer* native_layer = nullptr;
    int adaptor_kind = 0;
    if (adaptor != nullptr) {
        adaptor_kind = 1;
        width = static_cast<int>(adaptor->width());
        height = static_cast<int>(adaptor->height());
        // Mirror legacy D3DAdaptor origin (emoteplayerclass.cpp:2051-2052):
        // originX = orgX - width / 2, originY = orgY - height / 2.
        origin_x = static_cast<float>(adaptor->org_x()) - static_cast<float>(width) * 0.5f;
        origin_y = static_cast<float>(adaptor->org_y()) - static_cast<float>(height) * 0.5f;
        sink_.SetCapture(&adaptor->frame(), adaptor->CanDeltaForOwner(this));
    } else if (separate != nullptr) {
        adaptor_kind = 2;
        native_layer = separate->SyncAndGetLayer();
        if (native_layer == nullptr) {
            if (log_this) {
                KRKRNS_LOG("[native-emote] draw separate layer invalid call=%u", draw_calls);
            }
            return;
        }
        width = static_cast<int>(native_layer->GetWidth());
        height = static_cast<int>(native_layer->GetHeight());
        sink_.SetLayer(native_layer);
    } else if (layer->NativeInstanceSupport(
                   TJS_NIS_GETINSTANCE, tTJSNC_Layer::ClassID,
                   reinterpret_cast<iTJSNativeInstance**>(&native_layer)) >= 0 &&
               native_layer != nullptr) {
        width = static_cast<int>(native_layer->GetWidth());
        height = static_cast<int>(native_layer->GetHeight());
        sink_.SetLayer(native_layer);
    } else {
        if (log_this) KRKRNS_LOG("[native-emote] draw no native layer call=%u", draw_calls);
        return;
    }

    if (width <= 0 || height <= 0) {
        if (log_this) {
            KRKRNS_LOG("[native-emote] draw zero target call=%u %dx%d", draw_calls, width, height);
        }
        return;
    }

    if (stage_.origin_x != origin_x || stage_.origin_y != origin_y) {
        stage_.origin_x = origin_x;
        stage_.origin_y = origin_y;
        ApplyStage();
    }

    const std::uint64_t state_hash = ComputeRenderStateHash(width, height);
    if (adaptor != nullptr && adaptor->CanReuseDraw(this, state_hash)) {
        adaptor->ReuseDraw();
        return;
    }

    const Uint64 t0 = SDL_GetPerformanceCounter();
    krkrsdl2_prof_emote_pixel_read_take();

    Status status = Status::Success();
    {
        ScopedGles2State gl_guard;
        if (!gl_guard.active()) {
            if (log_this) KRKRNS_LOG("[native-emote] draw skipped: no GL context");
            return;
        }
        status = runtime_->Draw(Rect{0, 0, width, height}, opacity_);
    }

    const Uint64 freq = SDL_GetPerformanceFrequency();
    if (freq != 0) {
        const double total_ms =
            static_cast<double>(SDL_GetPerformanceCounter() - t0) * 1000.0 /
            static_cast<double>(freq);
        const double read_ms = krkrsdl2_prof_emote_pixel_read_take();
        krkrsdl2_prof_emote_draw(total_ms);
        if (read_ms > 0.0) {
            krkrsdl2_prof_emote_readback(read_ms);
            krkrsdl2_prof_emote_lock(read_ms);
        }
    }

    if (adaptor != nullptr && status.ok()) {
        adaptor->FinishDraw(this, state_hash, alive_token_);
    }

    if (log_this || !status.ok()) {
        KRKRNS_LOG("[native-emote] draw call=%u target=%dx%d adaptor=%d motion=%s tick=%.0f "
                   "coord=(%.1f,%.1f) aff=(%.1f,%.1f) org=(%.1f,%.1f) code=%d msg=%s",
                   draw_calls, width, height, adaptor_kind, motion_.c_str(),
                   tick_ms_, stage_.x, stage_.y, stage_.affine.m[2], stage_.affine.m[5],
                   stage_.origin_x, stage_.origin_y, static_cast<int>(status.code), status.message);
    }
}

void TjsPlayer::clear(iTJSDispatch2* layer, tjs_uint32) {
    if (layer == nullptr) return;
    if (auto* adaptor = ncbInstanceAdaptor<TjsD3DAdaptor>::GetNativeInstance(layer)) {
        adaptor->MarkCleared();
    }
}

bool TjsPlayer::ReadbackIntoCapture(CapturedFrame& capture, bool allow_delta) {
    if (!runtime_) return false;
    ScopedGles2State gl_guard;
    if (!gl_guard.active()) return false;

    krkrsdl2_prof_emote_pixel_read_take();
    Rect read_rect{};
    bool bottom_up = true;
    bool is_delta = false;
    bool is_bgra = true;
    const Status status = runtime_->ReadbackLastFrame(allow_delta, capture.rgba, &read_rect,
                                                      &bottom_up, &is_delta, &is_bgra);
    const double read_ms = krkrsdl2_prof_emote_pixel_read_take();
    if (read_ms > 0.0) {
        krkrsdl2_prof_emote_readback(read_ms);
        krkrsdl2_prof_emote_lock(read_ms);
    }
    if (!status.ok()) return false;

    capture.dst_rect = read_rect;
    capture.width = read_rect.w;
    capture.height = read_rect.h;
    capture.bottom_up = bottom_up;
    capture.is_delta = is_delta;
    capture.is_bgra = is_bgra;
    capture.has_pixels = true;
    return true;
}

tTJSVariant TjsPlayer::GetTimelineLabels(bool difference) const {
    iTJSDispatch2* array = TJSCreateArrayObject();
    if (array == nullptr) return tTJSVariant();
    tTJSVariant result(array, array);
    array->Release();

    const PsbValue* metadata = loaded_model_ ? loaded_model_->root.Find("metadata") : nullptr;
    const PsbValue* timelines = metadata ? metadata->Find("timelineControl") : nullptr;
    if (timelines == nullptr || timelines->type != PsbType::Array) return result;

    tjs_int index = 0;
    for (const PsbValue& entry : timelines->array) {
        const PsbValue* diff = entry.Find("diff");
        const auto kind = diff && diff->type == PsbType::Int ? diff->integer : 0;
        if (kind != (difference ? 1 : 0)) continue;
        const PsbValue* label = entry.Find("label");
        if (label == nullptr || label->type != PsbType::String) continue;
        tjs_string text;
        if (!TVPUtf8ToUtf16(text, label->text)) continue;
        tTJSVariant value{ttstr(text)};
        array->PropSetByNum(TJS_MEMBERENSURE, index++, &value, array);
    }
    return result;
}

tTJSVariant TjsPlayer::getPlayingTimelineInfoList() {
    // The legacy list enumerates explicitly started timeline controls. The
    // native player currently plays the root motion and its nested motions.
    iTJSDispatch2* array = TJSCreateArrayObject();
    tTJSVariant result(array, array);
    if (array) array->Release();
    return result;
}

tTJSVariant TjsPlayer::getVariableFrameList(tTJSString name) {
    const PsbValue* metadata = loaded_model_ ? loaded_model_->root.Find("metadata") : nullptr;
    const PsbValue* variables = metadata ? metadata->Find("variableList") : nullptr;
    if (!variables || variables->type != PsbType::Array) return {};

    // One control can span several records, e.g. open, closed and special eyes.
    const std::string key = Utf8(name);
    tTJSVariant result;
    iTJSDispatch2* array = nullptr;
    tjs_int index = 0;
    for (const auto& variable : variables->array) {
        const auto* label = variable.Find("label");
        if (!label || label->type != PsbType::String || label->text != key) continue;
        const auto* frames = variable.Find("frameList");
        if (!frames || frames->type != PsbType::Array) continue;
        if (!array) {
            array = TJSCreateArrayObject();
            if (!array) return {};
            result = tTJSVariant(array, array);
            array->Release();
        }
        for (const auto& frame : frames->array) {
            tTJSVariant value = PsbValueToTjsVariant(frame);
            array->PropSetByNum(TJS_MEMBERENSURE, index++, &value, array);
        }
    }
    return result;
}

tTJSVariant TjsPlayer::get_variableKeys() {
    iTJSDispatch2* array = TJSCreateArrayObject();
    if (array == nullptr) return tTJSVariant();
    if (model_ != nullptr) {
        static tjs_uint add_hint = 0;
        std::unordered_set<std::string> seen;
        auto push_name = [&](const std::string& key) {
            if (key.empty() || !seen.insert(key).second) return;
            tjs_string wide;
            if (!TVPUtf8ToUtf16(wide, key)) return;
            tTJSVariant name(wide.c_str());
            tTJSVariant* args[] = {&name};
            array->FuncCall(0, TJS_W("add"), &add_hint, nullptr, 1, args, array);
        };
        for (const auto& variable : model_->metadata.variables) {
            push_name(variable.name);
        }
        for (const auto& object : model_->objects) {
            for (const auto& motion : object.motions) {
                for (const auto& param : motion.parameters) {
                    push_name(param.name);
                }
            }
        }
    }
    tTJSVariant result(array, array);
    array->Release();
    return result;
}

void TjsPlayer::setCoord(tjs_real x, tjs_real y) {
    if (!std::isfinite(x) || !std::isfinite(y)) return;
    coord_x_ = static_cast<float>(x);
    coord_y_ = static_cast<float>(y);
    ApplyStage();
}

void TjsPlayer::setScale(tjs_real scale) {
    if (!std::isfinite(scale) || scale <= 0.0) return;
    stage_.zoom_x = static_cast<float>(scale);
    stage_.zoom_y = static_cast<float>(scale);
    ApplyStage();
}

void TjsPlayer::setRotate(tjs_real rotate) {
    if (!std::isfinite(rotate)) return;
    stage_.angle = static_cast<float>(rotate);
    ApplyStage();
}

void TjsPlayer::setColor(tjs_uint32 color) {
    color_[0] = static_cast<float>((color >> 16) & 0xFFu) / 255.0f;
    color_[1] = static_cast<float>((color >> 8) & 0xFFu) / 255.0f;
    color_[2] = static_cast<float>(color & 0xFFu) / 255.0f;
    color_[3] = static_cast<float>((color >> 24) & 0xFFu) / 255.0f;
}

void TjsPlayer::setVariable(tTJSString name, tjs_real value) {
    if (!std::isfinite(value)) return;
    const std::string key = Utf8(name);
    const float fval = static_cast<float>(value);
    if (key.empty() || !std::isfinite(fval) || !ApplyVariable(key, fval)) return;
    // Replay the latest writes in order: a direct fade can override a selector,
    // and selecting again must override that fade even after assign().
    auto old = std::find_if(variable_writes_.begin(), variable_writes_.end(),
                            [&](const NamedVariableValue& item) { return item.name == key; });
    if (old != variable_writes_.end()) variable_writes_.erase(old);
    variable_writes_.push_back({key, fval});
    ++state_revision_;
}

void TjsPlayer::RestoreVariables() {
    runtime_->ClearVariables();
    variables_.clear();
    const auto* metadata = loaded_model_->root.Find("metadata");
    const auto* selectors = metadata ? metadata->Find("selectorControl") : nullptr;
    if (selectors) {
        for (const auto& selector : selectors->array) {
            const auto* label = selector.Find("label");
            if (label && label->type == PsbType::String && SelectOption(selector, 0)) {
                SetResolvedVariable(label->text, 0);
            }
        }
    }
    for (const auto& entry : variable_writes_) ApplyVariable(entry.name, entry.value);
}

bool TjsPlayer::SelectOption(const PsbValue& selector, float value) {
    const auto* options = selector.Find("optionList");
    const double selected = std::trunc(value);
    if (!options || selected < 0 || selected >= options->array.size()) return false;
    const auto index = static_cast<std::size_t>(selected);
    for (std::size_t i = 0; i < options->array.size(); ++i) {
        const auto& option = options->array[i];
        const auto* target = option.Find("label");
        const auto* setting = option.Find(i == index ? "onValue" : "offValue");
        if (target && target->type == PsbType::String && setting && setting->IsNumber()) {
            SetResolvedVariable(target->text, static_cast<float>(setting->AsNumber()));
        }
    }
    return true;
}

bool TjsPlayer::ApplyVariable(const std::string& key, float value) {
    const auto* metadata = loaded_model_ ? loaded_model_->root.Find("metadata") : nullptr;
    const auto* selectors = metadata ? metadata->Find("selectorControl") : nullptr;
    if (selectors) {
        for (const auto& selector : selectors->array) {
            const auto* label = selector.Find("label");
            if (!label || label->type != PsbType::String || label->text != key) continue;
            if (!SelectOption(selector, value)) return false;
            break;
        }
    }
    SetResolvedVariable(key, value);
    return true;
}

void TjsPlayer::SetResolvedVariable(const std::string& key, float value) {
    variables_[key] = value;
    if (!runtime_ || model_ == nullptr) return;
    runtime_->SetNamedVariable(key, value);
    for (std::size_t i = 0; i < model_->metadata.variables.size(); ++i) {
        if (model_->metadata.variables[i].name == key) {
            runtime_->SetVariable(static_cast<std::uint32_t>(i), value);
            return;
        }
    }
}

tjs_real TjsPlayer::getVariable(tTJSString name) {
    const std::string key = Utf8(name);
    const auto it = variables_.find(key);
    return it != variables_.end() ? static_cast<tjs_real>(it->second) : 0.0;
}

void TjsPlayer::setFlip(bool flip) {
    stage_.flip_x = flip;
    ApplyStage();
}

void TjsPlayer::setSlant(tjs_real x, tjs_real y) {
    if (!std::isfinite(x) || !std::isfinite(y)) return;
    stage_.slant_x = static_cast<float>(x);
    stage_.slant_y = static_cast<float>(y);
    ApplyStage();
}

void TjsPlayer::setZoom(tjs_real x, tjs_real y) {
    if (!std::isfinite(x) || !std::isfinite(y) || x <= 0.0 || y <= 0.0) return;
    stage_.zoom_x = static_cast<float>(x);
    stage_.zoom_y = static_cast<float>(y);
    ApplyStage();
}

void TjsPlayer::setCameraOffset(tjs_int x, tjs_int y) {
    camera_x_ = static_cast<float>(x);
    camera_y_ = static_cast<float>(y);
    ApplyStage();
}

void TjsPlayer::setDrawAffineTranslateMatrix(tjs_real a, tjs_real b, tjs_real c,
                                             tjs_real d, tjs_int tx, tjs_int ty) {
    if (!std::isfinite(a) || !std::isfinite(b) || !std::isfinite(c) || !std::isfinite(d)) return;
    // Matches legacy emoteplayerclass.cpp:2244:
    // glm::mat4(a, -c, 0, 0,  -b, d, 0, 0,  0, 0, 1, 0,  tx, ty, 0, 1)
    // Column-major -> row-major Mat3:
    //   x' =  a * x - b * y + tx
    //   y' = -c * x + d * y + ty
    stage_.affine.m[0] = static_cast<float>(a);
    stage_.affine.m[1] = static_cast<float>(-b);
    stage_.affine.m[2] = static_cast<float>(tx);
    stage_.affine.m[3] = static_cast<float>(-c);
    stage_.affine.m[4] = static_cast<float>(d);
    stage_.affine.m[5] = static_cast<float>(ty);
    stage_.affine.m[6] = 0.0f;
    stage_.affine.m[7] = 0.0f;
    stage_.affine.m[8] = 1.0f;
    ApplyStage();
}

void TjsPlayer::setOuterForce(tTJSString, tjs_real, tjs_real) {}

void TjsPlayer::startWind(tjs_real, tjs_real, tjs_real, tjs_real, tjs_real) {}

void TjsPlayer::stopWind() {}

bool TjsPlayer::contains(tjs_real, tjs_real) {
    return false;
}

void TjsPlayer::set_speed(tjs_real speed) {
    if (!std::isfinite(speed) || speed <= 0.0) return;
    speed_ = static_cast<float>(speed);
}

tTJSString TjsPlayer::get_motionKey() {
    return FromUtf8(motion_key_);
}

void TjsPlayer::set_motionKey(tTJSString key) {
    motion_key_ = Utf8(key);
}

tTJSString TjsPlayer::get_motion() {
    return FromUtf8(motion_);
}

void TjsPlayer::set_motion(tTJSString motion) {
    play(motion, 0);
}

tTJSString TjsPlayer::get_chara() {
    return FromUtf8(chara_);
}

void TjsPlayer::set_chara(tTJSString chara) {
    chara_ = Utf8(chara);
}

#endif // KRKRNS_EMOTE_ENGINE_HOST

} // namespace host
} // namespace emoteplayer
