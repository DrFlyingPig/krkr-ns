// Engine lifecycle hooks the native backend must provide. The native renderer
// owns no private GL context, so restart/session-end have nothing to tear down;
// the symbols exist because SDLApplication calls them unconditionally.

#include "emote_lifecycle.h"
#include "tjs_player.h"

namespace krkrsdl3 {
void TVPReleaseRenderBackendForSessionEnd() {
#if defined(KRKRNS_EMOTE_ENGINE_HOST)
    emoteplayer::host::TjsResourceManager::ClearGlobalCache();
#endif
}
void TVPResetRenderBackendForEngineRestart() {
#if defined(KRKRNS_EMOTE_ENGINE_HOST)
    emoteplayer::host::TjsResourceManager::ClearGlobalCache();
#endif
}
} // namespace krkrsdl3
