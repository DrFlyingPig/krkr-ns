#pragma once

#include "emoteplayer/animation.h"
#include "emoteplayer/model.h"
#include "emoteplayer/status.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace emoteplayer {
namespace core {

// Model::metadata.variables entries carry no numeric id, so the vector index is
// the id until the loader learns a real id table. 0xFFFFFFFF is reserved so a
// caller can mean "no variable".
inline constexpr std::uint32_t kInvalidVariableId = 0xFFFFFFFFu;

// Minimal timeline combine modes. No oracle capture confirms either branch yet:
// Override replaces the resolved value, Additive adds on top of it. Recorded here
// because the flag has to live somewhere while the semantics are unverified.
enum class TimelineMode : std::uint8_t {
    Override = 0,
    Additive = 1,
};

// Runtime variable store: defaults from the model, values written by the host.
class VariableTable {
public:
    void Bind(const Model& model);
    void ClearOverrides() noexcept;

    Status Set(std::uint32_t id, float value);
    Status Clear(std::uint32_t id);
    bool HasOverride(std::uint32_t id) const noexcept;

    // Default value from VariableDef::begin; 0 for an unknown id.
    float Base(std::uint32_t id) const noexcept;
    // Override when set, otherwise Base.
    float Resolve(std::uint32_t id) const noexcept;
    // (Resolve - begin) / (end - begin), clamped to [0,1]. 0 when undefined or
    // the declared range has no span.
    float Normalize(std::uint32_t id) const noexcept;
    // begin + t * (end - begin); t for an unknown id.
    float Denormalize(std::uint32_t id, float normalized) const noexcept;

    // Parameterized-node tick: division * Normalize(id), matching
    // emoteVar::transToTick (emotefile.h:25-28). Returns -1 for an unknown id,
    // matching emotemotionref::getTickByIdx (emoterunner.cpp:488-503).
    float TickFor(std::uint32_t id) const noexcept;

    float Combine(std::uint32_t id, float value, TimelineMode mode) const noexcept;

    const VariableDef* Definition(std::uint32_t id) const noexcept;
    Result<std::uint32_t> FindId(const std::string& name) const noexcept;
    std::size_t DefinitionCount() const noexcept { return defs_.size(); }

private:
    struct Override {
        bool set = false;
        float value = 0.0f;
    };

    std::vector<VariableDef> defs_;
    std::vector<Override> overrides_;
};

// Label -> time store for named timelines. model.h has no timeline node type yet,
// so this holds host-written values only.
class TimelineTable {
public:
    Status Set(const std::string& label, float time);
    Status Clear(const std::string& label);
    void ClearAll() noexcept;
    bool Contains(const std::string& label) const noexcept;
    Result<float> Get(const std::string& label) const noexcept;
    std::size_t size() const noexcept { return entries_.size(); }

private:
    struct Entry {
        std::string label;
        float time = 0.0f;
    };

    std::vector<Entry> entries_;
};

} // namespace core
} // namespace emoteplayer
