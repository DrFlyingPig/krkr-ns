#ifndef TVP_DATA_PACK_H
#define TVP_DATA_PACK_H

#include "tjsVariant.h"
#include <array>
#include <string>
#include <vector>

namespace TJS { class iTJSBinaryStream; }

tTJSVariant TVPSaveDataPack(const tTJSVariant &destination, const tTJSVariant &value,
	const tTJSVariant *options, const tTJSVariant *thumbnail);
tTJSVariant TVPLoadDataPack(const tTJSVariant &source, const tTJSVariant *options = nullptr);
// The caller has consumed the eight-byte probe. Only an unknown signature
// returns false. A malformed DataPack must still fail its ordinary checks.
bool TVPTryLoadDataPackStruct(TJS::iTJSBinaryStream &stream, tjs_uint64 size,
	const tjs_uint8 (&header)[8], tTJSVariant *result);
tjs_int64 TVPMakeDataPackDigest(const tTJSVariant &value, tjs_uint32 seed,
	const tTJSVariant &extra, int algorithm);
tTJSVariant TVPMakeDataPackThumb(const tTJSVariant &layer, const ttstr &format,
	int quality, int component);
tTJSVariant TVPDecodeDataPackThumb(const tTJSVariant &layer, const tTJSVariant &bytes);
void TVPSaveOctet(const ttstr &name, const tTJSVariant &bytes);
bool TVPHasStandardBookmarks(const std::string &directory);

// Helpers shared by the independent stream, container and image codecs.
std::array<tjs_uint8, 32> TVPDataPackBlake(const tjs_uint8 *bytes, size_t size,
	const tjs_uint8 *key, size_t keySize, size_t digestSize);
void TVPDataPackCrypt(tjs_uint8 *bytes, size_t size, tjs_uint32 seed, unsigned mode,
	const std::vector<tjs_uint8> &iv, const std::vector<tjs_uint8> &outerIV);
std::vector<tjs_uint8> TVPDataPackAttach(const std::vector<tjs_uint8> &image,
	const std::vector<tjs_uint8> &pack, const ttstr &comment);
std::vector<tjs_uint8> TVPDataPackExtract(const std::vector<tjs_uint8> &image);
tTJSVariant TVPEncodeDataPackThumb(const tjs_uint8 *top, int width, int height,
	int pitch, const ttstr &format, int quality, int component);
std::vector<tjs_uint8> TVPDecodeDataPackThumbPixels(const tTJSVariant &bytes,
	int &width, int &height);

#endif
