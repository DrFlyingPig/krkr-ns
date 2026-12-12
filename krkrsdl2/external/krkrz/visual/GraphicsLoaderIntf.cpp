//---------------------------------------------------------------------------
/*
	TVP2 ( T Visual Presenter 2 )  A script authoring tool
	Copyright (C) 2000 W.Dee <dee@kikyou.info> and contributors

	See details of license at "license.txt"
*/
//---------------------------------------------------------------------------
// Graphics Loader ( loads graphic format from storage )
//---------------------------------------------------------------------------

#include "tjsCommHead.h"
#include "KrkrNSSlowOperation.h"
#include "KrkrNSPerf.h"

#include <stdlib.h>
#include "GraphicsLoaderIntf.h"
#include "GraphicsLoaderImpl.h"
#include "LayerBitmapIntf.h"
#include "LayerIntf.h"
#include "StorageIntf.h"
#include "MsgIntf.h"
#include "tjsHashSearch.h"
#include "EventIntf.h"
#include "SysInitIntf.h"
#include "DebugIntf.h"
#include "tvpgl.h"
#include "TickCount.h"
//#include "DetectCPU.h"
#include "UtilStreams.h"
#include "tjsDictionary.h"
#include "ScriptMgnIntf.h"
#include <algorithm>
#include <new>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <mutex>
#include <memory>
#include "StorageImpl.h"
#ifdef KRKRSDL2_ENABLE_ASYNC_IMAGE_LOAD
#include "Application.h"
#include "GraphicsLoadThread.h"
#endif
#ifdef __SWITCH__
#include "KrkrNSLog.h"
#include "KrkrNSBitmapProbe.h"
#include "XP3Archive.h"
#endif
//---------------------------------------------------------------------------

// PSB/PIMG resources keep historical virtual ".tlg" names even when their
// bytes are PNG or WebP. Route built-in formats by signature so a virtual
// filename cannot select the wrong decoder.
static void TVPLoadGraphicBySignature(void *formatdata, void *callbackdata,
	tTVPGraphicSizeCallback sizecallback,
	tTVPGraphicScanLineCallback scanlinecallback,
	tTVPMetaInfoPushCallback metainfopushcallback,
	tTJSBinaryStream *source, tjs_int32 keyidx, tTVPGraphicLoadMode mode)
{
	tjs_uint8 header[16] = {};
	const tjs_uint64 original = source->GetPosition();
	const tjs_uint read = source->Read(header, sizeof(header));
	source->SetPosition(original);
	if (read >= 2 && !std::memcmp(header, "BM", 2))
		return TVPLoadBMP(formatdata, callbackdata, sizecallback, scanlinecallback,
			metainfopushcallback, source, keyidx, mode);
	if (read >= 8 && !std::memcmp(header, "\x89PNG\r\n\x1a\n", 8))
		return TVPLoadPNG(formatdata, callbackdata, sizecallback, scanlinecallback,
			metainfopushcallback, source, keyidx, mode);
	if (read >= 3 && !std::memcmp(header, "TLG", 3))
		return TVPLoadTLG(formatdata, callbackdata, sizecallback, scanlinecallback,
			metainfopushcallback, source, keyidx, mode);
	if (read >= 3 && header[0] == 0xff && header[1] == 0xd8 && header[2] == 0xff)
		return TVPLoadJPEG(formatdata, callbackdata, sizecallback, scanlinecallback,
			metainfopushcallback, source, keyidx, mode);
#ifdef TVP_IMAGE_ENABLE_WEBP
	if (read >= 12 && !std::memcmp(header, "RIFF", 4) && !std::memcmp(header + 8, "WEBP", 4))
		return TVPLoadWEBP(formatdata, callbackdata, sizecallback, scanlinecallback,
			metainfopushcallback, source, keyidx, mode);
#endif
#ifdef _WIN32
	if (read >= 4 && !std::memcmp(header, "\x49\x49\xbc\x01", 4))
		return TVPLoadJXR(formatdata, callbackdata, sizecallback, scanlinecallback,
			metainfopushcallback, source, keyidx, mode);
#endif
	TVPThrowExceptionMessage(TVPImageLoadError, TJS_W("Invalid image signature"));
}

static void TVPLoadHeaderBySignature(void *formatdata, tTJSBinaryStream *source,
	iTJSDispatch2 **dictionary)
{
	tjs_uint8 header[16] = {};
	const tjs_uint64 original = source->GetPosition();
	const tjs_uint read = source->Read(header, sizeof(header));
	source->SetPosition(original);
	if (read >= 2 && !std::memcmp(header, "BM", 2)) return TVPLoadHeaderBMP(formatdata, source, dictionary);
	if (read >= 8 && !std::memcmp(header, "\x89PNG\r\n\x1a\n", 8)) return TVPLoadHeaderPNG(formatdata, source, dictionary);
	if (read >= 3 && !std::memcmp(header, "TLG", 3)) return TVPLoadHeaderTLG(formatdata, source, dictionary);
	if (read >= 3 && header[0] == 0xff && header[1] == 0xd8 && header[2] == 0xff) return TVPLoadHeaderJPG(formatdata, source, dictionary);
#ifdef TVP_IMAGE_ENABLE_WEBP
	if (read >= 12 && !std::memcmp(header, "RIFF", 4) && !std::memcmp(header + 8, "WEBP", 4)) return TVPLoadHeaderWEBP(formatdata, source, dictionary);
#endif
#ifdef _WIN32
	if (read >= 4 && !std::memcmp(header, "\x49\x49\xbc\x01", 4)) return TVPLoadHeaderJXR(formatdata, source, dictionary);
#endif
	TVPThrowExceptionMessage(TVPImageLoadError, TJS_W("Invalid image signature"));
}

//---------------------------------------------------------------------------

void tTVPGraphicHandlerType::Load( void* formatdata, void *callbackdata, tTVPGraphicSizeCallback sizecallback, tTVPGraphicScanLineCallback scanlinecallback,
	tTVPMetaInfoPushCallback metainfopushcallback, tTJSBinaryStream *src, tjs_int32 keyidx, tTVPGraphicLoadMode mode)
{
	if( LoadHandler == NULL ) TVPThrowExceptionMessage(TVPUnknownGraphicFormat, TJS_W("unknown"));

#ifdef _WIN32
#endif
#if 1
	if( IsPlugin )
	{
		tTVPIStreamAdapter *istream = new tTVPIStreamAdapter(src);
		try {
			LoadHandlerPlugin( formatdata, callbackdata, sizecallback, scanlinecallback, metainfopushcallback,
				istream, keyidx, mode);
		} catch(...) {
			istream->ClearStream();
			istream->Release();
			throw;
		}
		istream->ClearStream();
		istream->Release();
	}
	else
#endif
	{
		LoadHandler( formatdata, callbackdata, sizecallback, scanlinecallback, metainfopushcallback,
			src, keyidx, mode);
	}
}
void tTVPGraphicHandlerType::Save( const ttstr & storagename, const ttstr & mode, const tTVPBaseBitmap* image, iTJSDispatch2* meta )
{
	if( SaveHandler == NULL ) TVPThrowExceptionMessage(TVPUnknownGraphicFormat, mode );

	tTJSBinaryStream *stream = TVPCreateStream(TVPNormalizeStorageName(storagename), TJS_BS_WRITE);
#ifdef _WIN32
#endif
#if 1
	if( IsPlugin )
	{
		tTVPIStreamAdapter *istream = new tTVPIStreamAdapter(stream);
		try {
			tjs_uint h = image->GetHeight();
			tjs_uint w = image->GetWidth();
			SaveHandlerPlugin( FormatData, (void*)image, istream, mode, w, h, tTVPBitmapScanLineCallbackForSave, meta );
		} catch(...) {
			istream->Release();
			throw;
		}
		istream->Release();
	}
	else
#endif
	{
		try {
			SaveHandler( FormatData, stream, image, mode, meta );
		} catch(...) {
			delete stream;
			throw;
		}
		delete stream;
	}
}
void tTVPGraphicHandlerType::Header( tTJSBinaryStream *src, iTJSDispatch2** dic )
{
	if( HeaderHandler == NULL ) TVPThrowExceptionMessage(TVPUnknownGraphicFormat, TJS_W("unknown") );

#ifdef _WIN32
#endif
#if 1
	if( IsPlugin )
	{
		tTVPIStreamAdapter *istream = new tTVPIStreamAdapter(src);
		try {
			HeaderHandlerPlugin( FormatData, istream, dic );
		} catch(...) {
			istream->ClearStream();
			istream->Release();
			throw;
		}
		istream->ClearStream();
		istream->Release();
	}
	else
#endif
	{
		HeaderHandler( FormatData, src, dic );
	}
}

//---------------------------------------------------------------------------

bool TVPAcceptSaveAsBMP( void* formatdata, const ttstr & type, class iTJSDispatch2** dic )
{
	bool result = false;
	if( type.StartsWith(TJS_W("bmp")) ) result = true;
	else if( type == TJS_W(".bmp") ) result = true;
	else if( type == TJS_W(".dib") ) result = true;
	if( result && dic ) {
		tTJSVariant result;
		TVPExecuteExpression(
			TJS_W("(const)%[")
			TJS_W("\"bpp\"=>(const)%[\"type\"=>\"select\",\"items\"=>(const)[\"32\",\"24\",\"8\"],\"desc\"=>\"bpp\",\"default\"=>0]")
			TJS_W("]"),
			NULL, &result );
		if( result.Type() == tvtObject ) {
			*dic = result.AsObject();
		}
		//*dic = TJSCreateDictionaryObject();
	}
	return result;
}
//---------------------------------------------------------------------------
// Graphics Format Management
//---------------------------------------------------------------------------

class tTVPGraphicType
{
public:
	tTJSHashTable<ttstr, tTVPGraphicHandlerType> Hash;
	std::vector<tTVPGraphicHandlerType> Handlers;

	static bool Avail;

	tTVPGraphicType()
	{
		// register some native-supported formats
		Handlers.push_back(tTVPGraphicHandlerType(
			TJS_W(".bmp"), TVPLoadGraphicBySignature, TVPLoadHeaderBySignature, TVPSaveAsBMP, TVPAcceptSaveAsBMP, NULL));
		Handlers.push_back(tTVPGraphicHandlerType(
			TJS_W(".dib"), TVPLoadGraphicBySignature, TVPLoadHeaderBySignature, TVPSaveAsBMP, TVPAcceptSaveAsBMP, NULL));
		Handlers.push_back(tTVPGraphicHandlerType(
			TJS_W(".jpeg"), TVPLoadGraphicBySignature, TVPLoadHeaderBySignature, TVPSaveAsJPG, TVPAcceptSaveAsJPG, NULL));
		Handlers.push_back(tTVPGraphicHandlerType(
			TJS_W(".jpg"), TVPLoadGraphicBySignature, TVPLoadHeaderBySignature, TVPSaveAsJPG, TVPAcceptSaveAsJPG, NULL));
		Handlers.push_back(tTVPGraphicHandlerType(
			TJS_W(".jif"), TVPLoadGraphicBySignature, TVPLoadHeaderBySignature, TVPSaveAsJPG, TVPAcceptSaveAsJPG, NULL));
		Handlers.push_back(tTVPGraphicHandlerType(
			TJS_W(".png"), TVPLoadGraphicBySignature, TVPLoadHeaderBySignature, TVPSaveAsPNG, TVPAcceptSaveAsPNG, NULL));
#ifdef TVP_IMAGE_ENABLE_WEBP
		Handlers.push_back(tTVPGraphicHandlerType(
			TJS_W(".webp"), TVPLoadGraphicBySignature, TVPLoadHeaderBySignature, NULL, NULL, NULL));
#endif
		Handlers.push_back(tTVPGraphicHandlerType(
			TJS_W(".tlg"), TVPLoadGraphicBySignature, TVPLoadHeaderBySignature, TVPSaveAsTLG, TVPAcceptSaveAsTLG, NULL));
		Handlers.push_back(tTVPGraphicHandlerType(
			TJS_W(".tlg5"), TVPLoadGraphicBySignature, TVPLoadHeaderBySignature, TVPSaveAsTLG, TVPAcceptSaveAsTLG, NULL));
		Handlers.push_back(tTVPGraphicHandlerType(
			TJS_W(".tlg6"), TVPLoadGraphicBySignature, TVPLoadHeaderBySignature, TVPSaveAsTLG, TVPAcceptSaveAsTLG, NULL));
#ifdef _WIN32
		Handlers.push_back(tTVPGraphicHandlerType(
			TJS_W(".jxr"), TVPLoadJXR, TVPLoadHeaderJXR, TVPSaveAsJXR, TVPAcceptSaveAsJXR, NULL));
#endif
		ReCreateHash();
		Avail = true;
	}

	~tTVPGraphicType()
	{
		Avail = false;
	}

