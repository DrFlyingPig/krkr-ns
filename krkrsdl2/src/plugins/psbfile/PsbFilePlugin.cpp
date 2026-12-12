#include "tjsCommHead.h"
#include "PsbFilePlugin.h"

#include "CharacterSet.h"
#include "KrkrNSLog.h"
#include "KrkrNSSlowOperation.h"
#include "KrkrNSVMProf.h"
#include "KrkrNSPerf.h"
#include "StorageIntf.h"
#include "UtilStreams.h"
#include "SharedMemoryStream.h"
#include "tjsArray.h"
#include "proof_registry.h"
#include "tjsDictionary.h"
#if defined(__SWITCH__) && defined(KRKRSDL2_ENABLE_ASYNC_IMAGE_LOAD)
#include "Application.h"
#include "KrkrNSPaths.h"
#include <SDL_thread.h>
#include <cstdio>
#include "GraphicsLoadThread.h"
#include "GraphicsLoaderIntf.h"
#include "SysInitIntf.h"
#include "TextStream.h"
#include "XP3Archive.h"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <typeinfo>
#include <utility>
#include <vector>

#include <zlib.h>

// KRKR-ns: large decode scratch comes from the bitmap arena, not the general heap
// (defined in core/visual/sdl2/BitmapBitsAlloc.cpp).
extern "C" void *KrkrNSAllocateArenaBuffer(size_t &size);
extern "C" void KrkrNSFreeArenaBuffer(void *data, size_t size);

namespace
{
using ByteVector = std::vector<tjs_uint8>;

// psbfile.dll exposes the resources embedded in a PSB through URLs such as
// psb://common.pimg/93.tlg.  A process-wide media object is intentional: KAG
// invalidates the PSBFile instance immediately after creating its layers, but
// those layers load their images asynchronously afterwards.
class tTVPPsbMedia final : public iTVPStorageMedia
{
	std::atomic<tjs_uint> RefCount;
	std::mutex Mutex;
	std::map<tjs_string, KrkrSharedBytes> Resources;
	std::set<tjs_string> Containers;

	static tjs_string Normalized(const ttstr &value)
	{
		ttstr result(value);
		result.ToLowerCase();
		return result.AsStdString();
	}

public:
	tTVPPsbMedia() : RefCount(1) {}

	void TJS_INTF_METHOD AddRef() override { ++RefCount; }
	void TJS_INTF_METHOD Release() override
	{
		if (--RefCount == 0) delete this;
	}

	void TJS_INTF_METHOD GetName(ttstr &name) override { name = TJS_W("psb"); }
	void TJS_INTF_METHOD NormalizeDomainName(ttstr &name) override { name.ToLowerCase(); }
	void TJS_INTF_METHOD NormalizePathName(ttstr &name) override { name.ToLowerCase(); }

	bool TJS_INTF_METHOD CheckExistentStorage(const ttstr &name) override
	{
		const tjs_string key = Normalized(name);
		const size_t slash = key.find(TJS_W('/'));
		if (slash == tjs_string::npos || slash == 0) return false;
		const tjs_string containerKey = key.substr(0, slash);
		{
			std::lock_guard<std::mutex> lock(Mutex);
			if (Resources.find(key) != Resources.end()) return true;
			// A known container simply does not contain this extension/name.
			// Do not reparse it for every candidate tried by Layer.loadImages.
			if (Containers.find(containerKey) != Containers.end()) return false;
		}

		// Match psbfile's lazy-media behavior: scripts are allowed to refer to
		// psb://window.pimg/5.tlg before creating a PSBFile for window.pimg.
		// Loading while holding Mutex would deadlock when Load() commits the
		// parsed resources, so retry the lookup after the temporary loader exits.
		const ttstr container(containerKey);
		KRKRNS_LOG("[psb] lazy loading container");
		tTJSNI_PSBFile file;
		if (!file.Load(container)) return false;

		std::lock_guard<std::mutex> lock(Mutex);
		return Resources.find(key) != Resources.end();
	}

	tTJSBinaryStream *TJS_INTF_METHOD Open(const ttstr &name, tjs_uint32 flags) override
	{
		if ((flags & TJS_BS_ACCESS_MASK) != TJS_BS_READ)
			throw std::runtime_error("PSB media is read-only");

		KrkrSharedBytes bytes;
		{
			std::lock_guard<std::mutex> lock(Mutex);
			auto found = Resources.find(Normalized(name));
			if (found == Resources.end())
				throw std::runtime_error("PSB resource was not found");
			bytes = found->second;
		}

		return new tTVPSharedMemoryStream(std::move(bytes));
	}

	void TJS_INTF_METHOD GetListAt(const ttstr &name, iTVPStorageLister *lister) override
	{
		const tjs_string prefix = Normalized(name);
		std::lock_guard<std::mutex> lock(Mutex);
		for (const auto &entry : Resources)
		{
			if (entry.first.compare(0, prefix.size(), prefix) != 0) continue;
			tjs_string tail = entry.first.substr(prefix.size());
			while (!tail.empty() && tail.front() == TJS_W('/')) tail.erase(tail.begin());
			if (!tail.empty() && tail.find(TJS_W('/')) == tjs_string::npos)
				lister->Add(ttstr(tail));
		}
	}

	void TJS_INTF_METHOD GetLocallyAccessibleName(ttstr &name) override { name.Clear(); }

	void Commit(const ttstr &container, const std::map<tjs_string, KrkrSharedBytes> &resources)
	{
		ttstr normalizedContainer(container);
		normalizedContainer.ToLowerCase();
		const tjs_string prefix = normalizedContainer.AsStdString() + TJS_W("/");

		std::lock_guard<std::mutex> lock(Mutex);
		Containers.insert(normalizedContainer.AsStdString());
		// A reloaded container replaces its complete namespace. Existing streams
		// keep the previous immutable bytes until their last reader closes.
		auto old = Resources.lower_bound(prefix);
		while (old != Resources.end() && old->first.compare(0, prefix.size(), prefix) == 0)
			old = Resources.erase(old);
		for (const auto &entry : resources)
		{
			ttstr normalizedName(entry.first);
			normalizedName.ToLowerCase();
			Resources[prefix + normalizedName.AsStdString()] = entry.second;
		}
		KRKRNS_LOG("[psb] registered container resources=%u",
			static_cast<unsigned>(resources.size()));
	}

	/* Drop every parsed container/resource.  Called when a game session ends
	 * so the next game does not inherit (or keep resident) its PSB data. */
	void Clear()
	{
		std::lock_guard<std::mutex> lock(Mutex);
		Resources.clear();
		Containers.clear();
		KRKRNS_LOG("[psb] resources cleared");
	}
};

static tTVPPsbMedia *PsbMedia = nullptr;
static std::once_flag PsbMediaOnce;

static void EnsurePsbMedia()
{
	std::call_once(PsbMediaOnce, []() {
		PsbMedia = new tTVPPsbMedia();
		TVPRegisterStorageMedia(PsbMedia);
		PsbMedia->Release(); // the storage media manager owns the live reference
		KRKRNS_LOG("[psb] psb:// storage media registered");
	});
}

struct PsbHeader
{
	tjs_uint16 Version = 0;
	tjs_uint16 Encrypt = 0;
	tjs_uint32 OffsetEncrypt = 0;
	tjs_uint32 OffsetNames = 0;
	tjs_uint32 OffsetStrings = 0;
	tjs_uint32 OffsetStringsData = 0;
	tjs_uint32 OffsetChunkOffsets = 0;
	tjs_uint32 OffsetChunkLengths = 0;
	tjs_uint32 OffsetChunkData = 0;
	tjs_uint32 OffsetEntries = 0;
	tjs_uint32 Checksum = 0;
	tjs_uint32 OffsetExtraChunkOffsets = 0;
	tjs_uint32 OffsetExtraChunkLengths = 0;
	tjs_uint32 OffsetExtraChunkData = 0;
};

struct PsbArray
{
	std::vector<tjs_uint32> Values;
	size_t End = 0;
};


struct ParsedValue
{
	tTJSVariant Value;
	bool IsResource = false;
	tjs_uint32 ResourceIndex = 0;
	bool IsExtraResource = false;
};


class PsbReader;
#if defined(__SWITCH__) && defined(KRKRSDL2_ENABLE_ASYNC_IMAGE_LOAD)
struct SavedStandImage
{
	ttstr File, Dress, Pose;
};

struct SavedSceneImages
{
	ttstr Stage;
	std::vector<SavedStandImage> Stands;
};
#endif
static iTJSDispatch2 *UnsafeCreateLazyPsbValue(std::shared_ptr<PsbReader>, size_t, unsigned, bool, bool scenarioLines = false);

class PsbReader : public std::enable_shared_from_this<PsbReader>
{
public:
	// Parse cost is dominated by how many values are built into TJS objects, so
	// track that alongside time. A scene script taking seconds to parse is only
	// explicable by volume or by per-element overhead; these say which.
	const bool Profiling = krkrsdl2_perf_enabled();
	const bool SavePointLookupEnabled = ::krkr_exact_proof::SavePointIndexEnabled();
	std::uint64_t ProbeCounter() const noexcept
	{
		// Large scenarios contain hundreds of thousands of nodes. Timer reads
		// are diagnostic work and must not run in normal game sessions.
		return Profiling ? static_cast<std::uint64_t>(SDL_GetPerformanceCounter()) : 0;
	}
	tjs_uint64 StatValues = 0, StatArrays = 0, StatArrayElements = 0;
	tjs_uint64 StatDicts = 0, StatDictMembers = 0;
	// Split inside Build: creating the TJS container, reserving its hash, and
	// inserting members have different remedies, and a script parse of seconds
	// can only be attributed after they are counted separately.
	tjs_uint64 TicksCreateDict = 0, TicksRebuildHash = 0, TicksSetMember = 0;
	tjs_uint64 TicksCreateArray = 0, TicksSetElement = 0;
	// Reading the per-node tables is billed separately from building TJS
	// objects: for a scene script most of the tree is plain strings and ints,
	// and only these counters can say whether the cost is in the tables or in
	// the variant assignments.
	tjs_uint64 TicksReadArray = 0, TicksStrings = 0, TicksScalars = 0;
	tjs_uint64 StatStrings = 0, StatScalars = 0;
	// Child time is recursively inclusive and non-additive. It must never be
	// subtracted from total parse time or mistaken for main-loop dispatch cost.
	tjs_uint64 TicksEntryTables = 0, TicksDispatch = 0;
private:
	bool UnsafeEnabled = false;
	bool UnsafeForceSynthetic = false;
	bool PreparedTables = false;
	iTJSDispatch2 *UnsafePending = nullptr;
	size_t UnsafePendingOffset = 0;
	iTJSDispatch2 *UnsafeTakeTarget(size_t offset) {
		if (!UnsafePending || UnsafePendingOffset != offset) return nullptr;
		iTJSDispatch2 *result = UnsafePending;
		UnsafePending = nullptr;
		result->AddRef();
		return result;
	}
	std::shared_ptr<const ByteVector> Storage;
	const ByteVector &Data;
	PsbHeader Header;
	std::vector<ttstr> Names;
	std::vector<ttstr> Strings;
	std::vector<tjs_uint32> ChunkOffsets;
	std::vector<tjs_uint32> ChunkLengths;
	std::vector<tjs_uint32> ExtraChunkOffsets;
	std::vector<tjs_uint32> ExtraChunkLengths;
	// Keyed by property name, not by chunk index: a packer that stores
	// identical slices once binds several layer names to one chunk (event
	// images do this for shared parts).  Index-keyed bookkeeping kept only the
	// first of those names, so every alias answered "not found" and the game
	// substituted its error image over the layer.
	std::map<tjs_string, std::pair<tjs_uint32, bool>> ResourceByName;

	void RegisterResourceName(const ttstr &name, bool extra, tjs_uint32 index)
	{
		ResourceByName.emplace(name.AsStdString(), std::make_pair(index, extra));
	}

	void Require(size_t offset, size_t length, const char *what) const
	{
		if (offset > Data.size() || length > Data.size() - offset)
			throw std::runtime_error(std::string("PSB out of range while reading ") + what);
	}

