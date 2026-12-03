#pragma once

#include "tjsCommHead.h"
#include "tjsNative.h"

#include <map>
#include <vector>
#include "emotefile.h"
#include "emoterunner.h"
#include "EmoteHalfRateState.h"
#if defined(__SWITCH__)
#include "EmoteMotionBench.h"
#endif

#include "LayerIntf.h"
#include "TVPCompositor.h" // krkrsdl3::iTVPRenderBackend

namespace emoteplayer
{
enum MaskMode
{
    MaskModeNone,
    MaskModeAlpha
};

enum PlayFlag
{
    PlayFlagNone,
    PlayFlagForce
};

class Motion
{
public:
    static bool getD3DAvailable() { return true; }
    static bool getEnableD3D() { return _enableD3D; }
    static void setEnableD3D(bool enableD3D) { _enableD3D = enableD3D; }

private:
    inline static bool _enableD3D;
};

class EmotePlayer;
class ResourceManager
{
public:
    ResourceManager(iTJSDispatch2* kagWindow, tjs_int cacheSize);
    ~ResourceManager();

    void AddRef()
    {
        ++RefCount;
    }
    void Release()
    {
        if (RefCount > 0 && --RefCount == 0)
            delete this;
    }
    tTJSVariant load(tTJSString path);
    void unload(tTJSString path);
    void unloadAll();
    void clearCache();
    emotefile* GetPlayerByName(const tTJSString& name);

    static void setEmotePSBDecryptSeed(tjs_int decryptkey);
    static void setEmotePSBDecryptFunc(tTJSVariant funclosure);

    // Drop the cached PSB decrypt seed + closure for an in-process engine
    // restart.  Both are process-global statics, set once by a game's patch
    // script; after the script engine that created the closure is torn down,
    // the closure points at dead objects and every later .mtn parse dies
    // inside it (observed as silently missing OP / title animations in the
    // SECOND game while the first game kept working).  The next game's own
    // patch script re-installs whatever it needs.
    static void resetDecryptStateForEngineRestart()
    {
        // No Release() on purpose: the closure is a borrowed pointer whose
        // owner died with the previous engine (same reasoning as _kagWindow).
        _decryptClo = NULL;
        _decryptkey = 0;
    }

    static iTJSDispatch2* _kagWindow; // 本身就是唯一的，所以直接static
    std::map<ttstr, emotefile*> cacheData;

private:
    void unloadAllInternal(bool park);
    tjs_int RefCount = 1;
    inline static tjs_int _decryptkey = 0;
    inline static tTJSVariantClosure _decryptClo = NULL;
};

#define property_marco(name, type, storage) \
    type get_##name() \
    { \
        return storage; \
    } \
    void set_##name(type v) \
    { \
        storage = v; \
    }
// SeparateLayerAdaptor
class SeparateLayerAdaptor : public tTJSDispatch
{
public:
    SeparateLayerAdaptor(iTJSDispatch2* targetLayer);
    ~SeparateLayerAdaptor();

    void assign(iTJSDispatch2* anotherAdaptor);
    void clear();

    tjs_int get_absolute();
    void set_absolute(tjs_int v);
    bool get_isPrimary();
    void set_isPrimary(bool v);
    tTJSVariant get_parent();
    void set_parent(tTJSVariant v);
    tTJSNI_Layer* GetLayer() { return _this; };

    // canvas（渲染目标句柄，由 core/render 的 2D 渲染器管理）
    void checkDrawArea(tjs_int width, tjs_int height);
    void* target = nullptr;
    void* maskTarget = nullptr;
    tjs_int _width = 0, _height = 0;
    // Size `target` was allocated with; reused while the requested area fits.
    tjs_int _targetWidth = 0, _targetHeight = 0;

private:
    tTJSNI_Layer* _this = nullptr;
    tjs_int _type = 0;
};

// D3DAdaptor
class D3DAdaptor
{
public:
    D3DAdaptor(
        iTJSDispatch2* winRef, tjs_int width, tjs_int height, tjs_int orgX, tjs_int orgY);
    ~D3DAdaptor();
    void setClearColor(tjs_uint32 color);
    void captureCanvas(iTJSDispatch2* targetLayer);
    void unloadUnusedTextures();

    // 直接用于绘制的全尺寸 GPU 目标。_width/_height 是逻辑舞台尺寸。
    tjs_int _width = 0, _height = 0;
    tjs_int _orgX = 0, _orgY = 0;
    uint32_t _clearColor = 0;
    void* _target = nullptr;
    void* _maskTarget = nullptr;
};

// EmotePlayer 和Player是一个玩意
class EmotePlayer
{
public:
    enum EmotePlayerFlag
    {
        TimelinePlayFlagParallel = 0,
        TimelinePlayFlagDifference
    };

    EmotePlayer(ResourceManager* resourceManager) : _resourceManager(resourceManager){};
    ~EmotePlayer();