	void ReCreateHash()
	{
		// re-create hash table for faster search

		std::vector<tTVPGraphicHandlerType>::iterator i;
		for(i = Handlers.begin();
			i!= Handlers.end(); i++)
		{
			Hash.Add(i->Extension, *i);
		}
	}

	void Register( const tTVPGraphicHandlerType& hander )
	{
		// register graphic format to the table.
		Handlers.push_back(hander);
		ReCreateHash();
	}

	void Unregister( const tTVPGraphicHandlerType& hander )
	{
		// unregister format from table.

		std::vector<tTVPGraphicHandlerType>::iterator i;

		if(Handlers.size() > 0)
		{
			//for(i = Handlers.end() -1; i >= Handlers.begin(); i--)
			for(i = Handlers.begin(); i != Handlers.end(); i++)
			{
				if(hander == *i)
				{
					Handlers.erase(i);
					break;
				}
			}
		}

		ReCreateHash();
	}

} static TVPGraphicType;
bool tTVPGraphicType::Avail = false;
//---------------------------------------------------------------------------
void TVPRegisterGraphicLoadingHandler(const ttstr & name,
	tTVPGraphicLoadingHandler loading,
	tTVPGraphicHeaderLoadingHandler header,
	tTVPGraphicSaveHandler save,
	tTVPGraphicAcceptSaveHandler accept,
	void * formatdata)
{
	// name must be un-capitalized
	if(TVPGraphicType.Avail)
	{
		TVPGraphicType.Register(tTVPGraphicHandlerType(name, loading, header, save, accept, formatdata));
	}
}
//---------------------------------------------------------------------------
void TVPUnregisterGraphicLoadingHandler(const ttstr & name,
	tTVPGraphicLoadingHandler loading,
	tTVPGraphicHeaderLoadingHandler header,
	tTVPGraphicSaveHandler save,
	tTVPGraphicAcceptSaveHandler accept,
	void * formatdata)
{
	// name must be un-capitalized
	if(TVPGraphicType.Avail)
	{
		TVPGraphicType.Unregister(tTVPGraphicHandlerType(name, loading, header, save, accept, formatdata));
	}
}
//---------------------------------------------------------------------------
void TVPRegisterGraphicLoadingHandler(const ttstr & name,
	tTVPGraphicLoadingHandlerForPlugin loading,
	tTVPGraphicHeaderLoadingHandlerForPlugin header,
	tTVPGraphicSaveHandlerForPlugin save,
	tTVPGraphicAcceptSaveHandler accept,
	void* formatdata)
{
	// name must be un-capitalized
	if(TVPGraphicType.Avail)
	{
		TVPGraphicType.Register(tTVPGraphicHandlerType(name, loading, header, save, accept, formatdata));
	}
}
//---------------------------------------------------------------------------
void TVPUnregisterGraphicLoadingHandler(const ttstr & name,
	tTVPGraphicLoadingHandlerForPlugin loading,
	tTVPGraphicHeaderLoadingHandlerForPlugin header,
	tTVPGraphicSaveHandlerForPlugin save,
	tTVPGraphicAcceptSaveHandler accept,
	void* formatdata)
{
	// name must be un-capitalized
	if(TVPGraphicType.Avail)
	{
		TVPGraphicType.Unregister(tTVPGraphicHandlerType(name, loading, header, save, accept, formatdata));
	}
}
//---------------------------------------------------------------------------
tTVPGraphicHandlerType* TVPGetGraphicLoadHandler( const ttstr& ext )
{
	return TVPGraphicType.Hash.Find(ext);
}
bool TVPResolveGraphicForAsyncTouch(const ttstr &name, ttstr &loadname,
	tTVPGraphicHandlerType *&handler)
{
	// Handler registration and extension discovery belong to the
	// main thread. The worker receives a copy of the selected native handler.
	const ttstr ext = TVPExtractStorageExt(name);
	loadname = name;
	handler = NULL;
	if (ext.IsEmpty()) {
		for (auto i = TVPGraphicType.Hash.GetFirst(); !i.IsNull(); i++) {
			const ttstr candidate = name + i.GetKey();
			if (TVPIsExistentStorage(candidate)) {
				loadname = candidate;
				handler = &i.GetValue();
				break;
			}
		}
	} else {
		handler = TVPGetGraphicLoadHandler(ext);
	}
	// Like the reference's raw asynchronous path, accept registered native
	// plugin handlers and do not discover companion masks/province images here.
	return handler != NULL;
}
/*
	loading handlers return whether the image contains an alpha channel.
*/
//---------------------------------------------------------------------------
const void* tTVPBitmapScanLineCallbackForSave(void *callbackdata, tjs_int y)
{
	tTVPBaseBitmap* image = (tTVPBaseBitmap*)callbackdata;
	return image->GetScanLine(y);
}
//---------------------------------------------------------------------------
void TVPLoadImageHeader( const ttstr & storagename, iTJSDispatch2** dic )
{
	if( dic == NULL ) return;

	ttstr ext = TVPExtractStorageExt(storagename);
	if(ext == TJS_W("")) TVPThrowExceptionMessage(TVPUnknownGraphicFormat, storagename);
	tTVPGraphicHandlerType * handler = TVPGraphicType.Hash.Find(ext);
	if(!handler) TVPThrowExceptionMessage(TVPUnknownGraphicFormat, storagename);

	tTVPStreamHolder holder(storagename); // open a storage named "storagename"
	handler->Header( holder.Get(), dic );
}
//---------------------------------------------------------------------------
void TVPSaveImage( const ttstr & storagename, const ttstr & mode, const tTVPBaseBitmap* image, iTJSDispatch2* meta )
{
	if(!image->Is32BPP())
		TVPThrowInternalError;

	tTVPGraphicHandlerType * handler;
	tTJSHashTable<ttstr, tTVPGraphicHandlerType>::tIterator i;
	for(i = TVPGraphicType.Hash.GetFirst(); !i.IsNull(); i++)
	{
		handler = & i.GetValue();
		if( handler->AcceptSave( mode, NULL ) )
		{
			break;
		}
		else
		{
			handler = NULL;
		}
	}
	if( handler ) handler->Save( storagename, mode, image, meta );
	else TVPThrowExceptionMessage(TVPUnknownGraphicFormat, mode);
}
//---------------------------------------------------------------------------
bool TVPGetSaveOption( const ttstr & type, iTJSDispatch2** dic )
{
	tTVPGraphicHandlerType * handler;
	tTJSHashTable<ttstr, tTVPGraphicHandlerType>::tIterator i;
	for(i = TVPGraphicType.Hash.GetFirst(); !i.IsNull(); i++ )
	{
		handler = & i.GetValue();
		if( handler->AcceptSave( type, dic ) )
		{
			return true;
		}
	}
	return false;
}
//---------------------------------------------------------------------------


//---------------------------------------------------------------------------
// BMP loading handler
//---------------------------------------------------------------------------

//---------------------------------------------------------------------------
#define TVP_BMP_READ_LINE_MAX 8
void TVPInternalLoadBMP(void *callbackdata,
	tTVPGraphicSizeCallback sizecallback,
	tTVPGraphicScanLineCallback scanlinecallback,
	TVP_WIN_BITMAPINFOHEADER &bi,
	const tjs_uint8 *palsrc,
	tTJSBinaryStream * src,
	tjs_int keyidx,
	tTVPBMPAlphaType alphatype,
	tTVPGraphicLoadMode mode)
{
	// mostly taken ( but totally re-written ) from SDL,
	// http://www.libsdl.org/

	// TODO: only checked on Win32 platform


	if(bi.biSize == 12)
	{
		// OS/2
		bi.biCompression = BI_RGB;
		bi.biClrUsed = 1 << bi.biBitCount;
	}

	tjs_uint16 orgbitcount = bi.biBitCount;
	if(bi.biBitCount == 1 || bi.biBitCount == 4)
	{
		bi.biBitCount = 8;
	}

	switch(bi.biCompression)
	{
	case BI_RGB:
		// if there are no masks, use the defaults
		break; // use default
/*
		if( bf.bfOffBits == ( 14 + bi.biSize) )
		{
		}
		// fall through -- read the RGB masks
*/
	case BI_BITFIELDS:
		TVPThrowExceptionMessage(TVPImageLoadError, (const tjs_char*)TVPBitFieldsNotSupported );

	default:
 		TVPThrowExceptionMessage(TVPImageLoadError, (const tjs_char*)TVPCompressedBmpNotSupported );
	}

	// load palette
	tjs_uint32 palette[256];   // (msb) argb (lsb)
	if(orgbitcount <= 8)
	{
		if(bi.biClrUsed == 0) bi.biClrUsed = 1 << orgbitcount ;
		if(bi.biSize == 12)
		{
			// read OS/2 palette
			for(tjs_uint i = 0; i < bi.biClrUsed; i++)
			{
				palette[i] = palsrc[0] + (palsrc[1]<<8) + (palsrc[2]<<16) +
					0xff000000;
				palsrc += 3;
			}
		}
		else
		{
			// read Windows palette
			for(tjs_uint i = 0; i<bi.biClrUsed; i++)
			{
				palette[i] = palsrc[0] + (palsrc[1]<<8) + (palsrc[2]<<16) +
					0xff000000;
					// we assume here that the palette's unused segment is useless.
					// fill it with 0xff ( = completely opaque )
				palsrc += 4;
			}
		}

		if(mode == glmGrayscale)
		{
			TVPDoGrayScale(palette, 256);
		}

		if(keyidx != -1)
		{
			// if color key by palette index is specified
			palette[keyidx&0xff] &= 0x00ffffff; // make keyidx transparent
		}
	}
	else
	{
		if(mode == glmPalettized)
			TVPThrowExceptionMessage(TVPImageLoadError, (const tjs_char*)TVPUnsupportedColorModeForPalettImage );
	}

	tjs_int height;
	height = bi.biHeight<0?-bi.biHeight:bi.biHeight;
		// positive value of bi.biHeight indicates top-down DIB

	sizecallback(callbackdata, bi.biWidth, height);

	tjs_int pitch;
	pitch = (((bi.biWidth * orgbitcount) + 31) & ~31) /8;
	tjs_uint8 *readbuf = (tjs_uint8 *)TJSAlignedAlloc(pitch * TVP_BMP_READ_LINE_MAX, 4);
	tjs_uint8 *buf;
	tjs_int bufremain = 0;
	try
	{
		// process per a line
		tjs_int src_y = 0;
		tjs_int dest_y;
		if(bi.biHeight>0) dest_y = bi.biHeight-1; else dest_y = 0;

		for(; src_y < height; src_y++)
		{
			if(bufremain == 0)
			{
				tjs_int remain = height - src_y;
				tjs_int read_lines = remain > TVP_BMP_READ_LINE_MAX ?
					TVP_BMP_READ_LINE_MAX : remain;
				src->ReadBuffer(readbuf, pitch * read_lines);
				bufremain = read_lines;
				buf = readbuf;
			}

			void *scanline = scanlinecallback(callbackdata, dest_y);
			if(!scanline) break;

			switch(orgbitcount)
			{
				// convert pixel format
			case 1:
				if(mode == glmPalettized)
				{
					TVPBLExpand1BitTo8Bit(
						(tjs_uint8*)scanline,
						(tjs_uint8*)buf, bi.biWidth);
				}
				else if(mode == glmGrayscale)
				{
					TVPBLExpand1BitTo8BitPal(
						(tjs_uint8*)scanline,
						(tjs_uint8*)buf, bi.biWidth, palette);
				}
				else
				{
					TVPBLExpand1BitTo32BitPal(
						(tjs_uint32*)scanline,
						(tjs_uint8*)buf, bi.biWidth, palette);
				}
				break;

			case 4:
				if(mode == glmPalettized)
				{
					TVPBLExpand4BitTo8Bit(
						(tjs_uint8*)scanline,
						(tjs_uint8*)buf, bi.biWidth);
				}
				else if(mode == glmGrayscale)
				{
					TVPBLExpand4BitTo8BitPal(
						(tjs_uint8*)scanline,
						(tjs_uint8*)buf, bi.biWidth, palette);
				}
				else
				{
					TVPBLExpand4BitTo32BitPal(
						(tjs_uint32*)scanline,
						(tjs_uint8*)buf, bi.biWidth, palette);
				}
				break;

			case 8:
				if(mode == glmPalettized)
				{
					// intact copy
					memcpy(scanline, buf, bi.biWidth);
				}
				else
				if(mode == glmGrayscale)
				{
					// convert to grayscale
					TVPBLExpand8BitTo8BitPal(
						(tjs_uint8*)scanline,
						(tjs_uint8*)buf, bi.biWidth, palette);
				}
				else
				{
					TVPBLExpand8BitTo32BitPal(
						(tjs_uint32*)scanline,
						(tjs_uint8*)buf, bi.biWidth, palette);
				}
				break;

			case 15:
			case 16:
				if(mode == glmGrayscale)
				{
					TVPBLConvert15BitTo8Bit(
						(tjs_uint8*)scanline,
						(tjs_uint16*)buf, bi.biWidth);
				}
				else
				{
					TVPBLConvert15BitTo32Bit(
						(tjs_uint32*)scanline,
						(tjs_uint16*)buf, bi.biWidth);
				}
				break;

			case 24:
				if(mode == glmGrayscale)
				{
					TVPBLConvert24BitTo8Bit(
						(tjs_uint8*)scanline,
						(tjs_uint8*)buf, bi.biWidth);
				}
				else
				{
					TVPBLConvert24BitTo32Bit(
						(tjs_uint32*)scanline,
						(tjs_uint8*)buf, bi.biWidth);
				}
				break;

			case 32:
				if(mode == glmGrayscale)
				{
					TVPBLConvert32BitTo8Bit(
						(tjs_uint8*)scanline,
						(tjs_uint32*)buf, bi.biWidth);
				}
				else
				{
					if(alphatype == batNone)
					{
						// alpha channel is not given by the bitmap.
						// destination alpha is filled with 255.
						TVPBLConvert32BitTo32Bit_NoneAlpha(
							(tjs_uint32*)scanline,
							(tjs_uint32*)buf, bi.biWidth);
					}
					else if(alphatype == batMulAlpha)
					{
						// this is the TVP native representation of the alpha channel.
						// simply copy from the buffer.
						TVPBLConvert32BitTo32Bit_MulAddAlpha(
							(tjs_uint32*)scanline,
							(tjs_uint32*)buf, bi.biWidth);
					}
					else if(alphatype == batAddAlpha)
					{
						// this is alternate representation of the alpha channel,
						// this must be converted to TVP native representation.
						TVPBLConvert32BitTo32Bit_AddAlpha(
							(tjs_uint32*)scanline,
							(tjs_uint32*)buf, bi.biWidth);

					}
				}
				break;
			}

			scanlinecallback(callbackdata, -1); // image was written

			if(bi.biHeight>0) dest_y--; else dest_y++;
			buf += pitch;
			bufremain--;
		}
		if(mode == glmNormalRGBA)
		{
			for(tjs_int y = 0; y < height; y++)
			{
				tjs_uint32 *current = (tjs_uint32*)scanlinecallback(callbackdata, y);
				TVPRedBlueSwap( current, bi.biWidth );
			}
		}
	}
	catch(...)
	{
		TJSAlignedDealloc(readbuf);
		throw;
	}

	TJSAlignedDealloc(readbuf);
}
//---------------------------------------------------------------------------
void TVPLoadBMP(void* formatdata, void *callbackdata, tTVPGraphicSizeCallback sizecallback,
	tTVPGraphicScanLineCallback scanlinecallback, tTVPMetaInfoPushCallback metainfopushcallback,
	tTJSBinaryStream *src, tjs_int keyidx,  tTVPGraphicLoadMode mode)
{
	// Windows BMP Loader
	// mostly taken ( but totally re-written ) from SDL,
	// http://www.libsdl.org/

	// TODO: only checked in Win32 platform



	tjs_uint64 firstpos = src->GetPosition();

	// check the magic
	tjs_uint8 magic[2];
	src->ReadBuffer(magic, 2);
	if(magic[0] != TJS_N('B') || magic[1] != TJS_N('M'))
		TVPThrowExceptionMessage(TVPImageLoadError, (const tjs_char*)TVPNotWindowsBmp );

	// read the BITMAPFILEHEADER
	TVP_WIN_BITMAPFILEHEADER bf;
	bf.bfSize = src->ReadI32LE();
	bf.bfReserved1 = src->ReadI16LE();
	bf.bfReserved2 = src->ReadI16LE();
	bf.bfOffBits = src->ReadI32LE();

	// read the BITMAPINFOHEADER
	TVP_WIN_BITMAPINFOHEADER bi;
	bi.biSize = src->ReadI32LE();
	if(bi.biSize == 12)
	{
		// OS/2 Bitmap
		memset(&bi, 0, sizeof(bi));
		bi.biWidth = (tjs_uint32)src->ReadI16LE();
		bi.biHeight = (tjs_uint32)src->ReadI16LE();
		bi.biPlanes = src->ReadI16LE();
		bi.biBitCount = src->ReadI16LE();
		bi.biClrUsed = 1 << bi.biBitCount;
	}
	else if(bi.biSize == 40)
	{
		// Windows Bitmap
		bi.biWidth = src->ReadI32LE();
		bi.biHeight = src->ReadI32LE();
		bi.biPlanes = src->ReadI16LE();
		bi.biBitCount = src->ReadI16LE();
		bi.biCompression = src->ReadI32LE();
		bi.biSizeImage = src->ReadI32LE();
		bi.biXPelsPerMeter = src->ReadI32LE();
		bi.biYPelsPerMeter = src->ReadI32LE();
		bi.biClrUsed = src->ReadI32LE();
		bi.biClrImportant = src->ReadI32LE();
	}
	else
	{
		TVPThrowExceptionMessage(TVPImageLoadError, (const tjs_char*)TVPUnsupportedHeaderVersion );
	}


	// load palette
	tjs_int palsize = (bi.biBitCount <= 8) ?
		((bi.biClrUsed == 0 ? (1<<bi.biBitCount) : bi.biClrUsed) *
		((bi.biSize == 12) ? 3:4)) : 0;  // bi.biSize == 12 ( OS/2 palette )
	tjs_uint8 *palette = NULL;

	if(palsize) palette = new tjs_uint8 [palsize];

	try
	{
		src->ReadBuffer(palette, palsize);
		src->SetPosition(firstpos + bf.bfOffBits);

		TVPInternalLoadBMP(callbackdata, sizecallback, scanlinecallback,
			bi, palette, src, keyidx, batMulAlpha, mode);
	}
	catch(...)
	{
		if(palette) delete [] palette;
		throw;
	}
	if(palette) delete [] palette;
}
//---------------------------------------------------------------------------