	tjs_uint64 ReadUInt(size_t offset, size_t width, const char *what) const
	{
		if (width > 8) throw std::runtime_error("Unsupported PSB integer width");
		Require(offset, width, what);
		tjs_uint64 value = 0;
		for (size_t i = 0; i < width; ++i)
			value |= static_cast<tjs_uint64>(Data[offset + i]) << (i * 8);
		return value;
	}

	tjs_uint16 Read16(size_t offset, const char *what) const
	{
		return static_cast<tjs_uint16>(ReadUInt(offset, 2, what));
	}

	tjs_uint32 Read32(size_t offset, const char *what) const
	{
		return static_cast<tjs_uint32>(ReadUInt(offset, 4, what));
	}

	PsbArray ReadArray(size_t offset) const
	{
		Require(offset, 1, "array tag");
		const int countWidth = static_cast<int>(Data[offset++]) - 0x0c;
		if (countWidth < 1 || countWidth > 8)
			throw std::runtime_error("Invalid PSB array count tag");
		const tjs_uint64 count64 = ReadUInt(offset, static_cast<size_t>(countWidth), "array count");
		offset += static_cast<size_t>(countWidth);
		if (count64 > 0x1000000u) throw std::runtime_error("PSB array is unreasonably large");

		Require(offset, 1, "array entry tag");
		const int entryWidth = static_cast<int>(Data[offset++]) - 0x0c;
		// PSB encodes the element width as an integer tag.  Empty arrays
		// legitimately use NUMBER_N0 (0x0c), which means a zero-byte width.
		if (entryWidth < 0 || entryWidth > 8)
			throw std::runtime_error("Invalid PSB array entry tag");

		PsbArray result;
		result.Values.reserve(static_cast<size_t>(count64));
		for (tjs_uint64 i = 0; i < count64; ++i)
		{
			const tjs_uint64 value = ReadUInt(offset, static_cast<size_t>(entryWidth), "array entry");
			if (value > 0xffffffffu) throw std::runtime_error("PSB array entry exceeds 32 bits");
			result.Values.push_back(static_cast<tjs_uint32>(value));
			offset += static_cast<size_t>(entryWidth);
		}
		result.End = offset;
		return result;
	}

	PsbArray ReadEntryArray(size_t offset) const { return ReadArray(offset); }

	// Non-allocating reader for the validation walk. Validation only needs to
	// visit every entry once, and the scenario scenarios hold tens of thousands
	// of arrays: filling a std::vector per node made the walk cost ~70 ms per
	// load. The tags, widths and bounds are checked exactly as in ReadArray.
	struct PsbArrayView
	{
		size_t Entries = 0;
		tjs_uint64 Count = 0;
		size_t Width = 0;
		size_t End = 0;
	};

	PsbArrayView ReadArrayView(size_t offset) const
	{
		Require(offset, 1, "array tag");
		const int countWidth = static_cast<int>(Data[offset++]) - 0x0c;
		if (countWidth < 1 || countWidth > 8)
			throw std::runtime_error("Invalid PSB array count tag");
		const tjs_uint64 count64 = ReadUInt(offset, static_cast<size_t>(countWidth), "array count");
		offset += static_cast<size_t>(countWidth);
		if (count64 > 0x1000000u) throw std::runtime_error("PSB array is unreasonably large");

		Require(offset, 1, "array entry tag");
		const int entryWidth = static_cast<int>(Data[offset++]) - 0x0c;
		// PSB encodes the element width as an integer tag.  Empty arrays
		// legitimately use NUMBER_N0 (0x0c), which means a zero-byte width.
		if (entryWidth < 0 || entryWidth > 8)
			throw std::runtime_error("Invalid PSB array entry tag");

		PsbArrayView result;
		result.Entries = offset;
		result.Count = count64;
		result.Width = static_cast<size_t>(entryWidth);
		const tjs_uint64 span = count64 * static_cast<tjs_uint64>(entryWidth);
		const tjs_uint64 end64 = static_cast<tjs_uint64>(offset) + span;
		if (end64 > Data.size()) throw std::runtime_error("PSB array entries exceed the file");
		result.End = static_cast<size_t>(end64);
		return result;
	}

	tjs_uint32 ReadArrayViewElement(const PsbArrayView &view, tjs_uint64 index) const
	{
		size_t offset = view.Entries + static_cast<size_t>(index) * view.Width;
		const tjs_uint64 value = ReadUInt(offset, view.Width, "array entry");
		if (value > 0xffffffffu) throw std::runtime_error("PSB array entry exceeds 32 bits");
		return static_cast<tjs_uint32>(value);
	}

	static tjs_string Utf8(const char *data, size_t length)
	{
		tjs_string result;
		if (length == 0) return result;
		if (!TVPUtf8ToUtf16(result, std::string(data, length)))
			throw std::runtime_error("Invalid UTF-8 in PSB string table");
		return result;
	}

	tjs_string ReadZeroString(size_t offset, size_t *remaining = nullptr) const
	{
		Require(offset, 1, "string");
		const size_t limit = remaining
			? offset + std::min(Data.size() - offset, *remaining + 1) : Data.size();
		size_t end = offset;
		while (end < limit && Data[end] != 0) ++end;
		if (end == limit) throw std::runtime_error(remaining ? "Oversized PSB preparation string" : "Unterminated PSB string");
		if (remaining) *remaining -= end - offset;
		return Utf8(reinterpret_cast<const char *>(Data.data() + offset), end - offset);
	}

	void ParseHeader()
	{
		Require(0, 40, "header");
		if (std::memcmp(Data.data(), "PSB\0", 4) != 0)
			throw std::runtime_error("Not a PSB stream");

		Header.Version = Read16(4, "version");
		Header.Encrypt = Read16(6, "encryption flags");
		Header.OffsetEncrypt = Read32(8, "encryption offset");
		Header.OffsetNames = Read32(12, "names offset");
		Header.OffsetStrings = Read32(16, "strings offset");
		Header.OffsetStringsData = Read32(20, "string data offset");
		Header.OffsetChunkOffsets = Read32(24, "chunk offsets");
		Header.OffsetChunkLengths = Read32(28, "chunk lengths");
		Header.OffsetChunkData = Read32(32, "chunk data");
		Header.OffsetEntries = Read32(36, "entries offset");
		if (Header.Version >= 3)
		{
			Require(40, 4, "checksum");
			Header.Checksum = Read32(40, "checksum");
		}
		if (Header.Version >= 4)
		{
			Require(44, 12, "extra chunk header");
			Header.OffsetExtraChunkOffsets = Read32(44, "extra chunk offsets");
			Header.OffsetExtraChunkLengths = Read32(48, "extra chunk lengths");
			Header.OffsetExtraChunkData = Read32(52, "extra chunk data");
		}
		if (Header.Version < 1 || Header.Version > 4)
			throw std::runtime_error("Unsupported PSB version");
	}

	void LoadNames()
	{
		if (Header.Version == 1)
		{
			const PsbArray indexes = ReadArray(Header.OffsetEncrypt);
			Names.reserve(indexes.Values.size());
			for (tjs_uint32 index : indexes.Values)
				Names.emplace_back(ReadZeroString(static_cast<size_t>(Header.OffsetNames) + index));
			return;
		}

		const PsbArray charset = ReadArray(Header.OffsetNames);
		const PsbArray namesData = ReadArray(charset.End);
		const PsbArray nameIndexes = ReadArray(namesData.End);
		Names.reserve(nameIndexes.Values.size());

		for (tjs_uint32 index : nameIndexes.Values)
		{
			if (index >= namesData.Values.size()) throw std::runtime_error("Invalid PSB name index");
			tjs_uint32 chr = namesData.Values[index];
			std::string bytes;
			for (size_t guard = 0; chr != 0; ++guard)
			{
				if (guard > namesData.Values.size() || chr >= namesData.Values.size())
					throw std::runtime_error("Invalid PSB name tree");
				const tjs_uint32 code = namesData.Values[chr];
				if (code >= charset.Values.size()) throw std::runtime_error("Invalid PSB character table");
				const tjs_uint32 delta = charset.Values[code];
				if (chr < delta || chr - delta > 0xffu) throw std::runtime_error("Invalid PSB name byte");
				bytes.push_back(static_cast<char>(chr - delta));
				chr = code;
			}
			std::reverse(bytes.begin(), bytes.end());
			Names.emplace_back(Utf8(bytes.data(), bytes.size()));
		}
	}

	void LoadStrings(size_t *remaining = nullptr)
	{
		const PsbArray offsets = ReadArray(Header.OffsetStrings);
		Strings.reserve(offsets.Values.size());
		for (tjs_uint32 offset : offsets.Values)
			Strings.emplace_back(ReadZeroString(static_cast<size_t>(Header.OffsetStringsData) + offset,
				remaining));
	}

#if defined(__SWITCH__) && defined(KRKRSDL2_ENABLE_ASYNC_IMAGE_LOAD)
	struct ScenarioArray
	{
		PsbArrayView Offsets;
		size_t At(const PsbReader &reader, size_t index) const
		{
			return index < Offsets.Count ? Offsets.End + reader.ReadArrayViewElement(Offsets, index) : 0;
		}
	};

	bool HasTag(size_t offset, tjs_uint8 tag) const
	{
		return offset && offset < Data.size() && Data[offset] == tag;
	}

	ScenarioArray ScenarioElements(size_t offset) const
	{
		return {HasTag(offset, 0x20) ? ReadArrayView(offset + 1) : PsbArrayView{}};
	}

	size_t ScenarioMember(size_t offset, const tjs_char *name) const
	{
		if (!HasTag(offset, 0x21)) return 0;
		const auto names = ReadArrayView(offset + 1);
		const auto members = ReadArrayView(names.End);
		if (names.Count != members.Count || names.Count > 256) return 0;
		for (size_t i = 0; i < names.Count; ++i)
		{
			const auto index = ReadArrayViewElement(names, i);
			if (index < Names.size() && Names[index] == name)
				return members.End + ReadArrayViewElement(members, i);
		}
		return 0;
	}

	ttstr ScenarioString(size_t offset) const
	{
		if (!offset || offset >= Data.size() || Data[offset] < 0x15 || Data[offset] > 0x18) return {};
		const auto index = ReadUInt(offset + 1, Data[offset] - 0x14, "scenario string index");
		const auto strings = ReadArrayView(Header.OffsetStrings);
		if (index >= strings.Count) return {};
		return ttstr(ReadZeroString(static_cast<size_t>(Header.OffsetStringsData) +
			ReadArrayViewElement(strings, index)));
	}

	tjs_uint64 ScenarioUnsigned(size_t offset) const
	{
		if (!offset || offset >= Data.size() || Data[offset] < 0x04 || Data[offset] > 0x08)
			return UINT64_MAX;
		return ReadUInt(offset + 1, Data[offset] - 0x04, "scenario integer");
	}

	size_t ScenarioByLabel(const ttstr &label) const
	{
		const auto scenes = ScenarioElements(ScenarioMember(Header.OffsetEntries, TJS_W("scenes")));
		if (scenes.Offsets.Count > 256) return 0;
		for (size_t i = 0; i < scenes.Offsets.Count; ++i)
		{
			const auto scene = scenes.At(*this, i);
			if (ScenarioString(ScenarioMember(scene, TJS_W("label"))) == label) return scene;
		}
		return 0;
	}

	ttstr StageFile(size_t state) const
	{
		const auto redraw = ScenarioMember(state, TJS_W("redraw"));
		return ScenarioString(ScenarioMember(ScenarioMember(redraw, TJS_W("imageFile")), TJS_W("file")));
	}

public:
	bool ReadScenarioIndex(bool allowV3Backdrop = false)
	{
		ParseHeader();
		if (Header.Encrypt || (Header.Version != 2 && !(allowV3Backdrop && Header.Version == 3)))
			return false;
		const auto charset = ReadArrayView(Header.OffsetNames);
		const auto nodes = ReadArrayView(charset.End);
		const auto names = ReadArrayView(nodes.End);
		if (charset.Count > 32768 || nodes.Count > 32768 || names.Count > 1024) return false;
		LoadNames();
		return true;
	}

