#include "tjsCommHead.h"
#include "DataPack.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <limits>
#include <memory>
#include <strings.h>
#include <utility>
#include <vector>
#include <lz4.h>

#define XXH_INLINE_ALL
#include "../external/angle/src/common/third_party/xxhash/xxhash.h"

#include "StorageIntf.h"
#include "tjs.h"
#include "tjsArray.h"
#include "tjsDictionary.h"

namespace
{
// TJS/ns0 and the framed LZ4 TJS/4s0 variant. The type check advances only
// for non-void records. See lifegpc/msg-tool, scripts/kirikiri/tjs_ns0.rs.
constexpr tjs_uint8 Magic[] = {'T', 'J', 'S', '/', 'n', 's', '0', 0};
constexpr size_t HeaderSize = 16;
constexpr int BlockSize = 4096;
constexpr tjs_uint32 DefaultSeed = 0x00534a54;
constexpr unsigned MaxDepth = 128;

bool HasPackSignature(const tjs_uint8 *header)
{
	return !std::memcmp(header, Magic, 3) &&
		(header[3] == '/' || header[3] == '\\') &&
		(header[4] == 'n' || header[4] == '4') &&
		!std::memcmp(header + 5, Magic + 5, 3);
}

enum Tag : tjs_uint8
{
	Void = 0, Null = 1, String = 2, Octet = 3, Integer = 4, Real = 5, Array = 0x81, Dictionary = 0xc1
};

[[noreturn]] void Invalid()
{
	throw eTJSError(TJS_W("Scripts.loadDataPack: invalid or unsupported DataPack"));
}

using Bytes = std::vector<tjs_uint8>;

Bytes OctetBytes(const tTJSVariant &value)
{
	const auto *v = value.AsOctetNoAddRef();
	if (!v || !v->GetLength()) return {};
	return Bytes(v->GetData(), v->GetData() + v->GetLength());
}

Bytes ReadBytes(const tTJSVariant &source)
{
	if (source.Type() == tvtOctet) return OctetBytes(source);
	if (source.Type() != tvtString) Invalid();
	const std::unique_ptr<tTJSBinaryStream> stream(TVPCreateStream(ttstr(source), TJS_BS_READ));
	const auto size = stream->GetSize();
	if (size > std::numeric_limits<tjs_uint>::max()) Invalid();
	Bytes bytes(static_cast<size_t>(size));
	if (size) stream->ReadBuffer(bytes.data(), static_cast<tjs_uint>(size));
	return bytes;
}

void WriteBytes(const ttstr &name, const tjs_uint8 *data, size_t size)
{
	if (size > std::numeric_limits<tjs_uint>::max())
		TJS_eTJSError(TJS_W("DataPack: output is too large"));
	const std::unique_ptr<tTJSBinaryStream> stream(TVPCreateStream(name, TJS_BS_WRITE));
	if (size) stream->WriteBuffer(data, static_cast<tjs_uint>(size));
}

// PackinOne 5a818e93, tjsDataPack RVAs 10240, 18520 and 1c580. String IVs
// include the terminating UTF-16LE zero. An Octet is already a byte sequence.
Bytes IVBytes(const tTJSVariant &value)
{
	if (value.Type() == tvtVoid) return {};
	if (value.Type() == tvtOctet) return OctetBytes(value);
	if (value.Type() != tvtString) TJS_eTJSError(TJS_W("DataPack: expected a string or Octet IV"));
	const ttstr s(value);
	Bytes out((size_t(s.GetLen()) + 1) * 2);
	for (tjs_int i = 0; i < s.GetLen(); ++i)
	{
		out[2 * i] = static_cast<tjs_uint8>(s[i]);
		out[2 * i + 1] = static_cast<tjs_uint8>(s[i] >> 8);
	}
	return out;
}

struct PackOptions
{
	bool BigEndian = false;
	bool NoCheck = false;
	bool CheckFailed = false;
	int Compress = 0;
	unsigned Crypt = 0;
	tjs_uint32 Seed = 0;
	Bytes IV, OuterIV;
	ttstr Comment;