//---------------------------------------------------------------------------
// BMP saving handler
//---------------------------------------------------------------------------
#ifdef __SWITCH__
// Defined with the graphic cache below; saving a bitmap must not drop every
// decoded image (see TVPSaveAsBMP).
static void TVPCheckGraphicCacheLimit();
static void TVPTrimGraphicCache(bool scriptCompact = false);
#endif
static void TVPWriteLE16(tjs_uint8 *&data, tjs_uint16 number)
{
	data[0] = number & 0xff;
	data[1] = (number >> 8) & 0xff;
	data += 2;
}
//---------------------------------------------------------------------------
static void TVPWriteLE32(tjs_uint8 *&data, tjs_uint32 number)
{
	data[0] = number & 0xff;
	data[1] = (number >> 8) & 0xff;
	data[2] = (number >> 16) & 0xff;
	data[3] = (number >> 24) & 0xff;
	data += 4;
}
//---------------------------------------------------------------------------
void TVPSaveAsBMP( void* formatdata, tTJSBinaryStream* dst, const tTVPBaseBitmap* bmp, const ttstr & mode, iTJSDispatch2* meta )
{
	KrkrNSPerfScope perfSave(KrkrNSPerfOp::BmpSave);
	tjs_int pixelbytes;

	if(mode == TJS_W("bmp32") || mode == TJS_W("bmp"))
		pixelbytes = 4;
	else if(mode == TJS_W("bmp24"))
		pixelbytes = 3;
	else if(mode == TJS_W("bmp8"))
		pixelbytes = 1;
	else
		pixelbytes = 4;

	if( meta )
	{
		tTJSVariant val;
		tjs_error er = meta->PropGet(TJS_MEMBERMUSTEXIST, TJS_W("bpp"), NULL, &val, meta);
		if(TJS_SUCCEEDED(er))
		{
			tjs_int index = (tjs_int)val.AsInteger();
			switch( index ) {
			case 0: pixelbytes = 4; break;
			case 1: pixelbytes = 3; break;
			case 2: pixelbytes = 1; break;
			};
		}
	}

#ifdef __SWITCH__
	// Ordinary saves can keep scene art up to the configured limit. Preserve
	// the existing trim for small caches. Closing the output stream still
	// invalidates the rewritten thumbnail.
	if(TVPGetGraphicCacheLimit() > 64ull * 1024 * 1024)
		TVPCheckGraphicCacheLimit();
	else
		TVPTrimGraphicCache();
#else
	TVPClearGraphicCache();
#endif

	const tjs_uint width = bmp->GetWidth(), height = bmp->GetHeight();
	const tjs_uint bmppitch = (width * pixelbytes + 3u) & ~3u;
	tjs_uint8 header[sizeof(TVP_WIN_BITMAPFILEHEADER) + sizeof(TVP_WIN_BITMAPINFOHEADER)] = {};
	static_assert(sizeof(header) == 54, "BMP requires packed file and info headers");
	const tjs_uint offset = sizeof(header) + (pixelbytes == 1 ? 1024 : 0);
	const tjs_uint64 bytes = offset + tjs_uint64(bmppitch) * height;
	tjs_uint8 *field = header;
	TVPWriteLE16(field, 0x4d42);
	TVPWriteLE32(field, static_cast<tjs_uint32>(bytes));
	TVPWriteLE32(field, 0); // bfReserved1 and bfReserved2
	TVPWriteLE32(field, offset);
	TVPWriteLE32(field, sizeof(TVP_WIN_BITMAPINFOHEADER));
	TVPWriteLE32(field, width);
	TVPWriteLE32(field, height);
	TVPWriteLE16(field, 1);
	TVPWriteLE16(field, pixelbytes * 8);
	TVPWriteLE32(field, BI_RGB); // remaining info fields are zero
	dst->WriteBuffer(header, sizeof(header));

	if(pixelbytes == 1)
	{
		tjs_uint8 palette[1024];
		tjs_uint8 *p = palette;
		for(tjs_int i = 0; i < 256; i++)
		{
			p[0] = TVP252DitherPalette[0][i];
			p[1] = TVP252DitherPalette[1][i];
			p[2] = TVP252DitherPalette[2][i];
			p[3] = 0;
			p += 4;
		}
		dst->WriteBuffer(palette, sizeof(palette));
	}

	// Group complete bottom-up rows into synchronous writes. Fall back to
	// the original one-row footprint if the optional buffer cannot fit.
	constexpr tjs_uint chunkBytes = 64 * 1024;
	tjs_uint rows = bmppitch ? (std::min)(height, chunkBytes / bmppitch) : 0;
	std::unique_ptr<tjs_uint8[]> buffer;
	if(rows > 1) buffer.reset(new(std::nothrow) tjs_uint8[rows * bmppitch]);
	if(height && !buffer)
	{
		rows = 1;
		buffer.reset(new tjs_uint8[bmppitch]);
	}
	// Deterministic zero padding for non-aligned 8/24-bit scanlines.
	if(buffer && bmppitch != width * pixelbytes) memset(buffer.get(), 0, rows * bmppitch);
	tjs_uint pending = 0;
	for(tjs_uint y = height; y-- > 0;)
	{
		auto *dest = buffer.get() + pending * bmppitch;
		try
		{
			const auto *src = static_cast<const tjs_uint8 *>(bmp->GetScanLine(y));
			if(pixelbytes == 4)
				memcpy(dest, src, bmppitch);
			else if(pixelbytes == 1)
				TVPDither32BitTo8Bit(dest, reinterpret_cast<const tjs_uint32 *>(src), width, 0, y);
			else
			{
				for(tjs_uint x = 0; x < width; x++)
				{
					dest[0] = src[0];
					dest[1] = src[1];
					dest[2] = src[2];
					dest += 3;
					src += 4;
				}
			}
		}
		catch(...)
		{
			// Preserve the prefix of completed rows on a source failure.
			if(pending) dst->WriteBuffer(buffer.get(), pending * bmppitch);
			throw;
		}
		if(++pending == rows || y == 0)
		{
			dst->WriteBuffer(buffer.get(), pending * bmppitch);
			pending = 0;
		}
	}
	perfSave.Bytes(bytes);
}
//---------------------------------------------------------------------------