    void AddRef()
    {
        ++RefCount;
    }
    void Release()
    {
        if (RefCount > 0 && --RefCount == 0)
            delete this;
    }

    property_marco(playing, bool, _playing);
    property_marco(allplaying, bool, _allplaying);
    property_marco(animating, bool, _playing);
    int32_t get_loopTime();
    void set_loopTime(int32_t v) { throw "reject to set loopTime"; };
    tTJSString get_motionKey() { return _motionKey; }
    void set_motionKey(tTJSString motionKey)
    {
        _motionKey = motionKey;
        emtEngine._mainfile = _resourceManager->GetPlayerByName(motionKey);
    }
    tTJSString get_motion() { return _motion; }
    void set_motion(tTJSString v)
    {
        _motion = v;
        play(_motion, 0);
    };
    property_marco(chara, tTJSString, _chara);
    void set_variableKeys() { throw "reject to set variableKeys"; };
    tTJSVariant get_variableKeys();
    property_marco(tickCount, tjs_real, clockPassed);
    property_marco(speed, tjs_real, speedRatio);
    tTJSVariant get_outline() { return tTJSVariant(); }
    void set_outline(tTJSVariant v){/* TODO */};
    property_marco(tags, tTJSVariant, _tags);

    tTJSVariant serialize();
    void unserialize(tTJSVariant data);
    void play(tTJSString name, int flag);
    void initPhysics(tTJSVariant metadata);
    void clear(iTJSDispatch2* layer, tjs_uint32 neutralColor);
    void progress(tjs_real mstime);
    void draw(iTJSDispatch2* layer);
    void assign(iTJSDispatch2* anotherAdaptor);

    void setCoord(tjs_real x, tjs_real y);
    void setScale(tjs_real scale);
    void setRotate(tjs_real rotate);
    void setColor(tjs_uint32 color);
    void setVariable(tTJSString name, tjs_real value);
    tjs_real getVariable(tTJSString name);
    void setOuterForce(tTJSString name, tjs_real ofx, tjs_real ofy);
    void setDrawAffineTranslateMatrix(
        tjs_real a, tjs_real b, tjs_real c, tjs_real d, tjs_int tx, tjs_int ty);
    void setCameraOffset(tjs_int w, tjs_int h);

    void startWind(tjs_real start, tjs_real goal, tjs_real speed, tjs_real powMin, tjs_real powMax);
    void stopWind();
    bool contains(tjs_real x, tjs_real y);

    void skip();
    void skipToSync();
    void pass();
    void stop();

