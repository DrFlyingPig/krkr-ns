//---------------------------------------------------------------------------
/*
	TVP2 ( T Visual Presenter 2 )  A script authoring tool
	Copyright (C) 2000 W.Dee <dee@kikyou.info> and contributors

	See details of license at "license.txt"
*/
//---------------------------------------------------------------------------
// Base Layer Bitmap implementation
//---------------------------------------------------------------------------
#ifndef LayerBitmapImplH
#define LayerBitmapImplH

#include "tvpfontstruc.h"
#include "ComplexRect.h"

#include "BitmapInfomation.h"
#ifdef __SWITCH__
#include <cstdint>
#include <atomic>
#include "LoadedBitmapSource.h"
#include "ExternalBitmapAuthority.h"
namespace krkrns { struct BitmapView; }
#endif

//---------------------------------------------------------------------------
extern void TVPSetFontCacheForLowMem();
#ifdef __SWITCH__
extern tjs_uint TVPGetFontCacheLimit();
extern void TVPSetFontCacheLimit(tjs_uint limit);
#endif
// Drop process-global font rasterizer state at an in-process engine restart.
extern void TVPResetFontRasterizersForEngineRestart();
//---------------------------------------------------------------------------



//---------------------------------------------------------------------------
// tTVPBitmap : internal bitmap object
//---------------------------------------------------------------------------
class tTVPBitmap
{
    friend class tTVPNativeBaseBitmap;
public:
	static const tjs_int DEFAULT_PALETTE_COUNT = 256;
private:
	tjs_int RefCount;

	mutable void * Bits; // pointer to writable CPU bitmap bits
	BitmapInfomation *BitmapInfo; // DIB information

	tjs_int PitchBytes; // bytes required in a line
	tjs_int PitchStep; // step bytes to next(below) line
	tjs_int Width; // actual width
	tjs_int Height; // actual height

	tjs_int ActualPalCount;
	tjs_uint* Palette;
	void CheckScanLine(tjs_uint l) const;
	void * ScanLinePointer(tjs_uint l) const;
#ifdef __SWITCH__
	// Identity belongs to the shared pixel allocation, not a BaseBitmap
	// wrapper. COW/reallocation gets a new serial even if an address is reused.
	std::uint64_t GPUStorageSerial = 0;
	mutable std::uint64_t CPUVersion = 1;
	mutable bool CPUBufferExposed = false;
	mutable bool CPUReadBufferExposed = false;
	// BitmapView contains a raw row0 that can outlive the caller. Until view
	// borrowing is tracked, external ownership must not invalidate it.
	mutable std::atomic<bool> GPUViewExposed{false};
	mutable std::atomic<bool> GPUWriteTracked{false};
	// Non-zero while an external GPU texture holds this bitmap's pixels.
	mutable std::atomic<unsigned> GPUDirectTexture{0};
	mutable std::atomic<bool> GPUDirectCPUStale{false};
	mutable krkrns::ExternalBitmapAuthority ExternalAuthority;
	// Opt-in immutable source views. Initialization must happen before this
	// bitmap is made available to other threads or any raw view has escaped.
	std::shared_ptr<krkrns::ExternalBitmapRevision> ExternalViewRevision;
	mutable std::shared_ptr<const krkrns::ExternalBitmapView> ExternalViewCache;
	mutable krkrns::LoadedBitmapSource LoadedSource;
	void ResetGPUStorageIdentity();
	krkrns::ExternalBitmapAuthority::Destination ExternalDestination() const;
	void SyncForCPURead() const;
	void SyncForCPUReadAndExpose() const;
	void BeforeCPUWrite(bool exposeBuffer = false) const;
#endif

public:
	tTVPBitmap(tjs_uint width, tjs_uint height, tjs_uint bpp, bool unpadding=false);
	// for async load
	// @param bits : tTVPBitmapBitsAlloc::Allocで確保したものを使用すること
	tTVPBitmap(tjs_uint width, tjs_uint height, tjs_uint bpp, void* bits);

	tTVPBitmap(const tTVPBitmap & r);

	~tTVPBitmap();

	void Allocate(tjs_uint width, tjs_uint height, tjs_uint bpp, bool unpadding=false);

	void AddRef(void)
	{
		RefCount ++;
	}

	void Release(void)
	{
		if(RefCount == 1)
			delete this;
		else
			RefCount--;
	}

	tjs_uint GetWidth() const { return Width; }
	tjs_uint GetHeight() const { return Height; }

	tjs_uint GetBPP() const { return BitmapInfo->GetBPP(); }
	bool Is32bit() const { return BitmapInfo->Is32bit(); }
	bool Is8bit() const { return BitmapInfo->Is8bit(); }