void TVPLoadHeaderBMP( void* formatdata, tTJSBinaryStream *src, iTJSDispatch2** dic )
{
	tjs_uint64 firstpos = src->GetPosition();

	// check the magic
	tjs_uint8 magic[2];
	src->ReadBuffer(magic, 2);
	if(magic[0] != TJS_N('B') || magic[1] != TJS_N('M'))
		TVPThrowExceptionMessage(TVPImageLoadError, (const tjs_char*)TVPNotWindowsBmp );

	// read the BITMAPFILEHEADER
	TVP_WIN_BITMAPFILEHEADER bf;
	bf.bfSize = src->ReadI32LE();
	bf.bfReserved1 = src->ReadI16LE();
	bf.bfReserved2 = src->ReadI16LE();
	bf.bfOffBits = src->ReadI32LE();

	// read the BITMAPINFOHEADER
	TVP_WIN_BITMAPINFOHEADER bi;
	bi.biSize = src->ReadI32LE();
	if(bi.biSize == 12)
	{
		// OS/2 Bitmap
		memset(&bi, 0, sizeof(bi));
		bi.biWidth = (tjs_uint32)src->ReadI16LE();
		bi.biHeight = (tjs_uint32)src->ReadI16LE();
		bi.biPlanes = src->ReadI16LE();
		bi.biBitCount = src->ReadI16LE();
		bi.biClrUsed = 1 << bi.biBitCount;
	}
	else if(bi.biSize == 40)
	{
		// Windows Bitmap
		bi.biWidth = src->ReadI32LE();
		bi.biHeight = src->ReadI32LE();
		bi.biPlanes = src->ReadI16LE();
		bi.biBitCount = src->ReadI16LE();
		bi.biCompression = src->ReadI32LE();
		bi.biSizeImage = src->ReadI32LE();
		bi.biXPelsPerMeter = src->ReadI32LE();
		bi.biYPelsPerMeter = src->ReadI32LE();
		bi.biClrUsed = src->ReadI32LE();
		bi.biClrImportant = src->ReadI32LE();
	}
	else
	{
		TVPThrowExceptionMessage(TVPImageLoadError, (const tjs_char*)TVPUnsupportedHeaderVersion );
	}

	tjs_int palsize = (bi.biBitCount <= 8) ?
		((bi.biClrUsed == 0 ? (1<<bi.biBitCount) : bi.biClrUsed) *
		((bi.biSize == 12) ? 3:4)) : 0;  // bi.biSize == 12 ( OS/2 palette )
	palsize = palsize > 0 ? 1 : 0;

	*dic = TJSCreateDictionaryObject();
	tTJSVariant val(bi.biWidth);
	(*dic)->PropSet(TJS_MEMBERENSURE, TJS_W("width"), 0, &val, (*dic) );
	val = tTJSVariant(bi.biHeight);
	(*dic)->PropSet(TJS_MEMBERENSURE, TJS_W("height"), 0, &val, (*dic) );
	val = tTJSVariant(bi.biBitCount);
	(*dic)->PropSet(TJS_MEMBERENSURE, TJS_W("bpp"), 0, &val, (*dic) );
	val = tTJSVariant(palsize);
	(*dic)->PropSet(TJS_MEMBERENSURE, TJS_W("palette"), 0, &val, (*dic) );
}

//---------------------------------------------------------------------------
// TVPLoadGraphic related
//---------------------------------------------------------------------------
enum tTVPLoadGraphicType
{
	lgtFullColor, // full 32bit color
	lgtPalGray, // palettized or grayscale
	lgtMask // mask
};
struct tTVPLoadGraphicData
{
	ttstr Name;
	tTVPBaseBitmap *Dest;
	tTVPLoadGraphicType Type;
	tjs_int ColorKey;
	tjs_uint8 *Buffer;
	tjs_uint ScanLineNum;
	tjs_uint DesW;
	tjs_uint DesH;
	tjs_uint OrgW;
	tjs_uint OrgH;
	tjs_uint BufW;
	tjs_uint BufH;
	bool NeedMetaInfo;
	bool Unpadding;
	std::vector<tTVPGraphicMetaInfoPair> * MetaInfo;
};
//---------------------------------------------------------------------------
static void TVPLoadGraphic_SizeCallback(void *callbackdata, tjs_uint w,
	tjs_uint h)
{
	tTVPLoadGraphicData * data = (tTVPLoadGraphicData *)callbackdata;

	// check size
	data->OrgW = w;
	data->OrgH = h;
	if(data->DesW && w < data->DesW) w = data->DesW;
	if(data->DesH && h < data->DesH) h = data->DesH;
	data->BufW = w;
	data->BufH = h;

	// create buffer
	if(data->Type == lgtMask)
	{
		// mask ( _m ) load

		// check the image previously loaded
		if(data->Dest->GetWidth() != w || data->Dest->GetHeight() != h)
			TVPThrowExceptionMessage(TVPMaskSizeMismatch);

		// allocate line buffer
		data->Buffer = new tjs_uint8 [w];
	}
	else
	{
		// normal load or province load
		data->Dest->Recreate(w, h, data->Type!=lgtFullColor?8:32, data->Unpadding);
	}
}
//---------------------------------------------------------------------------
static void * TVPLoadGraphic_ScanLineCallback(void *callbackdata, tjs_int y)
{
	tTVPLoadGraphicData * data = (tTVPLoadGraphicData *)callbackdata;

	if(y >= 0)
	{
		// query of line buffer

		data->ScanLineNum = y;
		if(data->Type == lgtMask)
		{
			// mask
			return data->Buffer;
		}
		else
		{
			// return the scanline for writing
			return data->Dest->GetScanLineForWrite(y);
		}
	}
	else
	{
		// y==-1 indicates the buffer previously returned was written

		if(data->Type == lgtMask)
		{
			// mask

			// tile for horizontal direction
			tjs_uint i;
			for(i = data->OrgW; i<data->BufW; i+=data->OrgW)
			{
				tjs_uint w = data->BufW - i;
				w = w > data->OrgW ? data->OrgW : w;
				memcpy(data->Buffer + i, data->Buffer, w);
			}

			// bind mask buffer to main image buffer ( and tile for vertical )
			for(i = data->ScanLineNum; i<data->BufH; i+=data->OrgH)
			{
				TVPBindMaskToMain(
					(tjs_uint32*)data->Dest->GetScanLineForWrite(i),
					data->Buffer, data->BufW);
			}
			return NULL;
		}
		else if(data->Type == lgtFullColor)
		{
			tjs_uint32 * sl =
				(tjs_uint32*)data->Dest->GetScanLineForWrite(data->ScanLineNum);
			if((data->ColorKey & 0xff000000) == 0x00000000)
			{
				// make alpha from color key
				TVPMakeAlphaFromKey(
					sl,
					data->BufW,
					data->ColorKey);
			}

			// tile for horizontal direction
			tjs_uint i;
			for(i = data->OrgW; i<data->BufW; i+=data->OrgW)
			{
				tjs_uint w = data->BufW - i;
				w = w > data->OrgW ? data->OrgW : w;
				memcpy(sl + i, sl, w * sizeof(tjs_uint32));
			}

			// tile for vertical direction
			for(i = data->ScanLineNum + data->OrgH; i<data->BufH; i+=data->OrgH)
			{
				memcpy(
					(tjs_uint32*)data->Dest->GetScanLineForWrite(i),
					sl,
					data->BufW * sizeof(tjs_uint32) );
			}

			return NULL;
		}
		else if(data->Type == lgtPalGray)
		{
			// nothing to do
			if(data->OrgW < data->BufW || data->OrgH < data->BufH)
			{
				tjs_uint8 * sl =
					(tjs_uint8*)data->Dest->GetScanLineForWrite(data->ScanLineNum);
				tjs_uint i;

				// tile for horizontal direction
				for(i = data->OrgW; i<data->BufW; i+=data->OrgW)
				{
					tjs_uint w = data->BufW - i;
					w = w > data->OrgW ? data->OrgW : w;
					memcpy(sl + i, sl, w * sizeof(tjs_uint8));
				}

				// tile for vertical direction
				for(i = data->ScanLineNum + data->OrgH; i<data->BufH; i+=data->OrgH)
				{
					memcpy(
						(tjs_uint8*)data->Dest->GetScanLineForWrite(i),
						sl,
						data->BufW * sizeof(tjs_uint8));
				}
			}

			return NULL;
		}
	}
	return NULL;
}
//---------------------------------------------------------------------------
#if defined(__SWITCH__) && defined(TVP_IMAGE_ENABLE_WEBP)
bool TVPCanDecodeWebPToBitmap(void *callbackdata, tTVPGraphicSizeCallback sizecallback,
	tTVPGraphicScanLineCallback scanlinecallback, tjs_uint width, tjs_uint height, bool &unpadding)
{
	if (sizecallback != TVPLoadGraphic_SizeCallback || scanlinecallback != TVPLoadGraphic_ScanLineCallback)
		return false;
	auto *data = static_cast<tTVPLoadGraphicData *>(callbackdata);
	if (data->Type != lgtFullColor || data->DesW > width || data->DesH > height ||
		(data->ColorKey & 0xff000000) == 0) return false;
	unpadding = data->Unpadding;
	return true;
}

void TVPCommitDecodedWebP(void *callbackdata, const tTVPBaseBitmap &bitmap)
{
	auto *data = static_cast<tTVPLoadGraphicData *>(callbackdata);
	data->Dest->AssignBitmap(bitmap);
	data->OrgW = data->BufW = bitmap.GetWidth();
	data->OrgH = data->BufH = bitmap.GetHeight();
}
#endif
//---------------------------------------------------------------------------
static void TVPLoadGraphic_MetaInfoPushCallback(void *callbackdata,
	const ttstr & name, const ttstr & value)
{
	tTVPLoadGraphicData * data = (tTVPLoadGraphicData *)callbackdata;

	if(data->NeedMetaInfo)
	{
		if(!data->MetaInfo) data->MetaInfo = new std::vector<tTVPGraphicMetaInfoPair>();
		data->MetaInfo->push_back(tTVPGraphicMetaInfoPair(name, value));
	}
}
//---------------------------------------------------------------------------
//static int _USERENTRY TVPColorCompareFunc(const void *_a, const void *_b)
static int TVPColorCompareFunc(const void *_a, const void *_b)
{
	tjs_uint32 a = *(const tjs_uint32*)_a;
	tjs_uint32 b = *(const tjs_uint32*)_b;

	if(a<b) return -1;
	if(a==b) return 0;
	return 1;
}
//---------------------------------------------------------------------------
static void TVPMakeAlphaFromAdaptiveColor(tTVPBaseBitmap *dest)
{
	// make adaptive color key and make alpha from it.
	// adaptive color key is most used(popular) color at first line of the
	// graphic.
	if(!dest->Is32BPP()) return;

	// copy first line to buffer
	tjs_int w = dest->GetWidth();
	tjs_int pitch =  std::abs(dest->GetPitchBytes());
	tjs_uint32 * buffer = new tjs_uint32[pitch];

	try
	{
		const void *d = dest->GetScanLine(0);

		memcpy(buffer, d, pitch);
		tjs_int i;
		for(i = w -1; i>=0; i--) buffer[i] &= 0xffffff;
		buffer[w] = (tjs_uint32)-1; // a sentinel

		// sort by color
		qsort(buffer, dest->GetWidth(), sizeof(tjs_uint32), TVPColorCompareFunc);

		// find most used color
		tjs_int maxlen = 0;
		tjs_uint32 maxlencolor = 0;
		tjs_uint32 pcolor = (tjs_uint32)-1;
		tjs_int l = 0;
		for(i = 0; i< w+1; i++)
		{
			if(buffer[i] != pcolor)
			{
				if(maxlen < l)
				{
					maxlen = l;
					maxlencolor = pcolor;
					l = 0;
				}
			}
			else
			{
				l++;
			}
			pcolor = buffer[i];
		}

		if(maxlencolor == (tjs_uint32)-1)
		{
			// may color be not found...
			maxlencolor = 0; // black is a default colorkey
		}

		// make alpha from maxlencolor
		tjs_int h;
		for(h = dest->GetHeight()-1; h>=0; h--)
		{
			TVPMakeAlphaFromKey((tjs_uint32*)dest->GetScanLineForWrite(h),
				w, maxlencolor);

		}

	}
	catch(...)
	{
		delete [] buffer;
		throw;
	}

	delete [] buffer;
}
//---------------------------------------------------------------------------
static void TVPDoAlphaColorMat(tTVPBaseBitmap *dest, tjs_uint32 color)
{
	// Do alpha matting.
	// 'mat' means underlying color of the image. This function piles
	// specified color under the image, then blend. The output image
	// will be totally opaque. This function always assumes the image
	// has pixel value for alpha blend mode, not additive alpha blend mode.
	if(!dest->Is32BPP()) return;

	tjs_int w = dest->GetWidth();
	tjs_int h = dest->GetHeight();

	for(tjs_int y = 0; y < h; y++)
	{
		tjs_uint32 * buffer = (tjs_uint32*)dest->GetScanLineForWrite(y);
		TVPAlphaColorMat(buffer, color, w);
	}
}
//---------------------------------------------------------------------------



