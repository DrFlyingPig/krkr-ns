#pragma once

#include "emoteplayer/format.h"
#include "emoteplayer/model.h"
#include "emoteplayer/status.h"

#include <cstdint>
#include <string>
#include <vector>

namespace emoteplayer {
namespace host {

// Owns the PSB bytes because Model borrows resource views into them. Move-only
// to keep every Model's backing store tied to exactly one owner.
struct LoadedModel {
    std::vector<std::uint8_t> bytes;
    PsbValue root;
    Model model;

    LoadedModel() = default;
    LoadedModel(LoadedModel&&) noexcept = default;
    LoadedModel& operator=(LoadedModel&&) noexcept = default;
    LoadedModel(const LoadedModel&) = delete;
    LoadedModel& operator=(const LoadedModel&) = delete;
};

Result<LoadedModel> LoadModelFile(const std::string& path);

// Raw or container-wrapped bytes supplied by the host.
Result<LoadedModel> LoadModelBytes(std::vector<std::uint8_t> bytes);
// Entry point after container expansion and any application-provided preparation.
Result<LoadedModel> LoadExpandedModelBytes(std::vector<std::uint8_t> bytes,
                                           ByteView header_before_callback = {});

} // namespace host
} // namespace emoteplayer
