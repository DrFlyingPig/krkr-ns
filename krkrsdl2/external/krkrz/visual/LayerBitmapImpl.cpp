//---------------------------------------------------------------------------
/*
	TVP2 ( T Visual Presenter 2 )  A script authoring tool
	Copyright (C) 2000 W.Dee <dee@kikyou.info> and contributors

	See details of license at "license.txt"
*/
//---------------------------------------------------------------------------
// Base Layer Bitmap implementation
//---------------------------------------------------------------------------
#define _USE_MATH_DEFINES
#include "tjsCommHead.h"
#include "GLCompositeBridge.h"
#include "KrkrNSPerf.h"
#ifdef __SWITCH__
#include "KrkrNSBitmapProbe.h"
#endif
#ifdef __SWITCH__
#include "SDLBitmapCompositor.h"
#include <atomic>
#endif

#include <memory>
#include <stdlib.h>
#include <math.h>

#include "LayerBitmapIntf.h"
#include "LayerBitmapImpl.h"
#include "MsgIntf.h"
#include "ComplexRect.h"
#include "tvpgl.h"
#include "tjsHashSearch.h"
#include "EventIntf.h"
#include "SysInitImpl.h"
#include "StorageIntf.h"
#include "DebugIntf.h"
#ifdef _WIN32
#endif
#if defined(_WIN32) && !defined(TVP_COMPILING_KRKRSDL2)
#include "WindowFormUnit.h"
#endif
#include "UtilStreams.h"

//#include "FontSelectFormUnit.h"

#include "StringUtil.h"
#include "CharacterData.h"
#include "PrerenderedFont.h"
#include "FontSystem.h"
#include "FreeType.h"
#include "FreeTypeFontRasterizer.h"
#ifdef _WIN32
#endif
#if defined(_WIN32) && !defined(TVP_COMPILING_KRKRSDL2)
#include "TVPSysFont.h"
#include "GDIFontRasterizer.h"
#endif
#include "BitmapBitsAlloc.h"

#ifdef __ANDROID__
#include "VirtualKey.h"
#endif

//---------------------------------------------------------------------------
// prototypes
//---------------------------------------------------------------------------
void TVPClearFontCache();
//---------------------------------------------------------------------------


//---------------------------------------------------------------------------
// default FONT retrieve function
//---------------------------------------------------------------------------
FontSystem* TVPFontSystem = NULL;
static tjs_int TVPGlobalFontStateMagic = 0;
	// this is for checking global font status' change


enum {
	FONT_RASTER_FREE_TYPE,
#ifdef _WIN32
	FONT_RASTER_GDI,
#endif
	FONT_RASTER_EOT
};
static FontRasterizer* TVPFontRasterizers[FONT_RASTER_EOT];
static bool TVPFontRasterizersInit = false;
static tjs_int TVPCurrentFontRasterizers = FONT_RASTER_FREE_TYPE;

void TVPInializeFontRasterizers() {
	if( TVPFontRasterizersInit == false ) {
		TVPFontRasterizers[FONT_RASTER_FREE_TYPE] = new FreeTypeFontRasterizer();
#ifdef _WIN32
#endif
#if defined(_WIN32) && !defined(TVP_COMPILING_KRKRSDL2)
		TVPFontRasterizers[FONT_RASTER_GDI] = new GDIFontRasterizer();
#endif

		TVPFontSystem = new FontSystem();
		TVPFontRasterizersInit = true;
	}
}
void TVPUninitializeFontRasterizers() {
	for( tjs_int i = 0; i < FONT_RASTER_EOT; i++ ) {
		if( TVPFontRasterizers[i] ) {
			TVPFontRasterizers[i]->Release();
			TVPFontRasterizers[i] = NULL;
		}
	}
	if( TVPFontSystem ) {
		delete TVPFontSystem;
		TVPFontSystem = NULL;
	}
	TVPFontRasterizersInit = false;
}
static tTVPAtExit
	TVPUninitializeFontRaster(TVP_ATEXIT_PRI_RELEASE, TVPUninitializeFontRasterizers);

void TVPSetFontRasterizer( tjs_int index ) {
	if( TVPCurrentFontRasterizers != index && index >= 0 && index < FONT_RASTER_EOT ) {
		TVPCurrentFontRasterizers = index;
		TVPClearFontCache(); // ラスタライザが切り替わる時、キャッシュはクリアしてしまう
		TVPGlobalFontStateMagic++; // ApplyFont が走るようにする
	}
}
tjs_int TVPGetFontRasterizer() {
	return TVPCurrentFontRasterizers;
}
FontRasterizer* GetCurrentRasterizer() {
	return TVPFontRasterizers[TVPCurrentFontRasterizers];
}

//---------------------------------------------------------------------------
#define TVP_CH_MAX_CACHE_COUNT 1300
#define TVP_CH_MAX_CACHE_COUNT_LOW 100
#define TVP_CH_MAX_CACHE_HASH_SIZE 512
//---------------------------------------------------------------------------





//---------------------------------------------------------------------------
// Pre-rendered font management
//---------------------------------------------------------------------------
tTJSHashTable<ttstr, tTVPPrerenderedFont *> TVPPrerenderedFonts;



//---------------------------------------------------------------------------
// tTVPPrerenderedFontMap
//---------------------------------------------------------------------------
struct tTVPPrerenderedFontMap
{
	tTVPFont Font; // mapped font
	tTVPPrerenderedFont * Object; // prerendered font object
};
static std::vector<tTVPPrerenderedFontMap> TVPPrerenderedFontMapVector;
//---------------------------------------------------------------------------
void TVPMapPrerenderedFont(const tTVPFont & font, const ttstr & storage)
{
	// map specified font to specified prerendered font
	ttstr fn = TVPSearchPlacedPath(storage);

	// search or retrieve specified storage
	tTVPPrerenderedFont * object;

	tTVPPrerenderedFont ** found = TVPPrerenderedFonts.Find(fn);
	if(!found)
	{
		// not yet exist; create
		object = new tTVPPrerenderedFont(fn);
	}
	else
	{
		// already exist
		object = *found;
		object->AddRef();
	}

	// search existing mapped font
	std::vector<tTVPPrerenderedFontMap>::iterator i;
	for(i = TVPPrerenderedFontMapVector.begin();
		i !=TVPPrerenderedFontMapVector.end(); i++)
	{
		if(i->Font == font)
		{
			// found font
			// replace existing
			i->Object->Release();
			i->Object = object;
			break;
		}
	}
	if(i == TVPPrerenderedFontMapVector.end())
	{
		// not found
		tTVPPrerenderedFontMap map;
		map.Font = font;
		map.Object = object;
		TVPPrerenderedFontMapVector.push_back(map); // add
	}

	TVPGlobalFontStateMagic ++; // increase magic number

	TVPClearFontCache(); // clear font cache
}
//---------------------------------------------------------------------------
void TVPUnmapPrerenderedFont(const tTVPFont & font)
{
	// unmap specified font
	std::vector<tTVPPrerenderedFontMap>::iterator i;
	for(i = TVPPrerenderedFontMapVector.begin();
		i !=TVPPrerenderedFontMapVector.end(); i++)
	{
		if(i->Font == font)
		{
			// found font
			// replace existing
			i->Object->Release();
			TVPPrerenderedFontMapVector.erase(i);
			TVPGlobalFontStateMagic ++; // increase magic number
			TVPClearFontCache();
			return;
		}
	}
}
//---------------------------------------------------------------------------
static void TVPUnmapAllPrerenderedFonts()
{
	// unmap all prerendered fonts
	std::vector<tTVPPrerenderedFontMap>::iterator i;
	for(i = TVPPrerenderedFontMapVector.begin();
		i !=TVPPrerenderedFontMapVector.end(); i++)
	{
		i->Object->Release();
	}
	TVPPrerenderedFontMapVector.clear();
	TVPGlobalFontStateMagic ++; // increase magic number
}
//---------------------------------------------------------------------------
static tTVPAtExit TVPUnmapAllPrerenderedFontsAtExit
	(TVP_ATEXIT_PRI_PREPARE, TVPUnmapAllPrerenderedFonts);
//---------------------------------------------------------------------------
static tTVPPrerenderedFont * TVPGetPrerenderedMappedFont(const tTVPFont &font)
{
	// search mapped prerendered font
	std::vector<tTVPPrerenderedFontMap>::iterator i;
	for(i = TVPPrerenderedFontMapVector.begin();
		i !=TVPPrerenderedFontMapVector.end(); i++)
	{
		if(i->Font == font)
		{
			// found font
			// replace existing
			i->Object->AddRef();

			// note that the object is AddRefed
			return i->Object;
		}
	}
	return NULL;
}
//---------------------------------------------------------------------------


//---------------------------------------------------------------------------
typedef tTJSRefHolder<tTVPCharacterData> tTVPCharacterDataHolder;

typedef
tTJSHashCache<tTVPFontAndCharacterData, tTVPCharacterDataHolder,
	tTVPFontHashFunc, TVP_CH_MAX_CACHE_HASH_SIZE> tTVPFontCache;