	bool FindSavePointLine(size_t offset, tjs_int64 point, tjs_int &line) const
	{
		if (Header.Version != 2 || Header.Encrypt || !HasTag(offset, 0x20) || point < 0) return false;
		const auto rows = ScenarioElements(offset);
		if (rows.Offsets.Count > 32768) return false;
		for (size_t i = 0; i < rows.Offsets.Count; ++i)
		{
			const auto row = rows.At(*this, i);
			Require(row, 1, "scenario line");
			const auto tag = Data[row];
			if (tag != 0x20)
			{
				// The script skips scalar lines. Void ends its scan and
				// unfamiliar object representations require the VM lookup.
				if ((tag >= 0x02 && tag <= 0x0c) ||
					(tag >= 0x15 && tag <= 0x18) ||
					(tag >= 0x1d && tag <= 0x1f)) continue;
				return false;
			}
			const auto cells = ScenarioElements(row);
			if (!cells.Offsets.Count) continue;
			const auto checkpoint = cells.At(*this, 0);
			Require(checkpoint, 1, "scenario save point");
			const auto kind = Data[checkpoint];
			tjs_int64 value;
			if (kind == 0x02 || kind == 0x03)
				value = kind == 0x03 ? 1 : 0;
			else if (kind >= 0x04 && kind <= 0x0c)
				value = ReadSignedValue(checkpoint + 1, kind - 0x04);
			else
				continue; // TJS uses a strict Integer test for SAVE_POINT.
			if (value >= point)
			{
				line = static_cast<tjs_int>(i);
				return true;
			}
		}
		return false;
	}

	SavedSceneImages ReadSavedSceneImages(const ttstr &label, tjs_uint32 point) const
	{
		const auto scene = ScenarioByLabel(label);
		const auto lines = ScenarioElements(ScenarioMember(scene, TJS_W("lines")));
		if (lines.Offsets.Count > 32768) return {};
		for (size_t i = 0; i < lines.Offsets.Count; ++i)
		{
			const auto row = lines.At(*this, i);
			if (Header.Version == 3 && (!row || row >= Data.size() || Data[row] <= 1)) return {};
			const auto line = ScenarioElements(row);
			const auto slot = line.At(*this, 0);
			auto snapshot = line.At(*this, 1);
			if (Header.Version == 3)
			{
				// Only hint the exact checkpoint. A numeric SAVE_STATE indexes
				// texts (one based), not the next embedded replay snapshot.
				if (!slot || slot >= Data.size() || Data[slot] < 4 || Data[slot] > 0x0c) continue;
				const auto checkpoint = ReadSignedValue(slot + 1, Data[slot] - 4);
				if (checkpoint < point) continue;
				if (checkpoint != point) return {};
				if (!HasTag(snapshot, 0x21))
				{
					if (!snapshot || snapshot >= Data.size() || Data[snapshot] < 5 ||
						Data[snapshot] > 0x0c) return {};
					const auto ref = ReadSignedValue(snapshot + 1, Data[snapshot] - 4);
					const auto texts = ScenarioElements(ScenarioMember(scene, TJS_W("texts")));
					if (ref <= 0 || static_cast<tjs_uint64>(ref) > texts.Offsets.Count) return {};
					snapshot = ScenarioElements(texts.At(*this, static_cast<size_t>(ref - 1))).At(*this, 4);
				}
			}
			else
			{
				const auto checkpoint = ScenarioUnsigned(slot);
				if (checkpoint < point || checkpoint > INT32_MAX) continue;
			}
			const auto state = ScenarioElements(ScenarioMember(snapshot, TJS_W("data")));
			if (state.Offsets.Count == 0 && Header.Version == 2) continue;
			if (state.Offsets.Count > 256) return {};
			SavedSceneImages images;
			for (size_t entry = 0; entry < state.Offsets.Count; ++entry)
			{
				const auto replay = ScenarioElements(state.At(*this, entry));
				const auto kind = ScenarioString(replay.At(*this, 1));
				const auto object = replay.At(*this, 2);
				if (kind == TJS_W("stage"))
				{
					images.Stage = StageFile(object);
					continue;
				}
				if (Header.Version != 2 || kind != TJS_W("character") || images.Stands.size() == 8) continue;
				const auto redraw = ScenarioMember(object, TJS_W("redraw"));
				if (ScenarioUnsigned(ScenarioMember(redraw, TJS_W("disp"))) != 2) continue;
				const auto image = ScenarioMember(redraw, TJS_W("imageFile"));
				auto file = ScenarioString(ScenarioMember(image, TJS_W("file")));
				if (TVPExtractStorageExt(file) != TJS_W(".stand")) continue;
				const auto options = ScenarioMember(image, TJS_W("options"));
				images.Stands.push_back({std::move(file),
					ScenarioString(ScenarioMember(options, TJS_W("dress"))),
					ScenarioString(ScenarioMember(options, TJS_W("pose")))});
			}
			return images;
		}
		return {};
	}

	bool ScenarioSuccessor(const ttstr &current, const ttstr &label, ttstr &storage, ttstr &target) const
	{
		ttstr cursor = label;
		for (unsigned hop = 0; hop < 12; ++hop)
		{
			const auto scene = ScenarioByLabel(cursor);
			const auto jumps = ScenarioElements(ScenarioMember(scene, TJS_W("nexts")));
			if (jumps.Offsets.Count == 0 || jumps.Offsets.Count > 8) return false;
			for (size_t i = 0; i < jumps.Offsets.Count; ++i)
			{
				const auto jump = jumps.At(*this, i);
				if (ScenarioUnsigned(ScenarioMember(jump, TJS_W("type"))) != 0) return false;
				const auto file = ScenarioString(ScenarioMember(jump, TJS_W("storage")));
				const auto entry = ScenarioString(ScenarioMember(jump, TJS_W("target")));
				if (file.IsEmpty() || entry.IsEmpty()) return false;
				if (i == 0) { storage = file; target = entry; }
				else if (storage != file || target != entry) return false;
			}
			if (storage != current) return true;
			if (target == cursor) return false;
			cursor = target;
		}
		return false;
	}

	ttstr OpeningStageImage(const ttstr &storage, ttstr label, ttstr &rule) const
	{
		for (unsigned hop = 0; hop < 4; ++hop)
		{
			const auto scene = ScenarioByLabel(label);
			const auto lines = ScenarioElements(ScenarioMember(scene, TJS_W("lines")));
			for (size_t i = 0; i < lines.Offsets.Count && i < 16; ++i)
			{
				const auto line = ScenarioElements(lines.At(*this, i));
				if (line.Offsets.Count > 128 ||
					ScenarioString(line.At(*this, 0)) != TJS_W("envupdate")) continue;
				for (size_t field = 1; field + 1 < line.Offsets.Count; field += 2)
				{
					if (ScenarioString(line.At(*this, field)) != TJS_W("update")) continue;
					const auto updates = ScenarioElements(line.At(*this, field + 1));
					if (updates.Offsets.Count > 256) return {};
					for (size_t j = 0; j < updates.Offsets.Count; ++j)
					{
						const auto state = updates.At(*this, j);
						if (ScenarioString(ScenarioMember(state, TJS_W("class"))) == TJS_W("stage"))
						{
							const auto transition = ScenarioMember(state, TJS_W("trans"));
							if (ScenarioString(ScenarioMember(transition, TJS_W("method"))) == TJS_W("universal"))
								rule = ScenarioString(ScenarioMember(transition, TJS_W("rule")));
							return StageFile(state);
						}
					}
				}
			}
			const auto jumps = ScenarioElements(ScenarioMember(scene, TJS_W("nexts")));
			if (jumps.Offsets.Count != 1 ||
				ScenarioUnsigned(ScenarioMember(jumps.At(*this, 0), TJS_W("type"))) != 0 ||
				ScenarioString(ScenarioMember(jumps.At(*this, 0), TJS_W("storage"))) != storage)
				break;
			label = ScenarioString(ScenarioMember(jumps.At(*this, 0), TJS_W("target")));
		}
		return {};
	}

private:
#endif

	KrkrSharedBytes ResourceBytes(tjs_uint32 index, bool extra) const
	{
		const auto &offsets = extra ? ExtraChunkOffsets : ChunkOffsets;
		const auto &lengths = extra ? ExtraChunkLengths : ChunkLengths;
		const tjs_uint32 base = extra ? Header.OffsetExtraChunkData : Header.OffsetChunkData;
		if (index >= offsets.size() || index >= lengths.size())
			throw std::runtime_error("Invalid PSB resource index");
		const size_t begin = static_cast<size_t>(base) + offsets[index];
		const size_t length = lengths[index];
		Require(begin, length, "resource data");
		return {Storage, Data.data() + begin, length};
	}

	tjs_int64 ReadSignedValue(size_t offset, size_t width) const
	{
		tjs_uint64 value = ReadUInt(offset, width, "integer");
		if (width != 0 && width < 8 && (value & (static_cast<tjs_uint64>(1) << (width * 8 - 1))))
			value |= (~static_cast<tjs_uint64>(0)) << (width * 8);
		return static_cast<tjs_int64>(value);
	}

	// Previously exposed values are grafted into the existing full transaction
	// stage. No live Array storage is modified until that stage commits.
	struct SavePointArrayStage {
		tjs_int lines[::krkr_exact_proof::SavePointSlotLimit]{};
		std::array<tTJSVariant, ::krkr_exact_proof::SavePointSlotLimit> values;
		std::size_t count = 0;
		tjs_int probeLine = -1;

		const tTJSVariant *Find(tjs_int index) const
		{
			for (std::size_t i = 0; i < count; ++i)
				if (lines[i] == index) return &values[i];
			return nullptr;
		}
	};