    // GPU 直通绘制：把动画网格直接绘制到给定后端离屏目标（不经引擎 Layer、无 CPU 回读）。
    // 供 DrawDeviceD3D 的 D3DEmotePlayer 使用；renderer/target/maskTarget 来自渲染后端抽象。
    // GPU 直通绘制：width/height 为绘制区域（limit），originX/originY 为区域原点
    //（该区域在 progress()/updateTransMat() 中被依赖；软渲染路径由
    // ResetDrawArea() 初始化，直通路径必须显式传入）。
    // 直通路径的兼容约定：D3D 用 dx_ 模型，画布 y 自底向上锚定
    //（originY = canvasH - screenH），与软渲染 e- 模型（自上而下）不同。
    void drawToTarget(krkrsdl3::iTVPRenderBackend* renderer,
                      void* target,
                      void* maskTarget,
                      bool selfClear,
                      tjs_int width = 0,
                      tjs_int height = 0,
                      tjs_int originX = 0,
                      tjs_int originY = 0);
    void playTimeline(tTJSString name, tjs_int flags = 0);
    void stopTimeline(tTJSString name = "");
    bool getTimelinePlaying(tTJSString name = "");
    bool getLoopTimeline(tTJSString name);
    tjs_real getTimelineTotalFrameCount(tTJSString name);
    tTJSVariant getMainTimelineLabelList();
    tTJSVariant getDiffTimelineLabelList();
    void setTimelineBlendRatio(tTJSString name,
                               tjs_real ratio,
                               tjs_real time = 0,
                               tjs_real easing = 0);
    void fadeInTimeline(tTJSString name, tjs_real time = 0, tjs_real easing = 0);
    void fadeOutTimeline(tTJSString name, tjs_real time = 0, tjs_real easing = 0);
    tTJSVariant getPlayingTimelineInfoList();
    tTJSVariant getVariableFrameList(tTJSString name);
    tTJSVariant getCommandList();
    tTJSVariant getLayerGetter(tTJSString name);
    tTJSVariant getLayerMotion(tTJSString name);
    void setFlip(bool isFlip);
    void setSlant(tjs_real x, tjs_real y);
    void setZoom(tjs_real x, tjs_real y);
    
protected:
    bool isMotion = false;

private:
    tjs_int RefCount = 1;
    // runtime
    ResourceManager* _resourceManager;
    emoteengine emtEngine;
    tjs_real clockPassed = -1.0;
    tjs_real speedRatio = 20.0;
    bool isSelfClear = false; // true:draw使用完全copy(以实现自主clear) false:通过clear函数间接完成
                              // 其分别对应了两种emote的运行模式
    // canvas（渲染目标句柄，由 core/render 的 2D 渲染器管理）
    void* _target = nullptr;
    void* _maskTarget = nullptr;
    // Size the targets above were actually allocated with; _width/_height stay
    // the current logical stage size (KRKR-ns target reuse).
    tjs_int _targetWidth = 0, _targetHeight = 0;
    bool withD3DAdaptor = false;
    bool withoutAdaptor = false;
    bool loggedDrawReady = false;
    bool loggedDrawMissingState = false;
    int progressLogCount = 0;
    // transform
    void updateTransMat();
    void ResetDrawArea(tjs_int width, tjs_int height, bool needOwnedTarget);
    // KRKR-ns redundant-frame guard.  The caller drives progress() every frame and
    // progress() flips _pipoVal so draw() runs even while a finite motion sits
    // clamped on its last frame.  When the animation clock, the active motion, the
    // render targets and the stage size are all unchanged, re-rendering and reading
    // the result back yields exactly the same pixels, so the frame is skipped and
    // the layer keeps its previous content.  A forced repaint every
    // kDrawSkipRefresh frames bounds any drift.
    bool ShouldSkipRedundantDraw(void* target, void* maskTarget, tjs_int width, tjs_int height);
    EmoteHalfRateState halfRateState;
#if defined(__SWITCH__)
    EmoteMotionBench* motionBench = nullptr;
#endif
    uint64_t drawSkipSignature = 0;
    bool drawSkipHasSignature = false;
    void* drawSkipTarget = nullptr;
    void* drawSkipMaskTarget = nullptr;
    tjs_int drawSkipWidth = 0, drawSkipHeight = 0;
    tjs_int drawSkipRun = 0;
    tjs_int drawSkipStats = 0;
    // Drops the owner-allocated render targets (stop / destructor): a stopped
    // player must not keep two 11 MB surfaces alive.
    void ReleaseDrawTargets();
    tjs_int _width = 0, _height = 0;
    float currCoordx = 0, currCoordy = 0, currCoordz = 0; // 坐标
    float currCamX = 0, currCamY = 0;
    float currAngle = 0.0; // 变换参数 旋转angle 缩放zx/zy
    float currZx = 1.0, currZy = 1.0;
    emoteRender _renderMethod;
    emotelimit _limitArea;
    glm::mat4 _affineTrans = glm::mat4(1.0f);

    ttstr _motionKey;
    ttstr _motion;
    ttstr _chara;
    MaskMode _maskMode = MaskModeNone;
    bool _isStop = false;
    bool _playing = false;
    bool _allplaying = false;
    // Set once a draw() call completed for the current motion: a stopped player
    // may then keep its layer untouched instead of redrawing every frame.
    bool _finitePlaybackGraph = false;
    int _pipoVal = 0;
    tTJSVariant _tags;
};

class Player : public EmotePlayer
{
public:
    Player(ResourceManager* resourceManager) : EmotePlayer(resourceManager) { isMotion = true; }

    using EmotePlayer::assign;
    using EmotePlayer::draw;
    using EmotePlayer::fadeInTimeline;
    using EmotePlayer::fadeOutTimeline;
    using EmotePlayer::getDiffTimelineLabelList;
    using EmotePlayer::getLoopTimeline;
    using EmotePlayer::getMainTimelineLabelList;
    using EmotePlayer::getPlayingTimelineInfoList;
    using EmotePlayer::getTimelinePlaying;
    using EmotePlayer::getTimelineTotalFrameCount;
    using EmotePlayer::getVariable;
    using EmotePlayer::initPhysics;
    using EmotePlayer::pass;
    using EmotePlayer::play;
    using EmotePlayer::playTimeline;
    using EmotePlayer::progress;
    using EmotePlayer::serialize;
    using EmotePlayer::setCameraOffset;
    using EmotePlayer::setColor;
    using EmotePlayer::setCoord;
    using EmotePlayer::setDrawAffineTranslateMatrix;
    using EmotePlayer::setOuterForce;
    using EmotePlayer::setRotate;
    using EmotePlayer::setScale;
    using EmotePlayer::setTimelineBlendRatio;
    using EmotePlayer::setVariable;
    using EmotePlayer::skip;
    using EmotePlayer::startWind;
    using EmotePlayer::stopTimeline;
    using EmotePlayer::stopWind;
    using EmotePlayer::unserialize;
    using EmotePlayer::getCommandList;
    using EmotePlayer::getLayerGetter;
    using EmotePlayer::getLayerMotion;
    using EmotePlayer::setFlip;
    using EmotePlayer::setSlant;
    using EmotePlayer::setZoom;
};
}; // namespace emoteplayer