//---------------------------------------------------------------------------
iTJSDispatch2 * TVPMetaInfoPairsToDictionary(
	std::vector<tTVPGraphicMetaInfoPair> *vec)
{
	if(!vec) return NULL;
	std::vector<tTVPGraphicMetaInfoPair>::iterator i;
	iTJSDispatch2 *dic = TJSCreateDictionaryObject();
	try
	{
		for(i = vec->begin(); i != vec->end(); i++)
		{
			tTJSVariant val(i->Value);
			dic->PropSet(TJS_MEMBERENSURE, i->Name.c_str(), 0,
				&val, dic);
		}
	}
	catch(...)
	{
		dic->Release();
		throw;
	}
	return dic;
}
//---------------------------------------------------------------------------




//---------------------------------------------------------------------------
// Graphics Cache Management
//---------------------------------------------------------------------------
bool TVPAllocGraphicCacheOnHeap = false;
	// this allocates graphic cache's store memory on heap, rather than
	// sharing bitmap object. ( since sucking win9x cannot have so many bitmap
	// object at once, WinNT/2000 is ok. )
	// this will take more time for memory copying.
//---------------------------------------------------------------------------
struct tTVPGraphicsSearchData
{
	ttstr Name;
	tjs_int32 KeyIdx; // color key index
	tTVPGraphicLoadMode Mode; // image mode
	tjs_uint DesW; // desired width ( 0 for original size )
	tjs_uint DesH; // desired height ( 0 for original size )
	bool Unpadding = false; // requested CPU layout is part of the load contract
#ifdef __SWITCH__
	tjs_uint64 ArchiveGeneration = 0;
	tjs_int ArchiveIndex = -1;
#endif

	bool operator == (const tTVPGraphicsSearchData &rhs) const
	{
		return
#ifdef __SWITCH__
			ArchiveGeneration == rhs.ArchiveGeneration && ArchiveIndex == rhs.ArchiveIndex &&
#endif
			KeyIdx == rhs.KeyIdx && Mode == rhs.Mode &&
			Name == rhs.Name && DesW == rhs.DesW && DesH == rhs.DesH && Unpadding == rhs.Unpadding;
	}
};
//---------------------------------------------------------------------------
class tTVPGraphicsSearchHashFunc
{
public:
	static tjs_uint32 Make(const tTVPGraphicsSearchData &val)
	{
		tjs_uint32 v = tTJSHashFunc<ttstr>::Make(val.Name);

		v ^= val.KeyIdx + (val.KeyIdx >> 23);
		v ^= (static_cast<tjs_uint32>(val.Mode) << 30);
		v ^= val.DesW + (val.DesW >> 8);
		v ^= val.DesH + (val.DesH >> 8);
		if (val.Unpadding) v ^= 0x9e3779b9u;
#ifdef __SWITCH__
		if (val.ArchiveGeneration)
			v ^= tjs_uint32(val.ArchiveGeneration) ^ (tjs_uint32(val.ArchiveIndex) * 0x9e3779b9u);
#endif
		return v;
	}
};
//---------------------------------------------------------------------------
class tTVPGraphicImageData
{
public:
	// Pins capture this representation under the cache mutex. Upgrading a raw
	// entry can then retire its bytes outside the lock without invalidating a
	// concurrent reader which is still reconstructing that old representation.
	struct tImageSnapshot
	{
		std::shared_ptr<tTVPBaseBitmap> Bitmap;
		std::shared_ptr<tjs_uint8> RawData;
		tjs_int Width = 0, Height = 0, PixelSize = 0;
		bool PackedLayout = false;

		void AssignToBitmap(tTVPBaseBitmap *bmp) const
		{
			// Ownership, rather than today's heap-cache flag, selects the path.
			if (Bitmap) bmp->AssignBitmap(*Bitmap);
			else if (RawData) {
				bmp->Recreate(Width, Height, PixelSize==4?32:8, PackedLayout);
				tjs_uint8 *p = RawData.get();
				const tjs_int rawpitch = Width * PixelSize;
				for (tjs_int h = Height; h-- > 0;) {
					memcpy(bmp->GetScanLineForWrite(h), p, rawpitch);
					p += rawpitch;
				}
			}
		}
	};

	ttstr ProvinceName;
	std::vector<tTVPGraphicMetaInfoPair> *MetaInfo = nullptr;

private:
	tImageSnapshot Image;
	tjs_int RefCount = 1;
	tjs_uint Size = 0;

public:
	~tTVPGraphicImageData() { if (MetaInfo) delete MetaInfo; }

	void AssignBitmap(const tTVPBaseBitmap *bmp, bool sharedSource = false)
	{
		tImageSnapshot image;
		image.Width = bmp->GetWidth();
		image.Height = bmp->GetHeight();
		image.PixelSize = bmp->Is32BPP()?4:1;
		const tjs_int64 pitch = bmp->GetPitchBytes();
		image.PackedLayout = (pitch < 0 ? -pitch : pitch) == tjs_int64(image.Width) * image.PixelSize;
		const tjs_uint size = image.Width * image.Height * image.PixelSize;
		if (sharedSource || !TVPAllocGraphicCacheOnHeap)
			image.Bitmap = std::make_shared<tTVPBaseBitmap>(*bmp);
		else {
			image.RawData.reset(new tjs_uint8[size], std::default_delete<tjs_uint8[]>());
			tjs_uint8 *p = image.RawData.get();
			const tjs_int rawpitch = image.Width * image.PixelSize;
			for (tjs_int h = image.Height; h-- > 0;) {
				memcpy(p, bmp->GetScanLine(h), rawpitch);
				p += rawpitch;
			}
		}
		Image = std::move(image);
		Size = size;
	}

	// All snapshot/table representation access is serialized by the cache lock.
	tImageSnapshot GetImageSnapshot() const { return Image; }
	bool HasImageSnapshot(const tImageSnapshot &image) const {
		return Image.Bitmap == image.Bitmap && Image.RawData == image.RawData;
	}
	void ReplaceRawWithBitmap(const std::shared_ptr<tTVPBaseBitmap> &bitmap,
		std::shared_ptr<tjs_uint8> &retiredRaw)
	{
		Image.Bitmap = bitmap;
		Image.RawData.swap(retiredRaw);
	}

	tjs_uint GetSize() const { return Size; }
	bool HasMinimumDimensions(tjs_uint width, tjs_uint height) const
	{
		return static_cast<tjs_uint>(Image.Width) >= width &&
			static_cast<tjs_uint>(Image.Height) >= height;
	}
	void AddRef() { RefCount++; }
	void Release() { if (RefCount == 1) delete this; else RefCount--; }
};
//---------------------------------------------------------------------------
typedef tTJSRefHolder<tTVPGraphicImageData> tTVPGraphicImageHolder;

typedef
tTJSHashTable<tTVPGraphicsSearchData, tTVPGraphicImageHolder, tTVPGraphicsSearchHashFunc>
	tTVPGraphicCache;
tTVPGraphicCache TVPGraphicCache;
static bool TVPGraphicCacheEnabled = false;
static tjs_uint64 TVPGraphicCacheLimit = 0;
static tjs_uint64 TVPGraphicCacheTotalBytes = 0;
tjs_uint64 TVPGraphicCacheSystemLimit = 0; // maximum possible value of  TVPGraphicCacheLimit
// Keep cache access serialized, including compact callbacks. The asynchronous
// loader decodes private pixels in its worker and publishes on the main thread.
// Recursive so nested helpers (CheckLimit inside Push/SetLimit) do not deadlock.
static std::recursive_mutex gGraphicCacheLock;
static tjs_uint64 TVPGraphicCacheEpoch = 0;
#ifdef __SWITCH__
// Mutually exclusive with the normal cache. Share the LRU, pins, memory
// pressure callbacks and clear/epoch boundaries, but never expose raw
// (pre-mask) images to a normal cache lookup or asynchronous preload.
static tjs_uint64 TVPArchiveImageLimit = 0;
void TVPInvalidateWrittenGraphic(const ttstr &name)
{
	// A bookmark image is rewritten under the same path. Trimming by size
	// keeps recently viewed slots alive and is not a coherency mechanism.
	// The lookup key is the requested name, possibly without its extension.
	const auto *path = name.c_str();
	const auto *dot = path + name.GetLen();
	while (dot != path && dot[-1] != TJS_W('.') && dot[-1] != TJS_W('/')) --dot;
	if (dot == path || dot[-1] != TJS_W('.')) return;
	--dot;
	if (TJS_strcmp(dot, TJS_W(".bmp")) && TJS_strcmp(dot, TJS_W(".jpg")) &&
		TJS_strcmp(dot, TJS_W(".jpeg")) && TJS_strcmp(dot, TJS_W(".png"))) return;
	const auto stemLength = static_cast<tjs_int>(dot - path);
	std::lock_guard<std::recursive_mutex> lock(gGraphicCacheLock);
	// Synchronous loads that read the old bytes must not republish them.
	++TVPGraphicCacheEpoch;
	unsigned removed = 0;
	for (auto it = TVPGraphicCache.GetFirst(); !it.IsNull();)
	{
		auto current = it++;
		const auto &key = current.GetKey();
		if (key.Name != name && (key.Name.GetLen() != stemLength ||
			TJS_strncmp(key.Name.c_str(), path, stemLength) != 0)) continue;
		const auto size = current.GetValue().GetObjectNoAddRef()->GetSize();
		if (TVPGraphicCache.Delete(key)) {
			TVPGraphicCacheTotalBytes -= size;
			++removed;
		}
	}
	if (removed && krkrsdl2_perf_enabled())
		KRKRNS_LOG_DEFERRED("[image-cache] write invalidated=%u", removed);
}
#endif
static void TVPReleaseGraphicImageData(tTVPGraphicImageData *data)
{
	if (data) {
		std::lock_guard<std::recursive_mutex> lock(gGraphicCacheLock);
		data->Release();
	}
}

// Cache compaction may run while a loader allocates metadata or prepares a
// texture. Keep the entry alive without holding the cache lock across either.
class tTVPGraphicCachePin
{
	tTVPGraphicImageData *Data = nullptr;
	tTVPGraphicImageData::tImageSnapshot Image;
public:
	tTVPGraphicCachePin() = default;
	tTVPGraphicCachePin(const tTVPGraphicCachePin&) = delete;
	tTVPGraphicCachePin& operator=(const tTVPGraphicCachePin&) = delete;
	~tTVPGraphicCachePin() {
		TVPReleaseGraphicImageData(Data);
	}
	// Caller holds gGraphicCacheLock; all ordinary entry refcounts use it.
	void Capture(tTVPGraphicImageData *data) { Data = data; Data->AddRef(); Image = data->GetImageSnapshot(); }
	const tTVPGraphicImageData::tImageSnapshot &GetImage() const { return Image; }
	void AssignToBitmap(tTVPBaseBitmap *bitmap) const { Image.AssignToBitmap(bitmap); }
	tTVPGraphicImageData *Get() const { return Data; }
};

#ifdef __SWITCH__
bool TVPPrepareLoadedGraphic(tTVPBaseBitmap *bitmap)
{
	// Callers use this only for completed BGRA loads; heap entries may be
	// upgraded after a synchronous hit. The physical API handles eligibility.
	if (!bitmap || !bitmap->Is32BPP()) return false;
	// A deferred decode promotes its own object once the rows are complete;
	return bitmap->GetBitmap()->PromoteLoadedSource();
}
#endif

#ifdef __SWITCH__
// KRKR-ns diagnostic: how many graphic loads of the current session to log the
// resolved path for.  Reset at every session boundary (and at every game mount),
// so the log shows where a newly started game's images come from.
//
// Sized generously: a title screen alone pulls dozens of psb:// UI icons, and at
// 60 the budget was exhausted before the background/title art was requested --
// which made "no background loaded" indistinguishable from "not logged yet".
static int GraphicsLoadProbeLeft = 600;
void GraphicsLoaderResetSessionProbe()
{
	GraphicsLoadProbeLeft = 600;
}
#endif
//---------------------------------------------------------------------------
static void TVPCheckGraphicCacheLimit()
{
	std::lock_guard<std::recursive_mutex> lock(gGraphicCacheLock);
	tjs_uint64 limit = TVPGraphicCacheLimit;
#ifdef __SWITCH__
	if (TVPArchiveImageLimit) limit = TVPArchiveImageLimit;
#endif
	while(TVPGraphicCacheTotalBytes > limit)
	{
		// chop last graphics
		tTVPGraphicCache::tIterator i;
		i = TVPGraphicCache.GetLast();
		if(!i.IsNull())
		{
			tjs_uint size = i.GetValue().GetObjectNoAddRef()->GetSize();
			TVPGraphicCacheTotalBytes -= size;
			TVPGraphicCache.ChopLast(1);
		}
		else
		{
			break;
		}
	}
}
//---------------------------------------------------------------------------
static std::vector<ttstr> TVPCompactPrefetchNames;
static tjs_uint64 TVPCompactPrefetchDeadline = 0;