tTVPFontCache TVPFontCache(TVP_CH_MAX_CACHE_COUNT);
//---------------------------------------------------------------------------
void TVPSetFontCacheForLowMem()
{
	// set character cache limit
	TVPFontCache.SetMaxCount(TVP_CH_MAX_CACHE_COUNT_LOW);
}
#ifdef __SWITCH__
tjs_uint TVPGetFontCacheLimit() { return TVPFontCache.GetMaxCount(); }
void TVPSetFontCacheLimit(tjs_uint limit) { TVPFontCache.SetMaxCount(limit); }
#endif
//---------------------------------------------------------------------------
void TVPClearFontCache()
{
	TVPFontCache.Clear();
}
//---------------------------------------------------------------------------
void TVPResetFontRasterizersForEngineRestart()
{
	// Both the glyph cache and FreeTypeFontRasterizer are process globals.
	// A rebuilt script/application session must not retain a Face or LastBitmap
	// belonging to the title that just closed.
	TVPClearFontCache();
	TVPUninitializeFontRasterizers();
	TVPCurrentFontRasterizers = FONT_RASTER_FREE_TYPE;
	TVPGlobalFontStateMagic++;
}
//---------------------------------------------------------------------------
struct tTVPClearFontCacheCallback : public tTVPCompactEventCallbackIntf
{
	virtual void TJS_INTF_METHOD OnCompact(tjs_int level)
	{
		if(level >= TVP_COMPACT_LEVEL_MINIMIZE)
		{
			// clear the font cache on application minimize
			TVPClearFontCache();
		}
	}
} static TVPClearFontCacheCallback;
static bool TVPClearFontCacheCallbackInit = false;
//---------------------------------------------------------------------------
static tTVPCharacterData * TVPGetCharacter(const tTVPFontAndCharacterData & font,
	tTVPNativeBaseBitmap *bmp, tTVPPrerenderedFont *pfont, tjs_int aofsx, tjs_int aofsy)
{
	// returns specified character data.
	// draw a character if needed.

	// compact interface initialization
	if(!TVPClearFontCacheCallbackInit)
	{
		TVPAddCompactEventHook(&TVPClearFontCacheCallback);
		TVPClearFontCacheCallbackInit = true;
	}

	// make hash and search over cache
	tjs_uint32 hash = tTVPFontCache::MakeHash(font);

	tTVPCharacterDataHolder * ptr = TVPFontCache.FindAndTouchWithHash(font, hash);
	if(ptr)
	{
		// found in the cache
		return ptr->GetObject();
	}

	// not found in the cache

	// look prerendered font
	const tTVPPrerenderedCharacterItem *pitem = NULL;
	if(pfont)
		pitem = pfont->Find(font.Character);

	if(pitem)
	{
		// prerendered font
		tTVPCharacterData *data = new tTVPCharacterData();
		data->BlackBoxX = pitem->Width;
		data->BlackBoxY = pitem->Height;
		data->Metrics.CellIncX = pitem->IncX;
		data->Metrics.CellIncY = pitem->IncY;
		data->OriginX = pitem->OriginX + aofsx;
		data->OriginY = -pitem->OriginY + aofsy;

		data->Antialiased = font.Antialiased;

		data->FullColored = false;

		data->Blured = font.Blured;
		data->BlurWidth = font.BlurWidth;
		data->BlurLevel = font.BlurLevel;

		try
		{
			if(data->BlackBoxX && data->BlackBoxY)
			{
				// render
				tjs_int newpitch =  data->CalcAlignSize( pitem->Width );
				data->Pitch = newpitch;

				data->Alloc(newpitch * data->BlackBoxY);

				pfont->Retrieve(pitem, data->GetData(), newpitch);

				// apply blur
				if(font.Blured) data->Blur(); // nasty ...

				// add to hash table
				tTVPCharacterDataHolder holder(data);
				TVPFontCache.AddWithHash(font, hash, holder);
			}
		}
		catch(...)
		{
			data->Release();
			throw;
		}

		return data;
	}
	else
	{
		// render font
		tTVPCharacterData *data = GetCurrentRasterizer()->GetBitmap( font, aofsx, aofsy );

		// add to hash table
		tTVPCharacterDataHolder holder(data);
		TVPFontCache.AddWithHash(font, hash, holder);
		return data;
	}
}
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// tTVPBitmap : internal bitmap object
//---------------------------------------------------------------------------
/*
	important:
	Note that each lines must be started at tjs_uint32 ( 4bytes ) aligned address.
	This is the default Windows bitmap allocate behavior.
*/
tTVPBitmap::tTVPBitmap(tjs_uint width, tjs_uint height, tjs_uint bpp, bool unpadding)
{
	// tTVPBitmap constructor
#ifdef _WIN32
#endif
#if defined(_WIN32) && !defined(TVP_COMPILING_KRKRSDL2)
	TVPInitWindowOptions(); // ensure window/bitmap usage options are initialized
#endif
	RefCount = 1;

	Allocate(width, height, bpp, unpadding); // allocate initial bitmap
}
//---------------------------------------------------------------------------
tTVPBitmap::tTVPBitmap(tjs_uint width, tjs_uint height, tjs_uint bpp, void* bits)
{
	// tTVPBitmap constructor
#ifdef _WIN32
#endif
#if defined(_WIN32) && !defined(TVP_COMPILING_KRKRSDL2)
	TVPInitWindowOptions(); // ensure window/bitmap usage options are initialized
#endif
	RefCount = 1;

	BitmapInfo = new BitmapInfomation( width, height, bpp );
	Width = width;
	Height = height;
	PitchBytes = BitmapInfo->GetPitchBytes();
	PitchStep = -PitchBytes;

	// set bitmap bits
	try
	{
		Bits = bits;
		if( bpp == 8 ) {
			Palette = new tjs_uint[DEFAULT_PALETTE_COUNT];
			ActualPalCount = 0;
		} else {
			Palette = NULL;
			ActualPalCount = 0;
		}
	}
	catch(...)
	{
		delete BitmapInfo;
		BitmapInfo = NULL;
		throw;
	}
#ifdef __SWITCH__
	ResetGPUStorageIdentity();
#endif
}
//---------------------------------------------------------------------------
tTVPBitmap::~tTVPBitmap()
{
#ifdef __SWITCH__
	if (ExternalViewRevision) ExternalViewRevision->alive.store(false, std::memory_order_release);
	ExternalAuthority.Discard(); // this storage is being destroyed, not reused
	// CPU-only lifetimes need not have constructed the compositor yet.
	// Forget itself is noexcept once the process-lifetime instance exists.
	try { krkrns::GetBitmapCompositor().Forget(this, GPUStorageSerial); }
	catch (...) {}
#endif
	tTVPBitmapBitsAlloc::Free(Bits);
	delete BitmapInfo;
	if( Palette ) delete Palette;
}
//---------------------------------------------------------------------------
tTVPBitmap::tTVPBitmap(const tTVPBitmap & r)
{
	// constructor for cloning bitmap
#ifdef _WIN32
#endif
#if defined(_WIN32) && !defined(TVP_COMPILING_KRKRSDL2)
	TVPInitWindowOptions(); // ensure window/bitmap usage options are initialized
#endif
	RefCount = 1;

#ifdef __SWITCH__
	// A shared GPU destination may have newer pixels than its CPU buffer.
	// Materialize them before allocating (allocation can fire compact hooks).
	r.SyncForCPURead();
#endif
	// allocate bitmap which has the same metrics to r
#ifdef __SWITCH__
	// This allocation plus the memcpy below is the whole-image copy a shared
	// bitmap pays on its first write. Time only the allocation here; the copy
	// shows up in the caller's detach total.
	const std::uint64_t probeAllocStart = krkrns::BitmapProbeCounter();
	Allocate(r.GetWidth(), r.GetHeight(), r.GetBPP());
	krkrns::AddBitmapProbeAlloc(krkrns::BitmapProbeCounter() - probeAllocStart);
#else
	Allocate(r.GetWidth(), r.GetHeight(), r.GetBPP());
#endif

	// copy BitmapInfo
	*BitmapInfo = *r.BitmapInfo;

	// copy Bits
	if(const void* pixels = r.GetBits()) memcpy(Bits, pixels, r.BitmapInfo->GetImageSize() );
	if(r.Palette) {
		memcpy(Palette, r.Palette, sizeof(tjs_uint)*DEFAULT_PALETTE_COUNT );
		ActualPalCount = r.ActualPalCount;
	}

	// copy pitch
	PitchBytes = r.PitchBytes;
	PitchStep = r.PitchStep;
}
//---------------------------------------------------------------------------
void tTVPBitmap::Allocate(tjs_uint width, tjs_uint height, tjs_uint bpp, bool unpadding)
{
#ifdef __SWITCH__
	ResetGPUStorageIdentity();
#endif
	// allocate bitmap bits
	// bpp must be 8 or 32

	// create BITMAPINFO
	BitmapInfo = new BitmapInfomation( width, height, bpp, unpadding );

	Width = width;
	Height = height;
	PitchBytes = BitmapInfo->GetPitchBytes();
	PitchStep = -PitchBytes;

	// allocate bitmap bits
	try
	{
		Bits = tTVPBitmapBitsAlloc::Alloc(BitmapInfo->GetImageSize(), width, height);
		if( bpp == 8 ) {
			Palette = new tjs_uint[DEFAULT_PALETTE_COUNT];
			ActualPalCount = 0;
		} else {
			Palette = NULL;
			ActualPalCount = 0;
		}
	}
	catch(...)
	{
		delete BitmapInfo;
		BitmapInfo = NULL;
		throw;
	}
}
//---------------------------------------------------------------------------
#ifdef __SWITCH__
void tTVPBitmap::ResetGPUStorageIdentity()
{
	if (ExternalViewRevision) ExternalViewRevision->alive.store(false, std::memory_order_release);
	ExternalViewRevision.reset();
	ExternalViewCache.reset();
	ExternalAuthority.Discard(); // old storage is explicitly replaced
	if (GPUStorageSerial)
		krkrns::GetBitmapCompositor().Forget(this, GPUStorageSerial);
	static std::atomic<std::uint64_t> nextSerial{1};
	GPUStorageSerial = nextSerial.fetch_add(1, std::memory_order_relaxed);
	if (!GPUStorageSerial)
		GPUStorageSerial = nextSerial.fetch_add(1, std::memory_order_relaxed);
	CPUVersion = 1;
	CPUBufferExposed = false;
	CPUReadBufferExposed = false;
	GPUViewExposed.store(false, std::memory_order_relaxed);
	LoadedSource = {};
	GPUWriteTracked.store(false, std::memory_order_relaxed);
	GPUDirectTexture.store(0, std::memory_order_relaxed);
	GPUDirectCPUStale.store(false, std::memory_order_relaxed);
}

