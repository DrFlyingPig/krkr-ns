#include "tjsCommHead.h"
#include "GraphicsLoaderIntf.h"
#include "MsgIntf.h"
#include "tjsDictionary.h"
#ifdef __SWITCH__
#include "LayerBitmapIntf.h"
#include "GraphicsLoadThread.h"
#include "KrkrNSPerf.h"
#endif

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

#include <webp/decode.h>

namespace
{
std::vector<uint8_t> ReadRemaining(tTJSBinaryStream *source)
{
	const tjs_uint64 position = source->GetPosition();
	const tjs_uint64 total = source->GetSize();
	if (position > total || total - position > std::numeric_limits<tjs_uint>::max())
		TVPThrowExceptionMessage(TVPImageLoadError, TJS_W("Invalid WebP stream size"));
	std::vector<uint8_t> data(static_cast<size_t>(total - position));
	if (!data.empty()) source->ReadBuffer(data.data(), static_cast<tjs_uint>(data.size()));
	return data;
}
}

void TVPLoadWEBP(void *, void *callbackdata,
	tTVPGraphicSizeCallback sizecallback,
	tTVPGraphicScanLineCallback scanlinecallback,
	tTVPMetaInfoPushCallback,
	tTJSBinaryStream *source, tjs_int,
	tTVPGraphicLoadMode mode)
{
	const std::vector<uint8_t> data = ReadRemaining(source);
	int width = 0;
	int height = 0;
	if (data.empty() || !WebPGetInfo(data.data(), data.size(), &width, &height) ||
		width <= 0 || height <= 0 || width >= 65536 || height >= 65536)
		TVPThrowExceptionMessage(TVPImageLoadError, TJS_W("Invalid WebP image"));

	const auto decode = [&](uint8_t *pixels, int pitch, bool bottomUp) {
		WebPDecoderConfig config;
		if (!WebPInitDecoderConfig(&config))
			TVPThrowExceptionMessage(TVPImageLoadError, TJS_W("WebP decoder initialization failed"));
		struct DecoderBufferScope {
			WebPDecBuffer *buffer;
			~DecoderBufferScope() { WebPFreeDecBuffer(buffer); }
		} decoderBufferScope{&config.output};
		config.output.colorspace = mode == glmNormalRGBA ? MODE_RGBA : MODE_BGRA;
		config.output.is_external_memory = 1;
		config.output.u.RGBA.rgba = pixels;
		config.output.u.RGBA.stride = pitch;
		config.output.u.RGBA.size = static_cast<size_t>(pitch) * height;
		config.options.flip = bottomUp;
#ifdef __SWITCH__
		KrkrNSPerfScope perf(KrkrNSPerfOp::WebPDecode, data.size());
#endif
		// Use libwebp's single-threaded path. Its worker has crashed on Switch.
		if (WebPDecode(data.data(), data.size(), &config) != VP8_STATUS_OK)
			TVPThrowExceptionMessage(TVPImageLoadError, TJS_W("WebP decode failed"));
	};
#ifdef __SWITCH__
	bool unpadding = false;
	if ((mode == glmNormal || mode == glmNormalRGBA) &&
		TVPCanDecodeWebPToBitmap(callbackdata, sizecallback, scanlinecallback, width, height, unpadding))
	{
		// Decode straight into native pixels and publish only on success.
		tTVPBaseBitmap bitmap(width, height, 32, unpadding);
		const int pitch = bitmap.GetPitchBytes();
		const bool bottomUp = pitch < 0;
		auto *pixels = static_cast<uint8_t *>(bitmap.GetScanLineForWrite(bottomUp ? height - 1 : 0));
		decode(pixels, bottomUp ? -pitch : pitch, bottomUp);
		TVPCommitDecodedWebP(callbackdata, bitmap);
		return;
	}
	tjs_uint8 *asyncPixels = nullptr;
	int asyncPitch = 0;
	if ((mode == glmNormal || mode == glmNormalRGBA) &&
		TVPPrepareAsyncWebPOutput(callbackdata, sizecallback, scanlinecallback,
			width, height, asyncPixels, asyncPitch))
	{
		decode(asyncPixels, asyncPitch, true);
		return;
	}
#endif
	sizecallback(callbackdata, static_cast<tjs_uint>(width), static_cast<tjs_uint>(height));
	if (mode == glmPalettized)
		TVPThrowExceptionMessage(TVPImageLoadError, TJS_W("WebP does not support palettized loading"));

	const int stride = width * 4;
	if (static_cast<size_t>(height) > std::numeric_limits<size_t>::max() / stride)
		TVPThrowExceptionMessage(TVPImageLoadError, TJS_W("Invalid WebP output size"));
	std::unique_ptr<uint8_t[]> decoded(new uint8_t[static_cast<size_t>(stride) * height]);
	decode(decoded.get(), stride, false);

	for (int y = 0; y < height; ++y)
	{
		void *destination = scanlinecallback(callbackdata, y);
		if (!destination) break;
		const uint8_t *row = decoded.get() + static_cast<size_t>(y) * stride;
		if (mode == glmGrayscale)
		{
			uint8_t *gray = static_cast<uint8_t *>(destination);
			for (int x = 0; x < width; ++x)
			{
				const uint8_t *pixel = row + static_cast<size_t>(x) * 4;
				// decoded is BGRA in grayscale mode; coefficients sum to 256.
				gray[x] = static_cast<uint8_t>((pixel[0] * 19u + pixel[1] * 183u + pixel[2] * 54u) >> 8);
			}
		}
		else
		{
			std::copy(row, row + stride, static_cast<uint8_t *>(destination));
		}
		scanlinecallback(callbackdata, -1);
	}
}

void TVPLoadHeaderWEBP(void *, tTJSBinaryStream *source, iTJSDispatch2 **dictionary)
{
	const std::vector<uint8_t> data = ReadRemaining(source);
	WebPBitstreamFeatures features;
	if (data.empty() || WebPGetFeatures(data.data(), data.size(), &features) != VP8_STATUS_OK)
		TVPThrowExceptionMessage(TVPImageLoadError, TJS_W("Invalid WebP image"));

	*dictionary = TJSCreateDictionaryObject();
	tTJSVariant value(static_cast<tjs_int32>(features.width));
	(*dictionary)->PropSet(TJS_MEMBERENSURE, TJS_W("width"), nullptr, &value, *dictionary);
	value = static_cast<tjs_int32>(features.height);
	(*dictionary)->PropSet(TJS_MEMBERENSURE, TJS_W("height"), nullptr, &value, *dictionary);
	value = static_cast<tjs_int32>(features.has_alpha ? 32 : 24);
	(*dictionary)->PropSet(TJS_MEMBERENSURE, TJS_W("bpp"), nullptr, &value, *dictionary);
}