void TVPPrioritizeGraphicPrefetchOnCompact(std::vector<ttstr> names)
{
	std::lock_guard<std::recursive_mutex> lock(gGraphicCacheLock);
	TVPCompactPrefetchNames = std::move(names);
	// The game can compact several times during a handoff. Promote only
	// during that short window and trim to the usual byte budget.
	TVPCompactPrefetchDeadline = TVPGetTickCount() + 10000;
}

void TVPClearGraphicCache()
{
	std::lock_guard<std::recursive_mutex> lock(gGraphicCacheLock);
#ifdef __SWITCH__
	if (krkrsdl2_perf_enabled() && TVPGraphicCacheTotalBytes)
		KRKRNS_LOG_DEFERRED("[image-cache] clear bytes=%llu limit=%llu",
			static_cast<unsigned long long>(TVPGraphicCacheTotalBytes),
			static_cast<unsigned long long>(TVPGraphicCacheLimit));
#endif
	++TVPGraphicCacheEpoch;
	TVPGraphicCache.Clear();
	TVPGraphicCacheTotalBytes = 0;
	TVPCompactPrefetchNames.clear();
}

//---------------------------------------------------------------------------
// KRKR-ns: bounded trim for script-requested compacts (see the compact hook).
// Drops least-recently-used entries until the cache is back under the
// retention bound, without bumping the cache epoch: entries below the bound
// stay valid, so an in-flight async decode for one of them can still attach.
static const tjs_uint64 TVPGraphicCacheCompactRetention = 64ull * 1024 * 1024;
#ifdef __SWITCH__
void TVPBeginArchiveImageCache()
{
	std::lock_guard<std::recursive_mutex> lock(gGraphicCacheLock);
	if (TVPGraphicCacheEnabled || !TVPGraphicCacheSystemLimit) return;
	TVPArchiveImageLimit = std::min(TVPGraphicCacheSystemLimit, TVPGraphicCacheCompactRetention);
	if (krkrsdl2_perf_enabled())
		KRKRNS_LOG_DEFERRED("[image-cache] archive-only limit=%llu",
			static_cast<unsigned long long>(TVPArchiveImageLimit));
}
#endif
static void TVPTrimGraphicCache(bool scriptCompact)
{
	std::lock_guard<std::recursive_mutex> lock(gGraphicCacheLock);
	if (scriptCompact && !TVPCompactPrefetchNames.empty())
	{
		if (TVPGetTickCount() < TVPCompactPrefetchDeadline)
		{
			for (const auto &name : TVPCompactPrefetchNames)
				if (!TVPHasImageCache(name, glmNormal, 0, 0, TVP_clNone))
					TVPHasImageCache(name, glmGrayscale, 0, 0, TVPTransitionRuleColorKey);
		}
		else
			TVPCompactPrefetchNames.clear();
	}
	tjs_uint64 keep = TVPGraphicCacheCompactRetention;
	if (TVPGraphicCacheLimit && TVPGraphicCacheLimit < keep) keep = TVPGraphicCacheLimit / 2;
	if (TVPGraphicCacheTotalBytes <= keep) return;
	const tjs_uint64 before = TVPGraphicCacheTotalBytes;
	while (TVPGraphicCacheTotalBytes > keep)
	{
		tTVPGraphicCache::tIterator i = TVPGraphicCache.GetLast();
		if (i.IsNull()) break;
		const tjs_uint size = i.GetValue().GetObjectNoAddRef()->GetSize();
		TVPGraphicCacheTotalBytes -= size;
		TVPGraphicCache.ChopLast(1);
	}
#ifdef __SWITCH__
	if (krkrsdl2_perf_enabled())
		KRKRNS_LOG_DEFERRED("[image-cache] trim bytes=%llu kept=%llu limit=%llu",
			static_cast<unsigned long long>(before - TVPGraphicCacheTotalBytes),
			static_cast<unsigned long long>(TVPGraphicCacheTotalBytes),
			static_cast<unsigned long long>(TVPGraphicCacheLimit));
#endif
}

// Caller holds gGraphicCacheLock. Kirikiroid2 trims the previous contents
// before adding the new image. Consequently the newest image remains cached
// even if it alone exceeds the configured limit, until a later insertion or
// an explicit limit change. Keep replacement accounting exact when an async
// decode finishes after the same key was inserted synchronously.
static void TVPStoreGraphicCache(const tTVPGraphicsSearchData &key, tjs_uint32 hash,
	tTVPGraphicImageData *data)
{
	TVPCheckGraphicCacheLimit();
	const tjs_uint size = data->GetSize();
	auto *old = TVPGraphicCache.FindWithHash(key, hash);
	const tjs_uint oldSize = old ? old->GetObjectNoAddRef()->GetSize() : 0;
	tTVPGraphicImageHolder holder(data);
	TVPGraphicCache.AddWithHash(key, hash, holder);
	TVPGraphicCacheTotalBytes = TVPGraphicCacheTotalBytes - oldSize + size;
}
static tTVPAtExit
	TVPUninitMessageLoad(TVP_ATEXIT_PRI_RELEASE, TVPClearGraphicCache);
//---------------------------------------------------------------------------
struct tTVPClearGraphicCacheCallback : public tTVPCompactEventCallbackIntf
{
	virtual void TJS_INTF_METHOD OnCompact(tjs_int level)
	{
		if(level >= TVP_COMPACT_LEVEL_MINIMIZE)
		{
			// A script-requested compact (System.doCompact, level MAX) happens
			// while the game keeps running: dropping every decoded image means
			// the next scene re-decodes the same art. In one measured session
			// 663 ms of 1827 ms of logged decode time was re-decoding images
			// that had just been dropped this way. Keep a bounded,
			// most-recently-used set instead; the bound is still a hard memory
			// limit, and minimize/critical keep releasing everything.
			if(level == TVP_COMPACT_LEVEL_MAX)
			{
				TVPTrimGraphicCache(true);
				return;
			}
			// clear the font cache on application minimize
			TVPClearGraphicCache();
		}
	}
} static TVPClearGraphicCacheCallback;
static bool TVPClearGraphicCacheCallbackInit = false;
//---------------------------------------------------------------------------
void TVPPushGraphicCache(const ttstr &nname, tTVPBaseBitmap *bmp,
	std::vector<tTVPGraphicMetaInfoPair> *meta, tTVPGraphicLoadMode mode)
{
	tTVPGraphicsSearchData searchdata;
	searchdata.Name = nname;
	searchdata.KeyIdx = mode == glmGrayscale ? TVPTransitionRuleColorKey : TVP_clNone;
	searchdata.Mode = mode;
	searchdata.DesW = searchdata.DesH = 0;
	const tjs_uint32 hash = tTVPGraphicCache::MakeHash(searchdata);
	tjs_uint64 epoch = 0;
	bool heap = false, enabled = false;
	tTVPGraphicCachePin previous;
	{
		std::lock_guard<std::recursive_mutex> lock(gGraphicCacheLock);
		enabled = TVPGraphicCacheEnabled;
		epoch = TVPGraphicCacheEpoch;
		heap = TVPAllocGraphicCacheOnHeap;
		if (auto* old = TVPGraphicCache.FindWithHash(searchdata, hash)) previous.Capture(old->GetObjectNoAddRef());
	}
	if( enabled ) {
		// graphic compact initialization
		if(!TVPClearGraphicCacheCallbackInit)
		{
			TVPAddCompactEventHook(&TVPClearGraphicCacheCallback);
			TVPClearGraphicCacheCallbackInit = true;
		}

		tTVPGraphicImageData* data = NULL;
		try {
			data = new tTVPGraphicImageData();
			data->AssignBitmap( bmp );
			data->ProvinceName = TJS_W("");
			data->MetaInfo = meta;
			meta = NULL;

			std::lock_guard<std::recursive_mutex> lock(gGraphicCacheLock);
			auto* current = TVPGraphicCache.FindWithHash(searchdata, hash);
			if (TVPGraphicCacheEnabled && TVPGraphicCacheEpoch == epoch && TVPAllocGraphicCacheOnHeap == heap &&
				(current ? current->GetObjectNoAddRef() : nullptr) == previous.Get())
				TVPStoreGraphicCache(searchdata, hash, data);
		} catch(...) {
			if(meta) delete meta;
			TVPReleaseGraphicImageData(data);
			throw;
		}
		TVPReleaseGraphicImageData(data);
	} else {
		if( meta ) delete meta;
	}
}
//---------------------------------------------------------------------------
bool TVPCheckImageCache( const ttstr& nname, tTVPBaseBitmap* dest, tTVPGraphicLoadMode mode, tjs_uint dw, tjs_uint dh, tjs_int32 keyidx, iTJSDispatch2** metainfo )
{
	tTVPGraphicCachePin pin;
	tjs_uint32 hash;
	tTVPGraphicsSearchData searchdata;
	{
		std::lock_guard<std::recursive_mutex> lock(gGraphicCacheLock);
		if(TVPGraphicCacheEnabled)
		{
			searchdata.Name = nname;
			searchdata.KeyIdx = keyidx;
			searchdata.Mode = mode;
			searchdata.DesW = dw;
			searchdata.DesH = dh;
			hash = tTVPGraphicCache::MakeHash(searchdata);
			if (auto* ptr = TVPGraphicCache.FindAndTouchWithHash(searchdata, hash))
				pin.Capture(ptr->GetObjectNoAddRef());
		}
	}
	if (auto* data = pin.Get()) {
		pin.AssignToBitmap(dest);
		if (metainfo) *metainfo = TVPMetaInfoPairsToDictionary(data->MetaInfo);
		return true;
	}
	return false;
}
//---------------------------------------------------------------------------
// 検索だけする
bool TVPHasImageCache( const ttstr& nname, tTVPGraphicLoadMode mode, tjs_uint dw, tjs_uint dh, tjs_int32 keyidx )
{
	std::lock_guard<std::recursive_mutex> lock(gGraphicCacheLock);
	tjs_uint32 hash;
	tTVPGraphicsSearchData searchdata;
	if(TVPGraphicCacheEnabled)
	{
		searchdata.Name = nname;
		searchdata.KeyIdx = keyidx;
		searchdata.Mode = mode;
		searchdata.DesW = dw;
		searchdata.DesH = dh;

		hash = tTVPGraphicCache::MakeHash(searchdata);

		tTVPGraphicImageHolder * ptr =
			TVPGraphicCache.FindAndTouchWithHash(searchdata, hash);
		if(ptr)
		{
			return true;
		}
	}
	return false;
}
//---------------------------------------------------------------------------
#ifdef __SWITCH__
// The caller has already opened the actual winning stream. Only reuse native
// decoder output; mask and province selection still run on every request.
template<class Decode>
static bool TVPDecodeArchiveGraphic(tTVPGraphicHandlerType *handler, tTVPLoadGraphicData &data,
	tTJSBinaryStream *stream, tTVPGraphicLoadMode mode, const Decode &decode)
{
	auto *entry = dynamic_cast<tTVPXP3ArchiveStream *>(stream);
	if (!entry || TVPHasXP3ArchiveFilters() || handler->IsPlugin ||
		handler->LoadHandler != TVPLoadGraphicBySignature || mode != glmNormal) return false;

	tTVPGraphicsSearchData key;
	key.Name = data.Name;
	key.KeyIdx = data.ColorKey;
	key.Mode = mode;
	key.DesW = data.DesW;
	key.DesH = data.DesH;
	key.Unpadding = data.Unpadding;
	key.ArchiveGeneration = entry->GetContentGeneration();
	key.ArchiveIndex = entry->GetStorageIndex();
	const auto hash = tTVPGraphicCache::MakeHash(key);
	tTVPGraphicCachePin pin;
	tjs_uint64 epoch, limit;
	{
		std::lock_guard<std::recursive_mutex> lock(gGraphicCacheLock);
		if (!TVPArchiveImageLimit) return false;
		epoch = TVPGraphicCacheEpoch;
		limit = TVPArchiveImageLimit;
		if (auto *hit = TVPGraphicCache.FindAndTouchWithHash(key, hash))
			pin.Capture(hit->GetObjectNoAddRef());
	}
	if (auto *hit = pin.Get()) {
		KrkrNSPerfScope perf(KrkrNSPerfOp::ArchiveImageHit, hit->GetSize());
		pin.AssignToBitmap(data.Dest);
		data.BufW = data.Dest->GetWidth();
		data.BufH = data.Dest->GetHeight();
		if (hit->MetaInfo) data.MetaInfo = new std::vector<tTVPGraphicMetaInfoPair>(*hit->MetaInfo);
		krkrsdl2_perf_cache(true);
		return true;
	}

	decode();
	const tjs_uint64 bytes = tjs_uint64(data.Dest->GetWidth()) * data.Dest->GetHeight() * 4;
	if (bytes > limit || TVPHasXP3ArchiveFilters()) return true;
	try {
		KrkrNSPerfScope perf(KrkrNSPerfOp::ArchiveImageStore, bytes);
		std::unique_ptr<tTVPGraphicImageData, decltype(&TVPReleaseGraphicImageData)>
			image(new tTVPGraphicImageData(), TVPReleaseGraphicImageData);
		image->AssignBitmap(data.Dest, true); // shared, copy-on-write before applying masks
		if (data.MetaInfo) image->MetaInfo = new std::vector<tTVPGraphicMetaInfoPair>(*data.MetaInfo);
		std::lock_guard<std::recursive_mutex> lock(gGraphicCacheLock);
		if (epoch == TVPGraphicCacheEpoch && TVPArchiveImageLimit &&
			!TVPGraphicCache.FindWithHash(key, hash)) {
			TVPStoreGraphicCache(key, hash, image.get());
			TVPCheckGraphicCacheLimit();
		}
	} catch (const std::bad_alloc &) {
		// Caching is optional. The original decode already succeeded.
	}
	return true;
}
#endif