	void * GetScanLine(tjs_uint l) const;
	const void * GetScanLineForRead(tjs_uint l) const;
	void * GetScanLineForWrite(tjs_uint l);
	// Exported write pointers can outlive one call. Such CPU storage must be
	// uploaded on each GPU use instead of trusting a one-time version bump.
	void MarkCPUBufferExposed();
#ifdef __SWITCH__
	krkrns::BitmapView GetGPUView() const;
	bool PromoteLoadedSource();
	// Call only while this bitmap is uniquely owned and has not been published
	// to other threads. All opt-in views are immutable source snapshots.
	enum class ExternalSnapshotResult {
		Enabled, AlreadyEnabled, MissingStorage, UnsupportedFormat, SharedStorage,
		LoadedSource, CPUWritePointer, CPUReadPointer, GPUView, GPUWrite,
		LegacyDirect, AllocationFailed, Count
	};
	ExternalSnapshotResult TryEnableExternalSnapshotViews() noexcept;
	// Try the transition and immediately undo it while still exclusively owned;
	// no view or external frame may be published during this diagnostic call.
	ExternalSnapshotResult ProbeExternalSnapshotViews() noexcept;
	bool EnableExternalSnapshotViews() noexcept;
	// Experimental integration seam. Until the compositor can retain external
	// immutable frames itself, GetGPUView materializes them before use.
	bool PublishExternalFrame(std::shared_ptr<krkrns::ExternalBitmapFrame> frame,
	                          std::uint64_t generation) const noexcept;
	// E-mote direct composition: while a GL texture is registered here, this
	// bitmap's pixels live on the GPU (another context) and the compositor must
	// sample that texture instead of uploading the untouched CPU mirror.
	void SetGPUDirectTexture(unsigned texture) const
	{
		if (ExternalViewRevision && texture) return; // separate ownership protocols
		GPUDirectTexture.store(texture, std::memory_order_release);
		GPUDirectCPUStale.store(texture != 0, std::memory_order_release);
	}
	unsigned GetGPUDirectTexture() const
	{
		return GPUDirectTexture.load(std::memory_order_acquire);
	}
	// The registered texture is re-rendered every frame, so the generation the
	// compositor keys its texture cache on has to advance with it even though no
	// CPU row is ever written.
	void BumpGPUDirectVersion() const
	{
		++CPUVersion;
		if (GPUDirectTexture.load(std::memory_order_acquire) != 0)
			GPUDirectCPUStale.store(true, std::memory_order_release);
	}
#endif

	tjs_int GetPitch() const { return PitchStep; }

	bool IsIndependent() const { return RefCount == 1; }

	const BitmapInfomation* GetBitmapInfomation() const { return BitmapInfo; }
#ifdef _WIN32
	const BITMAPINFO * GetBITMAPINFO() const { return BitmapInfo->GetBITMAPINFO(); }
	const BITMAPINFOHEADER * GetBITMAPINFOHEADER() const { return (const BITMAPINFOHEADER*)( BitmapInfo->GetBITMAPINFO() ); }
#endif

	const void * GetBits() const;
	const tjs_uint* GetPalette() const { return Palette; };
	tjs_uint* GetPalette() { return Palette; };
	tjs_uint GetPaletteCount() const { return ActualPalCount; };
	void SetPaletteCount( tjs_uint count );
};
//---------------------------------------------------------------------------




//---------------------------------------------------------------------------
// tTVPNativeBaseBitmap
//---------------------------------------------------------------------------
class tTVPBitmap;
class tTVPComplexRect;
class tTVPCharacterData;
struct tTVPDrawTextData;
class tTVPPrerenderedFont;
class tTVPNativeBaseBitmap
{
public:
	tTVPNativeBaseBitmap(tjs_uint w, tjs_uint h, tjs_uint bpp, bool unpadding=false);
	tTVPNativeBaseBitmap(const tTVPNativeBaseBitmap & r);
	virtual ~tTVPNativeBaseBitmap();

	/* metrics */
	tjs_uint GetWidth() const ;
	void SetWidth(tjs_uint w);
	tjs_uint GetHeight() const;
	void SetHeight(tjs_uint h);

	void SetSize(tjs_uint w, tjs_uint h, bool keepimage = true);
	// for async load
	// @param bits : tTVPBitmapBitsAlloc::Allocで確保したものを使用すること
	void SetSizeAndImageBuffer( tjs_uint width, tjs_uint height, void* bits );

	/* color depth */
	tjs_uint GetBPP() const;

	bool Is32BPP() const;
	bool Is8BPP() const;

	/* assign */
	bool Assign(const tTVPNativeBaseBitmap &rhs) ;
	bool AssignBitmap(const tTVPNativeBaseBitmap &rhs) ; // assigns only bitmap

	/* scan line */
	const void * GetScanLine(tjs_uint l) const;
	void * GetScanLineForWrite(tjs_uint l);
	tjs_int GetPitchBytes() const;


	/* object lifetime management */
	void Independ();
	void IndependNoCopy();
	void Recreate();
	void Recreate(tjs_uint w, tjs_uint h, tjs_uint bpp, bool unpadding=false);

