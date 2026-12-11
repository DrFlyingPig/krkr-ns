// NCB registration for the native Motion namespace. The exposed names match
// the legacy plugin: Motion.ResourceManager, Motion.EmotePlayer and
// Motion.Player. The legacy
// timeline/physics surface is present as no-ops so existing scripts resolve.
//
// NCB's registration macros declare specializations in the global namespace,
// so these blocks must stay outside emoteplayer::host.

#if defined(KRKRNS_EMOTE_ENGINE_HOST)

#include "ncbind/ncbind.hpp"
#include "tjs_player.h"
#include "tjs_adaptor.h"

#define NCB_MODULE_NAME TJS_W("emoteplayer.dll")
#define ENUM(n) Variant(#n, (int)n)

using emoteplayer::host::TjsD3DAdaptor;
using emoteplayer::host::TjsEmotePlayer;
using emoteplayer::host::TjsPlayer;
using emoteplayer::host::TjsResourceManager;
using emoteplayer::host::TjsSeparateLayerAdaptor;

// Namespace object for Motion.*.  The legacy plugin exposes class constants
// here (PlayFlagForce / MaskModeAlpha) and a class-level useD3D default that
// games assign before constructing players.
enum
{
    PlayFlagForce = 1,
    MaskModeAlpha = 1,
};

class Motion
{
public:
    static bool getD3DAvailable() { return true; }
    static bool getEnableD3D() { return true; }
    static void setEnableD3D(bool) {}
};

NCB_REGISTER_SUBCLASS(TjsResourceManager)
{
    NCB_CONSTRUCTOR((iTJSDispatch2*, tjs_int));
    NCB_METHOD(load);
    NCB_METHOD(unload);
    NCB_METHOD(unloadAll);
    NCB_METHOD(clearCache);
    NCB_METHOD(setEmotePSBDecryptSeed);
    NCB_METHOD(setEmotePSBDecryptFunc);
}

template <class Class, class Binding>
void RegisterPlayerInterface(Binding& binding)
{
    binding.Method(TJS_W("serialize"), &Class::serialize);
    binding.Method(TJS_W("unserialize"), &Class::unserialize);
    binding.Method(TJS_W("play"), &Class::play);
    binding.Method(TJS_W("stop"), &Class::stop);
    binding.Method(TJS_W("progress"), &Class::progress);
    binding.Method(TJS_W("draw"), &Class::draw);
    binding.Method(TJS_W("clear"), &Class::clear);
    binding.Method(TJS_W("setCoord"), &Class::setCoord);
    binding.Method(TJS_W("setScale"), &Class::setScale);
    binding.Method(TJS_W("setRotate"), &Class::setRotate);
    binding.Method(TJS_W("setColor"), &Class::setColor);
    binding.Method(TJS_W("setVariable"), &Class::setVariable);
    binding.Method(TJS_W("getVariable"), &Class::getVariable);
    binding.Method(TJS_W("setFlip"), &Class::setFlip);
    binding.Method(TJS_W("setSlant"), &Class::setSlant);
    binding.Method(TJS_W("setZoom"), &Class::setZoom);
    binding.Method(TJS_W("setCameraOffset"), &Class::setCameraOffset);
    binding.Method(TJS_W("setDrawAffineTranslateMatrix"), &Class::setDrawAffineTranslateMatrix);
    binding.Method(TJS_W("setOuterForce"), &Class::setOuterForce);
    binding.Method(TJS_W("startWind"), &Class::startWind);
    binding.Method(TJS_W("stopWind"), &Class::stopWind);
    binding.Method(TJS_W("contains"), &Class::contains);
    binding.Method(TJS_W("initPhysics"), &Class::initPhysics);
    binding.Method(TJS_W("assign"), &Class::assign);
    binding.Method(TJS_W("skip"), &Class::skip);
    binding.Method(TJS_W("skipToSync"), &Class::skipToSync);
    binding.Method(TJS_W("pass"), &Class::pass);
    binding.Method(TJS_W("getTimelinePlaying"), &Class::getTimelinePlaying);
    binding.Method(TJS_W("getLoopTimeline"), &Class::getLoopTimeline);
    binding.Method(TJS_W("getTimelineTotalFrameCount"), &Class::getTimelineTotalFrameCount);
    binding.Method(TJS_W("getMainTimelineLabelList"), &Class::getMainTimelineLabelList);
    binding.Method(TJS_W("getDiffTimelineLabelList"), &Class::getDiffTimelineLabelList);
    binding.Method(TJS_W("getPlayingTimelineInfoList"), &Class::getPlayingTimelineInfoList);
    binding.Method(TJS_W("getVariableFrameList"), &Class::getVariableFrameList);
    binding.Method(TJS_W("getCommandList"), &Class::getCommandList);
    binding.Method(TJS_W("getLayerGetter"), &Class::getLayerGetter);
    binding.Method(TJS_W("getLayerMotion"), &Class::getLayerMotion);
    binding.Method(TJS_W("playTimeline"), &Class::playTimeline);
    binding.Method(TJS_W("stopTimeline"), &Class::stopTimeline);
    binding.Method(TJS_W("setTimelineBlendRatio"), &Class::setTimelineBlendRatio);
    binding.Method(TJS_W("fadeInTimeline"), &Class::fadeInTimeline);
    binding.Method(TJS_W("fadeOutTimeline"), &Class::fadeOutTimeline);

    binding.Property(TJS_W("playing"), &Class::get_playing, &Class::set_playing);
    binding.Property(TJS_W("allplaying"), &Class::get_allplaying, &Class::set_allplaying);
    binding.Property(TJS_W("animating"), &Class::get_animating, &Class::set_animating);
    binding.Property(TJS_W("tickCount"), &Class::get_tickCount, &Class::set_tickCount);
    binding.Property(TJS_W("speed"), &Class::get_speed, &Class::set_speed);
    binding.Property(TJS_W("motionKey"), &Class::get_motionKey, &Class::set_motionKey);
    binding.Property(TJS_W("motion"), &Class::get_motion, &Class::set_motion);
    binding.Property(TJS_W("chara"), &Class::get_chara, &Class::set_chara);
    binding.Property(TJS_W("loopTime"), &Class::get_loopTime, &Class::set_loopTime);
    binding.Property(TJS_W("variableKeys"), &Class::get_variableKeys, &Class::set_variableKeys);
    binding.Property(TJS_W("tags"), &Class::get_tags, &Class::set_tags);
    binding.Property(TJS_W("outline"), &Class::get_outline, &Class::set_outline);
    binding.Variant("TimelinePlayFlagParallel", static_cast<tjs_int>(1 << 0), 0);
    binding.Variant("TimelinePlayFlagDifference", static_cast<tjs_int>(1 << 1), 0);
}