static bool TVPInternalLoadGraphic(tTVPBaseBitmap *dest, const ttstr &_name,
	tjs_uint32 keyidx, tjs_uint desw, tjs_int desh, std::vector<tTVPGraphicMetaInfoPair> * * MetaInfo,
		tTVPGraphicLoadMode mode, ttstr *provincename, bool unpadding, bool archiveCache)
{
	// name must be normalized.
	// if "provincename" is non-null, this function set it to province storage
	// name ( with _p suffix ) for convinience.
	// desw and desh are desired size. if the actual picture is smaller than
	// the given size, the graphic is to be tiled. give 0,0 to obtain default
	// size graphic.


	// graphic compact initialization
	if(!TVPClearGraphicCacheCallbackInit)
	{
		TVPAddCompactEventHook(&TVPClearGraphicCacheCallback);
		TVPClearGraphicCacheCallbackInit = true;
	}


	// search according with its extension
	tjs_int namelen = _name.GetLen();
	ttstr name(_name);

	ttstr ext = TVPExtractStorageExt(name);
	int extlen = ext.GetLen();
	tTVPGraphicHandlerType * handler;

	if(ext == TJS_W(""))
	{
		// missing extension
		// suggest registered extensions
		tTJSHashTable<ttstr, tTVPGraphicHandlerType>::tIterator i;
		for(i = TVPGraphicType.Hash.GetFirst(); !i.IsNull(); /*i++*/)
		{
			ttstr newname = name + i.GetKey();
			if(TVPIsExistentStorage(newname))
			{
				// file found
				name = newname;
				break;
			}
			i++;
		}
		if(i.IsNull())
		{
			// not found
			TVPThrowExceptionMessage(TVPCannotSuggestGraphicExtension, name);
		}

		handler = & i.GetValue();
	}
	else
	{
		handler = TVPGraphicType.Hash.Find(ext);
	}

	if(!handler) TVPThrowExceptionMessage(TVPUnknownGraphicFormat, name);


	// Splitting open from decode says which half of a slow image load is
	// storage (XP3 lookup, segment inflate, disk read) and which is format
	// decoding. The two need different remedies, so measure before choosing.
#ifdef __SWITCH__
	const Uint64 loadStarted = SDL_GetPerformanceCounter();
#endif
	tTVPStreamHolder holder(name); // open a storage named "name"
#ifdef __SWITCH__
	const Uint64 openFinished = SDL_GetPerformanceCounter();
#endif

	// load the image
	tTVPLoadGraphicData data;
	data.Dest = dest;
	data.ColorKey = keyidx;
	data.Type = (mode == glmNormal || mode == glmNormalRGBA) ? lgtFullColor : lgtPalGray;
	data.Name = name;
	data.DesW = desw;
	data.DesH = desh;
	data.NeedMetaInfo = true;
	data.MetaInfo = NULL;
	data.Unpadding = unpadding;

	bool keyadapt = (keyidx == TVP_clAdapt);
	bool doalphacolormat = TVP_Is_clAlphaMat(keyidx);
	tjs_uint32 alphamatcolor = TVP_get_clAlphaMat(keyidx);

	if(TVP_Is_clPalIdx(keyidx))
	{
		// pass the palette index number to the handler.
		// ( since only Graphic Loading Handler can process the palette information )
		keyidx = TVP_get_clPalIdx(keyidx);
	}
	else
	{
		keyidx = -1;
	}

#ifdef TVP_COMPILING_KRKRSDL2
	if (!TVPLoadEmscriptenPreloadedData(handler->FormatData, (void*)&data, TVPLoadGraphic_SizeCallback,
		TVPLoadGraphic_ScanLineCallback, TVPLoadGraphic_MetaInfoPushCallback,
		name, keyidx, mode))
	{
		auto decode = [&]() {
			krkrsdl2_perf_cache(false);
			KrkrNSPerfScope perfDecode(KrkrNSPerfOp::ImageDecode);
			(handler->Load)(handler->FormatData, (void*)&data, TVPLoadGraphic_SizeCallback,
				TVPLoadGraphic_ScanLineCallback, TVPLoadGraphic_MetaInfoPushCallback,
				holder.Get(), keyidx, mode);
		};
#ifdef __SWITCH__
		if (!archiveCache || !TVPDecodeArchiveGraphic(handler, data, holder.Get(), mode, decode))
#endif
			decode();
	}
#endif

#ifdef __SWITCH__
	// Report only loads worth splitting. A slow one is the case this exists
	// for; logging every decode would flood the SD-card log during preloads.
	{
		const Uint64 finished = SDL_GetPerformanceCounter();
		const double frequency = static_cast<double>(SDL_GetPerformanceFrequency());
		const double totalMs = (finished - loadStarted) * 1000.0 / frequency;
		if (totalMs >= 50.0)
		{
			std::string u8;
			for (tjs_uint i = 0; i < name.GetLen() && i < 120; ++i)
			{
				tjs_uint32 ch = static_cast<tjs_uint32>(name[i]);
				if (ch < 0x80) u8 += static_cast<char>(ch);
				else if (ch < 0x800)
				{
					u8 += static_cast<char>(0xC0 | (ch >> 6));
					u8 += static_cast<char>(0x80 | (ch & 0x3F));
				}
				else
				{
					u8 += static_cast<char>(0xE0 | (ch >> 12));
					u8 += static_cast<char>(0x80 | ((ch >> 6) & 0x3F));
					u8 += static_cast<char>(0x80 | (ch & 0x3F));
				}
			}
			// The write path runs once per decoded row; its three parts are
			// what a slow codec would otherwise hide inside one total. The
			// stream total isolates byte supply from libpng's own filtering.
			const KrkrNSBitmapProbeTicks probe = krkrns::TakeBitmapProbe();
			KRKRNS_LOG("[img-split] total=%.1fms open=%.1fms decode=%.1fms %dx%d "
				"rows=%llu detach=%.1fms cpuwrite=%.1fms alloc=%.1fms "
				"stream=%.1fms streamKB=%llu golomb=%.1fms tlgline=%.1fms "
				"lzss=%.1fms compose=%.1fms %s",
				totalMs, (openFinished - loadStarted) * 1000.0 / frequency,
				(finished - openFinished) * 1000.0 / frequency,
				int(data.BufW), int(data.BufH),
				static_cast<unsigned long long>(probe.scanlines),
				probe.detach * 1000.0 / frequency,
				probe.cpuWrite * 1000.0 / frequency,
				probe.alloc * 1000.0 / frequency,
				probe.streamRead * 1000.0 / frequency,
				static_cast<unsigned long long>(probe.streamBytes / 1024),
				probe.golomb * 1000.0 / frequency,
				probe.tlgLine * 1000.0 / frequency,
				probe.tlgLzss * 1000.0 / frequency,
				probe.tlgCompose * 1000.0 / frequency, u8.c_str());
		}
		else
		{
			// Discard partial counters so the next slow load starts clean.
			(void)krkrns::TakeBitmapProbe();
		}
	}
#endif

	// Byte swap for big endian
#if TJS_HOST_IS_BIG_ENDIAN
	if(mode == glmNormal)
	{
		for(tjs_int y = 0; y < data.BufH; y++)
		{
			tjs_uint32 *current = (tjs_uint32*)TVPLoadGraphic_ScanLineCallback((void*)&data, y);
			for (tjs_uint i = 0; i < data.BufW; i += 1)
			{
				current[i] = __builtin_bswap32(current[i]);
			}
		}
	}
#endif

	*MetaInfo = data.MetaInfo;

	if(keyadapt && mode == glmNormal)
	{
		// adaptive color key
		TVPMakeAlphaFromAdaptiveColor(dest);
	}


	if(mode != glmNormal) return true;

	if(provincename)
	{
		// set province name
		*provincename = ttstr(_name, namelen-extlen) + TJS_W("_p");

		// search extensions
		tTJSHashTable<ttstr, tTVPGraphicHandlerType>::tIterator i;
		for(i = TVPGraphicType.Hash.GetFirst(); !i.IsNull(); /*i++*/)
		{
			ttstr newname = *provincename + i.GetKey();
			if(TVPIsExistentStorage(newname))
			{
				// file found
				*provincename = newname;
				break;
			}
			i++;
		}
		if(i.IsNull())
		{
			// not found
			provincename->Clear();
		}
	}

	// mask image handling ( addding _m suffix with the filename )
	while(true)
	{
		name = ttstr(_name, namelen-extlen) + TJS_W("_m") + ext;
		if(ext.IsEmpty())
		{
			// missing extension
			// suggest registered extensions
			tTJSHashTable<ttstr, tTVPGraphicHandlerType>::tIterator i;
			for(i = TVPGraphicType.Hash.GetFirst(); !i.IsNull(); /*i++*/)
			{
				ttstr newname = name;
				newname += i.GetKey();
				if(TVPIsExistentStorage(newname))
				{
					// file found
					name = newname;
					break;
				}
				i++;
			}
			if(i.IsNull())
			{
				// not found
				handler = NULL;
				break;
			}

			handler = & i.GetValue();
			break;
		}
		else
		{
			if(!TVPIsExistentStorage(name))
			{
				// not found
				ext.Clear();
				continue; // retry searching
			}
			handler = TVPGraphicType.Hash.Find(ext);
			break;
		}
	}

	if(handler)
	{
		// open the mask file
		holder.Open(name);

		// fill "data"'s member
	    data.Type = lgtMask;
	    data.Name = name;
		data.Buffer = NULL;
		data.DesW = desw;
		data.DesH = desh;
		data.NeedMetaInfo = false;

	    try
	    {
			// load image via handler
			KrkrNSPerfScope perfDecode(KrkrNSPerfOp::ImageDecode);
			(handler->Load)(handler->FormatData, (void*)&data,
				TVPLoadGraphic_SizeCallback, TVPLoadGraphic_ScanLineCallback,
				NULL,
				holder.Get(), -1, glmGrayscale);
	    }
		catch(...)
	    {
			if(data.Buffer) delete [] data.Buffer;
			throw;
		}

	    if(data.Buffer) delete [] data.Buffer;
	}

	// do color matting
	if(doalphacolormat)
	{
		// alpha color mat
		TVPDoAlphaColorMat(dest, alphamatcolor);
	}

	return true;
}
//---------------------------------------------------------------------------





