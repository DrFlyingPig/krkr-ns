#include "tjsCommHead.h"
#include "DataPack.h"
#include "tjs.h"
#include "tjsError.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>
#include <png.h>
#include <turbojpeg.h>

#ifdef __SWITCH__
#include "LayerImpl.h"
#include "LayerBitmapIntf.h"
#endif

namespace
{
using Bytes = std::vector<tjs_uint8>;
using JpegHandle = std::unique_ptr<void, decltype(&tjDestroy)>;

struct PngImage : png_image
{
	PngImage() : png_image{} { version = PNG_IMAGE_VERSION; }
	~PngImage() { png_image_free(this); }
};

[[noreturn]] void InvalidThumbnail()
{
	throw eTJSError(TJS_W("Scripts.makeDataPackThumb: invalid thumbnail image"));
}

size_t PixelCount(unsigned width, unsigned height)
{
	// Both the bitmap pitch and the offsets used by TurboJPEG are signed ints.
	if (!width || !height || width > std::numeric_limits<int>::max() / 4u / height)
		InvalidThumbnail();
	return size_t(width) * height;
}

tTJSVariant EncodeJpeg(const Bytes &rgb, int width, int height, int quality)
{
	// The original encoder uses sampling factors 1x1 for all three components.
	// Check the padded size before tjBufSize calculates it in signed arithmetic.
	if (((width + 7) & ~7) * tjs_int64((height + 7) & ~7) * 6 + 2048 >
		std::numeric_limits<int>::max()) InvalidThumbnail();
	unsigned long length = tjBufSize(width, height, TJSAMP_444);
	if (length == 0 || length == static_cast<unsigned long>(-1)) InvalidThumbnail();
	Bytes bytes(length);
	auto *output = bytes.data();
	JpegHandle encoder(tjInitCompress(), tjDestroy);
	if (quality == -1 || quality == 0) quality = 90;
	if (!encoder || tjCompress2(encoder.get(), rgb.data(), width, 0, height, TJPF_RGB,
		&output, &length, TJSAMP_444, std::clamp(quality, 1, 100), TJFLAG_NOREALLOC) ||
		!length || length > bytes.size())
		throw eTJSError(TJS_W("Scripts.makeDataPackThumb: JPEG encoding failed"));
	return tTJSVariant(output, static_cast<tjs_uint>(length));
}
}

// The Layer API points at logical row zero, with a negative pitch on Switch.
tTJSVariant TVPEncodeDataPackThumb(const tjs_uint8 *top, int width, int height, int pitch,
	const ttstr &format, int quality, int component)
{
	const auto count = PixelCount(width, height);
	if (!top || (pitch > -width * 4 && pitch < width * 4) || component < 0 || component > 4)
		InvalidThumbnail();
	if (component == 0) component = 3;
	ttstr type = format.AsLowerCase();
	if (type.IsEmpty()) type = TJS_W("png");
	else if (type[0] == TJS_W('.')) type = ttstr(type.c_str() + 1);
	const bool jpeg = type == TJS_W("jpeg") || type == TJS_W("jpg");
	if (!jpeg && type != TJS_W("png"))
		throw eTJSError(TJS_W("Scripts.makeDataPackThumb: unsupported image format"));

	const int channels = jpeg ? 3 : component;
	Bytes pixels(count * channels);
	auto *dst = pixels.data();
	for (int y = 0; y < height; ++y)
	{
		const auto *src = top + std::ptrdiff_t(y) * pitch;
		for (int x = 0; x < width; ++x, src += 4, dst += channels)
		{
			// Single and dual component thumbnails use the layer's alpha mask.
			if (component <= 2) std::fill_n(dst, channels, src[3]);
			else
			{
				dst[0] = src[2];
				dst[1] = src[1];
				dst[2] = src[0];
				if (channels == 4) dst[3] = src[3];
			}
		}
	}
	if (jpeg) return EncodeJpeg(pixels, width, height, quality);

	static constexpr unsigned formats[] = {PNG_FORMAT_GRAY, PNG_FORMAT_GA, PNG_FORMAT_RGB, PNG_FORMAT_RGBA};
	PngImage image;
	image.width = width;
	image.height = height;
	image.format = formats[channels - 1];
	png_alloc_size_t length = PNG_IMAGE_PNG_SIZE_MAX(image);
	Bytes bytes(length);
	if (!png_image_write_to_memory(&image, bytes.data(), &length, 0, pixels.data(), 0, nullptr))
		throw eTJSError(TJS_W("Scripts.makeDataPackThumb: PNG encoding failed"));
	return tTJSVariant(bytes.data(), static_cast<tjs_uint>(length));
}