krkrns::BitmapView tTVPBitmap::GetGPUView() const
{
	if (ExternalViewRevision)
	{
		// The snapshot owns its pixels or GPU frame independently of this
		// bitmap. A renderer validates the revision while holding this gate.
		krkrns::ExternalBitmapExclusive lock(ExternalViewRevision);
		if (!lock || !ExternalViewRevision->alive.load(std::memory_order_acquire) || CPUBufferExposed)
			return {};
		if (!ExternalViewCache)
		{
			auto view = std::make_shared<krkrns::ExternalBitmapView>();
			view->revision = ExternalViewRevision;
			view->frame = ExternalAuthority.Acquire().frame;
			if (!view->frame)
			{
				if (!Bits || !BitmapInfo) return {};
				auto pixels = std::make_shared<std::vector<std::uint8_t>>(BitmapInfo->GetImageSize());
				memcpy(pixels->data(), Bits, pixels->size());
				view->cpuPixels = std::move(pixels);
			}
			ExternalViewCache = std::move(view);
		}
		krkrns::BitmapView result{this, GPUStorageSerial, CPUVersion, nullptr,
			Width, Height, PitchStep, static_cast<int>(GetBPP()), false,
			nullptr, {}, 0, false};
		result.externalView = ExternalViewCache;
		return result;
	}
	// Until the compositor supports external authority, its row0 is a CPU
	// source. Never expose an unsynchronized mirror to its upload/fallback.
	if (ExternalAuthority.CPUStale()) SyncForCPURead();
	GPUViewExposed.store(true, std::memory_order_relaxed);
	auto* row0 = static_cast<std::uint8_t*>(Bits ? Bits : const_cast<void*>(LoadedSource.PeekCPUBuffer()));
	if (row0 && Height > 0)
		row0 += static_cast<std::size_t>(Height - 1) * PitchBytes;
	const unsigned directTexture = GetGPUDirectTexture();
	return {this, GPUStorageSerial, CPUVersion, row0,
		Width, Height, PitchStep, static_cast<int>(GetBPP()), CPUBufferExposed,
		&GPUWriteTracked, LoadedSource, directTexture, directTexture != 0};
}

tTVPBitmap::ExternalSnapshotResult tTVPBitmap::TryEnableExternalSnapshotViews() noexcept
{
	// This one-time transition is allowed only before sharing the bitmap with
	// other threads. Previous raw pointers cannot be retroactively protected.
	using Result = ExternalSnapshotResult;
	if (ExternalViewRevision) return Result::AlreadyEnabled;
	if (!Bits || !BitmapInfo) return Result::MissingStorage;
	if (!Is32bit()) return Result::UnsupportedFormat;
	if (!IsIndependent()) return Result::SharedStorage;
	if (LoadedSource) return Result::LoadedSource;
	if (CPUBufferExposed) return Result::CPUWritePointer;
	if (CPUReadBufferExposed) return Result::CPUReadPointer;
	if (GPUViewExposed.load(std::memory_order_acquire)) return Result::GPUView;
	if (GPUWriteTracked.load(std::memory_order_acquire)) return Result::GPUWrite;
	if (GetGPUDirectTexture()) return Result::LegacyDirect;
	try {
		auto revision = std::make_shared<krkrns::ExternalBitmapRevision>();
		revision->version.store(CPUVersion, std::memory_order_relaxed);
		ExternalViewRevision = std::move(revision);
		return Result::Enabled;
	} catch (...) { return Result::AllocationFailed; }
}

bool tTVPBitmap::EnableExternalSnapshotViews() noexcept
{
	const auto result = TryEnableExternalSnapshotViews();
	return result == ExternalSnapshotResult::Enabled ||
		result == ExternalSnapshotResult::AlreadyEnabled;
}

tTVPBitmap::ExternalSnapshotResult tTVPBitmap::ProbeExternalSnapshotViews() noexcept
{
	const auto result = TryEnableExternalSnapshotViews();
	if (result == ExternalSnapshotResult::Enabled) ExternalViewRevision.reset();
	return result;
}

krkrns::ExternalBitmapAuthority::Destination tTVPBitmap::ExternalDestination() const
{
	auto* row0 = static_cast<std::uint8_t*>(Bits);
	if (row0 && Height > 0) row0 += static_cast<std::size_t>(Height - 1) * PitchBytes;
	return {row0, PitchStep, Width, Height, static_cast<int>(GetBPP()), IsIndependent(),
		CPUReadBufferExposed || (!ExternalViewRevision && GPUViewExposed.load(std::memory_order_relaxed)), CPUBufferExposed};
}

bool tTVPBitmap::PublishExternalFrame(std::shared_ptr<krkrns::ExternalBitmapFrame> frame,
	std::uint64_t generation) const noexcept
{
	krkrns::ExternalBitmapExclusive lock(ExternalViewRevision);
	if (ExternalViewRevision) {
		if (!lock || !ExternalViewRevision->alive.load(std::memory_order_acquire)) return false;
	}
	// Existing compositor GPU writes and the legacy experimental GL-name seam
	// have separate ownership protocols. Do not mix them with this one.
	if (LoadedSource || GPUWriteTracked.load(std::memory_order_acquire) || GetGPUDirectTexture())
		return false;
	// Pin the old frame until after the lock is released; provider destructors
	// may release GPU resources and must not run while holding the revision gate.
	auto previous = ExternalAuthority.Acquire();
	if (!ExternalAuthority.Publish(std::move(frame), generation, ExternalDestination()))
		return false;
	++CPUVersion;
	if (ExternalViewRevision) {
		ExternalViewRevision->version.store(CPUVersion, std::memory_order_release);
		ExternalViewCache.reset();
		lock.Unlock();
	}
	return true;
}

bool tTVPBitmap::PromoteLoadedSource()
{
	if (LoadedSource) return true;
	if (ExternalViewRevision) return false;
	if (!Bits || !Is32bit() || CPUBufferExposed || GPUWriteTracked.load(std::memory_order_acquire)) return false;
	auto source = krkrns::GetBitmapCompositor().CreateLoadedSource(GetGPUView(), Bits,
		[](std::uint32_t bytes, std::uint32_t width, std::uint32_t height) -> void* {
			return tTVPBitmapBitsAlloc::AllocNoCompact(bytes, width, height);
		},
		[](void* pixels) { tTVPBitmapBitsAlloc::Free(pixels); }, !CPUReadBufferExposed);
	if (!source) return false;
	LoadedSource = std::move(source);
	// The raw decoded pixels stay resident as the recovery mirror. Releasing
	// them only paid off when a compressed copy existed to restore from, and
	// building that copy cost more than it saved on every load.
	return true;
}

//---------------------------------------------------------------------------
void tTVPBitmap::SyncForCPURead() const
{
	if (ExternalViewRevision)
	{
		krkrns::ExternalBitmapExclusive lock(ExternalViewRevision);
		if (!lock || !ExternalViewRevision->alive.load(std::memory_order_acquire) ||
			!ExternalAuthority.SyncCPU(ExternalDestination()))
			TVPThrowExceptionMessage(TJS_W("Cannot synchronize external GPU bitmap pixels for CPU access"));
		return;
	}
	if (ExternalAuthority.CPUStale() && !ExternalAuthority.SyncCPU(ExternalDestination()))
		TVPThrowExceptionMessage(TJS_W("Cannot synchronize external GPU bitmap pixels for CPU access"));
	if (LoadedSource && !LoadedSource.CPUBuffer())
		TVPThrowExceptionMessage(TJS_W("Cannot restore immutable loaded bitmap pixels"));
	if (const unsigned directTex = GPUDirectTexture.load(std::memory_order_acquire))
	{
		if (GPUDirectCPUStale.load(std::memory_order_acquire) && Bits && Is32bit())
		{
			auto* row0 = static_cast<std::uint8_t*>(Bits);
			if (Height > 0) row0 += static_cast<std::size_t>(Height - 1) * PitchBytes;
			if (krkrns::GetBitmapCompositor().ReadGPUDirectTexture(
					directTex, true, row0, PitchStep, Width, Height))
			{
				GPUDirectCPUStale.store(false, std::memory_order_release);
			}
		}
	}
	// Most bitmaps remain CPU-owned sources for the renderer. Their reads
	// need no renderer mutex or hash lookup, just like NX's software textures.
	if (!GPUWriteTracked.load(std::memory_order_acquire)) return;
	if (!krkrns::GetBitmapCompositor().SyncCPU(GetGPUView()))
		TVPThrowExceptionMessage(TJS_W("Cannot synchronize GPU bitmap pixels for CPU access"));
}