	ParsedValue ParseValue(size_t offset, unsigned depth, bool scenarioLines = false,
		const SavePointArrayStage *savePointStage = nullptr)
	{
		if (depth > 256) throw std::runtime_error("PSB nesting is too deep");
		Require(offset, 1, "value tag");
		const tjs_uint8 tag = Data[offset++];
		++StatValues;
		ParsedValue result;

		if (tag == 0x00 || tag == 0x01) return result;
		if (tag == 0x02 || tag == 0x03)
		{
			result.Value = (tag == 0x03);
			return result;
		}
		if (tag >= 0x04 && tag <= 0x0c)
		{
			const std::uint64_t tScalar = ProbeCounter();
			const size_t width = static_cast<size_t>(tag - 0x04);
			result.Value = ReadSignedValue(offset, width);
			TicksScalars += ProbeCounter() - tScalar;
			++StatScalars;
			return result;
		}
		if (tag >= 0x0d && tag <= 0x14)
		{
			const auto values = ReadEntryArray(offset - 1);
			++StatArrays;
			StatArrayElements += values.Values.size();
			const std::uint64_t tArrCreate = ProbeCounter();
			iTJSDispatch2 *array = UnsafeTakeTarget(offset - 1);
			if (!array && UnsafeEnabled) {
				array = UnsafeCreateLazyPsbValue(shared_from_this(), offset - 1, depth, true);
				result.Value = tTJSVariant(array, array);
				array->Release();
				return result;
			}
			if (!array) array = TJSCreateArrayObject();
			TicksCreateArray += ProbeCounter() - tArrCreate;
			try
			{
				const std::uint64_t tElem = ProbeCounter();
				for (tjs_uint i = 0; i < values.Values.size(); ++i)
				{
					tTJSVariant value(static_cast<tjs_int64>(values.Values[i]));
					array->PropSetByNum(TJS_MEMBERENSURE, i, &value, array);
					::krkr_exact_proof::TransactionPoint(krkr_lazy_transaction_test::Point::AfterInsert,array,i+1);
				}
				TicksSetElement += ProbeCounter() - tElem;
				result.Value = tTJSVariant(array, array);
			}
			catch (...)
			{
				array->Release();
				throw;
			}
			array->Release();
			return result;
		}
		if (tag >= 0x15 && tag <= 0x18)
		{
			const std::uint64_t tStr = ProbeCounter();
			const tjs_uint32 index = static_cast<tjs_uint32>(ReadUInt(offset, tag - 0x14, "string index"));
			if (index >= Strings.size()) throw std::runtime_error("Invalid PSB string index");
			// PSB strings are interned by index. TJS strings use copy-on-write,
			// so repeated references can share storage without aliasing edits.
			result.Value = Strings[index];
			TicksStrings += ProbeCounter() - tStr;
			++StatStrings;
			return result;
		}
		if ((tag >= 0x19 && tag <= 0x1c) || (tag >= 0x22 && tag <= 0x25))
		{
			result.IsExtraResource = tag >= 0x22;
			const tjs_uint8 baseTag = result.IsExtraResource ? 0x21 : 0x18;
			result.ResourceIndex = static_cast<tjs_uint32>(ReadUInt(offset, tag - baseTag, "resource index"));
			const auto bytes = ResourceBytes(result.ResourceIndex, result.IsExtraResource);
			// TJS owns its octet value; copy once directly from the PSB, without
			// constructing another full-size temporary resource vector.
			result.Value = tTJSVariant(bytes.size ? bytes.data : nullptr, static_cast<tjs_uint>(bytes.size));
			result.IsResource = true;
			return result;
		}
		if (tag == 0x1d)
		{
			result.Value = static_cast<tjs_real>(0.0);
			return result;
		}
		if (tag == 0x1e)
		{
			const tjs_uint32 bits = Read32(offset, "float");
			float value;
			std::memcpy(&value, &bits, sizeof(value));
			result.Value = static_cast<tjs_real>(value);
			return result;
		}
		if (tag == 0x1f)
		{
			const tjs_uint64 bits = ReadUInt(offset, 8, "double");
			double value;
			std::memcpy(&value, &bits, sizeof(value));
			result.Value = static_cast<tjs_real>(value);
			return result;
		}
		if (tag == 0x20)
		{
			const std::uint64_t tTables = ProbeCounter();
			const auto offsets = ReadEntryArray(offset);
			TicksEntryTables += ProbeCounter() - tTables;
			const size_t base = offsets.End;
			++StatArrays;
			StatArrayElements += offsets.Values.size();
			const std::uint64_t tCreate = ProbeCounter();
			iTJSDispatch2 *array = UnsafeTakeTarget(offset - 1);
			if (!array && UnsafeEnabled) {
				array = UnsafeCreateLazyPsbValue(shared_from_this(), offset - 1, depth, true, scenarioLines);
				result.Value = tTJSVariant(array, array);
				array->Release();
				return result;
			}
			if (!array) array = TJSCreateArrayObject();
			TicksCreateArray += ProbeCounter() - tCreate;
			try
			{
				std::size_t grafted = 0;
				for (tjs_uint i = 0; i < offsets.Values.size(); ++i)
				{
					// Keep recursive parsing outside the setter timer. Inclusive
					// child time must not masquerade as array insertion cost.
					const std::uint64_t tDispatch = ProbeCounter();
					ParsedValue item;
					const auto *slot = savePointStage ? savePointStage->Find(static_cast<tjs_int>(i)) : nullptr;
					if (slot) {
						item.Value = *slot;
						++grafted;
					} else {
						item = ParseValue(base + offsets.Values[i], depth + 1);
					}
					TicksDispatch += ProbeCounter() - tDispatch;
					if (savePointStage && static_cast<tjs_int>(i) == savePointStage->probeLine)
						::krkr_exact_proof::MarkSavePointRowForProbe(item.Value, savePointStage->probeLine);
					const std::uint64_t tSet = ProbeCounter();
					array->PropSetByNum(TJS_MEMBERENSURE, i, &item.Value, array);
					::krkr_exact_proof::TransactionPoint(krkr_lazy_transaction_test::Point::AfterInsert,array,i+1);
					TicksSetElement += ProbeCounter() - tSet;
				}
				if (savePointStage && grafted != savePointStage->count)
					throw std::runtime_error("Escaped save point slot fell outside its PSB array");
				result.Value = tTJSVariant(array, array);
			}
			catch (...)
			{
				array->Release();
				throw;
			}
			array->Release();
			return result;
		}
		if (tag == 0x21)
		{
			const std::uint64_t tTables = ProbeCounter();
			const auto nameIndexes = ReadEntryArray(offset);
			const auto offsets = ReadEntryArray(nameIndexes.End);
			TicksEntryTables += ProbeCounter() - tTables;
			const size_t base = offsets.End;
			if (nameIndexes.Values.size() != offsets.Values.size())
				throw std::runtime_error("Mismatched PSB dictionary tables");
			++StatDicts;
			StatDictMembers += nameIndexes.Values.size();

			const std::uint64_t tCreate = ProbeCounter();
			iTJSDispatch2 *dictionary = UnsafeTakeTarget(offset - 1);
			if (!dictionary && UnsafeEnabled) {
				dictionary = UnsafeCreateLazyPsbValue(shared_from_this(), offset - 1, depth, false);
				result.Value = tTJSVariant(dictionary, dictionary);
				dictionary->Release();
				return result;
			}
			if (!dictionary) dictionary = TJSCreateDictionaryObject();
			TicksCreateDict += ProbeCounter() - tCreate;
			try
			{
				// Match Dictionary.assign's capacity reservation. Large UI tables
				// otherwise put thousands of keys into the default small hash.
				if (nameIndexes.Values.size() >= 8)
				{
					const std::uint64_t tHash = ProbeCounter();
					static_cast<tTJSDictionaryObject *>(dictionary)->RebuildHash(
						static_cast<tjs_int>(nameIndexes.Values.size()));
					TicksRebuildHash += ProbeCounter() - tHash;
				}
				for (size_t i = 0; i < nameIndexes.Values.size(); ++i)
				{
					const tjs_uint32 nameIndex = nameIndexes.Values[i];
					if (nameIndex >= Names.size()) throw std::runtime_error("Invalid PSB property name index");
					const std::uint64_t tDispatch = ProbeCounter();
					const ttstr &name = Names[nameIndex];
					ParsedValue item = ParseValue(base + offsets.Values[i], depth + 1,
						SavePointLookupEnabled && name == TJS_W("lines"));
					TicksDispatch += ProbeCounter() - tDispatch;
					// Repeated PSB keys share their TJS string and cached hash, as
					// native member copying already does. Dictionary symbols hold
					// their own references after this reader is destroyed. Preserve
					// the empty-name path: an empty ttstr has no variant string.
					const std::uint64_t tSet = ProbeCounter();
					if (auto *key = name.AsVariantStringNoAddRef())
						dictionary->PropSetByVS(TJS_MEMBERENSURE, key, &item.Value, dictionary);
					else
						dictionary->PropSet(TJS_MEMBERENSURE, name.c_str(), nullptr, &item.Value, dictionary);
					TicksSetMember += ProbeCounter() - tSet;
					::krkr_exact_proof::TransactionPoint(krkr_lazy_transaction_test::Point::AfterInsert,dictionary,i+1);
					if (item.IsResource)
						RegisterResourceName(name, item.IsExtraResource, item.ResourceIndex);
				}
				result.Value = tTJSVariant(dictionary, dictionary);
			}
			catch (...)
			{
				dictionary->Release();
				throw;
			}
			dictionary->Release();
			return result;
		}

		throw std::runtime_error("Unknown PSB value tag");
	}


    struct ValidatedResource { bool resource = false; bool extra = false; tjs_uint32 index = 0; };
    template<bool Preparing = false>
    ValidatedResource UnsafeValidateValue(size_t offset, unsigned depth, size_t *remaining = nullptr) {
        if constexpr (Preparing) {
            if (*remaining == 0) throw std::runtime_error("PSB preparation budget exceeded");
            --*remaining;
        }
        if (depth > 256) throw std::runtime_error("PSB nesting is too deep");
        Require(offset, 1, "value tag");
        const tjs_uint8 tag = Data[offset++];
        ValidatedResource result;
        if (tag <= 3 || tag == 0x1d) return result;
        if (tag >= 0x04 && tag <= 0x0c) {
            ReadUInt(offset, tag - 0x04, "integer"); return result;
        }
        if (tag >= 0x0d && tag <= 0x14) {
            if constexpr (Preparing) {
                const auto entries = ReadArrayView(offset - 1);
                if (entries.Count > *remaining)
                    throw std::runtime_error("PSB preparation budget exceeded");
                *remaining -= static_cast<size_t>(entries.Count);
                for (tjs_uint64 i = 0; i < entries.Count; ++i)
                    ReadArrayViewElement(entries, i);
            } else {
                ReadEntryArray(offset - 1);
            }
            return result;
        }
        if (tag >= 0x15 && tag <= 0x18) {
            const tjs_uint32 index = static_cast<tjs_uint32>(ReadUInt(offset, tag - 0x14, "string index"));
            if (index >= Strings.size()) throw std::runtime_error("Invalid PSB string index");
            return result;
        }
        if ((tag >= 0x19 && tag <= 0x1c) || (tag >= 0x22 && tag <= 0x25)) {
            if constexpr (Preparing)
                throw std::runtime_error("PSB preparation requires a resource-free scene");
            result.extra = tag >= 0x22;
            result.index = static_cast<tjs_uint32>(ReadUInt(offset, tag - (result.extra ? 0x21 : 0x18), "resource index"));
            ResourceBytes(result.index, result.extra);
            result.resource = true; return result;
        }
        if (tag == 0x1e) { Read32(offset, "float"); return result; }
        if (tag == 0x1f) { ReadUInt(offset, 8, "double"); return result; }
        if (tag == 0x20) {
            // Same checks as ReadEntryArray, but without materializing the
            // element vector; see ReadArrayView.
            const auto offsets = ReadArrayView(offset);
            for (tjs_uint64 i = 0; i < offsets.Count; ++i)
                UnsafeValidateValue<Preparing>(offsets.End + ReadArrayViewElement(offsets, i), depth + 1, remaining);
            return result;
        }
        if (tag == 0x21) {
            const auto names = ReadArrayView(offset);
            const auto offsets = ReadArrayView(names.End);
            if (names.Count != offsets.Count)
                throw std::runtime_error("Mismatched PSB dictionary tables");
            for (tjs_uint64 i = 0; i < names.Count; ++i) {
                const auto nameIndex = ReadArrayViewElement(names, i);
                if (nameIndex >= Names.size()) throw std::runtime_error("Invalid PSB property name index");
                const auto child = UnsafeValidateValue<Preparing>(
                    offsets.End + ReadArrayViewElement(offsets, i), depth + 1, remaining);
                if constexpr (!Preparing) {
                    if (child.resource)
                        RegisterResourceName(Names[nameIndex], child.extra, child.index);
                }
            }
            return result;
        }
        throw std::runtime_error("Unknown PSB value tag");
    }

public:
	explicit PsbReader(ByteVector data, bool forceSynthetic = false)
		: UnsafeForceSynthetic(forceSynthetic),
		  Storage(std::make_shared<const ByteVector>(std::move(data))), Data(*Storage) {}

#if defined(__SWITCH__) && defined(KRKRSDL2_ENABLE_ASYNC_IMAGE_LOAD)
	// Only a successfully verified, resource-free scene gets this constructor.
	// Mutable parsing, lazy registrations and TJS containers stay per reader.
	struct PreparedScene {};
	PsbReader(const PsbReader &scene, PreparedScene)
		: PreparedTables(true), Storage(scene.Storage), Data(*Storage),
		  Header(scene.Header), Names(scene.Names), Strings(scene.Strings) {}

	bool ReadScenePreparationTables()
	{
		if (Header.Version != 2 || ReadArrayView(Header.OffsetStrings).Count > 16384 ||
			ReadArrayView(Header.OffsetChunkOffsets).Count != 0 ||
			ReadArrayView(Header.OffsetChunkLengths).Count != 0)
			return false;
		size_t remainingStringBytes = 1024 * 1024;
		LoadStrings(&remainingStringBytes);
		return true;
	}

	void ValidatePreparedScene()
	{
		// This worker only visits immutable byte offsets and table lengths.
		// Encountering a resource abandons preparation before registering it.
		size_t remaining = 2'000'000;
		UnsafeValidateValue<true>(Header.OffsetEntries, 0, &remaining);
	}