	PackOptions(const tTJSVariant *value, bool writing)
	{
		if (!value || value->Type() == tvtVoid) return;
		const auto obj = value->AsObjectClosureNoAddRef();
		if (!obj.Object) return;
		auto get = [&](const tjs_char *name) {
			tTJSVariant item;
			const auto status = obj.PropGet(TJS_IGNOREPROP, name, nullptr, &item, nullptr);
			if (TJS_FAILED(status) && status != TJS_E_MEMBERNOTFOUND)
				TJS_eTJSError(TJS_W("DataPack: cannot read options"));
			return item;
		};
		OuterIV = IVBytes(get(TJS_W("outeriv")));
		if (!writing)
		{
			NoCheck = get(TJS_W("nocheck")).AsInteger() != 0;
			return;
		}
		BigEndian = get(TJS_W("bigendian")).AsInteger() != 0;
		Compress = static_cast<int>(get(TJS_W("compress")).AsInteger());
		Crypt = static_cast<unsigned>(get(TJS_W("cryptmode")).AsInteger());
		Seed = static_cast<tjs_uint32>(get(TJS_W("seed")).AsInteger());
		IV = IVBytes(get(TJS_W("iv")));
		const auto comment = get(TJS_W("comment"));
		if (comment.Type() != tvtVoid) Comment = ttstr(comment);
		if (IV.size() > 65535 || (Compress != 0 && Compress != 1) || Crypt > 6)
			TJS_eTJSError(TJS_W("Scripts.saveDataPack: invalid IV length, compression or cryptmode"));
	}

	void Report(const tTJSVariant *value) const
	{
		if (!value || value->Type() == tvtVoid) return;
		auto obj = value->AsObjectClosureNoAddRef();
		if (!obj.Object) return;
		auto set = [&](const tjs_char *name, const tTJSVariant &item) {
			if (TJS_FAILED(obj.PropSet(TJS_MEMBERENSURE | TJS_IGNOREPROP, name, nullptr, &item, nullptr)))
				TJS_eTJSError(TJS_W("Scripts.loadDataPack: cannot return options"));
		};
		set(TJS_W("checkfail"), tTJSVariant(CheckFailed));
		set(TJS_W("bigendian"), tTJSVariant(BigEndian));
		set(TJS_W("compress"), tTJSVariant(Compress));
		set(TJS_W("cryptmode"), tTJSVariant(tjs_int(Crypt)));
		set(TJS_W("seed"), tTJSVariant(tjs_int64(Seed)));
		set(TJS_W("iv"), tTJSVariant(IV.data(), static_cast<tjs_uint>(IV.size())));
	}
};

// Each frame starts with its compressed byte count. Independent blocks are
// sufficient for writing, but other writers may refer to prior output.
void CompressBody(Bytes &bytes, size_t header)
{
	Bytes packed(bytes.begin(), bytes.begin() + header);
	packed[4] = '4';
	std::array<char, LZ4_COMPRESSBOUND(BlockSize)> block;
	for (size_t offset = header; offset < bytes.size(); offset += BlockSize)
	{
		const int size = static_cast<int>(std::min<size_t>(BlockSize, bytes.size() - offset));
		const int written = LZ4_compress_default(reinterpret_cast<const char *>(bytes.data() + offset),
			block.data(), size, block.size());
		if (!written) TJS_eTJSError(TJS_W("Scripts.saveDataPack: compression failed"));
		packed.push_back(static_cast<tjs_uint8>(written));
		packed.push_back(static_cast<tjs_uint8>(written >> 8));
		packed.insert(packed.end(), block.begin(), block.begin() + written);
	}
	bytes.swap(packed);
}

std::vector<tjs_uint8> Decompress(const tjs_uint8 *data, size_t size)
{
	std::vector<tjs_uint8> output;
	while (size)
	{
		if (size < 2) Invalid();
		const unsigned length = data[0] | (unsigned(data[1]) << 8);
		size -= 2;
		data += 2;
		if (!length && !size) break;
		if (!length || length > size) Invalid();
		const size_t offset = output.size();
		if (offset > std::numeric_limits<tjs_uint>::max() - BlockSize) Invalid();
		output.resize(offset + BlockSize);
		const int history = static_cast<int>(std::min<size_t>(offset, 65536));
		auto *destination = reinterpret_cast<char *>(output.data() + offset);
		const int written = LZ4_decompress_safe_usingDict(reinterpret_cast<const char *>(data),
			destination, length, BlockSize, destination - history, history);
		if (written <= 0) Invalid();
		output.resize(offset + written);
		data += length;
		size -= length;
	}
	return output;
}

class TagChecker
{
	std::array<tjs_uint8, 4> State;

