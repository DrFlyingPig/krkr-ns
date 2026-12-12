#include "tjsCommHead.h"
#include "DataPack.h"
#include "CharacterSet.h"
#include "tjsError.h"

#include <algorithm>
#include <cstring>
#include <vector>
#include <zlib.h>

namespace
{
using Bytes = std::vector<tjs_uint8>;
constexpr tjs_uint8 PngSignature[] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
constexpr size_t JpegBlockSize = 0x4000;

[[noreturn]] void InvalidImage()
{
	throw eTJSError(TJS_W("DataPack: invalid or unsupported thumbnail"));
}

bool IsPng(const Bytes &image)
{
	return image.size() >= sizeof(PngSignature) &&
		std::memcmp(image.data(), PngSignature, sizeof(PngSignature)) == 0;
}

void AppendBE16(Bytes &out, size_t value)
{
	if (value > 0xffff) InvalidImage();
	out.push_back(static_cast<tjs_uint8>(value >> 8));
	out.push_back(static_cast<tjs_uint8>(value));
}

void AppendBE32(Bytes &out, tjs_uint32 value)
{
	AppendBE16(out, value >> 16);
	AppendBE16(out, value & 0xffff);
}

tjs_uint32 ReadBE32(const tjs_uint8 *p)
{
	return (tjs_uint32(p[0]) << 24) | (tjs_uint32(p[1]) << 16) |
		(tjs_uint32(p[2]) << 8) | p[3];
}

// tjsDataPack stores the complete stream in one private ancillary tjSs chunk.
// A replacement keeps the original image up to that chunk (or the first IEND).
size_t ScanPng(const Bytes &image, Bytes *pack)
{
	size_t offset = sizeof(PngSignature);
	size_t prefix = 0;
	while (image.size() - offset >= 12)
	{
		const auto *chunk = image.data() + offset;
		const size_t size = ReadBE32(chunk);
		if (size > 0x7fffffff || size > image.size() - offset - 12) InvalidImage();
		const auto *type = chunk + 4;
		const auto *data = chunk + 8;
		if (crc32(0, type, static_cast<uInt>(size + 4)) != ReadBE32(data + size))
			InvalidImage();
		if (!std::memcmp(type, "tjSs", 4))
		{
			if (prefix || !size) InvalidImage();
			prefix = offset;
			if (pack) pack->assign(data, data + size);
		}
		if (!std::memcmp(type, "IEND", 4))
		{
			if (size != 0 || offset + 12 != image.size()) InvalidImage();
			return prefix ? prefix : offset;
		}
		offset += size + 12;
	}
	InvalidImage();
}

void AppendPngChunk(Bytes &out, const char (&name)[5], const Bytes &data)
{
	if (data.size() > 0x7fffffff) InvalidImage();
	AppendBE32(out, static_cast<tjs_uint32>(data.size()));
	const size_t type = out.size();
	out.insert(out.end(), name, name + 4);
	out.insert(out.end(), data.begin(), data.end());
	AppendBE32(out, crc32(0, out.data() + type, static_cast<uInt>(data.size() + 4)));
}

// APP11 before the first scan is ordinary JPEG metadata. Only the markers
// following SOS carry a DataPack. Skip other segments by length so marker-like
// bytes inside EXIF or a comment cannot become attachment boundaries.
size_t ScanJpeg(const Bytes &image, Bytes *pack)
{
	if (image.size() < 4 || image[0] != 0xff || image[1] != 0xd8) InvalidImage();
	size_t offset = 2;
	size_t prefix = 0;
	bool seenScan = false;
	bool inScan = false;
	while (offset < image.size())
	{
		if (inScan)
			while (offset < image.size() && image[offset] != 0xff) ++offset;
		const size_t marker = offset;
		while (offset < image.size() && image[offset] == 0xff) ++offset;
		if (marker == offset || offset == image.size()) InvalidImage();
		const auto code = image[offset++];
		if (inScan && (!code || (code >= 0xd0 && code <= 0xd7))) continue;
		if (code == 0xd9)
		{
			if (!seenScan || offset != image.size()) InvalidImage();
			return prefix ? prefix : marker;
		}
		if (prefix && code != 0xeb && code != 0xfe) InvalidImage();
		if (!code || (code >= 0xd0 && code <= 0xd8) || image.size() - offset < 2)
			InvalidImage();
		const size_t size = (size_t(image[offset]) << 8) | image[offset + 1];
		if (size < 2 || size > image.size() - offset) InvalidImage();
		if (code == 0xeb && seenScan)
		{
			if (!prefix) prefix = marker;
			for (size_t i = offset + 2; i < offset + size; ++i)
			{
				const auto byte = image[i];
				if (byte == 0xff && (++i == offset + size || image[i] != 0)) InvalidImage();
				if (pack) pack->push_back(byte);
			}
		}
		inScan = code == 0xda;
		if (inScan) seenScan = true;
		offset += size;
	}
	InvalidImage();
}

void AppendJpegData(Bytes &out, const Bytes &pack)
{
	// Split before byte stuffing. The APP11 length includes its two length
	// bytes, and counts the stuffed bytes as well.
	for (size_t offset = 0; offset < pack.size();)
	{
		const size_t end = offset + std::min(JpegBlockSize, pack.size() - offset);
		out.insert(out.end(), {0xff, 0xeb});
		const size_t length = out.size();
		AppendBE16(out, 0);
		while (offset < end)
		{
			const auto byte = pack[offset++];
			out.push_back(byte);
			if (byte == 0xff) out.push_back(0);
		}
		const size_t stuffed = out.size() - length;
		out[length] = static_cast<tjs_uint8>(stuffed >> 8);
		out[length + 1] = static_cast<tjs_uint8>(stuffed);
	}
}
}

std::vector<tjs_uint8> TVPDataPackAttach(const std::vector<tjs_uint8> &image,
	const std::vector<tjs_uint8> &pack, const ttstr &comment)
{
	if (pack.empty()) InvalidImage();
	const bool png = IsPng(image);
	const size_t prefix = png ? ScanPng(image, nullptr) : ScanJpeg(image, nullptr);
	Bytes out(image.begin(), image.begin() + prefix);
	std::string utf8;
	if (comment.GetLen() && !TVPUtf16ToUtf8(utf8, comment.AsStdString())) InvalidImage();
	if (png)
	{
		AppendPngChunk(out, "tjSs", pack);
		if (!utf8.empty())
		{
			Bytes text{'C','o','m','m','e','n','t',0,0,0,0,0};
			text.insert(text.end(), utf8.begin(), utf8.end());
			text.push_back(0);
			AppendPngChunk(out, "iTXt", text);
		}
		AppendPngChunk(out, "IEND", {});
	}
	else
	{
		AppendJpegData(out, pack);
		if (!utf8.empty())
		{
			out.insert(out.end(), {0xff, 0xfe});
			AppendBE16(out, utf8.size() + 3);
			out.insert(out.end(), utf8.begin(), utf8.end());
			out.push_back(0);
		}
		out.insert(out.end(), {0xff, 0xd9});
	}
	return out;
}

std::vector<tjs_uint8> TVPDataPackExtract(const std::vector<tjs_uint8> &image)
{
	Bytes pack;
	if (IsPng(image)) ScanPng(image, &pack);
	else ScanJpeg(image, &pack);
	if (pack.empty()) throw eTJSError(TJS_W("Scripts.loadDataPack: no data in thumbnail"));
	return pack;
}
