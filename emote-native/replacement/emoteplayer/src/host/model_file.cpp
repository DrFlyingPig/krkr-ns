#include "model_file.h"

#include "../core/model_loader.h"
#include "compressed_source.h"
#if defined(KRKRNS_EMOTE_ENGINE_HOST)
#include "KrkrNSPerf.h"
#endif

#include <fstream>
#include <iterator>
#include <utility>

namespace emoteplayer {
namespace host {

Result<LoadedModel> LoadExpandedModelBytes(std::vector<std::uint8_t> bytes,
                                           ByteView header_before_callback) {
    using ResultT = Result<LoadedModel>;
    if (bytes.empty()) {
        return ResultT::Error(Code::InvalidArgument, "PSB payload is empty");
    }
#if defined(KRKRNS_EMOTE_ENGINE_HOST)
    KrkrNSPerfScope build(KrkrNSPerfOp::EmoteBuildTree, bytes.size());
#endif
    MemoryByteSource source(bytes.data(), bytes.size());
    PsbReadOptions options;
    options.header_before_callback = header_before_callback;
    Result<PsbDocument> parsed = PsbReader::Parse(source, options);
    if (!parsed.ok()) {
        return ResultT::Error(parsed.status.code, parsed.status.message);
    }

    Result<Model> model = LoadModel(parsed.value.root);
    if (!model.ok()) {
        return ResultT::Error(model.status.code, model.status.message);
    }

    LoadedModel loaded;
    loaded.bytes = std::move(bytes);
    loaded.root = std::move(parsed.value.root);
    loaded.model = std::move(model.value);
    return ResultT::Success(std::move(loaded));
}

Result<LoadedModel> LoadModelFile(const std::string& path) {
    using ResultT = Result<LoadedModel>;
    if (path.empty()) {
        return ResultT::Error(Code::InvalidArgument, "model path is empty");
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return ResultT::Error(Code::Io, "cannot open model file");
    }
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                    std::istreambuf_iterator<char>());
    if (!in.eof() && in.fail()) {
        return ResultT::Error(Code::Io, "cannot read model file");
    }
    return LoadModelBytes(std::move(bytes));
}

Result<LoadedModel> LoadModelBytes(std::vector<std::uint8_t> bytes) {
    Result<std::vector<std::uint8_t>> expanded = ExpandCompressed(std::move(bytes));
    if (!expanded.ok()) {
        return Result<LoadedModel>::Error(expanded.status.code, expanded.status.message);
    }
    return LoadExpandedModelBytes(std::move(expanded.value));
}

} // namespace host
} // namespace emoteplayer