	void Advance()
	{
		const tjs_uint8 a = State[0] ^ (State[0] << 1);
		const tjs_uint8 c = State[2];
		const tjs_uint8 next = a ^ (a >> 5) ^ c ^ (c >> 3);
		State = {{State[1], c, next, State[3]}};
	}

public:
	explicit TagChecker(tjs_uint32 seed)
	{
		for (unsigned i = 0; i < State.size(); ++i)
			State[i] = static_cast<tjs_uint8>(seed >> (i * 8));
		State[0] ^= State[3];
	}

	tjs_uint8 Check(tjs_uint8 tag)
	{
		if (tag != Void) Advance();
		return State[2];
	}

	tjs_uint32 Finish()
	{
		for (unsigned i = 0; i < 3; ++i) Advance();
		return State[2] | (tjs_uint32(State[1]) << 8) |
			(tjs_uint32(State[0]) << 16);
	}
};

class PackWriter
{
	std::vector<tjs_uint8> Bytes;
	std::vector<iTJSDispatch2 *> Parents;
	TagChecker Checker;
	bool BigEndian;
	bool Digest;

	void Write(tjs_uint64 value, unsigned width)
	{
		for (unsigned i = 0; i < width; ++i)
			Bytes.push_back(static_cast<tjs_uint8>(value >> ((BigEndian ? width - 1 - i : i) * 8)));
	}

	void WriteTag(Tag tag)
	{
		Bytes.push_back(tag);
		Bytes.push_back(Digest ? 0 : Checker.Check(tag));
	}

	void WriteString(const ttstr &value)
	{
		Write(value.GetLen(), 4);
		for (tjs_int i = 0; i < value.GetLen(); ++i)
		{
			// The archive writes the string buffer verbatim even in big-endian mode.
			Bytes.push_back(static_cast<tjs_uint8>(value[i]));
			Bytes.push_back(static_cast<tjs_uint8>(value[i] >> 8));
		}
	}

	struct DictionaryWriter : tTJSDispatch
	{
		std::vector<ttstr> Keys;

		tjs_error TJS_INTF_METHOD FuncCall(tjs_uint32, const tjs_char *, tjs_uint32 *,
			tTJSVariant *result, tjs_int numparams, tTJSVariant **param, iTJSDispatch2 *) override
		{
			if (numparams < 3) return TJS_E_BADPARAMCOUNT;
			if (!(static_cast<tjs_int>(*param[1]) & TJS_HIDDENMEMBER))
			{
				Keys.emplace_back(*param[0]);
			}
			if (result) *result = true;
			return TJS_S_OK;
		}
	};

	void WriteObject(const tTJSVariantClosure &object)
	{
		if (!object.Object) { WriteTag(Null); return; }
		if (std::find(Parents.begin(), Parents.end(), object.Object) != Parents.end())
			TJS_eTJSError(TJS_W("Scripts.saveDataPack: cyclic object"));
		if (Parents.size() >= MaxDepth)
			TJS_eTJSError(TJS_W("Scripts.saveDataPack: data is nested too deeply"));
		Parents.push_back(object.Object);
		// As in the plug-in (142a0/13ce0), use dispatch reads rather than
		// retaining a vector iterator through recursive member access.
		if (object.IsInstanceOf(TJS_IGNOREPROP, nullptr, nullptr, TJS_W("Array"), nullptr) == TJS_S_TRUE)
		{
			tTJSVariant length;
			if (TJS_FAILED(object.PropGet(0, TJS_W("count"), nullptr, &length, nullptr)))
				TJS_eTJSError(TJS_W("Scripts.saveDataPack: cannot read array count"));
			const auto count = length.AsInteger();
			if (count < 0 || count > std::numeric_limits<tjs_int>::max())
				TJS_eTJSError(TJS_W("Scripts.saveDataPack: invalid array count"));
			WriteTag(Array);
			Write(count, 4);
			for (tjs_int i = 0; i < count; ++i)
			{
				tTJSVariant item;
				if (TJS_FAILED(object.PropGetByNum(TJS_IGNOREPROP, i, &item, nullptr)))
					TJS_eTJSError(TJS_W("Scripts.saveDataPack: cannot read array item"));
				WriteValue(item);
			}
		}
		else
		{
			WriteTag(Dictionary);
			// Enumerate keys first, then fetch the values in TJS string order.
			// This is significant for makeDataPackDigest (plug-in RVA 13eb0).
			DictionaryWriter callback;
			tTJSVariantClosure closure(&callback);
			if (TJS_FAILED(object.EnumMembers(TJS_IGNOREPROP, &closure, nullptr)))
				TJS_eTJSError(TJS_W("Scripts.saveDataPack: cannot enumerate dictionary"));
			auto &keys = callback.Keys;
			std::sort(keys.begin(), keys.end());
			Write(keys.size(), 4);
			for (auto &key : keys)
			{
				tTJSVariant item;
				if (TJS_FAILED(object.PropGet(TJS_IGNOREPROP, key.c_str(), key.GetHint(), &item, nullptr)))
					TJS_eTJSError(TJS_W("Scripts.saveDataPack: cannot read dictionary member"));
				WriteString(key);
				WriteValue(item);
			}
		}
		Parents.pop_back();
	}