	bool MatchesSceneBytes(const ByteVector &raw) const { return Data == raw; }
	size_t SceneByteSize() const { return Data.size(); }
#endif

	void UnsafePopulateInto(iTJSDispatch2 *target, size_t offset, unsigned depth,
		const SavePointArrayStage *savePointStage = nullptr) {
		if (UnsafePending) throw std::runtime_error("Lazy materialization reentered");
		UnsafePending = target; UnsafePendingOffset = offset;
		try {
			ParsedValue ignored = ParseValue(offset, depth, false, savePointStage);
			if (UnsafePending) throw std::runtime_error("Lazy target was not consumed");
		} catch (...) { UnsafePending = nullptr; throw; }
	}

	// Isolated proof only. Caller must keep the receiver alive for the *whole*
	// dispatch, not merely for this function. This remains an open limitation.
	void UnsafeMaterialize(iTJSDispatch2 *target, size_t offset, unsigned depth) {
		using namespace krkr_exact_proof;
		using krkr_lazy_transaction_test::Point;
		const bool isArray=typeid(*target)==typeid(tTJSArrayObject);
		const bool isDictionary=typeid(*target)==typeid(tTJSDictionaryObject);
		if (!isArray && !isDictionary) throw std::runtime_error("unexpected transaction target");
		auto *dst=static_cast<tTJSCustomObject *>(target);
		if (isDictionary && !dst->UnsafeTxnEmptyStorage())
			throw std::runtime_error("nonempty dictionary cannot use transaction");
		TransactionScope scope(target,nullptr);
		TransactionPoint(Point::BeforeStage,nullptr,0);
		iTJSDispatch2 *stage=isArray ? TJSCreateArrayObject() : TJSCreateDictionaryObject();
		if (!stage) throw std::runtime_error("stage creation failed");
		scope.stage=stage;
		tTJSCustomObject::UnsafeTxnTable *dictTable=nullptr;
		std::vector<tTJSVariant> *arrayItems=nullptr;
		bool detached=false;
		try {
			if ((isArray && typeid(*stage)!=typeid(tTJSArrayObject)) ||
			    (isDictionary && typeid(*stage)!=typeid(tTJSDictionaryObject)))
				throw std::runtime_error("stage factory changed");
			auto *st=static_cast<tTJSCustomObject *>(stage);
			if (isDictionary && (!st->UnsafeTxnEmptyStorage() ||
			    dst->UnsafeTxnHashSize()!=st->UnsafeTxnHashSize() ||
			    dst->UnsafeTxnHashMask()!=st->UnsafeTxnHashMask()))
				throw std::runtime_error("stage Dictionary is not an empty matching target");
			if (isArray) {
				auto *a=static_cast<tTJSArrayNI *>(dst->UnsafeTxnNative(TJSGetArrayClassID()));
				auto *b=static_cast<tTJSArrayNI *>(st->UnsafeTxnNative(TJSGetArrayClassID()));
				if (!a || !b || !a->Items.empty() || !b->Items.empty())
					throw std::runtime_error("stage Array is not an empty matching target");
			}
			SavePointArrayStage savePoint;
			if (isArray) {
				savePoint.probeLine = SavePointParentProbeLine(target);
				savePoint.count = CopyEscapedSavePointSlots(target, savePoint.lines, savePoint.values.data());
			}
			UnsafePopulateInto(stage,offset,depth,
				savePoint.count || savePoint.probeLine >= 0 ? &savePoint : nullptr);
			TransactionPoint(Point::BeforeCommit,stage,0);
			if (isArray) {
				auto *a=static_cast<tTJSArrayNI *>(dst->UnsafeTxnNative(TJSGetArrayClassID()));
				auto *b=static_cast<tTJSArrayNI *>(st->UnsafeTxnNative(TJSGetArrayClassID()));
				if (!a || !b || !a->Items.empty()) throw std::runtime_error("invalid Array stage");
				for (const auto &v : b->Items) if (v.Type()==tvtObject) {
					const auto c=v.AsObjectClosureNoAddRef();
					if (c.Object==stage || c.ObjThis==stage || c.Object==target || c.ObjThis==target)
						throw std::runtime_error("self-bound Array stage");
				}
				arrayItems=new std::vector<tTJSVariant>();
				arrayItems->swap(b->Items); // default allocator; no callbacks
				detached=true;
			} else {
				dictTable=new tTJSCustomObject::UnsafeTxnTable();
				if (!st->UnsafeTxnDetachDictionary(*dictTable,*dst))
					throw std::runtime_error("unsafe Dictionary stage");
				detached=true;
			}
			TransactionPoint(Point::BeforeStageRelease,stage,0);
			// After this point a failing Release may have destroyed or partially
			// destroyed stage. Never touch stage again on any exception.
			if (stage->Release()!=0) throw std::runtime_error("stage escaped before commit");
			stage=nullptr;
			if (isArray) {
				auto *a=static_cast<tTJSArrayNI *>(dst->UnsafeTxnNative(TJSGetArrayClassID()));
				if (!a || !a->Items.empty()) throw std::runtime_error("target Array changed before commit");
				a->Items.swap(*arrayItems);
				delete arrayItems; arrayItems=nullptr; // now empty, no value releases
			} else {
				if (!dst->UnsafeTxnCommitDictionary(*dictTable))
					throw std::runtime_error("target Dictionary changed before commit");
				delete dictTable; dictTable=nullptr; // now contains no table
			}
		} catch (...) {
			auto initial=std::current_exception();
			if (detached) {
				// The detached holder has no automatic value destruction; after a
				// stage teardown error we deliberately quarantine it forever.
				Poison(target,initial);
			} else {
				try {
					TransactionPoint(Point::CleanupStep,stage,0);
					if (isArray) {
						auto *ni=static_cast<tTJSArrayNI *>(static_cast<tTJSCustomObject *>(stage)->UnsafeTxnNative(TJSGetArrayClassID()));
						if (!ni) throw std::runtime_error("stage Array lost native instance");
						static_cast<tTJSArrayObject *>(stage)->Clear(ni);
					} else static_cast<tTJSCustomObject *>(stage)->Clear();
					stage->Release();
					delete dictTable; delete arrayItems; // both empty when not detached
				} catch (...) {
					// Never retry an entry whose private cleanup is uncertain.
					Poison(target,std::current_exception());
				}
			}
			std::rethrow_exception(initial);
		}
	}

#if defined(__SWITCH__) && defined(KRKRSDL2_ENABLE_ASYNC_IMAGE_LOAD)
	bool ReadSavePointSlot(size_t offset, unsigned depth, tjs_int index, tTJSVariant &value)
	{
		if (!UnsafeEnabled || Header.Version != 2 || Header.Encrypt ||
			index < 0 || !HasTag(offset, 0x20)) return false;
		const auto row = ScenarioElements(offset).At(*this, static_cast<size_t>(index));
		if (!row || row >= Data.size()) return false;
		const auto tag = Data[row];
		if (tag == 0x20)
		{
			value = ParseValue(row, depth + 1).Value;
			if (value.Type() != tvtObject) return false;
			const auto closure = value.AsObjectClosureNoAddRef();
			return closure.Object && closure.ObjThis == closure.Object &&
				typeid(*closure.Object) == typeid(tTJSArrayObject);
		}

		// Ordinary play reads interleave tag arrays and scalar text indices.
		// Use the existing PSB conversion and VM property access for both.
		tTJSVariantType type;
		if (tag >= 0x02 && tag <= 0x0c) type = tvtInteger;
		else if (tag >= 0x15 && tag <= 0x18) type = tvtString;
		else if (tag >= 0x1d && tag <= 0x1f) type = tvtReal;
		else return false;
		value = ParseValue(row, depth + 1).Value;
		return value.Type() == type;
	}
#endif

	ParsedValue Parse()
	{
		KrkrNSPerfScope perfTables(KrkrNSPerfOp::PsbTables);
		if (!PreparedTables)
		{
			ParseHeader();
			LoadNames();
			LoadStrings();
			ChunkOffsets = ReadArray(Header.OffsetChunkOffsets).Values;
			ChunkLengths = ReadArray(Header.OffsetChunkLengths).Values;
			if (ChunkOffsets.size() != ChunkLengths.size())
				throw std::runtime_error("Mismatched PSB resource tables");
			if (Header.Version >= 4)
			{
				ExtraChunkOffsets = ReadArray(Header.OffsetExtraChunkOffsets).Values;
				ExtraChunkLengths = ReadArray(Header.OffsetExtraChunkLengths).Values;
				if (ExtraChunkOffsets.size() != ExtraChunkLengths.size())
					throw std::runtime_error("Mismatched PSB extra resource tables");
			}
		}
		// The local names.psb override exists only to exercise the isolated
		// synthetic fixture. Its resource publication is intentionally incomplete.
		UnsafeEnabled = (UnsafeForceSynthetic || (ChunkOffsets.empty() && ExtraChunkOffsets.empty())) &&
			::krkr_exact_proof::FactoriesPristine();
		KRKRNS_LOG("[lazy-value-proof] enabled=%d chunks=%llu extra=%llu forced-synthetic=%d",
			UnsafeEnabled ? 1 : 0, static_cast<unsigned long long>(ChunkOffsets.size()),
			static_cast<unsigned long long>(ExtraChunkOffsets.size()), UnsafeForceSynthetic ? 1 : 0);
		perfTables.Finish();
		KrkrNSPerfScope perfBuild(KrkrNSPerfOp::PsbBuild);
		if (UnsafeEnabled && !PreparedTables) UnsafeValidateValue(Header.OffsetEntries, 0);
		return ParseValue(Header.OffsetEntries, 0);
	}

	std::map<tjs_string, KrkrSharedBytes> NamedResources() const
	{
		std::map<tjs_string, KrkrSharedBytes> result;
		for (const auto &entry : ResourceByName)
			result[entry.first] = ResourceBytes(entry.second.first, entry.second.second);
		return result;
	}

