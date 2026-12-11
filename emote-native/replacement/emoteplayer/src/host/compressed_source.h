#pragma once

#include "emoteplayer/status.h"

#include <cstdint>
#include <vector>

namespace emoteplayer {
namespace host {

// Expands the two containers that can prefix an E-mote PSB: "MDF" (zlib) and
// the lzfs/LZ4 stream. Returns the input unchanged when no container marker is
// present. lzfs is reported as Unsupported until an LZ4 block decoder is wired
// into this module; the caller must not treat that as a malformed PSB.
Result<std::vector<std::uint8_t>> ExpandCompressed(std::vector<std::uint8_t> bytes);

} // namespace host
} // namespace emoteplayer
