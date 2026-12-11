#pragma once

#include <cstdint>
#include <utility>

namespace emoteplayer {

enum class Code : std::uint8_t {
    Ok = 0,
    InvalidArgument,
    NotFound,
    Io,
    Parse,
    Unsupported,
    OutOfMemory,
    Gl,
    State,
    Timeout,
};

struct Status {
    Code code = Code::Ok;
    const char* message = "";

    constexpr bool ok() const noexcept { return code == Code::Ok; }
    constexpr explicit operator bool() const noexcept { return ok(); }

    static constexpr Status Success() noexcept { return {}; }
    static constexpr Status Error(Code c, const char* m = "") noexcept { return {c, m}; }
};

template <typename T>
struct Result {
    T value{};
    Status status{};

    constexpr bool ok() const noexcept { return status.ok(); }
    constexpr explicit operator bool() const noexcept { return ok(); }

    static Result Success(T v) { return {std::move(v), Status::Success()}; }
    static Result Error(Code c, const char* m = "") { return {{}, Status::Error(c, m)}; }
};

template <>
struct Result<void> {
    Status status{};

    constexpr bool ok() const noexcept { return status.ok(); }
    constexpr explicit operator bool() const noexcept { return ok(); }

    static Result Success() { return {}; }
    static Result Error(Code c, const char* m = "") { return {{c, m}}; }
};

} // namespace emoteplayer