	void WriteValue(const tTJSVariant &value)
	{
		switch (value.Type())
		{
			case tvtVoid:
				WriteTag(Void);
				break;
			case tvtString:
				WriteTag(String);
				WriteString(ttstr(value));
				break;
			case tvtOctet:
			{
				WriteTag(Octet);
				const auto *octet = value.AsOctetNoAddRef();
				const auto size = octet ? octet->GetLength() : 0;
				Write(size, 4);
				if (size) Bytes.insert(Bytes.end(), octet->GetData(), octet->GetData() + size);
				break;
			}
			case tvtInteger:
				WriteTag(Integer);
				Write(static_cast<tjs_uint64>(static_cast<tjs_int64>(value)), 8);
				break;
			case tvtReal:
			{
				WriteTag(Real);
				const tjs_real number = value;
				tjs_uint64 bits;
				std::memcpy(&bits, &number, sizeof(bits));
				Write(bits, 8);
				break;
			}
			case tvtObject:
				WriteObject(value.AsObjectClosureNoAddRef());
				break;
			default:
				TJS_eTJSError(TJS_W("Scripts.saveDataPack: unsupported value type"));
		}
	}

public:
	PackWriter(tjs_uint32 seed, bool bigEndian, bool digest) :
		Checker(seed), BigEndian(bigEndian), Digest(digest) {}

	std::vector<tjs_uint8> Pack(const tTJSVariant &value, const PackOptions &settings)
	{
		Bytes.insert(Bytes.end(), std::begin(Magic), std::end(Magic));
		if (BigEndian) Bytes[3] = '\\';
		Write(settings.Seed, 4);
		Write(settings.Crypt, 2);
		Write(settings.IV.size(), 2);
		Bytes.insert(Bytes.end(), settings.IV.begin(), settings.IV.end());
		const auto header = Bytes.size();
		WriteValue(value);
		// The plug-in converts this field twice, leaving it little endian.
		BigEndian = false;
		Write(Checker.Finish(), 4);
		if (settings.Compress) CompressBody(Bytes, header);
		if (Bytes.size() > std::numeric_limits<tjs_uint>::max())
			TJS_eTJSError(TJS_W("Scripts.saveDataPack: data is too large"));
		TVPDataPackCrypt(Bytes.data() + header, Bytes.size() - header, settings.Seed,
			settings.Crypt, settings.IV, settings.OuterIV);
		return std::move(Bytes);
	}

	std::vector<tjs_uint8> DigestInput(const tTJSVariant &value, const tTJSVariant &extra)
	{
		WriteValue(value);
		WriteValue(extra);
		return std::move(Bytes);
	}
};

class PackReader
{
	const tjs_uint8 *Next;
	size_t Remaining;
	bool BigEndian = false;
	PackOptions &Settings;

	tjs_uint64 Read(unsigned width)
	{
		if (Remaining < width) Invalid();
		tjs_uint64 value = 0;
		for (unsigned i = 0; i < width; ++i)
			value |= tjs_uint64(*Next++) << ((BigEndian ? width - 1 - i : i) * 8);
		Remaining -= width;
		return value;
	}

	ttstr ReadString()
	{
		const auto length = Read(4);
		if (length > Remaining / 2 || length > std::numeric_limits<tjs_int>::max()) Invalid();
		ttstr text;
		if (!length) return text;
		auto *units = text.AllocBuffer(static_cast<tjs_uint>(length));
		for (size_t i = 0; i < length; ++i)
		{
			units[i] = static_cast<tjs_char>(Next[0] | (unsigned(Next[1]) << 8));
			Next += 2;
		}
		Remaining -= 2 * length;
		return text;
	}