	tjs_uint16 Version() const { return Header.Version; }
	size_t ResourceCount() const { return ResourceByName.size(); }
};

static iTJSDispatch2 *UnsafeCreateLazyPsbValue(std::shared_ptr<PsbReader> reader,
        size_t offset, unsigned depth, bool isArray, [[maybe_unused]] bool scenarioLines) {
    iTJSDispatch2 *object = isArray ? TJSCreateArrayObject() : TJSCreateDictionaryObject();
    if (!object) throw std::runtime_error("Exact lazy factory returned null");
    try {
        bool registered = false;
        const bool eligible = isArray || static_cast<tTJSCustomObject *>(object)->UnsafeTxnCount()==0;
        try {
            if (eligible) {
                ::krkr_exact_proof::SavePointLookup lookup;
                ::krkr_exact_proof::SavePointSlotRead slot;
#if defined(__SWITCH__) && defined(KRKRSDL2_ENABLE_ASYNC_IMAGE_LOAD)
                if (scenarioLines) {
                    lookup = [reader, offset](tjs_int64 point, tjs_int &line) {
                        return reader->FindSavePointLine(offset, point, line);
                    };
                    if (::krkr_exact_proof::SavePointSlotEnabled() ||
                        ::krkr_exact_proof::SavePointMultiSlotEnabled())
                        slot = [reader, offset, depth](tjs_int index, tTJSVariant &value) {
                            return reader->ReadSavePointSlot(offset, depth, index, value);
                        };
                }
#endif
                registered = ::krkr_exact_proof::Register(object, [reader, object, offset, depth] {
                    reader->UnsafeMaterialize(object, offset, depth);
                }, std::move(lookup), std::move(slot));
            }
        } catch (const std::bad_alloc &) { registered = false; }
        if (!registered) reader->UnsafePopulateInto(object, offset, depth);
        return object;
    } catch (...) { object->Release(); throw; }
}


static ByteVector ReadAll(tTJSBinaryStream *stream)
{
	const tjs_uint64 size64 = stream->GetSize();
	if (size64 > 512u * 1024u * 1024u) throw std::runtime_error("PSB stream is too large");
	ByteVector data(static_cast<size_t>(size64));
	stream->SetPosition(0);
	if (!data.empty()) stream->ReadBuffer(data.data(), static_cast<tjs_uint>(data.size()));
	return data;
}

static ByteVector ExpandMdf(ByteVector input)
{
	// MDF files in the wild use both "MDF\0" and "mdf\0".  The classic
	// mdftool writes the lowercase signature, while newer implementations
	// commonly test for uppercase.  Treat the three letters case-insensitively
	// and keep the required NUL terminator strict.
	if (input.size() < 8 ||
		((input[0] | 0x20u) != 'm') ||
		((input[1] | 0x20u) != 'd') ||
		((input[2] | 0x20u) != 'f') ||
		input[3] != 0)
		return input;
	const tjs_uint32 outputSize = static_cast<tjs_uint32>(input[4]) |
		(static_cast<tjs_uint32>(input[5]) << 8) |
		(static_cast<tjs_uint32>(input[6]) << 16) |
		(static_cast<tjs_uint32>(input[7]) << 24);
	if (outputSize == 0 || outputSize > 512u * 1024u * 1024u)
		throw std::runtime_error("Invalid MDF output size");
	// KRKR-ns: the declared size can be hundreds of megabytes and this runs for
	// every PSB that the game loads, so the decompression scratch must not come
	// from the general heap -- repeated 100 MB allocations there were what
	// fragmented the arena in long sessions.  The arena reuses these pages, and
	// the result is copied out at its exact size below.
	size_t capacity = outputSize;
	void *scratch = KrkrNSAllocateArenaBuffer(capacity);
	if (scratch == nullptr)
		throw std::bad_alloc();
	uLongf actual = static_cast<uLongf>(capacity);
	const int status = uncompress(static_cast<Bytef *>(scratch), &actual, input.data() + 8,
		static_cast<uLong>(input.size() - 8));
	if (status != Z_OK)
	{
		KrkrNSFreeArenaBuffer(scratch, capacity);
		throw std::runtime_error("Unable to decompress MDF-wrapped PSB");
	}
	ByteVector output(static_cast<const uint8_t *>(scratch),
		static_cast<const uint8_t *>(scratch) + actual);
	KrkrNSFreeArenaBuffer(scratch, capacity);
	return output;
}

#if defined(__SWITCH__) && defined(KRKRSDL2_ENABLE_ASYNC_IMAGE_LOAD)
struct ContinuePoint
{
	ttstr Storage, Label;
	tjs_uint32 Point = 0;
};

static std::vector<ttstr> ContinuePrefetchNames;
static ttstr ContinuePrefetchDataPath;
static ttstr ContinueSceneStorage, ContinueNextSceneImage;
static ttstr ContinueNextSceneRule;

struct ScenePsbPreparation
{
	enum class Status { Pending, Ready, Rejected };
	ttstr Placed, DataPath;
	SDL_threadID Owner;
	std::unique_ptr<PsbReader> Reader;
	std::atomic<Status> State{Status::Pending};
	SDL_Thread *Worker = nullptr;

	ScenePsbPreparation(ttstr placed, std::unique_ptr<PsbReader> reader)
		: Placed(std::move(placed)), DataPath(TVPDataPath), Owner(SDL_ThreadID()),
		  Reader(std::move(reader)) {}

	~ScenePsbPreparation() { if (Worker) SDL_WaitThread(Worker, nullptr); }

	static int SDLCALL Validate(void *opaque) noexcept
	{
		auto &job = *static_cast<ScenePsbPreparation *>(opaque);
		SDL_SetThreadPriority(SDL_THREAD_PRIORITY_LOW);
		const auto start = SDL_GetTicks();
		Status result = Status::Rejected;
		try {
			KrkrNSPerfScope perf(KrkrNSPerfOp::PsbBuild, job.Reader->SceneByteSize());
			job.Reader->ValidatePreparedScene();
			result = Status::Ready;
		} catch (...) {}
		job.State.store(result, std::memory_order_release);
		KRKRNS_LOG("[scene-psb-prepare] %s validation=%ums bytes=%llu",
			result == Status::Ready ? "ready" : "rejected", unsigned(SDL_GetTicks() - start),
			static_cast<unsigned long long>(job.Reader->SceneByteSize()));
		return 0;
	}
};

static std::mutex ScenePsbMutex;
static std::unique_ptr<ScenePsbPreparation> ScenePsb;

static bool ScenePsbPreparationEnabled()
{
	static const bool enabled = [] {
		FILE *marker = std::fopen(KRKRNS_BASE_A "/psb-continue-prepare.txt", "rb");
		if (!marker) return false;
		std::fclose(marker);
		return true;
	}();
	return enabled;
}

static bool IsPlacedXp3Member(const ttstr &placed)
{
	const auto qualified = placed.AsStdString();
	const auto member = qualified.find(TVPArchiveDelimiter);
	return member != tjs_string::npos &&
		TVPExtractStorageExt(ttstr(qualified.substr(0, member))) == TJS_W(".xp3");
}

static void PrepareScenePsb(const ttstr &placed, std::unique_ptr<PsbReader> reader)
{
	if (!ScenePsbPreparationEnabled() || !::krkr_exact_proof::FactoriesPristine() || !IsPlacedXp3Member(placed))
		return;
	std::lock_guard<std::mutex> lock(ScenePsbMutex);
	if (ScenePsb && ((ScenePsb->Placed == placed && ScenePsb->DataPath == TVPDataPath) ||
		ScenePsb->State.load(std::memory_order_acquire) == ScenePsbPreparation::Status::Pending))
		return;
	const auto start = SDL_GetTicks();
	if (!reader->ReadScenePreparationTables()) return;
	auto job = std::make_unique<ScenePsbPreparation>(placed, std::move(reader));
	KRKRNS_LOG("[scene-psb-prepare] selected tables=%ums bytes=%llu",
		unsigned(SDL_GetTicks() - start), static_cast<unsigned long long>(job->Reader->SceneByteSize()));
	job->Worker = SDL_CreateThread(ScenePsbPreparation::Validate, "scene-psb", job.get());
	if (job->Worker) ScenePsb = std::move(job);
	else KRKRNS_LOG("[scene-psb-prepare] worker unavailable");
}

static std::shared_ptr<PsbReader> OpenPreparedScenePsb(const ttstr &placed, const ByteVector &raw)
{
	std::lock_guard<std::mutex> lock(ScenePsbMutex);
	if (!ScenePsb || ScenePsb->Owner != SDL_ThreadID() ||
		ScenePsb->DataPath != TVPDataPath || ScenePsb->Placed != placed)
		return {};
	const auto status = ScenePsb->State.load(std::memory_order_acquire);
	if (status != ScenePsbPreparation::Status::Ready) {
		KRKRNS_LOG("[scene-psb-prepare] miss %s",
			status == ScenePsbPreparation::Status::Pending ? "pending" : "rejected");
		return {};
	}
	// Re-read with the current archive and extraction filters. The same path
	// can name a replaced archive, so compare the actual member bytes.
	if (!::krkr_exact_proof::FactoriesPristine() || !ScenePsb->Reader->MatchesSceneBytes(raw)) {
		KRKRNS_LOG("[scene-psb-prepare] miss changed source or factories");
		return {};
	}
	try {
		auto result = std::make_shared<PsbReader>(*ScenePsb->Reader, PsbReader::PreparedScene{});
		KRKRNS_LOG("[scene-psb-prepare] hit bytes=%llu", static_cast<unsigned long long>(raw.size()));
		return result;
	} catch (const std::bad_alloc &) {
		return {};
	}
}

static bool IsLocalAssetName(const ttstr &name)
{
	const auto value = name.AsStdString();
	return !value.empty() && value.size() <= 192 &&
		value.find_first_of(TJS_W("/\\>:*\"")) == tjs_string::npos &&
		value != TJS_W(".") && value != TJS_W("..");
}

static ContinuePoint ReadContinuePoint()
{
	if (TVPDataPath.IsEmpty()) return {};
	const ttstr path = TVPDataPath +
		(TVPDataPath[TVPDataPath.GetLen() - 1] == TJS_W('/') ? TJS_W("data_continue.bmp") : TJS_W("/data_continue.bmp"));
	if (!TVPIsExistentStorage(path)) return {};
	tTVPStreamHolder bitmap(path);
	auto *file = bitmap.Get();
	const auto bytes = file->GetSize();
	char signature[2];
	file->ReadBuffer(signature, sizeof(signature));
	if (signature[0] != 'B' || signature[1] != 'M') return {};
	const auto offset = file->ReadI32LE();
	// This KAG layout appends a compressed UTF-16 save record to the BMP.
	if (offset < 54 || offset > 8 * 1024 * 1024 || bytes < static_cast<tjs_uint64>(offset) + 21) return {};
	file->SetPosition(offset);
	unsigned char marker[5];
	file->ReadBuffer(marker, sizeof(marker));
	if (std::memcmp(marker, "\xfe\xfe\x02\xff\xfe", sizeof(marker))) return {};
	const auto packed = file->ReadI64LE();
	const auto unpacked = file->ReadI64LE();
	if (!packed || packed > 128 * 1024 || packed > bytes - offset - 21 ||
		!unpacked || unpacked > 512 * 1024 || unpacked % sizeof(tjs_char)) return {};

	ByteVector compressed(static_cast<size_t>(packed));
	file->ReadBuffer(compressed.data(), static_cast<tjs_uint>(compressed.size()));
	tjs_string text(static_cast<size_t>(unpacked / sizeof(tjs_char)), 0);
	uLongf decoded = static_cast<uLongf>(unpacked);
	if (uncompress(reinterpret_cast<Bytef *>(text.data()), &decoded,
		compressed.data(), static_cast<uLong>(compressed.size())) != Z_OK || decoded != unpacked)
		return {};
	const tjs_string sceneKey = TJS_W("\"scene\" => \"");
	const tjs_string pointKey = TJS_W("\"point\" => ");
	const auto key = text.find(pointKey);
	if (key == tjs_string::npos) return {};
	auto pos = key + pointKey.size();
	const auto pointStart = pos;
	tjs_uint32 point = 0;
	while (pos < text.size() && text[pos] >= TJS_W('0') && text[pos] <= TJS_W('9'))
	{
		if (point > 1000000) return {};
		point = point * 10 + text[pos++] - TJS_W('0');
	}
	if (pos == pointStart) return {};
	const auto adjacent = text.find_first_not_of(TJS_W(" \t\r\n,"), pos);
	if (adjacent == tjs_string::npos || text.compare(adjacent, sceneKey.size(), sceneKey)) return {};
	const auto begin = adjacent + sceneKey.size();
	const auto end = text.find(TJS_W('"'), begin);
	const auto star = text.find(TJS_W('*'), begin);
	if (end == tjs_string::npos || star == tjs_string::npos || star >= end) return {};
	const ttstr storage(text.substr(begin, star - begin));
	if (!IsLocalAssetName(storage) || TVPExtractStorageExt(storage) != TJS_W(".ks")) return {};
	return {storage, ttstr(text.substr(star, end - star)), point};
}

static std::unique_ptr<PsbReader> OpenScenarioIndex(const ttstr &storage, ttstr *selected = nullptr)
{
	if (!IsLocalAssetName(storage) || TVPExtractStorageExt(storage) != TJS_W(".ks")) return {};
	const ttstr name = storage + TJS_W(".scn");
	auto placed = TVPGetPlacedPath(name);
	if (placed.IsEmpty()) placed = TVPGetPlacedPath(TJS_W("scn/") + name);
	if (placed.IsEmpty()) placed = TVPGetPlacedPath(TJS_W("data.xp3>scn/") + name);
	if (placed.IsEmpty()) return {};
	tTVPStreamHolder holder(placed);
	if (holder.Get()->GetSize() > 8 * 1024 * 1024) return {};
	auto reader = std::make_unique<PsbReader>(ReadAll(holder.Get()));
	// Only the active save supplies a selected member. Keep successor
	// speculation and filtered or loose sources on the previous v2 path.
	const bool allowV3Backdrop = selected && !TVPHasXP3ArchiveFilters() && IsPlacedXp3Member(placed);
	if (!reader->ReadScenarioIndex(allowV3Backdrop)) return {};
	if (selected) *selected = placed;
	return reader;
}

using StandText = std::basic_string_view<tjs_char>;

static tjs_string ReadStandText(const ttstr &name)
{
	const auto path = TVPGetPlacedPath(name);
	if (path.IsEmpty()) return {};
	{
		tTVPStreamHolder holder(path);
		if (holder.Get()->GetSize() > 128 * 1024) return {};
	}
	// The game reads these tables with the engine's text reader. Use its
	// encoding detection for Shift-JIS and BOM-less ports as well as UTF-16.
	std::unique_ptr<iTJSTextReadStream> reader(TVPCreateTextStreamForRead(path, TJS_W("")));
	ttstr text;
	if (reader) reader->Read(text, 128 * 1024);
	return text.AsStdString();
}

static unsigned StandNumber(StandText text, unsigned limit)
{
	unsigned number = 0;
	for (const auto ch : text)
	{
		if (ch < TJS_W('0') || ch > TJS_W('9')) return 0;
		number = number * 10 + ch - TJS_W('0');
		if (number > limit) return 0;
	}
	return number;
}

static StandText TakeStandField(StandText &text, tjs_char delimiter)
{
	const auto end = text.find(delimiter);
	const auto field = text.substr(0, end);
	text.remove_prefix(end == StandText::npos ? text.size() : end + 1);
	return field;
}

static ttstr StandPoseBase(StandText definition, unsigned pose)
{
	const StandText field = TJS_W("filename");
	size_t from = 0;
	while (pose)
	{
		const auto match = definition.find(field, from);
		if (match == StandText::npos) return {};
		from = match + field.size();
		const auto colon = definition.find_first_not_of(TJS_W(" \t"), from);
		if (colon == StandText::npos || definition[colon] != TJS_W(':')) continue;
		const auto quote = definition.find_first_not_of(TJS_W(" \t"), colon + 1);
		if (quote == StandText::npos || (definition[quote] != TJS_W('\'') &&
			definition[quote] != TJS_W('"'))) continue;
		const auto end = definition.find(definition[quote], quote + 1);
		if (end == StandText::npos) return {};
		if (--pose == 0) return ttstr(tjs_string(definition.substr(quote + 1, end - quote - 1)));
		from = end + 1;
	}
	return {};
}

struct StandBody
{
	ttstr Stem;
	tjs_uint64 Bytes = 0;
};

static StandBody ReadStandBody(const ttstr &base, StandText part)
{
	const auto layers = ReadStandText(base + TJS_W(".txt"));
	StandText rows(layers);
	if (TakeStandField(rows, TJS_W('\t')) != TJS_W("#layer_type")) return {};
	TakeStandField(rows, TJS_W('\n'));
	StandBody body;
	for (; !rows.empty();)
	{
		auto row = TakeStandField(rows, TJS_W('\n'));
		if (TakeStandField(row, TJS_W('\t')) != TJS_W("0") ||
			TakeStandField(row, TJS_W('\t')) != part) continue;
		TakeStandField(row, TJS_W('\t')); // left
		TakeStandField(row, TJS_W('\t')); // top
		const auto width = StandNumber(TakeStandField(row, TJS_W('\t')), 8192);
		const auto height = StandNumber(TakeStandField(row, TJS_W('\t')), 8192);
		for (int i = 0; i < 3; ++i) TakeStandField(row, TJS_W('\t')); // type, opacity, visibility
		const auto id = TakeStandField(row, TJS_W('\t'));
		const auto group = TakeStandField(row, TJS_W('\t'));
		if (!group.empty() || !StandNumber(id, 1000000)) continue;
		const auto bytes = tjs_uint64(width) * height * 4;
		if (!body.Stem.IsEmpty()) return {}; // Ambiguous root layer.
		if (bytes >= 4 * 1024 * 1024)
			body = {base + TJS_W("_") + ttstr(tjs_string(id)), bytes};
	}
	return body;
}

static std::array<StandBody, 2> ResolveStandBodies(const SavedStandImage &image)
{
	const auto pose = StandNumber(image.Pose.AsStdString(), 16);
	if (!pose || !IsLocalAssetName(image.File) || !IsLocalAssetName(image.Dress)) return {};

	// Recognize literal filename fields in the stand definitions.
	// Preload a hint only. The script still interprets the entire definition.
	const auto base = StandPoseBase(ReadStandText(image.File), pose);
	if (!IsLocalAssetName(base) || !TVPExtractStorageExt(base).IsEmpty()) return {};

	auto outfits = ReadStandText(base + TJS_W(".sinfo"));
	if (outfits.empty()) outfits = ReadStandText(base + TJS_W("_info.txt"));
	const auto dress = image.Dress.AsStdString();
	StandText part;
	for (StandText rows(outfits); !rows.empty();)
	{
		auto row = TakeStandField(rows, TJS_W('\n'));
		if (!row.empty() && row.back() == TJS_W('\r')) row.remove_suffix(1);
		if (TakeStandField(row, TJS_W('\t')) == TJS_W("dress") &&
			TakeStandField(row, TJS_W('\t')) == dress &&
			TakeStandField(row, TJS_W('\t')) == TJS_W("diff") &&
			TakeStandField(row, TJS_W('\t')) == TJS_W("1"))
		{
			part = row;
			break;
		}
	}
	if (part.empty() || part.find_first_of(TJS_W("/\\\t")) != StandText::npos) return {};

	// Some ports load a reduced copy before restoring the full-size pose.
	// Take both names and their sizes from the corresponding layer tables.
	return {ReadStandBody(base, part), ReadStandBody(base + TJS_W("_0"), part)};
}

static bool AddWarmImage(std::vector<ttstr> &images, const ttstr &stem, const tjs_char *ext,
	bool requireArchive = false)
{
	if (!IsLocalAssetName(stem) || !TVPExtractStorageExt(stem).IsEmpty()) return false;
	const ttstr name = TVPNormalizeStorageName(stem + ext);
	const ttstr base = TVPNormalizeStorageName(stem);
	ttstr placed;
	tTVPGraphicHandlerType *handler = nullptr;
	if (TVPResolveGraphicForAsyncTouch(name, placed, handler) &&
		(!requireArchive || (!handler->IsPlugin && IsPlacedXp3Member(TVPGetPlacedPath(placed)))) &&
		!TVPResolveGraphicForAsyncTouch(base + TJS_W("_m"), placed, handler) &&
		!TVPResolveGraphicForAsyncTouch(base + TJS_W("_p"), placed, handler) &&
		std::find(images.begin(), images.end(), name) == images.end())
	{
		images.push_back(name);
		return true;
	}
	return false;
}
#endif
} // namespace

