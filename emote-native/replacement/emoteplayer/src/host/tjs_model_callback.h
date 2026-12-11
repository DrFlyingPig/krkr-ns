#pragma once

#if defined(KRKRNS_EMOTE_ENGINE_HOST)

#include "tjs.h"

#include <cstdint>
#include <vector>

namespace emoteplayer {
namespace host {

// Invoke the game's existing callback on the script thread. The byte view is
// valid only while the callback runs, even if the script retains a reference.
tjs_error ApplyModelCallback(const tTJSVariant& callback, std::vector<std::uint8_t>& bytes);

} // namespace host
} // namespace emoteplayer

#endif