NCB_REGISTER_SUBCLASS(TjsEmotePlayer)
{
    NCB_CONSTRUCTOR((TjsResourceManager*));
    RegisterPlayerInterface<TjsEmotePlayer>(*this);
}

NCB_REGISTER_SUBCLASS(TjsPlayer)
{
    NCB_CONSTRUCTOR((TjsResourceManager*));
    RegisterPlayerInterface<TjsPlayer>(*this);
    // Class-level default for the distinct Motion.Player API.
    Variant("useD3D", static_cast<tjs_int>(0), 0);
}

NCB_REGISTER_SUBCLASS(TjsSeparateLayerAdaptor)
{
    NCB_CONSTRUCTOR((iTJSDispatch2*));
    NCB_METHOD(assign);
    NCB_METHOD(clear);
    NCB_PROPERTY(absolute, get_absolute, set_absolute);
    NCB_PROPERTY(isPrimary, get_isPrimary, set_isPrimary);
    NCB_PROPERTY(parent, get_parent, set_parent);
}

// The legacy offscreen-surface object. Scripts construct it with the window,
// the stage size and the origin, then call captureCanvas(motionWorkLayer)
// before drawing the player into it.
NCB_REGISTER_SUBCLASS(TjsD3DAdaptor)
{
    NCB_CONSTRUCTOR((iTJSDispatch2*, tjs_int, tjs_int, tjs_int, tjs_int));
    NCB_METHOD(setClearColor);
    NCB_METHOD(captureCanvas);
    NCB_METHOD(unloadUnusedTextures);
}

NCB_REGISTER_CLASS(Motion)
{
    NCB_METHOD(getD3DAvailable);
    NCB_PROPERTY(enableD3D, getEnableD3D, setEnableD3D);
    ENUM(MaskModeAlpha);
    ENUM(PlayFlagForce);
    NCB_SUBCLASS(ResourceManager, TjsResourceManager);
    NCB_SUBCLASS(EmotePlayer, TjsEmotePlayer);
    NCB_SUBCLASS(Player, TjsPlayer);
    NCB_SUBCLASS(SeparateLayerAdaptor, TjsSeparateLayerAdaptor);
    NCB_SUBCLASS(D3DAdaptor, TjsD3DAdaptor);
}

#endif // KRKRNS_EMOTE_ENGINE_HOST

extern "C" void krkrsdl2_link_emoteplayer_plugin() {}
