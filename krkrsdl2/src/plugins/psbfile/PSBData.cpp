#include "tjsCommHead.h"
#include "tjsError.h"
#include "PSBData.h"
#include "KrkrNSLog.h"

#include <algorithm>
#include <cstdint>

namespace PSB
{

bool PSBHeader::isEncrypted() const
{
    return offsetEncrypt > MAX_LENGTH + 16 || offsetNames == 0 ||
           (version > 1 && offsetEncrypt != offsetNames && offsetEncrypt != 0);
}

tjs_uint32 PSBHeader::getHeaderLength() const
{
    if (version < 3)
        return 40u;
    if (version > 3)
        return 56u;
    return 44u;
}

bool PSBHeader::parsePSBHeader(TJS::tTJSBinaryStream* stream)
{
    stream->ReadBuffer(signature, 4);
    stream->ReadBuffer(&version, 2);
    stream->ReadBuffer(&encrypt, 2);
    stream->ReadBuffer(&offsetEncrypt, 4);
    stream->ReadBuffer(&offsetNames, 4);

    if (!memcmp(signature, "MDF", 3) || !memcmp(signature, "MFL", 3))
    {
        KRKRNS_LOG("[psb] Maybe an MDF file");
        return false;
    }
    if (memcmp(signature, "PSB", 3))
    {
        KRKRNS_LOG("[psb] Not a valid PSB file");
        return false;
    }
    if (offsetNames < stream->GetSize())
    {
        stream->ReadBuffer(&offsetStrings, 4);
        stream->ReadBuffer(&offsetStringsData, 4);
        stream->ReadBuffer(&offsetChunkOffsets, 4);
        stream->ReadBuffer(&offsetChunkLengths, 4);
        stream->ReadBuffer(&offsetChunkData, 4);
        stream->ReadBuffer(&offsetEntries, 4);

        if (version > 2)
        {
            stream->ReadBuffer(&checksum, 4);
        }
        if (version > 3)
        {
            stream->ReadBuffer(&offsetExtraChunkOffsets, 4);
            stream->ReadBuffer(&offsetExtraChunkLengths, 4);
            stream->ReadBuffer(&offsetExtraChunkData, 4);
        }
    }
    return true;
}

bool parsePSBArray(std::vector<tjs_uint32>* target, tjs_int8 n, TJS::tTJSBinaryStream* stream)
{
    if (n < 0 || n > 8)
    {
        KRKRNS_LOG("[psb] bad length type size");
        return false;
    }
    const auto readUnsigned = [](const std::uint8_t* bytes, int width) {
        std::uint64_t value = 0;
        for (int i = 0; i < width; ++i)
            value |= std::uint64_t(bytes[i]) << (i * 8);
        return value;
    };
    std::uint8_t buffer[1024];
    stream->ReadBuffer(buffer, n);
    const auto count = readUnsigned(buffer, n);
    if (count > INT32_MAX)
    {
        KRKRNS_LOG("[psb] Long array is not supported yet");
        return false;
    }
    const int entryWidth = stream->ReadI8LE() - static_cast<int>(PSBObjType::NumberN8);
    if (entryWidth < 0 || entryWidth > 8)
    {
        KRKRNS_LOG("[psb] bad array entry width");
        return false;
    }
    if (entryWidth == 0)
    {
        target->insert(target->end(), static_cast<size_t>(count), 0);
        return true;
    }

    const auto position = stream->GetPosition();
    const auto size = stream->GetSize();
    if (position > size || count * entryWidth > size - position)
        TJS_eTJSError(TJSReadError);

    target->reserve(target->size() + static_cast<size_t>(count));
    size_t remaining = static_cast<size_t>(count);
    while (remaining != 0)
    {
        const size_t entries = std::min(remaining, sizeof(buffer) / entryWidth);
        const size_t bytes = entries * entryWidth;
        stream->ReadBuffer(buffer, static_cast<tjs_uint>(bytes));
        for (size_t offset = 0; offset < bytes; offset += entryWidth)
        {
            const auto value = readUnsigned(buffer + offset, entryWidth);
            if (value > UINT32_MAX)
                TJS_eTJSError(TJSReadError);
            target->push_back(static_cast<tjs_uint32>(value));
        }
        remaining -= entries;
    }
    return true;
}
} // namespace PSB



