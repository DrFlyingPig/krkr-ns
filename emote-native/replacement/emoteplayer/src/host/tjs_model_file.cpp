#include "tjs_model_file.h"

#if defined(KRKRNS_EMOTE_ENGINE_HOST)

#include "tjs.h"
#include "StorageIntf.h"
#include "compressed_source.h"
#include "tjs_model_callback.h"

#include <cstdint>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

namespace emoteplayer {
namespace host {

Result<LoadedModel> LoadModelFromTjs(const ttstr& path, const tTJSVariant& callback) {
    using ResultT = Result<LoadedModel>;
    if (path.IsEmpty()) {
        return ResultT::Error(Code::InvalidArgument, "model path is empty");
    }

    std::unique_ptr<tTJSBinaryStream> stream(TVPCreateStream(path));
    if (stream == nullptr) {
        return ResultT::Error(Code::Io, "cannot open TJS model stream");
    }

    const tjs_uint64 size = stream->GetSize();
    if (size < 9 || size > (512ull * 1024ull * 1024ull)) {
        return ResultT::Error(Code::InvalidArgument, "TJS model size is out of range");
    }

    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    const tjs_uint read = stream->Read(bytes.data(), static_cast<tjs_uint>(bytes.size()));
    stream.reset();
    if (read != bytes.size()) {
        return ResultT::Error(Code::Io, "TJS model read was short");
    }

    if (callback.Type() != tvtObject || !callback.AsObjectNoAddRef()) {
        return LoadModelBytes(std::move(bytes));
    }
    auto expanded = ExpandCompressed(std::move(bytes));
    if (!expanded.ok()) {
        return ResultT::Error(expanded.status.code, expanded.status.message);
    }
    // Keep a copy of just the v4 header. The callback works in place, and
    // the reader needs to distinguish untouched extension words from edits.
    std::uint8_t header[56];
    ByteView before;
    if (expanded.value.size() >= sizeof(header)) {
        std::memcpy(header, expanded.value.data(), sizeof(header));
        before = {header, sizeof(header)};
    }
    const auto result = ApplyModelCallback(callback, expanded.value);
    if (TJS_FAILED(result)) {
        return ResultT::Error(Code::InvalidArgument, "TJS model callback failed");
    }
    return LoadExpandedModelBytes(std::move(expanded.value), result == TJS_S_OK ? before : ByteView{});
}

} // namespace host
} // namespace emoteplayer

#endif