	tTJSVariant ReadObject(TagChecker &checker, unsigned depth, bool array)
	{
		if (depth >= MaxDepth) Invalid();
		const auto count = Read(4);
		if (count > Remaining / (array ? 2 : 6) ||
			count > std::numeric_limits<tjs_int>::max()) Invalid();
		iTJSDispatch2 *object = array ? TJSCreateArrayObject() : TJSCreateDictionaryObject();
		if (!object) Invalid();
		tTJSVariant result(object, object);
		object->Release();
		const auto flags = TJS_MEMBERENSURE | TJS_IGNOREPROP;
		for (tjs_int i = 0; i < static_cast<tjs_int>(count); ++i)
		{
			ttstr key;
			if (!array)
			{
				key = ReadString();
				if (TJS_strlen(key.c_str()) != static_cast<size_t>(key.GetLen())) Invalid();
			}
			const tTJSVariant value = ReadValue(checker, depth + 1);
			const tjs_error status = array ?
				object->PropSetByNum(flags, i, &value, object) :
				object->PropSet(flags, key.c_str(), key.GetHint(), &value, object);
			if (TJS_FAILED(status)) Invalid();
		}
		return result;
	}

	tTJSVariant ReadValue(TagChecker &checker, unsigned depth)
	{
		const auto tag = static_cast<tjs_uint8>(Read(1));
		if (Read(1) != checker.Check(tag)) Settings.CheckFailed = true;
		switch (tag)
		{
			case Void: return tTJSVariant();
			case Null: return tTJSVariant(static_cast<iTJSDispatch2 *>(nullptr));
			case String: return tTJSVariant(ReadString());
			case Octet:
			{
				const auto length = static_cast<tjs_uint>(Read(4));
				if (length > Remaining) Invalid();
				tTJSVariant bytes(Next, length);
				Next += length;
				Remaining -= length;
				return bytes;
			}
			case Integer: return tTJSVariant(static_cast<tjs_int64>(Read(8)));
			case Real:
			{
				const auto bits = Read(8);
				tjs_real number;
				std::memcpy(&number, &bits, sizeof(number));
				return tTJSVariant(number);
			}
			case Array: return ReadObject(checker, depth, true);
			case Dictionary: return ReadObject(checker, depth, false);
			default: Invalid();
		}
	}

public:
	PackReader(Bytes &bytes, PackOptions &settings)
		: Next(bytes.data()), Remaining(bytes.size()), Settings(settings) {}

	tTJSVariant Unpack(Bytes &bytes)
	{
		if (Remaining < HeaderSize || !HasPackSignature(Next)) Invalid();
		BigEndian = Settings.BigEndian = Next[3] == '\\';
		Settings.Compress = Next[4] == '4';
		Read(sizeof(Magic));
		Settings.Seed = static_cast<tjs_uint32>(Read(4));
		Settings.Crypt = static_cast<unsigned>(Read(2));
		const auto ivSize = static_cast<size_t>(Read(2));
		if (ivSize > Remaining) Invalid();
		Settings.IV.assign(Next, Next + ivSize);
		Next += ivSize;
		Remaining -= ivSize;
		TVPDataPackCrypt(bytes.data() + HeaderSize + ivSize, Remaining, Settings.Seed,
			Settings.Crypt, Settings.IV, Settings.OuterIV);
		Bytes decoded;
		if (Settings.Compress)
		{
			decoded = Decompress(Next, Remaining);
			Next = decoded.data();
			Remaining = decoded.size();
		}
		TagChecker checker(Settings.Seed);
		tTJSVariant result = ReadValue(checker, 0);
		BigEndian = false;
		if (Read(4) != checker.Finish()) Settings.CheckFailed = true;
		if (Remaining || (Settings.CheckFailed && !Settings.NoCheck)) Invalid();
		return result;
	}
};
}

tjs_int64 TVPMakeDataPackDigest(const tTJSVariant &value, tjs_uint32 seed,
	const tTJSVariant &extra, int algorithm)
{
	// RVAs 13a70 and 1bb30 feed two headerless big-endian archives into
	// the same hash. Each tag has a zero check byte, including trailing void.
	if (algorithm != 0 && algorithm != 1) return -1;
	const auto data = PackWriter(0, true, true).DigestInput(value, extra);
	if (algorithm == 0) return XXH32(data.data(), data.size(), seed);
	const tjs_uint8 key[] = {tjs_uint8(seed), tjs_uint8(seed >> 8),
		tjs_uint8(seed >> 16), tjs_uint8(seed >> 24)};
	const auto hash = TVPDataPackBlake(data.data(), data.size(), key, sizeof(key), 8);
	tjs_uint64 digest = 0;
	for (unsigned i = 0; i < 8; ++i) digest |= tjs_uint64(hash[i]) << (8 * i);
	return static_cast<tjs_int64>(digest);
}

