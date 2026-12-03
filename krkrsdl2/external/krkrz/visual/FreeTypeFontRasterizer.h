
#ifndef __FREE_TYPE_FONT_RASTERIZER_H__
#define __FREE_TYPE_FONT_RASTERIZER_H__

#include "tjsCommHead.h"
#include "CharacterData.h"
#include "FontRasterizer.h"
#include <array>
#include <memory>

class tFreeTypeFace;

class FreeTypeFontRasterizer : public FontRasterizer {
	friend class tTVPFontFaceReuseScope;

	tjs_int RefCount;
	std::unique_ptr<tFreeTypeFace> Face;
	std::array<std::unique_ptr<tFreeTypeFace>, 2> RecentFaces;
	unsigned FaceReuseDepth = 0;
	class tFreeTypeFace* FaceFallback = nullptr; //!< 選択中フォントに無い字形を既定フォントで引く（Kirikiroid2 と同じ）
	class tTVPNativeBaseBitmap * LastBitmap;
	tTVPFont CurrentFont;
	tjs_uint32 FontCatalogRevision = 0;
	void ApplyFallbackFace();

public:
	FreeTypeFontRasterizer();
	virtual ~FreeTypeFontRasterizer();
	void AddRef();
	void Release();
	void ApplyFont( class tTVPNativeBaseBitmap *bmp, bool force );
	void ApplyFont( const struct tTVPFont& font );
	void GetTextExtent(tjs_char ch, tjs_int &w, tjs_int &h);
	tjs_int GetAscentHeight();
	tTVPCharacterData* GetBitmap( const tTVPFontAndCharacterData & font, tjs_int aofsx, tjs_int aofsy );
	void GetGlyphDrawRect( const ttstr & text, struct tTVPRect& area );
	bool AddFont( const ttstr& storage, std::vector<tjs_string>* faces );
	void GetFontList(std::vector<ttstr> & list, tjs_uint32 flags, const struct tTVPFont & font );
};

// Retain alternate faces only during a synchronous settings layout load.
class tTVPFontFaceReuseScope {
	FreeTypeFontRasterizer *Rasterizer;

public:
	tTVPFontFaceReuseScope();
	~tTVPFontFaceReuseScope();
	tTVPFontFaceReuseScope(const tTVPFontFaceReuseScope &) = delete;
	tTVPFontFaceReuseScope &operator=(const tTVPFontFaceReuseScope &) = delete;
};

#endif // __FREE_TYPE_FONT_RASTERIZER_H__