//---------------------------------------------------------------------------
// TVPLoadGraphic
//---------------------------------------------------------------------------
void TVPLoadGraphic(tTVPBaseBitmap *dest, const ttstr &name, tjs_int32 keyidx,
	tjs_uint desw, tjs_uint desh,
	tTVPGraphicLoadMode mode, ttstr *provincename, iTJSDispatch2 ** metainfo, bool unpadding)
{
	KrkrNSPerfScope perfLoad(KrkrNSPerfOp::GraphicLoad);
	// loading with cache management
	ttstr nname = TVPNormalizeStorageName(name);
	tjs_uint32 hash;
	tTVPGraphicsSearchData searchdata;
	searchdata.Name = nname;
	searchdata.KeyIdx = keyidx;
	searchdata.Mode = mode;
	searchdata.DesW = desw;
	searchdata.DesH = desh;
	searchdata.Unpadding = unpadding;
	hash = tTVPGraphicCache::MakeHash(searchdata);
	tTVPGraphicCachePin cached;
	tjs_uint64 cacheEpoch = 0;
	bool cacheInitiallyEnabled = false, cacheHeap = false, archiveCache = false;
	bool tileCachedRule = false;
	{
		std::lock_guard<std::recursive_mutex> lock(gGraphicCacheLock);
		cacheInitiallyEnabled = TVPGraphicCacheEnabled;
#ifdef __SWITCH__
		archiveCache = TVPArchiveImageLimit != 0;
#endif
		cacheEpoch = TVPGraphicCacheEpoch;
		cacheHeap = TVPAllocGraphicCacheOnHeap;
		if (cacheInitiallyEnabled) {
			if (auto* ptr = TVPGraphicCache.FindAndTouchWithHash(searchdata, hash)) cached.Capture(ptr->GetObjectNoAddRef());
			else if (mode == glmGrayscale && keyidx == TVPTransitionRuleColorKey &&
				!unpadding && (desw || desh)) {
				// The decoder supplies the original rule. The normal graphic
				// callbacks tile its pixels to the requested minimum size.
				auto original = searchdata;
				original.DesW = original.DesH = 0;
				const auto originalHash = tTVPGraphicCache::MakeHash(original);
				if (auto *rule = TVPGraphicCache.FindAndTouchWithHash(original, originalHash)) {
					auto *value = rule->GetObjectNoAddRef();
					cached.Capture(value);
					tileCachedRule = !value->HasMinimumDimensions(desw, desh);
				}
			}
		}
	}
	if (auto* data = cached.Get()) {
		krkrsdl2_perf_cache(true);
		{
			// Attribution only: a cache hit still has to hand the pixels to the
			// caller's bitmap, and that copy is the whole reason a hit is not
			// free.
			KrkrNSPerfScope perfHit(KrkrNSPerfOp::GraphicCacheHit);
			if (tileCachedRule) {
				tTVPBaseBitmap rule(TVPGetInitialBitmap());
				cached.AssignToBitmap(&rule);
				tTVPLoadGraphicData dimensions{};
				dimensions.Dest = dest;
				dimensions.Type = lgtPalGray;
				dimensions.DesW = desw;
				dimensions.DesH = desh;
				const auto width = rule.GetWidth(), height = rule.GetHeight();
				TVPLoadGraphic_SizeCallback(&dimensions, width, height);
				for (tjs_uint y = 0; y < height; ++y) {
					auto *row = TVPLoadGraphic_ScanLineCallback(&dimensions, y);
					std::memcpy(row, rule.GetScanLine(y), width);
					TVPLoadGraphic_ScanLineCallback(&dimensions, -1);
				}
			}
			else cached.AssignToBitmap(dest);
		}
		iTJSDispatch2* metadata = nullptr;
		try {
			if (metainfo) metadata = TVPMetaInfoPairsToDictionary(data->MetaInfo);
			if (provincename) *provincename = data->ProvinceName;
#ifdef __SWITCH__
			if (mode == glmNormal && TVPPrepareLoadedGraphic(dest) && cached.GetImage().RawData) {
				// Building a wrapper can compact/reenter the cache, so prepare it
				// first and only replace this still-current raw representation.
				std::shared_ptr<tTVPBaseBitmap> prepared;
				try { prepared = std::make_shared<tTVPBaseBitmap>(*dest); }
				catch (...) { /* The valid CPU/raw entry remains a usable fallback. */ }
				std::shared_ptr<tjs_uint8> retiredRaw;
				if (prepared) {
					std::lock_guard<std::recursive_mutex> lock(gGraphicCacheLock);
					auto* current = TVPGraphicCache.FindWithHash(searchdata, hash);
					if (TVPGraphicCacheEnabled && TVPGraphicCacheEpoch == cacheEpoch && TVPAllocGraphicCacheOnHeap == cacheHeap &&
						current && current->GetObjectNoAddRef() == data && data->HasImageSnapshot(cached.GetImage()))
						data->ReplaceRawWithBitmap(prepared, retiredRaw);
				}
				// retiredRaw and the pin's raw snapshot release after the lock.
			}
#endif
		} catch (...) { if (metadata) metadata->Release(); throw; }
		if (metainfo) *metainfo = metadata;
		// The retained entry may have been cleared/replaced during allocation.
		// The destination still owns its pixels; never put that old entry back.
		return;
	}

#ifdef __SWITCH__
	// KRKR-ns diagnostic: the resolved path is the ONE fact that says which game
	// an image belongs to.  Logged for the first loads of each session only
	// (see GraphicsLoaderResetSessionProbe), so the volume stays small while the
	// transition into a new game is captured.
	if (GraphicsLoadProbeLeft > 0)
	{
		--GraphicsLoadProbeLeft;
		std::string u8;
		for (tjs_uint i = 0; i < nname.GetLen() && i < 190; ++i)
		{
			tjs_uint32 ch = static_cast<tjs_uint32>(nname[i]);
			if (ch < 0x80) u8 += static_cast<char>(ch);
			else if (ch < 0x800)
			{
				u8 += static_cast<char>(0xC0 | (ch >> 6));
				u8 += static_cast<char>(0x80 | (ch & 0x3F));
			}
			else
			{
				u8 += static_cast<char>(0xE0 | (ch >> 12));
				u8 += static_cast<char>(0x80 | ((ch >> 6) & 0x3F));
				u8 += static_cast<char>(0x80 | (ch & 0x3F));
			}
		}
		KRKRNS_LOG("[gload] %s", u8.c_str());
	}
#endif

	// load into dest
	KrkrNSSlowOperation slow("image-decode", &nname);
	tTVPGraphicImageData * data = NULL;

	ttstr pn;
	std::vector<tTVPGraphicMetaInfoPair> * mi = NULL;
	iTJSDispatch2* metadata = nullptr;
	try
	{
		TVPInternalLoadGraphic(dest, nname, keyidx, desw, desh, &mi, mode, &pn, unpadding, archiveCache);
		if(provincename) *provincename = pn;
		// Attribution: a cache miss still has bookkeeping after the codec, and
		// the outer graphic-load figure hides where it goes.
		{
			KrkrNSPerfScope perfMeta(KrkrNSPerfOp::GraphicMetaDict);
			if(metainfo) metadata = TVPMetaInfoPairsToDictionary(mi);
		}
		bool sharedSource = false;
#ifdef __SWITCH__
		if (mode == glmNormal) sharedSource = TVPPrepareLoadedGraphic(dest);
#endif

		if(cacheInitiallyEnabled)
		{
			KrkrNSPerfScope perfStore(KrkrNSPerfOp::GraphicCacheStore);
			data = new tTVPGraphicImageData();
			data->AssignBitmap(dest, sharedSource);
			data->ProvinceName = pn;
			data->MetaInfo = mi; // now mi is managed under tTVPGraphicImageData
			mi = NULL;

			std::lock_guard<std::recursive_mutex> lock(gGraphicCacheLock);
			if (TVPGraphicCacheEnabled && TVPGraphicCacheEpoch == cacheEpoch && TVPAllocGraphicCacheOnHeap == cacheHeap &&
				!TVPGraphicCache.FindWithHash(searchdata, hash))
				TVPStoreGraphicCache(searchdata, hash, data);
		}
	}
	catch(...)
	{
		if(mi) delete mi;
		if(metadata) metadata->Release();
		TVPReleaseGraphicImageData(data);
		throw;
	}

	if(mi) delete mi;
	TVPReleaseGraphicImageData(data);
	if(metainfo) *metainfo = metadata;
}
//---------------------------------------------------------------------------



//---------------------------------------------------------------------------
// TVPTouchImages
//---------------------------------------------------------------------------
void TVPTouchImages(const std::vector<ttstr> & storages, tjs_int64 limit,
	tjs_uint64 timeout, tTVPGraphicLoadMode mode)
{
	// preload graphic files into the cache.
	// "limit" is a limit memory for preload, in bytes.
	// this function gives up when "timeout" (in ms) expired.
	// The script API uses normal graphics. Internal callers can warm an 8-bit
	// transition rule in its original dimensions.
	if (mode != glmNormal && mode != glmGrayscale) return;
	const tjs_uint32 keyidx = mode == glmGrayscale ? TVPTransitionRuleColorKey : TVP_clNone;

	tjs_uint64 cachelimit;
	{
		std::lock_guard<std::recursive_mutex> lock(gGraphicCacheLock);
		if (!TVPGraphicCacheEnabled || !TVPGraphicCacheLimit) return;
		cachelimit = TVPGraphicCacheLimit;
	}

	tjs_uint64 limitbytes;
	if(limit >= 0)
	{
		if( (tjs_uint64)limit > cachelimit || limit == 0)
			limitbytes = cachelimit;
		else
			limitbytes = limit;
	}
	else
	{
		// negative value of limit indicates remaining bytes after loading
		const tjs_uint64 remaining = static_cast<tjs_uint64>(-(limit + 1)) + 1;
		if (remaining >= cachelimit) return;
		limitbytes = cachelimit - remaining;
	}

#ifdef KRKRSDL2_ENABLE_ASYNC_IMAGE_LOAD
	if (Application && Application->GetAsyncImageLoader()) {
		{
			std::lock_guard<std::recursive_mutex> lock(gGraphicCacheLock);
			if (!TVPClearGraphicCacheCallbackInit) {
				TVPAddCompactEventHook(&TVPClearGraphicCacheCallback);
				TVPClearGraphicCacheCallbackInit = true;
			}
		}
		Application->GetAsyncImageLoader()->TouchImages(storages, limitbytes, timeout, mode);
		return;
	}
#endif

	tjs_int count = 0;
	tjs_uint64 bytes = 0;
	tjs_uint64 starttime = TVPGetTickCount();
	tjs_uint64 limittime = starttime + timeout;
	tTVPBaseBitmap tmp(32, 32, 32);
 	ttstr statusstr( (const tjs_char*)TVPInfoTouching );
	bool first = true;
	while((tjs_uint)count < storages.size())
	{
		if(timeout && TVPGetTickCount() >= limittime)
		{
			statusstr += (const tjs_char*)TVPAbortedTimeOut;
			break;
		}
		if(bytes >= limitbytes)
		{
			statusstr += (const tjs_char*)TVPAbortedLimitByte;
			break;
		}

		try
		{
			if(!first) statusstr += TJS_W(", ");
			first = false;
			statusstr += storages[count];

			TVPLoadGraphic(&tmp, storages[count++], keyidx,
				0, 0, mode, NULL); // load image

			// get image size
			tTVPGraphicImageData * data = new tTVPGraphicImageData();
			try
			{
				data->AssignBitmap(&tmp);
				bytes += data->GetSize();
			}
			catch(...)
			{
				data->Release();
				throw;
			}
			data->Release();
		}
		catch(eTJS &e)
		{
			statusstr += TJS_W("(error!:");
			statusstr += e.GetMessage();
			statusstr += TJS_W(")");
		}
		catch(...)
		{
			// ignore all errors
		}
	}

	// re-touch graphic cache to ensure that more earlier graphics in storages
	// array can get more priority in cache order.
	count--;
	for(;count >= 0; count--)
	{
		std::lock_guard<std::recursive_mutex> lock(gGraphicCacheLock);
		tTVPGraphicsSearchData searchdata;
		searchdata.Name = TVPNormalizeStorageName(storages[count]);
		searchdata.KeyIdx = keyidx;
		searchdata.Mode = mode;
		searchdata.DesW = 0;
		searchdata.DesH = 0;

		tjs_uint32 hash = tTVPGraphicCache::MakeHash(searchdata);

		TVPGraphicCache.FindAndTouchWithHash(searchdata, hash);
	}

	statusstr += TJS_W(" (elapsed ");
	statusstr += ttstr((tjs_int)(TVPGetTickCount() - starttime));
	statusstr += TJS_W("ms)");

	TVPAddLog(statusstr);
}
//---------------------------------------------------------------------------







//---------------------------------------------------------------------------
// TVPSetGraphicCacheLimit
//---------------------------------------------------------------------------
void TVPSetGraphicCacheLimit(tjs_uint64 limit)
{
	// set limit of graphic cache by total bytes.
	std::lock_guard<std::recursive_mutex> lock(gGraphicCacheLock);
#ifdef __SWITCH__
	if (TVPArchiveImageLimit) {
		TVPArchiveImageLimit = 0;
		TVPClearGraphicCache();
	}
#endif
	++TVPGraphicCacheEpoch;
	if(limit == 0 )
	{
		TVPGraphicCacheLimit = limit;
		TVPGraphicCacheEnabled = false;
	}
	else if(limit == -1)
	{
		TVPGraphicCacheLimit = TVPGraphicCacheSystemLimit;
		TVPGraphicCacheEnabled = true;
	}
	else
	{
		if(limit > TVPGraphicCacheSystemLimit)
			limit = TVPGraphicCacheSystemLimit;
		TVPGraphicCacheLimit = limit;
		TVPGraphicCacheEnabled = true;
	}

	TVPCheckGraphicCacheLimit();
#ifdef __SWITCH__
	if (krkrsdl2_perf_enabled())
		KRKRNS_LOG_DEFERRED("[image-cache] limit=%llu system=%llu enabled=%d",
			static_cast<unsigned long long>(TVPGraphicCacheLimit),
			static_cast<unsigned long long>(TVPGraphicCacheSystemLimit),
			int(TVPGraphicCacheEnabled));
#endif
}
//---------------------------------------------------------------------------
tjs_uint64 TVPGetGraphicCacheLimit()
{
	std::lock_guard<std::recursive_mutex> lock(gGraphicCacheLock);
	return TVPGraphicCacheLimit;
}
//---------------------------------------------------------------------------