tTJSVariant TVPSaveDataPack(const tTJSVariant &destination, const tTJSVariant &value,
	const tTJSVariant *options, const tTJSVariant *thumbnail)
{
	PackOptions settings(options, true);
	if (!settings.Seed) settings.Seed = settings.BigEndian ? 0x544a5300u : DefaultSeed;
	const auto pack = PackWriter(settings.Seed, settings.BigEndian, false).Pack(value, settings);
	// The return value is the raw stream even if the file has a picture.
	// Prepare it before opening the output. A rewrite may use the target
	// itself as the source of the existing image.
	const tTJSVariant result(pack.data(), static_cast<tjs_uint>(pack.size()));
	if (destination.Type() == tvtString)
	{
		if (thumbnail && thumbnail->Type() != tvtVoid)
		{
			const auto image = TVPDataPackAttach(ReadBytes(*thumbnail), pack, settings.Comment);
			WriteBytes(ttstr(destination), image.data(), image.size());
		}
		else WriteBytes(ttstr(destination), pack.data(), pack.size());
	}
	return result;
}

tTJSVariant TVPLoadDataPack(const tTJSVariant &source, const tTJSVariant *options)
{
	PackOptions settings(options, false);
	auto bytes = ReadBytes(source);
	if (bytes.size() >= 2 && (bytes[0] == 0x89 || bytes[0] == 0xff))
		bytes = TVPDataPackExtract(bytes);
	const auto value = PackReader(bytes, settings).Unpack(bytes);
	settings.Report(options);
	return value;
}

bool TVPTryLoadDataPackStruct(TJS::iTJSBinaryStream &stream, tjs_uint64 size,
	const tjs_uint8 (&header)[8], tTJSVariant *result)
{
	if (!HasPackSignature(header)) return false;
	if (size < HeaderSize || size > std::numeric_limits<tjs_uint>::max()) Invalid();
	Bytes bytes(static_cast<size_t>(size));
	std::memcpy(bytes.data(), header, sizeof(header));
	for (size_t pos = sizeof(header); pos < bytes.size();)
	{
		const auto remaining = static_cast<tjs_uint>(bytes.size() - pos);
		const auto read = stream.Read(bytes.data() + pos, remaining);
		if (!read || read > remaining) Invalid();
		pos += read;
	}
	PackOptions settings(nullptr, false);
	const auto value = PackReader(bytes, settings).Unpack(bytes);
	if (result) *result = value;
	return true;
}

void TVPSaveOctet(const ttstr &name, const tTJSVariant &bytes)
{
	const auto *octet = bytes.AsOctetNoAddRef();
	WriteBytes(name, octet ? octet->GetData() : nullptr, octet ? octet->GetLength() : 0);
}

// KAG chooses a single extension for all slots when probing saveDataPack.
// Recognize an existing standard bookmark by its payload, not by game name
// or by the presence of unrelated BMPs or configuration files.
bool TVPHasStandardBookmarks(const std::string &directory)
{
	if (directory.empty()) return false;
	std::unique_ptr<DIR, int(*)(DIR *)> dir(opendir(directory.c_str()), closedir);
	if (!dir) return false;
	while (const auto *entry = readdir(dir.get()))
	{
		const auto *ext = std::strrchr(entry->d_name, '.');
		if (!ext) continue;
		const bool bmp = !strcasecmp(ext, ".bmp");
		if (!bmp && strcasecmp(ext, ".kdt")) continue;
		const std::string path = directory + (directory.back() == '/' ? "" : "/") + entry->d_name;
		std::unique_ptr<FILE, int(*)(FILE *)> file(std::fopen(path.c_str(), "rb"), std::fclose);
		if (!file) continue;
		unsigned char header[6];
		if (bmp)
		{
			if (std::fread(header, 1, 6, file.get()) != 6 || header[0] != 'B' || header[1] != 'M')
				continue;
			const auto offset = header[2] | (unsigned(header[3]) << 8) |
				(unsigned(header[4]) << 16) | (unsigned(header[5]) << 24);
			if (offset < 54 || std::fseek(file.get(), offset, SEEK_SET)) continue;
		}
		if (std::fread(header, 1, 5, file.get()) != 5) continue;
		if ((header[0] == 0xff && header[1] == 0xfe) ||
			(header[0] == 0xfe && header[1] == 0xfe && header[2] <= 2 &&
			 header[3] == 0xff && header[4] == 0xfe)) return true;
	}
	return false;
}
