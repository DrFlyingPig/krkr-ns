#pragma once

#include "model_file.h"

#if defined(KRKRNS_EMOTE_ENGINE_HOST)
#include "tjs.h"

namespace emoteplayer {
namespace host {

// Reads through the engine's storage layer (XP3, lzfs, placed paths) instead of
// the host filesystem, then hands the bytes to the same PSB -> Model path used
// by LoadModelFile. The TJS wrapper is responsible for path placement.
Result<LoadedModel> LoadModelFromTjs(const ttstr& path, const tTJSVariant& callback);

} // namespace host
} // namespace emoteplayer
#endif