void tTVPBitmap::SyncForCPUReadAndExpose() const
{
	if (!ExternalViewRevision) {
		SyncForCPURead();
		CPUReadBufferExposed = true;
		return;
	}
	krkrns::ExternalBitmapExclusive lock(ExternalViewRevision);
	if (!lock || !ExternalViewRevision->alive.load(std::memory_order_acquire) ||
		!ExternalAuthority.SyncCPU(ExternalDestination()))
		TVPThrowExceptionMessage(TJS_W("Cannot synchronize external GPU bitmap pixels for CPU access"));
	// Publication is thereafter refused because this pointer has no bounded
	// lifetime; setting the flag while holding the gate closes the race.
	CPUReadBufferExposed = true;
}

void tTVPBitmap::BeforeCPUWrite(bool exposeBuffer) const
{
#ifdef __SWITCH__
	// Decoding writes one scanline at a time, so this runs once per row. Time
	// it to tell a slow write path from a slow codec.
	const std::uint64_t probeStart = krkrns::BitmapProbeCounter();
	struct ProbeScope {
		std::uint64_t start;
		~ProbeScope() { krkrns::AddBitmapProbeCPUWrite(krkrns::BitmapProbeCounter() - start); }
	} probeScope{probeStart};
	krkrns::AddBitmapProbeScanline();
#endif
	if (ExternalViewRevision)
	{
		// Internal scanline writers also return an unbounded raw pointer. Treat
		// it as escaped for opt-in sources, and never publish a later GPU frame.
		krkrns::ExternalBitmapAuthority::Snapshot previous;
		krkrns::ExternalBitmapExclusive lock(ExternalViewRevision);
		if (!lock || !ExternalViewRevision->alive.load(std::memory_order_acquire))
			TVPThrowExceptionMessage(TJS_W("Cannot detach external GPU bitmap pixels for CPU write"));
		previous = ExternalAuthority.Acquire();
		if (!ExternalAuthority.MaterializeAndDetach(ExternalDestination()))
			TVPThrowExceptionMessage(TJS_W("Cannot detach external GPU bitmap pixels for CPU write"));
		CPUBufferExposed = true;
		++CPUVersion;
		ExternalViewRevision->version.store(CPUVersion, std::memory_order_release);
		ExternalViewCache.reset();
		lock.Unlock();
		return;
	}
	SyncForCPURead();
	if (GPUDirectTexture.load(std::memory_order_acquire) != 0)
	{
		GPUDirectTexture.store(0, std::memory_order_release);
		GPUDirectCPUStale.store(false, std::memory_order_release);
	}
	if (ExternalAuthority.HasFrame() && !ExternalAuthority.MaterializeAndDetach(ExternalDestination()))
		TVPThrowExceptionMessage(TJS_W("Cannot detach external GPU bitmap pixels for CPU write"));
	if (LoadedSource)
	{
		// Even a single bitmap can have external scene/source handles. Copy the
		// immutable recovery pixels; moving its sole raw buffer would corrupt
		// those snapshots when this caller writes through the returned pointer.
		auto source = LoadedSource;
		const void* pixels = source.CPUBuffer();
		void* replacement = tTVPBitmapBitsAlloc::Alloc(BitmapInfo->GetImageSize(), Width, Height);
		memcpy(replacement, pixels, BitmapInfo->GetImageSize());
		Bits = replacement;
		LoadedSource = {};
	}
	if (exposeBuffer) CPUBufferExposed = true;
	++CPUVersion;
	// CPU source caches validate this generation in Source(). Only a storage
	// that could hold GPU-written pixels needs eager target invalidation.
	if (GPUWriteTracked.load(std::memory_order_acquire))
		krkrns::GetBitmapCompositor().CPUWritten(GetGPUView());
}
#endif

void tTVPBitmap::MarkCPUBufferExposed()
{
#ifdef __SWITCH__
	BeforeCPUWrite(true);
#endif
}

void tTVPBitmap::CheckScanLine(tjs_uint l) const
{
	if (l >= static_cast<tjs_uint>(BitmapInfo->GetHeight()))
		TVPThrowExceptionMessage(TVPScanLineRangeOver, ttstr((tjs_int)l),
			ttstr((tjs_int)BitmapInfo->GetHeight() - 1));
}

void * tTVPBitmap::ScanLinePointer(tjs_uint l) const
{
	CheckScanLine(l);
	const void* base = Bits;
#ifdef __SWITCH__
	if (!base) base = LoadedSource.PeekCPUBuffer();
#endif
	return (BitmapInfo->GetHeight() - l - 1) * PitchBytes + (tjs_uint8*)base;
}

const void * tTVPBitmap::GetBits() const
{
#ifdef __SWITCH__
	SyncForCPUReadAndExpose();
	return Bits ? Bits : LoadedSource.PeekCPUBuffer();
#else
	return Bits;
#endif
}

const void * tTVPBitmap::GetScanLineForRead(tjs_uint l) const
{
	CheckScanLine(l);
#ifdef __SWITCH__
	SyncForCPUReadAndExpose();
#endif
	return ScanLinePointer(l);
}
//---------------------------------------------------------------------------
void * tTVPBitmap::GetScanLine(tjs_uint l) const
{
	CheckScanLine(l);
#ifdef __SWITCH__
	// This legacy public method exposes a mutable pointer with no bounded
	// lifetime. Internal writers use the explicit ephemeral write accessor.
	BeforeCPUWrite(true);
#endif
	return ScanLinePointer(l);
}