	bool IsIndependent() const { return Bitmap->IsIndependent(); }
	void SetGPUWindowDrawTarget(bool enabled = true)
	{
#ifdef __SWITCH__
		GPUWindowDrawTarget = enabled;
#else
		(void)enabled;
#endif
	}
	bool IsGPUWindowDrawTarget() const
	{
#ifdef __SWITCH__
		return GPUWindowDrawTarget;
#else
		return false;
#endif
	}

	/* other utilities */
	tTVPBitmap * GetBitmap() const { return Bitmap; }

	tjs_uint GetPalette( tjs_uint index ) const;
	void SetPalette( tjs_uint index, tjs_uint color );

	/* font and text functions */
private:
#ifdef __SWITCH__
	// Eligibility is a property of the layer manager's wrapper. It must not
	// follow pixels shared by AssignBitmap or be inherited by a copied wrapper.
	bool GPUWindowDrawTarget = false;
#endif
	tTVPFont Font;
	bool FontChanged;
	tjs_int GlobalFontState;

	// v--- these can be recreated in ApplyFont if FontChanged flag is set
	tTVPPrerenderedFont *PrerenderedFont;
	tjs_int AscentOfsX;
	tjs_int AscentOfsY;
	double RadianAngle;
	tjs_uint32 FontHash;
	// ^---

	void ApplyFont();

public:
	void SetFont(const tTVPFont &font);
	const tTVPFont & GetFont() const { return Font; };

	void GetFontList(tjs_uint32 flags, std::vector<ttstr> &list);

	void MapPrerenderedFont(const ttstr & storage);
	void UnmapPrerenderedFont();

private:
	bool InternalDrawText(tTVPCharacterData *data, tjs_int x,
		tjs_int y, tjs_uint32 shadowcolor,tTVPDrawTextData *dtdata, tTVPRect &drect);

public:
	void DrawTextSingle(const tTVPRect &destrect, tjs_int x, tjs_int y, const ttstr &text,
		tjs_uint32 color, tTVPBBBltMethod bltmode, tjs_int opa = 255,
			bool holdalpha = true, bool aa = true, tjs_int shlevel = 0,
			tjs_uint32 shadowcolor = 0,
			tjs_int shwidth = 0, tjs_int shofsx = 0, tjs_int shofsy = 0,
			tTVPComplexRect *updaterects = NULL);
	void DrawTextMultiple(const tTVPRect &destrect, tjs_int x, tjs_int y, const ttstr &text,
		tjs_uint32 color, tTVPBBBltMethod bltmode, tjs_int opa = 255,
			bool holdalpha = true, bool aa = true, tjs_int shlevel = 0,
			tjs_uint32 shadowcolor = 0,
			tjs_int shwidth = 0, tjs_int shofsx = 0, tjs_int shofsy = 0,
			tTVPComplexRect *updaterects = NULL);
	void DrawText(const tTVPRect &destrect, tjs_int x, tjs_int y, const ttstr &text,
		tjs_uint32 color, tTVPBBBltMethod bltmode, tjs_int opa = 255,
			bool holdalpha = true, bool aa = true, tjs_int shlevel = 0,
			tjs_uint32 shadowcolor = 0,
			tjs_int shwidth = 0, tjs_int shofsx = 0, tjs_int shofsy = 0,
			tTVPComplexRect *updaterects = NULL)
	{
		tjs_int len = text.GetLen();
		if(len == 0) return;
		if(len >= 2)
			DrawTextMultiple(
				destrect, x, y, text,
				color, bltmode, opa,
				holdalpha, aa, shlevel,
				shadowcolor, shwidth, shofsx, shofsy,
				updaterects);
		else    /* if len == 1 */
			DrawTextSingle(
				destrect, x, y, text,
				color, bltmode, opa,
				holdalpha, aa, shlevel,
				shadowcolor, shwidth, shofsx, shofsy,
				updaterects);
	}
	void DrawGlyph(iTJSDispatch2* glyph, const tTVPRect &destrect, tjs_int x, tjs_int y,
			tjs_uint32 color, tTVPBBBltMethod bltmode, tjs_int opa = 255,
			bool holdalpha = true, bool aa = true, tjs_int shlevel = 0,
			tjs_uint32 shadowcolor = 0,
			tjs_int shwidth = 0, tjs_int shofsx = 0, tjs_int shofsy = 0,
			tTVPComplexRect *updaterects = NULL);


private:
	tjs_int TextWidth;
	tjs_int TextHeight;
	ttstr CachedText;

	void GetTextSize(const ttstr & text);

public:
	tjs_int GetTextWidth(const ttstr & text);
	tjs_int GetTextHeight(const ttstr & text);
	double GetEscWidthX(const ttstr & text);
	double GetEscWidthY(const ttstr & text);
	double GetEscHeightX(const ttstr & text);
	double GetEscHeightY(const ttstr & text);
	void GetFontGlyphDrawRect( const ttstr & text, struct tTVPRect& area );

protected:
private:
	tTVPBitmap *Bitmap;
public:
	void operator =(const tTVPNativeBaseBitmap &rhs) { Assign(rhs); }
};
//---------------------------------------------------------------------------


#endif