#if defined(__SWITCH__) && defined(KRKRSDL2_ENABLE_ASYNC_IMAGE_LOAD)
void TVPWarmKAGContinueImages()
{
	ContinuePrefetchNames.clear();
	ContinueNextSceneImage = ttstr();
	ContinueNextSceneRule = ttstr();
	if (!Application || !Application->GetAsyncImageLoader() ||
		TVPGetGraphicCacheLimit() < 64ULL * 1024 * 1024) return;
	try
	{
		ContinuePrefetchDataPath = TVPDataPath;
		std::vector<ttstr> images;
		std::vector<ttstr> rules;
		AddWarmImage(rules, TJS_W("systrans_rule"), TJS_W(""));
		AddWarmImage(rules, TJS_W("systrans_rev"), TJS_W(""));
		TVPTouchImages(rules, 0, 0, glmGrayscale);
		ContinuePrefetchNames = std::move(rules);
		AddWarmImage(images, TJS_W("option__pack"), TJS_W(""));
		AddWarmImage(images, TJS_W("option_0simple__pack"), TJS_W(""));
		TVPTouchImages(images, 0, 0);
		ContinuePrefetchNames.insert(ContinuePrefetchNames.end(), images.begin(), images.end());
		images.clear();

		const auto saved = ReadContinuePoint();
		if (saved.Storage.IsEmpty())
		{
			if (krkrsdl2_perf_enabled()) KRKRNS_LOG_DEFERRED("[scene-prefetch] no supported continue record");
			return;
		}
		ttstr placedScene;
		auto current = OpenScenarioIndex(saved.Storage, &placedScene);
		if (!current)
		{
			if (krkrsdl2_perf_enabled()) KRKRNS_LOG_DEFERRED("[scene-prefetch] scenario unavailable");
			return;
		}
		if (current->Version() == 3)
		{
			// A v3 index is only used to enqueue the saved backdrop. No
			// successor prediction, stand lookup or prepared PSB publication.
			const auto savedImages = current->ReadSavedSceneImages(saved.Label, saved.Point);
			const bool queued = AddWarmImage(images, savedImages.Stage, TJS_W(".png"), /*requireArchive=*/true);
			if (krkrsdl2_perf_enabled())
				KRKRNS_LOG_DEFERRED("[scene-prefetch] v3 point=%u backdrop=%d", saved.Point, int(queued));
			if (queued)
			{
				TVPTouchImages(images, 0, 0);
				ContinuePrefetchNames.push_back(images.front());
			}
			return;
		}
		if (saved.Point == 339 &&
			saved.Storage == TJS_W("003\u30fb\u5deb\u5973\u306e\u79d8\u5bc6ver1.11.ks") &&
			saved.Label == TJS_W("*com_part_3:2"))
			TVPPrepareBgm27Segment();
		ContinueSceneStorage = saved.Storage;
		ttstr next, target;
		if (current->ScenarioSuccessor(saved.Storage, saved.Label, next, target))
			if (auto successor = OpenScenarioIndex(next))
				if (AddWarmImage(images, successor->OpeningStageImage(next, target, ContinueNextSceneRule), TJS_W(".png")))
					ContinueNextSceneImage = images.back();
		AddWarmImage(images, TJS_W("option__bg0"), TJS_W(""));
		const auto sceneImages = current->ReadSavedSceneImages(saved.Label, saved.Point);
		const auto savedFirst = images.size();
		AddWarmImage(images, sceneImages.Stage, TJS_W(".png"));
		// Prioritize the current save over the speculative next backdrop on
		// an LRU trim. Leave room for the current and settings backgrounds.
		tjs_uint64 standBudget = 46ULL * 1024 * 1024;
		unsigned stands = 0;
		for (const auto &stand : sceneImages.Stands)
		{
			std::array<StandBody, 2> bodies;
			try { bodies = ResolveStandBodies(stand); }
			catch (...) { continue; }
			bool queued = false;
			for (const auto &body : bodies)
			{
				if (body.Bytes <= standBudget && AddWarmImage(images, body.Stem, TJS_W("")))
				{
					standBudget -= body.Bytes;
					queued = true;
				}
			}
			if (queued && ++stands == 3) break;
		}
		// The KAG replay still opens and restores its own scenario. These are
		// ordinary image cache entries and can be discarded at any time.
		if (krkrsdl2_perf_enabled()) KRKRNS_LOG_DEFERRED("[scene-prefetch] attempted images=%u stands=%u",
			static_cast<unsigned>(images.size()), stands);
		TVPTouchImages(images, 0, 0);
		if (stands)
			ContinuePrefetchNames.insert(ContinuePrefetchNames.end(), images.begin() + savedFirst, images.end());
		PrepareScenePsb(placedScene, std::move(current));
	}
	catch (...)
	{
		// Speculative reads must never affect title startup or save loading.
	}
}

void TVPPreferKAGContinueImages()
{
	if (!ContinuePrefetchNames.empty() && ContinuePrefetchDataPath == TVPDataPath)
		TVPPrioritizeGraphicPrefetchOnCompact(std::move(ContinuePrefetchNames));
	ContinuePrefetchNames.clear();
}