void * tTVPBitmap::GetScanLineForWrite(tjs_uint l)
{
	CheckScanLine(l);
#ifdef __SWITCH__
	BeforeCPUWrite();
#endif
	return ScanLinePointer(l);
}
//---------------------------------------------------------------------------
void tTVPBitmap::SetPaletteCount( tjs_uint count ) {
	if( !Is8bit() ) TVPThrowExceptionMessage(TVPInvalidOperationFor32BPP);
	if( count >= DEFAULT_PALETTE_COUNT )
		TVPThrowExceptionMessage(TJSRangeError);

	ActualPalCount = count;
}
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
// tTVPNativeBaseBitmap
//---------------------------------------------------------------------------
tTVPNativeBaseBitmap::tTVPNativeBaseBitmap(tjs_uint w, tjs_uint h, tjs_uint bpp, bool unpadding)
{
	TVPInializeFontRasterizers();
	// TVPFontRasterizer->AddRef(); TODO

	Font = TVPFontSystem->GetDefaultFont();
	PrerenderedFont = NULL;
	FontChanged = true;
	GlobalFontState = -1;
	TextWidth = TextHeight = 0;
	Bitmap = new tTVPBitmap(w, h, bpp, unpadding);
}
//---------------------------------------------------------------------------
tTVPNativeBaseBitmap::tTVPNativeBaseBitmap(const tTVPNativeBaseBitmap & r)
{
	TVPInializeFontRasterizers();
	// TVPFontRasterizer->AddRef(); TODO

	Bitmap = r.Bitmap;
	Bitmap->AddRef();

	Font = r.Font;
	PrerenderedFont = NULL;
	FontChanged = true;
	TextWidth = TextHeight = 0;
}
//---------------------------------------------------------------------------
tTVPNativeBaseBitmap::~tTVPNativeBaseBitmap()
{
	Bitmap->Release();
	if(PrerenderedFont) PrerenderedFont->Release();

	// TVPFontRasterizer->Release(); TODO
}
//---------------------------------------------------------------------------
tjs_uint tTVPNativeBaseBitmap::GetWidth() const
{
	return Bitmap->GetWidth();
}
//---------------------------------------------------------------------------
void tTVPNativeBaseBitmap::SetWidth(tjs_uint w)
{
	SetSize(w, Bitmap->GetHeight());
}
//---------------------------------------------------------------------------
tjs_uint tTVPNativeBaseBitmap::GetHeight() const
{
	return Bitmap->GetHeight();
}
//---------------------------------------------------------------------------
void tTVPNativeBaseBitmap::SetHeight(tjs_uint h)
{
	SetSize(Bitmap->GetWidth(), h);
}
//---------------------------------------------------------------------------
void tTVPNativeBaseBitmap::SetSize(tjs_uint w, tjs_uint h, bool keepimage)
{
	if(Bitmap->GetWidth() != w || Bitmap->GetHeight() != h)
	{
		// create a new bitmap and copy existing bitmap
		// Reading the old bitmap may synchronize GPU data and throw. Keep
		// the replacement owned until every preserved row has been copied.
		std::unique_ptr<tTVPBitmap> newbitmap(new tTVPBitmap(w, h, Bitmap->GetBPP()));

		if(keepimage)
		{
			tjs_int pixelsize = Bitmap->Is32bit() ? 4 : 1;
			tjs_int lh = h < Bitmap->GetHeight() ?
				h : Bitmap->GetHeight();
			tjs_int lw = w < Bitmap->GetWidth() ?
				w : Bitmap->GetWidth();
			tjs_int cs = lw * pixelsize;
			tjs_int i;
			for(i = 0; i < lh; i++)
			{
				void * ds = newbitmap->GetScanLineForWrite(i);
				const void * ss = Bitmap->GetScanLineForRead(i);

				memcpy(ds, ss, cs);
			}
			if( pixelsize == 1 )
				memcpy(newbitmap->GetPalette(), Bitmap->GetPalette(), sizeof(tjs_uint)*tTVPBitmap::DEFAULT_PALETTE_COUNT);
		}

		Bitmap->Release();
		Bitmap = newbitmap.release();

		FontChanged = true;
	}
}
//---------------------------------------------------------------------------
void tTVPNativeBaseBitmap::SetSizeAndImageBuffer( tjs_uint width, tjs_uint height, void* bits )
{
	// create a new bitmap and copy existing bitmap
	tTVPBitmap *newbitmap = new tTVPBitmap(width, height, Bitmap->GetBPP(), bits );
	Bitmap->Release();
	Bitmap = newbitmap;
	FontChanged = true;
}
//---------------------------------------------------------------------------
tjs_uint tTVPNativeBaseBitmap::GetBPP() const
{
	return Bitmap->GetBPP();
}
//---------------------------------------------------------------------------
bool tTVPNativeBaseBitmap::Is32BPP() const
{
	return Bitmap->Is32bit();
}
//---------------------------------------------------------------------------
bool tTVPNativeBaseBitmap::Is8BPP() const
{
	return Bitmap->Is8bit();
}
//---------------------------------------------------------------------------
bool tTVPNativeBaseBitmap::Assign(const tTVPNativeBaseBitmap &rhs)
{
	krkrsdl2_glc_bump_version(this);
	if(this == &rhs || Bitmap == rhs.Bitmap) return false;

	Bitmap->Release();
	Bitmap = rhs.Bitmap;
	Bitmap->AddRef();

	Font = rhs.Font;
	FontChanged = true; // informs internal font information is invalidated


	return true; // changed
}
//---------------------------------------------------------------------------
bool tTVPNativeBaseBitmap::AssignBitmap(const tTVPNativeBaseBitmap &rhs)
{
	// assign only bitmap
	if(this == &rhs || Bitmap == rhs.Bitmap) return false;

	Bitmap->Release();
	Bitmap = rhs.Bitmap;
	Bitmap->AddRef();

	// font information are not copyed
	FontChanged = true; // informs internal font information is invalidated

	return true;
}
//---------------------------------------------------------------------------
const void * tTVPNativeBaseBitmap::GetScanLine(tjs_uint l) const
{
	return Bitmap->GetScanLineForRead(l);
}
//---------------------------------------------------------------------------
void * tTVPNativeBaseBitmap::GetScanLineForWrite(tjs_uint l)
{
	Bitmap->CheckScanLine(l);
#ifdef __SWITCH__
	// Called once per decoded row. Independ() deep-copies the whole bitmap when
	// it is still shared, so this probes where a slow decode actually goes.
	const std::uint64_t probeStart = krkrns::BitmapProbeCounter();
	const bool shared = !Bitmap->IsIndependent();
	Independ();
	krkrns::AddBitmapProbeDetach(krkrns::BitmapProbeCounter() - probeStart, shared);
#else
	Independ();
#endif
	return Bitmap->GetScanLineForWrite(l);
}
//---------------------------------------------------------------------------
tjs_int tTVPNativeBaseBitmap::GetPitchBytes() const
{
	return Bitmap->GetPitch();
}
//---------------------------------------------------------------------------
void tTVPNativeBaseBitmap::Independ()
{
	// sever Bitmap's image sharing
	if(Bitmap->IsIndependent()) return;
	KrkrNSPerfScope perfDetach(KrkrNSPerfOp::BitmapDetach,
		static_cast<std::uint64_t>(std::abs(static_cast<std::int64_t>(Bitmap->GetPitch()))) *
		static_cast<std::uint64_t>(std::abs(static_cast<std::int64_t>(Bitmap->GetHeight()))));
	tTVPBitmap *newb = new tTVPBitmap(*Bitmap);
	Bitmap->Release();
	Bitmap = newb;
	FontChanged = true; // informs internal font information is invalidated
}
//---------------------------------------------------------------------------
void tTVPNativeBaseBitmap::IndependNoCopy()
{
	// indepent the bitmap, but not to copy the original bitmap
	if(Bitmap->IsIndependent()) return;
	Recreate();
}
//---------------------------------------------------------------------------
void tTVPNativeBaseBitmap::Recreate()
{
	Recreate(Bitmap->GetWidth(), Bitmap->GetHeight(), Bitmap->GetBPP());
}
//---------------------------------------------------------------------------
void tTVPNativeBaseBitmap::Recreate(tjs_uint w, tjs_uint h, tjs_uint bpp, bool unpadding)
{
	std::unique_ptr<tTVPBitmap> replacement(new tTVPBitmap(w, h, bpp, unpadding));
	Bitmap->Release();
	Bitmap = replacement.release();
	FontChanged = true; // informs internal font information is invalidated
}
//---------------------------------------------------------------------------
tjs_uint tTVPNativeBaseBitmap::GetPalette( tjs_uint index ) const {
	if( !Is8BPP() ) TVPThrowExceptionMessage(TVPInvalidOperationFor32BPP);
	if( index >= Bitmap->GetPaletteCount() )
		TVPThrowExceptionMessage(TJSRangeError);

	return Bitmap->GetPalette()[index];
}
//---------------------------------------------------------------------------
void tTVPNativeBaseBitmap::SetPalette( tjs_uint index, tjs_uint color ) {
	if( !Is8BPP() ) TVPThrowExceptionMessage(TVPInvalidOperationFor32BPP);
	if( index >= Bitmap->GetPaletteCount() ) {
		Bitmap->SetPaletteCount( index+1 );
	}
	Bitmap->GetPalette()[index] = color;
}
//---------------------------------------------------------------------------
void tTVPNativeBaseBitmap::ApplyFont()
{
	// apply font
	if(FontChanged || GlobalFontState != TVPGlobalFontStateMagic)
	{
		// Font state belongs to this wrapper. Measuring text does not write
		// shared pixels; drawing and writable scan lines detach them instead.
		FontChanged = false;
		GlobalFontState = TVPGlobalFontStateMagic;
		CachedText.Clear();
		TextWidth = TextHeight = 0;

		if(PrerenderedFont) PrerenderedFont->Release();
		PrerenderedFont = TVPGetPrerenderedMappedFont(Font);

		// compute ascent offset
		GetCurrentRasterizer()->ApplyFont( this, true );
		tjs_int ascent = GetCurrentRasterizer()->GetAscentHeight();
		RadianAngle = Font.Angle * (M_PI/1800);
		double angle90 = RadianAngle + M_PI_2;
		AscentOfsX = static_cast<tjs_int>(-cos(angle90) * ascent);
		AscentOfsY = static_cast<tjs_int>(sin(angle90) * ascent);

		// compute font hash
		FontHash = tTJSHashFunc<ttstr>::Make(Font.Face);
		FontHash ^= Font.Height ^ Font.Flags ^ Font.Angle;
	}
	else
	{
		GetCurrentRasterizer()->ApplyFont( this, false );
	}
}
//---------------------------------------------------------------------------
void tTVPNativeBaseBitmap::SetFont(const tTVPFont &font)
{
	Font = font;
	FontChanged = true;
}
//---------------------------------------------------------------------------
void tTVPNativeBaseBitmap::GetFontList(tjs_uint32 flags, std::vector<ttstr> &list)
{
	ApplyFont();
	TVPFontSystem->GetFontList( list, flags, GetFont() );
}
//---------------------------------------------------------------------------
void tTVPNativeBaseBitmap::MapPrerenderedFont(const ttstr & storage)
{
	ApplyFont();
	TVPMapPrerenderedFont(Font, storage);
	FontChanged = true;
}
//---------------------------------------------------------------------------
void tTVPNativeBaseBitmap::UnmapPrerenderedFont()
{
	ApplyFont();
	TVPUnmapPrerenderedFont(Font);
	FontChanged = true;
}
//---------------------------------------------------------------------------
struct tTVPDrawTextData
{
	tTVPRect rect;
	tjs_int bmppitch;
	tjs_int opa;
	bool holdalpha;
	tTVPBBBltMethod bltmode;
};
bool tTVPNativeBaseBitmap::InternalDrawText(tTVPCharacterData *data, tjs_int x,
	tjs_int y, tjs_uint32 color, tTVPDrawTextData *dtdata, tTVPRect &drect)
{
	tjs_uint8 *sl;
	tjs_int h;
	tjs_int w;
	tjs_uint8 *bp;
	tjs_int pitch;

	// setup destination and source rectangle
	drect.left = x + data->OriginX;
	drect.top = y + data->OriginY;
	drect.right = drect.left + data->BlackBoxX;
	drect.bottom = drect.top + data->BlackBoxY;

	tTVPRect srect;
	srect.left = srect.top = 0;
	srect.right = data->BlackBoxX;
	srect.bottom = data->BlackBoxY;

	// check boundary
	if(drect.left < dtdata->rect.left)
	{
		srect.left += (dtdata->rect.left - drect.left);
		drect.left = dtdata->rect.left;
	}

	if(drect.right > dtdata->rect.right)
	{
		srect.right -= (drect.right - dtdata->rect.right);
		drect.right = dtdata->rect.right;
	}

	if(srect.left >= srect.right) return false; // not drawable

	if(drect.top < dtdata->rect.top)
	{
		srect.top += (dtdata->rect.top - drect.top);
		drect.top = dtdata->rect.top;
	}

	if(drect.bottom > dtdata->rect.bottom)
	{
		srect.bottom -= (drect.bottom - dtdata->rect.bottom);
		drect.bottom = dtdata->rect.bottom;
	}

	if(srect.top >= srect.bottom) return false; // not drawable


	// blend to the bitmap
	pitch = data->Pitch;
	sl = (tjs_uint8*)GetScanLineForWrite(drect.top);
	h = drect.bottom - drect.top;
	w = drect.right - drect.left;
	bp = data->GetData() + pitch * srect.top;
	if( Is8BPP() ) {
		// カラーフォントはコピーできない
		if( data->FullColored ) TVPThrowExceptionMessage(TVPInvalidOperationFor8BPP);

		// 8bit colorの時はただコピーするだけ
		while( h-- ) {
			memcpy( sl + drect.left, bp + srect.left, w );
			sl += dtdata->bmppitch;
			bp += pitch;
		}
		return true;
	}
	if( data->Gray == 256 ) {
		if(dtdata->bltmode == bmAlphaOnAlpha)
		{
			if(dtdata->opa > 0)
			{
				if(dtdata->opa == 255)
				{
					while(h--)
						TVPApplyColorMap_d((tjs_uint32*)sl + drect.left,
							bp + srect.left, w, color), sl += dtdata->bmppitch,
							bp += pitch;
				}
				else
				{
					while(h--)
						TVPApplyColorMap_do((tjs_uint32*)sl + drect.left,
							bp + srect.left, w, color, dtdata->opa), sl += dtdata->bmppitch,
							bp += pitch;
				}
			}
			else
			{
				// opacity removal
				if(dtdata->opa == -255)
				{
					while(h--)
						TVPRemoveOpacity((tjs_uint32*)sl + drect.left,
							bp + srect.left, w), sl += dtdata->bmppitch,
							bp += pitch;
				}
				else
				{
					while(h--)
						TVPRemoveOpacity_o((tjs_uint32*)sl + drect.left,
							bp + srect.left, w, -dtdata->opa), sl += dtdata->bmppitch,
							bp += pitch;
				}
			}
		}
		else if(dtdata->bltmode == bmAlphaOnAddAlpha)
		{
			if(dtdata->opa == 255)
			{
				while(h--)
					TVPApplyColorMap_a((tjs_uint32*)sl + drect.left,
						bp + srect.left, w, color), sl += dtdata->bmppitch,
						bp += pitch;
			}
			else
			{
				while(h--)
					TVPApplyColorMap_ao((tjs_uint32*)sl + drect.left,
						bp + srect.left, w, color, dtdata->opa), sl += dtdata->bmppitch,
						bp += pitch;
			}
		}
		else
		{
			if(dtdata->opa == 255)
			{
				if(dtdata->holdalpha)
					while(h--)
						TVPApplyColorMap_HDA((tjs_uint32*)sl + drect.left,
							bp + srect.left, w, color), sl += dtdata->bmppitch,
							bp += pitch;
				else
					while(h--)
						TVPApplyColorMap((tjs_uint32*)sl + drect.left,
							bp + srect.left, w, color), sl += dtdata->bmppitch,
							bp += pitch;
			}
			else
			{
				if(dtdata->holdalpha)
					while(h--)
						TVPApplyColorMap_HDA_o((tjs_uint32*)sl + drect.left,
							bp + srect.left, w, color, dtdata->opa), sl += dtdata->bmppitch,
							bp += pitch;
				else
					while(h--)
						TVPApplyColorMap_o((tjs_uint32*)sl + drect.left,
							bp + srect.left, w, color, dtdata->opa), sl += dtdata->bmppitch,
							bp += pitch;
			}
		}
	} else if( data->FullColored ) {
		if(dtdata->bltmode == bmAlphaOnAlpha)
		{
			if(dtdata->opa > 0)
			{
				if(dtdata->opa == 255)
				{
					while(h--)
						TVPAlphaBlend_d((tjs_uint32*)sl + drect.left,
							(tjs_uint32*)bp + srect.left, w), sl += dtdata->bmppitch,
							bp += pitch;
				}
				else
				{
					while(h--)
						TVPAlphaBlend_do((tjs_uint32*)sl + drect.left,
							(tjs_uint32*)bp + srect.left, w, dtdata->opa), sl += dtdata->bmppitch,
							bp += pitch;
				}
			}
		}
		else if(dtdata->bltmode == bmAlphaOnAddAlpha)
		{
			if(dtdata->opa == 255)
			{
				while(h--)
					TVPAlphaBlend_a((tjs_uint32*)sl + drect.left,
						(tjs_uint32*)bp + srect.left, w), sl += dtdata->bmppitch,
						bp += pitch;
			}
			else
			{
				while(h--)
					TVPAlphaBlend_ao((tjs_uint32*)sl + drect.left,
						(tjs_uint32*)bp + srect.left, w, dtdata->opa), sl += dtdata->bmppitch,
						bp += pitch;
			}
		}
		else
		{
			if(dtdata->opa == 255)
			{
				if(dtdata->holdalpha)
					while(h--)
						TVPAlphaBlend_HDA((tjs_uint32*)sl + drect.left,
							(tjs_uint32*)bp + srect.left, w), sl += dtdata->bmppitch,
							bp += pitch;
				else
					while(h--)
						TVPAlphaBlend((tjs_uint32*)sl + drect.left,
							(tjs_uint32*)bp + srect.left, w), sl += dtdata->bmppitch,
							bp += pitch;
			}
			else
			{
				if(dtdata->holdalpha)
					while(h--)
						TVPAlphaBlend_HDA_o((tjs_uint32*)sl + drect.left,
							(tjs_uint32*)bp + srect.left, w, dtdata->opa), sl += dtdata->bmppitch,
							bp += pitch;
				else
					while(h--)
						TVPAlphaBlend_o((tjs_uint32*)sl + drect.left,
							(tjs_uint32*)bp + srect.left, w, dtdata->opa), sl += dtdata->bmppitch,
							bp += pitch;
			}
		}
	} else {
		if(dtdata->bltmode == bmAlphaOnAlpha)
		{
			if(dtdata->opa > 0)
			{
				if(dtdata->opa == 255)
				{
					while(h--)
						TVPApplyColorMap65_d((tjs_uint32*)sl + drect.left,
							bp + srect.left, w, color), sl += dtdata->bmppitch,
							bp += pitch;
				}
				else
				{
					while(h--)
						TVPApplyColorMap65_do((tjs_uint32*)sl + drect.left,
							bp + srect.left, w, color, dtdata->opa), sl += dtdata->bmppitch,
							bp += pitch;
				}
			}
			else
			{
				// opacity removal
				if(dtdata->opa == -255)
				{
					while(h--)
						TVPRemoveOpacity65((tjs_uint32*)sl + drect.left,
							bp + srect.left, w), sl += dtdata->bmppitch,
							bp += pitch;
				}
				else
				{
					while(h--)
						TVPRemoveOpacity65_o((tjs_uint32*)sl + drect.left,
							bp + srect.left, w, -dtdata->opa), sl += dtdata->bmppitch,
							bp += pitch;
				}
			}
		}
		else if(dtdata->bltmode == bmAlphaOnAddAlpha)
		{
			if(dtdata->opa == 255)
			{
				while(h--)
					TVPApplyColorMap65_a((tjs_uint32*)sl + drect.left,
						bp + srect.left, w, color), sl += dtdata->bmppitch,
						bp += pitch;
			}
			else
			{
				while(h--)
					TVPApplyColorMap65_ao((tjs_uint32*)sl + drect.left,
						bp + srect.left, w, color, dtdata->opa), sl += dtdata->bmppitch,
						bp += pitch;
			}
		}
		else
		{
			if(dtdata->opa == 255)
			{
				if(dtdata->holdalpha)
					while(h--)
						TVPApplyColorMap65_HDA((tjs_uint32*)sl + drect.left,
							bp + srect.left, w, color), sl += dtdata->bmppitch,
							bp += pitch;
				else
					while(h--)
						TVPApplyColorMap65((tjs_uint32*)sl + drect.left,
							bp + srect.left, w, color), sl += dtdata->bmppitch,
							bp += pitch;
			}
			else
			{
				if(dtdata->holdalpha)
					while(h--)
						TVPApplyColorMap65_HDA_o((tjs_uint32*)sl + drect.left,
							bp + srect.left, w, color, dtdata->opa), sl += dtdata->bmppitch,
							bp += pitch;
				else
					while(h--)
						TVPApplyColorMap65_o((tjs_uint32*)sl + drect.left,
							bp + srect.left, w, color, dtdata->opa), sl += dtdata->bmppitch,
							bp += pitch;
			}
		}
	}
	return true;
}
//---------------------------------------------------------------------------
void tTVPNativeBaseBitmap::DrawGlyph(iTJSDispatch2* glyph, const tTVPRect &destrect, tjs_int x, tjs_int y,
			tjs_uint32 color, tTVPBBBltMethod bltmode, tjs_int opa,
			bool holdalpha, bool aa, tjs_int shlevel,
			tjs_uint32 shadowcolor,
			tjs_int shwidth, tjs_int shofsx, tjs_int shofsy,
			tTVPComplexRect *updaterects )
{
	krkrsdl2_glc_bump_version(this);
	if(!Is32BPP()) TVPThrowExceptionMessage(TVPInvalidOperationFor8BPP);

	if(bltmode == bmAlphaOnAlpha)
	{
		if(opa < -255) opa = -255;
		if(opa > 255) opa = 255;
	}
	else
	{
		if(opa < 0) opa = 0;
		if(opa > 255 ) opa = 255;
	}

	if(opa == 0) return; // nothing to do


	tjs_int itemcount;
	tTJSVariant tmp;
	if(TJS_SUCCEEDED(glyph->PropGet(TJS_MEMBERMUSTEXIST, TJS_W("count"), 0, &tmp, glyph)))
		itemcount = tmp;
	else
		itemcount = 0;

	if( itemcount < 8 ) TVPThrowExceptionMessage( TVPFaildGlyphForDrawGlyph );

	enum {
		GLYPH_WIDTH,
		GLYPH_HEIGHT,
		GLYPH_ORIGINX,
		GLYPH_ORIGINY,
		GLYPH_INCX,
		GLYPH_INCY,
		GLYPH_INC,
		GLYPH_BITMAP,
		GLYPH_COLORS,
		GLYPH_EOT
	};
	tjs_int glyphitem[7];
	for( tjs_int i = 0; i < 7; i++ ) {
		if(TJS_FAILED(glyph->PropGetByNum(TJS_MEMBERMUSTEXIST, i, &tmp, glyph)))
			TVPThrowExceptionMessage( TVPFaildGlyphForDrawGlyph );
		glyphitem[i] = tmp;
	}

	if(TJS_FAILED(glyph->PropGetByNum(TJS_MEMBERMUSTEXIST, GLYPH_BITMAP, &tmp, glyph)))
		TVPThrowExceptionMessage( TVPFaildGlyphForDrawGlyph );

	tjs_int numcolor = 256;
	if( itemcount >= 9 ) {
		if(TJS_FAILED(glyph->PropGetByNum(TJS_MEMBERMUSTEXIST, GLYPH_COLORS, &tmp, glyph)))
			TVPThrowExceptionMessage( TVPFaildGlyphForDrawGlyph );
		numcolor = tmp;
	}
	tTJSVariantOctet *o = tmp.AsOctetNoAddRef();

	Independ();
	ApplyFont();

	tTVPDrawTextData dtdata;
	dtdata.rect = destrect;
	dtdata.bmppitch = GetPitchBytes();
	dtdata.bltmode = bltmode;
	dtdata.opa = opa;
	dtdata.holdalpha = holdalpha;

	tTVPCharacterData* data = NULL;
	tTVPCharacterData* shadow = NULL;
	try {
		tGlyphMetrics metrics;
		metrics.CellIncX = glyphitem[GLYPH_INCX];
		metrics.CellIncY = glyphitem[GLYPH_INCY];
		data = new tTVPCharacterData( o->GetData(), glyphitem[GLYPH_WIDTH],
			glyphitem[GLYPH_ORIGINX] + AscentOfsX, -glyphitem[GLYPH_ORIGINY] + AscentOfsY,
			glyphitem[GLYPH_WIDTH], glyphitem[GLYPH_HEIGHT],
			metrics, numcolor > 256 );

		data->Antialiased = aa;
		data->Blured = false;
		data->BlurWidth = shwidth;
		data->BlurLevel = shlevel;
		data->Gray = numcolor;
		if( shlevel != 0 ) {
			if( shlevel == 255 && shwidth == 0 ) {
				// normal shadow
				shadow = data;
				shadow->AddRef();
			} else {
				// blured shadow
				shadow = new tTVPCharacterData( o->GetData(), glyphitem[GLYPH_WIDTH],
					glyphitem[GLYPH_ORIGINX] + AscentOfsX, -glyphitem[GLYPH_ORIGINY] + AscentOfsY,
					glyphitem[GLYPH_WIDTH], glyphitem[GLYPH_HEIGHT],
					metrics, numcolor > 256 );
				shadow->Antialiased = aa;
				shadow->Blured = true;
				shadow->BlurWidth = shwidth;
				shadow->BlurLevel = shlevel;
				shadow->Gray = numcolor;
				if( !shadow->FullColored ) shadow->Blur();
			}
		}

		if(data)
		{

			if(data->BlackBoxX != 0 && data->BlackBoxY != 0)
			{
				tTVPRect drect;
				tTVPRect shadowdrect;

				bool shadowdrawn = false;

				if(shadow)
				{
					shadowdrawn = InternalDrawText(shadow, x + shofsx, y + shofsy,
						shadowcolor, &dtdata, shadowdrect);
				}

				bool drawn = InternalDrawText(data, x, y, color, &dtdata, drect);
				if(updaterects)
				{
					if(!shadowdrawn)
					{
						if(drawn) updaterects->Or(drect);
					}
					else
					{
						if(drawn)
						{
							tTVPRect d;
							TVPUnionRect(&d, drect, shadowdrect);
							updaterects->Or(d);
						}
						else
						{
							updaterects->Or(shadowdrect);
						}
					}
				}
			}
		}
	}
	catch(...)
	{
		if(data) data->Release();
		if(shadow) shadow->Release();
		throw;
	}

	if(data) data->Release();
	if(shadow) shadow->Release();
}
//---------------------------------------------------------------------------
void tTVPNativeBaseBitmap::DrawTextSingle(const tTVPRect &destrect,
	tjs_int x, tjs_int y, const ttstr &text,
		tjs_uint32 color, tTVPBBBltMethod bltmode, tjs_int opa,
			bool holdalpha, bool aa, tjs_int shlevel,
			tjs_uint32 shadowcolor,
			tjs_int shwidth, tjs_int shofsx, tjs_int shofsy,
			tTVPComplexRect *updaterects)
{
	// text drawing function for single character

	// if(!Is32BPP()) TVPThrowExceptionMessage(TVPInvalidOperationFor8BPP);

	if(bltmode == bmAlphaOnAlpha)
	{
		if(opa < -255) opa = -255;
		if(opa > 255) opa = 255;
	}
	else
	{
		if(opa < 0) opa = 0;
		if(opa > 255 ) opa = 255;
	}

	if(opa == 0) return; // nothing to do

	Independ();

	ApplyFont();

	const tjs_char *p = text.c_str();
	tTVPDrawTextData dtdata;
	dtdata.rect = destrect;
	dtdata.bmppitch = GetPitchBytes();
	dtdata.bltmode = bltmode;
	dtdata.opa = opa;
	dtdata.holdalpha = holdalpha;

	tTVPFontAndCharacterData font;
	font.Font = Font;
	font.Antialiased = aa;
	font.Hinting = true;
	font.BlurLevel = shlevel;
	font.BlurWidth = shwidth;
	font.FontHash = FontHash;

	font.Character = *p;

	font.Blured = false;
	tTVPCharacterData * shadow = NULL;
	tTVPCharacterData * data = NULL;

	try
	{
		data = TVPGetCharacter(font, this, PrerenderedFont, AscentOfsX, AscentOfsY);

		if(shlevel != 0)
		{
			if(shlevel == 255 && shwidth == 0)
			{
				// normal shadow
				shadow = data;
				shadow->AddRef();
			}
			else
			{
				// blured shadow
				font.Blured = true;
				shadow =
					TVPGetCharacter(font, this, PrerenderedFont, AscentOfsX, AscentOfsY);
			}
		}


		if(data)
		{

			if(data->BlackBoxX != 0 && data->BlackBoxY != 0)
			{
				tTVPRect drect;
				tTVPRect shadowdrect;

				bool shadowdrawn = false;

				if(shadow)
				{
					shadowdrawn = InternalDrawText(shadow, x + shofsx, y + shofsy,
						shadowcolor, &dtdata, shadowdrect);
				}

				bool drawn = InternalDrawText(data, x, y, color, &dtdata, drect);
				if(updaterects)
				{
					if(!shadowdrawn)
					{
						if(drawn) updaterects->Or(drect);
					}
					else
					{
						if(drawn)
						{
							tTVPRect d;
							TVPUnionRect(&d, drect, shadowdrect);
							updaterects->Or(d);
						}
						else
						{
							updaterects->Or(shadowdrect);
						}
					}
				}
			}
		}
	}
	catch(...)
	{
		if(data) data->Release();
		if(shadow) shadow->Release();
		throw;
	}

	if(data) data->Release();
	if(shadow) shadow->Release();
}
//---------------------------------------------------------------------------
// structure for holding data for a character
struct tTVPCharacterDrawData
{
	tTVPCharacterData * Data; // main character data
	tTVPCharacterData * Shadow; // shadow character data
	tjs_int X, Y;
	tTVPRect ShadowRect;
	bool ShadowDrawn;