std::vector<tjs_uint8> TVPDecodeDataPackThumbPixels(const tTJSVariant &bytes, int &width, int &height)
{
	const auto *octet = bytes.AsOctetNoAddRef();
	if (!octet || octet->GetLength() < 8) InvalidThumbnail();
	const auto *src = octet->GetData();
	const auto size = octet->GetLength();
	if (png_sig_cmp(src, 0, 8) == 0)
	{
		PngImage image;
		if (!png_image_begin_read_from_memory(&image, src, size)) InvalidThumbnail();
		Bytes pixels(PixelCount(image.width, image.height) * 4);
		image.format = PNG_FORMAT_BGRA;
		if (!png_image_finish_read(&image, nullptr, pixels.data(), 0, nullptr)) InvalidThumbnail();
		width = static_cast<int>(image.width);
		height = static_cast<int>(image.height);
		return pixels;
	}
	JpegHandle decoder(tjInitDecompress(), tjDestroy);
	int subsampling, color;
	if (!decoder || tjDecompressHeader3(decoder.get(), src, size, &width, &height, &subsampling, &color))
		InvalidThumbnail();
	Bytes pixels(PixelCount(width, height) * 4);
	if (tjDecompress2(decoder.get(), src, size, pixels.data(), width, 0, height, TJPF_BGRA, 0))
		InvalidThumbnail();
	return pixels;
}

#ifdef __SWITCH__
namespace
{
tTJSNI_Layer *ThumbLayer(const tTJSVariant &layer)
{
	auto *object = layer.AsObjectNoAddRef();
	iTJSNativeInstance *instance = nullptr;
	if (!object || TJS_FAILED(object->NativeInstanceSupport(TJS_NIS_GETINSTANCE,
		tTJSNC_Layer::ClassID, &instance)) || !instance)
		throw eTJSError(TJS_W("Scripts.makeDataPackThumb: expected a Layer"));
	return static_cast<tTJSNI_Layer *>(instance);
}
}

tTJSVariant TVPMakeDataPackThumb(const tTJSVariant &layer, const ttstr &format, int quality, int component)
{
	auto *source = ThumbLayer(layer);
	const auto *bitmap = source->GetMainImage();
	if (!bitmap || !bitmap->Is32BPP()) InvalidThumbnail();
	if (component == 0) component = source->GetType() == ltOpaque ? 3 : 4;
	return TVPEncodeDataPackThumb(static_cast<const tjs_uint8 *>(bitmap->GetScanLine(0)),
		bitmap->GetWidth(), bitmap->GetHeight(), bitmap->GetPitchBytes(), format, quality, component);
}

tTJSVariant TVPDecodeDataPackThumb(const tTJSVariant &layer, const tTJSVariant &bytes)
{
	auto *target = ThumbLayer(layer);
	int width, height;
	// Do not change the layer or its type if decoding the attachment fails.
	const auto pixels = TVPDecodeDataPackThumbPixels(bytes, width, height);
	target->SetHasImage(true);
	target->SetImageSize(width, height);
	auto *top = static_cast<tjs_uint8 *>(target->GetMainImagePixelBufferForTransientWrite());
	if (!top) InvalidThumbnail();
	const auto pitch = target->GetMainImagePixelBufferPitch();
	const auto row = size_t(width) * 4;
	for (int y = 0; y < height; ++y)
		std::memcpy(top + std::ptrdiff_t(y) * pitch, pixels.data() + y * row, row);
	return tTJSVariant();
}
#endif