void TVPWarmKAGNextSceneImage(const ttstr &current)
{
	if (ContinueNextSceneImage.IsEmpty() || ContinuePrefetchDataPath != TVPDataPath ||
		!Application || !Application->GetAsyncImageLoader() || !TVPGetGraphicCacheLimit()) return;
	try
	{
		const auto name = TVPExtractStorageName(current);
		if (name != ContinueSceneStorage && name != ContinueSceneStorage + TJS_W(".scn"))
		{
			if (krkrsdl2_perf_enabled())
				KRKRNS_LOG_DEFERRED("[scene-prefetch] next request ignored current=%s expected=%s",
					name.AsNarrowStdString().c_str(), ContinueSceneStorage.AsNarrowStdString().c_str());
			return;
		}
		std::vector<ttstr> images{ContinueNextSceneImage};
		ContinueNextSceneImage = ttstr();
		if (krkrsdl2_perf_enabled()) KRKRNS_LOG_DEFERRED("[scene-prefetch] next request accepted");
		AddWarmImage(images, TJS_W("\u753b\u9762_\u9ed2"), TJS_W(".png"));
		AddWarmImage(images, TJS_W("window__pack"), TJS_W(""));
		TVPTouchImages(images, 0, 0);
		std::vector<ttstr> rules;
		AddWarmImage(rules, ContinueNextSceneRule, TJS_W(""));
		ContinueNextSceneRule = ttstr();
		TVPTouchImages(rules, 0, 0, glmGrayscale);
		images.insert(images.end(), rules.begin(), rules.end());
		TVPPrioritizeGraphicPrefetchOnCompact(std::move(images));
	}
	catch (...)
	{
		// The original scene replay is independent of speculative reads.
	}
}
#endif

#include "proof_registry.inc"

tTJSNI_PSBFile::tTJSNI_PSBFile() : Root(nullptr) { EnsurePsbMedia(); }

tTJSNI_PSBFile::~tTJSNI_PSBFile() { Invalidate(); }

tjs_error TJS_INTF_METHOD tTJSNI_PSBFile::Construct(tjs_int numparams,
	tTJSVariant **param, iTJSDispatch2 *)
{
	if (numparams > 0 && param[0]->Type() != tvtVoid)
	{
		if (param[0]->Type() != tvtString) return TJS_E_INVALIDPARAM;
		Load(ttstr(*param[0]));
	}
	return TJS_S_OK;
}

void TJS_INTF_METHOD tTJSNI_PSBFile::Invalidate()
{
	if (Root)
	{
		KrkrNSPerfScope perfRelease(KrkrNSPerfOp::PsbRelease);
		KrkrNSVMProfNativeScope profile("psb-root-release");
		Root->Release();
		Root = nullptr;
	}
}

bool tTJSNI_PSBFile::Load(const ttstr &storage)
{
	KrkrNSSlowOperation slow("psb-load", &storage);
	try
	{
		// Preserve phase logs while optional scopes separate nested I/O and
		// table/object work from the enclosing load and parse measurements.
		const ttstr placed = TVPGetPlacedPath(storage);
		if (placed.IsEmpty()) throw std::runtime_error("PSB storage was not found");
		const Uint32 t1 = SDL_GetTicks();
		KrkrNSPerfScope perfRead(KrkrNSPerfOp::PsbRead);
		std::unique_ptr<tTJSBinaryStream> stream(TVPCreateStream(placed, TJS_BS_READ));
		std::vector<tjs_uint8> raw = ReadAll(stream.get());
		perfRead.Bytes(raw.size());
		perfRead.Finish();
		const Uint32 t2 = SDL_GetTicks();
		const bool unsafeSynthetic = storage == TJS_W("names.psb");
		std::shared_ptr<PsbReader> readerOwner;
#if defined(__SWITCH__) && defined(KRKRSDL2_ENABLE_ASYNC_IMAGE_LOAD)
		if (!unsafeSynthetic && ScenePsbPreparationEnabled())
			readerOwner = OpenPreparedScenePsb(placed, raw);
#endif
		KrkrNSPerfScope perfExpand(KrkrNSPerfOp::PsbExpand);
		std::vector<tjs_uint8> expanded;
		if (!readerOwner) expanded = ExpandMdf(std::move(raw));
		const size_t expandedBytes = readerOwner ? raw.size() : expanded.size();
		if (readerOwner) ByteVector().swap(raw);
		perfExpand.Finish();
		const Uint32 t3 = SDL_GetTicks();
		KrkrNSPerfScope perfParse(KrkrNSPerfOp::PsbParse, expandedBytes);
		// The reader and committed resource streams share ownership of these
		// bytes, so neither the input nor the expanded buffer needs a copy.
		if (!readerOwner)
			readerOwner = std::make_shared<PsbReader>(std::move(expanded), unsafeSynthetic);
		PsbReader &reader = *readerOwner;
		ParsedValue root = reader.Parse();
		perfParse.Finish();
		if (root.Value.Type() != tvtObject) throw std::runtime_error("PSB root is not a dictionary");
		const Uint32 t4 = SDL_GetTicks();

		iTJSDispatch2 *newRoot = root.Value.AsObjectNoAddRef();
		// The script may use an extension-less auto-path lookup.  psb:// URLs,
		// however, are keyed by the placed container name (common.pimg, etc.).
		const ttstr container = TVPExtractStorageName(placed);
		KrkrNSPerfScope perfCommit(KrkrNSPerfOp::PsbCommit);
		PsbMedia->Commit(container, reader.NamedResources());
		perfCommit.Finish();
		const Uint32 t5 = SDL_GetTicks();
		// No file name here on purpose: AsNarrowStdString() THROWS on a path the
		// active code page cannot represent, and game directories are routinely
		// CJK ("【KRKR】LimeLight_lj").  Naming the file in a diagnostic line cost
		// a title its boot once; the numbers are what matter.
		KRKRNS_LOG("[psb] phases read=%ums mdf=%ums parse=%ums commit=%ums",
			(unsigned)(t2 - t1), (unsigned)(t3 - t2),
			(unsigned)(t4 - t3), (unsigned)(t5 - t4));
		if (reader.Profiling)
		{
			KRKRNS_LOG("[psb] parsed values=%llu arrays=%llu array-elems=%llu dicts=%llu dict-members=%llu bytes=%llu",
				static_cast<unsigned long long>(reader.StatValues),
				static_cast<unsigned long long>(reader.StatArrays),
				static_cast<unsigned long long>(reader.StatArrayElements),
				static_cast<unsigned long long>(reader.StatDicts),
				static_cast<unsigned long long>(reader.StatDictMembers),
				static_cast<unsigned long long>(expandedBytes));
			// Attribution inside Parse: container creation, hash reservation and
			// member insertion are the only work besides reading tags.
			const double freq = static_cast<double>(SDL_GetPerformanceFrequency());
			KRKRNS_LOG("[psb] build create-dict=%.1fms rebuild-hash=%.1fms set-member=%.1fms "
				"create-array=%.1fms set-element=%.1fms",
				reader.TicksCreateDict * 1000.0 / freq,
				reader.TicksRebuildHash * 1000.0 / freq,
				reader.TicksSetMember * 1000.0 / freq,
				reader.TicksCreateArray * 1000.0 / freq,
				reader.TicksSetElement * 1000.0 / freq);
			KRKRNS_LOG("[psb] leaves scalars=%llu (%.1fms) strings=%llu (%.1fms)",
				static_cast<unsigned long long>(reader.StatScalars),
				reader.TicksScalars * 1000.0 / freq,
				static_cast<unsigned long long>(reader.StatStrings),
				reader.TicksStrings * 1000.0 / freq);
			KRKRNS_LOG("[psb] tree entry-tables=%.1fms child-inclusive=%.1fms",
				reader.TicksEntryTables * 1000.0 / freq,
				reader.TicksDispatch * 1000.0 / freq);
#ifdef __SWITCH__
			const auto pool = krkrns::SymbolAllocator<
				sizeof(tTJSCustomObject::tTJSSymbolData),
				alignof(tTJSCustomObject::tTJSSymbolData)>::GetRuntimeStatistics();
			KRKRNS_LOG("[psb-pool] pages=%llu peak-pages=%llu standalone-live=%llu standalone-total=%llu",
				static_cast<unsigned long long>(pool.pages),
				static_cast<unsigned long long>(pool.peakPages),
				static_cast<unsigned long long>(pool.standaloneLive),
				static_cast<unsigned long long>(pool.standaloneTotal));
			const auto arrays = krkrns::SymbolArrayAllocator::GetRuntimeStatistics();
			// Independent pool high-water marks are summed; this is not a
			// simultaneous memory peak. Large/global arrays are not included.
			KRKRNS_LOG("[psb-array-pool] pages=%llu peak-pages-sum=%llu standalone-live=%llu standalone-total=%llu",
				static_cast<unsigned long long>(arrays.pages),
				static_cast<unsigned long long>(arrays.peakPagesSum),
				static_cast<unsigned long long>(arrays.standaloneLive),
				static_cast<unsigned long long>(arrays.standaloneTotal));
#endif
		}
		newRoot->AddRef();
		Invalidate();
		Root = newRoot;
		// Same reason as above: no names.  This line used to convert both paths
		// with AsNarrowStdString() on the SUCCESS path, so a PSB file under a CJK
		// game directory threw after its resources were already committed -- the
		// load reported failure while half its work had been done.
		KRKRNS_LOG("[psb] loaded version=%u named-resources=%u",
			static_cast<unsigned>(reader.Version()),
			static_cast<unsigned>(reader.ResourceCount()));
		return true;
	}
	catch (const std::exception &exception)
	{
		KRKRNS_LOG("[psb] load failed %s: %s", storage.AsStdString().c_str(), exception.what());
		return false;
	}
	catch (...)
	{
		KRKRNS_LOG("[psb] load failed %s: unknown exception", storage.AsStdString().c_str());
		return false;
	}
}

tjs_uint32 tTJSNC_PSBFile::ClassID = static_cast<tjs_uint32>(-1);

tTJSNC_PSBFile::tTJSNC_PSBFile() : inherited(TJS_W("PSBFile"))
{
	EnsurePsbMedia();
	TJS_BEGIN_NATIVE_MEMBERS(PSBFile)
	TJS_DECL_EMPTY_FINALIZE_METHOD

	TJS_BEGIN_NATIVE_CONSTRUCTOR_DECL(_this, tTJSNI_PSBFile, PSBFile)
	{
		return TJS_S_OK;
	}
	TJS_END_NATIVE_CONSTRUCTOR_DECL(PSBFile)

	TJS_BEGIN_NATIVE_METHOD_DECL(load)
	{
		TJS_GET_NATIVE_INSTANCE(_this, tTJSNI_PSBFile);
		if (numparams < 1) return TJS_E_BADPARAMCOUNT;
		if (param[0]->Type() != tvtString) return TJS_E_INVALIDPARAM;
		const bool loaded = _this->Load(ttstr(*param[0]));
		if (result) *result = loaded;
		return TJS_S_OK;
	}
	TJS_END_NATIVE_METHOD_DECL(load)

	TJS_BEGIN_NATIVE_PROP_DECL(root)
	{
		TJS_BEGIN_NATIVE_PROP_GETTER
		{
			TJS_GET_NATIVE_INSTANCE(_this, tTJSNI_PSBFile);
			if (_this->GetRoot()) *result = tTJSVariant(_this->GetRoot(), _this->GetRoot());
			else result->Clear();
			return TJS_S_OK;
		}
		TJS_END_NATIVE_PROP_GETTER
		TJS_DENY_NATIVE_PROP_SETTER
	}
	TJS_END_NATIVE_PROP_DECL(root)

	TJS_END_NATIVE_MEMBERS
}

tTJSNativeInstance *tTJSNC_PSBFile::CreateNativeInstance()
{
	return new tTJSNI_PSBFile();
}

tTJSNativeClass *TVPCreateNativeClass_PSBFile()
{
	return new tTJSNC_PSBFile();
}

// Stop validation before the application shuts down its thread and log support.
void krkrsdl2_psb_stop_preparation()
{
#if defined(__SWITCH__) && defined(KRKRSDL2_ENABLE_ASYNC_IMAGE_LOAD)
	std::lock_guard<std::mutex> lock(ScenePsbMutex);
	ScenePsb.reset();
#endif
}

// KRKR-ns: exported to SDLApplication.cpp's end-of-session cleanup.
void krkrsdl2_psb_clear_resources()
{
	krkrsdl2_psb_stop_preparation();
	if (PsbMedia) PsbMedia->Clear();
}