	tTVPCharacterDrawData(
		tTVPCharacterData * data,
		tTVPCharacterData * shadow,
		tjs_int x, tjs_int y)
	{
		Data = data;
		Shadow = shadow;
		X = x;
		Y = y;
		ShadowDrawn = false;

		if(Data) Data->AddRef();
		if(Shadow) Shadow->AddRef();
	}

	~tTVPCharacterDrawData()
	{
		if(Data) Data->Release();
		if(Shadow) Shadow->Release();
	}

	tTVPCharacterDrawData(const tTVPCharacterDrawData & rhs)
	{
		Data = Shadow = NULL;
		*this = rhs;
	}

	void operator = (const tTVPCharacterDrawData & rhs)
	{
		X = rhs.X;
		Y = rhs.Y;
		ShadowRect = rhs.ShadowRect;
		ShadowDrawn = rhs.ShadowDrawn;

		if(Data != rhs.Data)
		{
			if(Data) Data->Release();
			Data = rhs.Data;
			if(Data) Data->AddRef();
		}
		if(Shadow != rhs.Shadow)
		{
			if(Shadow) Shadow->Release();
			Shadow = rhs.Shadow;
			if(Shadow) Shadow->AddRef();
		}
	}
};
//---------------------------------------------------------------------------
void tTVPNativeBaseBitmap::DrawTextMultiple(const tTVPRect &destrect,
	tjs_int x, tjs_int y, const ttstr &text,
		tjs_uint32 color, tTVPBBBltMethod bltmode, tjs_int opa,
			bool holdalpha, bool aa, tjs_int shlevel,
			tjs_uint32 shadowcolor,
			tjs_int shwidth, tjs_int shofsx, tjs_int shofsy,
			tTVPComplexRect *updaterects)
{
	// text drawing function for multiple characters

	// if(!Is32BPP()) TVPThrowExceptionMessage(TVPInvalidOperationFor8BPP);

	if(bltmode == bmAlphaOnAlpha)
	{
		if(opa < -255) opa = -255;
		if(opa > 255) opa = 255;
	}
	else
	{
		if(opa < 0) opa = 0;
		if(opa > 255 ) opa = 255;
	}

	if(opa == 0) return; // nothing to do

	Independ();

	ApplyFont();

	const tjs_char *p = text.c_str();
	tTVPDrawTextData dtdata;
	dtdata.rect = destrect;
	dtdata.bmppitch = GetPitchBytes();
	dtdata.bltmode = bltmode;
	dtdata.opa = opa;
	dtdata.holdalpha = holdalpha;

	tTVPFontAndCharacterData font;
	font.Font = Font;
	font.Antialiased = aa;
	font.Hinting = true;
	font.BlurLevel = shlevel;
	font.BlurWidth = shwidth;
	font.FontHash = FontHash;


	std::vector<tTVPCharacterDrawData> drawdata;
	drawdata.reserve(text.GetLen());

	// prepare all drawn characters
	while(*p) // while input string is remaining
	{
		font.Character = *p;

		font.Blured = false;
		tTVPCharacterData * data = NULL;
		tTVPCharacterData * shadow = NULL;
		try
		{
			data =
				TVPGetCharacter(font, this, PrerenderedFont, AscentOfsX, AscentOfsY);

			if(data)
			{
				if(shlevel != 0)
				{
					if(shlevel == 255 && shwidth == 0)
					{
						// normal shadow
						// shadow is the same as main character data
						shadow = data;
						shadow->AddRef();
					}
					else
					{
						// blured shadow
						font.Blured = true;
						shadow =
							TVPGetCharacter(font, this, PrerenderedFont, AscentOfsX, AscentOfsY);
					}
				}


				if(data->BlackBoxX != 0 && data->BlackBoxY != 0)
				{
					// append to array
					drawdata.push_back(tTVPCharacterDrawData(data, shadow, x, y));
				}

				// step to the next character position
				x += data->Metrics.CellIncX;
				if(data->Metrics.CellIncY != 0)
				{
					// Windows 9x returns negative CellIncY.
					// so we must verify whether CellIncY is proper.
					if(Font.Angle < 1800)
					{
						if(data->Metrics.CellIncY > 0) data->Metrics.CellIncY = - data->Metrics.CellIncY;
					}
					else
					{
						if(data->Metrics.CellIncY < 0) data->Metrics.CellIncY = - data->Metrics.CellIncY;
					}
					y += data->Metrics.CellIncY;
				}
			}
		}
		catch(...)
		{
			 if(data) data->Release();
			 if(shadow) shadow->Release();
			 throw;
		}
		if(data) data->Release();
		if(shadow) shadow->Release();

		p++;
	}

	// draw shadows first
	if(shlevel != 0)
	{
		for(std::vector<tTVPCharacterDrawData>::iterator i = drawdata.begin();
			i != drawdata.end(); i++)
		{
			tTVPCharacterData * shadow = i->Shadow;

			if(shadow)
			{
				i->ShadowDrawn = InternalDrawText(shadow, i->X + shofsx, i->Y + shofsy,
					shadowcolor, &dtdata, i->ShadowRect);
			}
		}
	}

	// then draw main characters
	// and compute returning update rectangle
	for(std::vector<tTVPCharacterDrawData>::iterator i = drawdata.begin();
		i != drawdata.end(); i++)
	{
		tTVPCharacterData * data = i->Data;
		tTVPRect drect;

		bool drawn = InternalDrawText(data, i->X, i->Y, color, &dtdata, drect);
		if(updaterects)
		{
			if(!i->ShadowDrawn)
			{
				if(drawn) updaterects->Or(drect);
			}
			else
			{
				if(drawn)
				{
					tTVPRect d;
					TVPUnionRect(&d, drect, i->ShadowRect);
					updaterects->Or(d);
				}
				else
				{
					updaterects->Or(i->ShadowRect);
				}
			}
		}
	}
}
//---------------------------------------------------------------------------
void tTVPNativeBaseBitmap::GetTextSize(const ttstr & text)
{
	ApplyFont();

	if(text != CachedText)
	{
		CachedText = text;

		if(PrerenderedFont)
		{
			tjs_uint width = 0;
			const tjs_char *buf = text.c_str();
			while(*buf)
			{
				const tTVPPrerenderedCharacterItem * item =
					PrerenderedFont->Find(*buf);
				if(item != NULL)
				{
					width += item->Inc;
				}
				else
				{
					tjs_int w, h;
					GetCurrentRasterizer()->GetTextExtent( *buf, w, h );
					width += w;
				}
				buf++;
			}
			TextWidth = width;
			TextHeight = std::abs(Font.Height);
		}
		else
		{
			tjs_uint width = 0;
			const tjs_char *buf = text.c_str();

			while(*buf)
			{
				tjs_int w, h;
				GetCurrentRasterizer()->GetTextExtent( *buf, w, h );
				width += w;
				buf++;
			}
			TextWidth = width;
			TextHeight = std::abs(Font.Height);
		}
	}
}
//---------------------------------------------------------------------------
tjs_int tTVPNativeBaseBitmap::GetTextWidth(const ttstr & text)
{
	GetTextSize(text);
	return TextWidth;
}
//---------------------------------------------------------------------------
tjs_int tTVPNativeBaseBitmap::GetTextHeight(const ttstr & text)
{
	GetTextSize(text);
	return TextHeight;
}
//---------------------------------------------------------------------------
double tTVPNativeBaseBitmap::GetEscWidthX(const ttstr & text)
{
	GetTextSize(text);
	return cos(RadianAngle) * TextWidth;
}
//---------------------------------------------------------------------------
double tTVPNativeBaseBitmap::GetEscWidthY(const ttstr & text)
{
	GetTextSize(text);
	return sin(RadianAngle) * (-TextWidth);
}
//---------------------------------------------------------------------------
double tTVPNativeBaseBitmap::GetEscHeightX(const ttstr & text)
{
	GetTextSize(text);
	return sin(RadianAngle) * TextHeight;
}
//---------------------------------------------------------------------------
double tTVPNativeBaseBitmap::GetEscHeightY(const ttstr & text)
{
	GetTextSize(text);
	return cos(RadianAngle) * TextHeight;
}
//---------------------------------------------------------------------------
void tTVPNativeBaseBitmap::GetFontGlyphDrawRect( const ttstr & text, struct tTVPRect& area )
{
	ApplyFont();
	GetCurrentRasterizer()->GetGlyphDrawRect( text, area );
}
//---------------------------------------------------------------------------

