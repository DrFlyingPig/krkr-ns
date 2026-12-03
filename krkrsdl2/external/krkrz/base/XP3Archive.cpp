//---------------------------------------------------------------------------
/*
	TVP2 ( T Visual Presenter 2 )  A script authoring tool
	Copyright (C) 2000 W.Dee <dee@kikyou.info> and contributors

	See details of license at "license.txt"
*/
//---------------------------------------------------------------------------
// XP3 virtual file system support
//---------------------------------------------------------------------------

#include "tjsCommHead.h"

#include "XP3Archive.h"
#include "KrkrNSLog.h"
#include "KrkrNSPerf.h"
#include "MsgIntf.h"
#include "DebugIntf.h"
#include "EventIntf.h"
#include "UtilStreams.h"
#include "SysInitIntf.h"
#ifdef __SWITCH__
#include "CharacterSet.h"
#include "KrkrNSPaths.h"
#include "SharedByteView.h"
#include <SDL_thread.h>
#include <chrono>
#include <cstdio>
#include <limits>
#include <utility>
#endif

#ifdef ANDROID
#endif
#if 1
#include <zlib.h>
#else
#include <zlib/zlib.h>
#endif
#include <algorithm>
#include <atomic>
#include <mutex>
#include "libdeflate.h"

bool TVPAllowExtractProtectedStorage = true;

#ifdef __SWITCH__
// A mount can replace an archive while keeping its normalized path. Segment
// cache compaction alone does not replace the archive or change its contents.
static std::atomic<std::uint64_t> TVPXP3ContentGeneration{1};
#endif

// KRKR-ns: XP3 index blocks and compressed segments are one-shot zlib streams.
// libdeflate decodes those several times faster than zlib's streaming
// uncompress() wrapper, at the cost of not accepting truncated/additional
// trailing bytes. Anything it rejects is retried with zlib below, so the set of
// accepted inputs and the produced bytes are unchanged; only the decoder that
// wins the race changes. Returns the zlib status the call sites already check.
static int TVPXP3ZlibDecompress(unsigned char *dest, unsigned long *destlen,
	const unsigned char *source, unsigned long sourcelen)
{
	if (dest && destlen && source && sourcelen)
	{
		struct libdeflate_decompressor *decompressor = libdeflate_alloc_decompressor();
		if (decompressor)
		{
			size_t actual = 0;
			const enum libdeflate_result result = libdeflate_zlib_decompress(decompressor,
				source, (size_t)sourcelen, dest, (size_t)*destlen, &actual);
			libdeflate_free_decompressor(decompressor);
			if (result == LIBDEFLATE_SUCCESS)
			{
				*destlen = (unsigned long)actual;
				return Z_OK;
			}
		}
	}
	return uncompress(dest, destlen, source, sourcelen);
}


//---------------------------------------------------------------------------
// archive filter related
//---------------------------------------------------------------------------
tTVPXP3ArchiveExtractionFilter TVPXP3ArchiveExtractionFilter  = NULL;
void TVPSetXP3ArchiveExtractionFilter(tTVPXP3ArchiveExtractionFilter filter)
{
	TVPXP3ArchiveExtractionFilter = filter;
}

static tTVPXP3ArchiveContentFilter TVPXP3ArchiveContentFilter = NULL;
void TVPSetXP3ArchiveContentFilter(tTVPXP3ArchiveContentFilter filter)
{
	TVPXP3ArchiveContentFilter = filter;
}
bool TVPHasXP3ArchiveFilters()
{
	return TVPXP3ArchiveExtractionFilter != nullptr || TVPXP3ArchiveContentFilter != nullptr;
}
//---------------------------------------------------------------------------



//---------------------------------------------------------------------------
// tTVPXP3ArchiveHandleCache
//---------------------------------------------------------------------------
#define TVP_MAX_ARCHIVE_HANDLE_CACHE 8
static tjs_uint TVPArchiveHandleCacheAge = 0;
struct tTVPArchiveHandleCacheItem
{
	void * Pointer;
	tTJSBinaryStream * Stream;
	tjs_uint Age;
};
//---------------------------------------------------------------------------
static tTVPArchiveHandleCacheItem * TVPArchiveHandleCachePool = NULL;
static bool TVPArchiveHandleCacheInit = false;
static bool TVPArchiveHandleCacheShutdown = false;
static tTJSCriticalSection TVPArchiveHandleCacheCS;
//---------------------------------------------------------------------------
static tTJSBinaryStream * TVPGetCachedArchiveHandle(void * pointer, const ttstr & name)
{
	// get cached archive file handle from the pool
	if(TVPArchiveHandleCacheShutdown)
	{
		// the pool has shutdown
		return TVPCreateStream(name);
	}

	tTJSCriticalSectionHolder cs_holder(TVPArchiveHandleCacheCS);

	if(!TVPArchiveHandleCacheInit)
	{
		// initialize the pool
		TVPArchiveHandleCachePool =
			new tTVPArchiveHandleCacheItem[TVP_MAX_ARCHIVE_HANDLE_CACHE];
		for(tjs_int i =0; i < TVP_MAX_ARCHIVE_HANDLE_CACHE; i++)
		{
			TVPArchiveHandleCachePool[i].Pointer = NULL;
			TVPArchiveHandleCachePool[i].Stream = NULL;
			TVPArchiveHandleCachePool[i].Age = 0;
		}
		TVPArchiveHandleCacheInit = true;
	}

	// linear search wiil be enough here because the 
	// TVP_MAX_ARCHIVE_HANDLE_CACHE is relatively small
	for(tjs_int i =0; i < TVP_MAX_ARCHIVE_HANDLE_CACHE; i++)
	{
		tTVPArchiveHandleCacheItem *item =
			TVPArchiveHandleCachePool + i;
		if(item->Stream && item->Pointer == pointer)
		{
			// found in the pool
			tTJSBinaryStream * stream = item->Stream;
			item->Stream = NULL;
			return stream;
		}
	}

	// not found in the pool
	// simply create a stream and return it
	return TVPCreateStream(name);
}
//---------------------------------------------------------------------------
static void TVPReleaseCachedArchiveHandle(void * pointer,
						tTJSBinaryStream * stream)
{
	// release archive file handle
	if(TVPArchiveHandleCacheShutdown) return;
	if(!TVPArchiveHandleCacheInit) return;

	tTJSCriticalSectionHolder cs_holder(TVPArchiveHandleCacheCS);

	// search empty cell in the pool
	tjs_uint oldest_age = 0;
	tjs_int oldest = 0;
	for(tjs_int i = 0; i < TVP_MAX_ARCHIVE_HANDLE_CACHE; i++)
	{
		tTVPArchiveHandleCacheItem *item =
			TVPArchiveHandleCachePool + i;
		if(item->Stream == NULL)
		{
			// found the empty cell; fill it
			item->Pointer = pointer;
			item->Stream = stream;
			item->Age = ++TVPArchiveHandleCacheAge;
				// counter overflow in TVPArchiveHandleCacheAge
				// is not so a big problem.
				// counter overflow can worsen the cache performance,
				// but it occurs only when the counter is overflowed
				// (it's too far less than usual)
			return;
		}

		if(i == 0 || oldest_age > item->Age)
		{
			oldest_age = item->Age;
			oldest = i;
		}
	}

	// empty cell not found
	// free oldest cell and fill it
	tTVPArchiveHandleCacheItem *oldest_item =
		TVPArchiveHandleCachePool + oldest;
	delete oldest_item->Stream, oldest_item->Stream = NULL;
	oldest_item->Pointer = pointer;
	oldest_item->Stream = stream;
	oldest_item->Age = ++TVPArchiveHandleCacheAge;
}
//---------------------------------------------------------------------------
static void TVPFreeArchiveHandlePoolByPointer(void * pointer)
{
	// free all streams which have specified pointer
	if(TVPArchiveHandleCacheShutdown) return;
	if(!TVPArchiveHandleCacheInit) return;

	tTJSCriticalSectionHolder cs_holder(TVPArchiveHandleCacheCS);

	for(tjs_int i = 0; i < TVP_MAX_ARCHIVE_HANDLE_CACHE; i++)
	{
		tTVPArchiveHandleCacheItem *item =
			TVPArchiveHandleCachePool + i;
		if(item->Stream && item->Pointer == pointer)
		{
			delete item->Stream, item->Stream = NULL;
			item->Pointer = NULL;
			item->Age = 0;
		}
	}
}
//---------------------------------------------------------------------------
static void TVPFreeArchiveHandlePool()
{
	// free all streams
	if(TVPArchiveHandleCacheShutdown) return;
	if(!TVPArchiveHandleCacheInit) return;

	tTJSCriticalSectionHolder cs_holder(TVPArchiveHandleCacheCS);

	for(tjs_int i = 0; i < TVP_MAX_ARCHIVE_HANDLE_CACHE; i++)
	{
		tTVPArchiveHandleCacheItem *item =
			TVPArchiveHandleCachePool + i;
		if(item->Stream)
		{
			delete item->Stream, item->Stream = NULL;
			item->Pointer = NULL;
			item->Age = 0;
		}
	}
}
//---------------------------------------------------------------------------
static void TVPShutdownArchiveHandleCache()
{
	// free all stream and shutdown the pool
	tTJSCriticalSectionHolder cs_holder(TVPArchiveHandleCacheCS);

	TVPArchiveHandleCacheShutdown = true;
	if(!TVPArchiveHandleCacheInit) return;

	for(tjs_int i =0; i < TVP_MAX_ARCHIVE_HANDLE_CACHE; i++)
	{
		if(TVPArchiveHandleCachePool[i].Stream)
			delete TVPArchiveHandleCachePool[i].Stream;
	}
	delete [] TVPArchiveHandleCachePool;
}
//---------------------------------------------------------------------------
static tTVPAtExit TVPShutdownArchiveCacheAtExit
	(TVP_ATEXIT_PRI_CLEANUP, TVPShutdownArchiveHandleCache);
//---------------------------------------------------------------------------





//---------------------------------------------------------------------------
// tTVPXP3Archive
//---------------------------------------------------------------------------
/*
	TVP XPK3 virtual file system support. (in short : XP3)
	TVP supports no longer archive type of "XPK1/XPK2"
	( XPK1/XPK2 is used by TVP ver under 0.9x ).

	here word "in-archive" is used for the storages which are contained in
	archive.
*/
//---------------------------------------------------------------------------
static bool TVPGetXP3ArchiveOffset(tTJSBinaryStream *st, const ttstr name,
	tjs_uint64 & offset, bool raise)
{
	st->SetPosition(0);
	tjs_uint8* mark = new tjs_uint8[11+1];

	// XP3 header mark contains:
	// 1. line feed and carriage return to detect corruption by unnecessary
	//    line-feeds convertion
	// 2. 1A EOF mark which indicates file's text readable header ending.
	// 3. 8B67 KANJI-CODE to detect curruption by unnecessary code convertion
	// 4. 01 file structure version and character coding
	//    higher 4 bits are file structure version, currently 0.
	//    lower 4 bits are character coding, currently 1, is BMP 16bit Unicode.

	static const tjs_uint8 XP3Mark[] = {
		0x58/*'X'*/, 0x50/*'P'*/, 0x33/*'3'*/, 0x0d/*'\r'*/,
		0x0a/*'\n'*/, 0x20/*' '*/, 0x0a/*'\n'*/, 0x1a/*EOF*/,
		0x8b, 0x67, 0x01, 0xff/* sentinel */
	};

	mark[0] = 0; // sentinel
	st->ReadBuffer(mark, 11);
	if(mark[0] == 0x4d/*'M'*/ && mark[1] == 0x5a/*'Z'*/)
	{
		// "MZ" is a mark of Win32/DOS executables,
		// TVP searches the first mark of XP3 archive
		// in the executeble file.
		bool found = false;

		offset = 16;
		st->SetPosition(16);

		// XP3 mark must be aligned by a paragraph ( 16 bytes )
		const tjs_uint one_read_size = 256*1024;
		tjs_uint read;
		tjs_uint8* buffer = new tjs_uint8[one_read_size]; // read 256kbytes at once

		while(0!=(read = st->Read(buffer, one_read_size)))
		{
			if (read > one_read_size)
			{
				read = one_read_size;
			}
			tjs_uint p = 0;
			while(p + 11 < read)
			{
				if(!memcmp(XP3Mark, buffer + p, 11))
				{
					// found the mark
					offset += p;
					found = true;
					break;
				}
				p+=16;
			}
			if(found) break;
			offset += one_read_size;
		}
		delete[] buffer;

		if(!found)
		{
			delete[] mark;
			if(raise)
				TVPThrowExceptionMessage(TVPCannotUnbindXP3EXE, name);
			else
				return false;
		}
	}
	else if(!memcmp(XP3Mark, mark, 11))
	{
		// XP3 mark found
		offset = 0;
	}
	else
	{
		delete[] mark;
		if(raise)
			TVPThrowExceptionMessage(TVPCannotFindXP3Mark, name);
		return false;
	}

	delete[] mark;
	return true;
}
//---------------------------------------------------------------------------
bool TVPIsXP3Archive(const ttstr &name)
{
	tTVPStreamHolder holder(name);
	try
	{
		tjs_uint64 offset = 0;
		return TVPGetXP3ArchiveOffset(holder.Get(), name, offset, false);
	}
	catch(...)
	{
		return false;
	}
}
//---------------------------------------------------------------------------
tTVPXP3Archive::tTVPXP3Archive(const ttstr & name) : tTVPArchive(name)
{
	Name = name;
	Count = 0;
#ifdef __SWITCH__
	ContentGeneration = TVPXP3ContentGeneration.fetch_add(1, std::memory_order_relaxed);
#endif

	tjs_uint64 offset = 0;

	tTJSBinaryStream *st = TVPCreateStream(name);

	tjs_uint8 *indexdata = NULL;

	static const tjs_uint8 cn_File[] =
		{ 0x46/*'F'*/, 0x69/*'i'*/, 0x6c/*'l'*/, 0x65/*'e'*/ };
	static const tjs_uint8 cn_info[] =
		{ 0x69/*'i'*/, 0x6e/*'n'*/, 0x66/*'f'*/, 0x6f/*'o'*/ };
	static const tjs_uint8 cn_segm[] =
		{ 0x73/*'s'*/, 0x65/*'e'*/, 0x67/*'g'*/, 0x6d/*'m'*/ };
	static const tjs_uint8 cn_adlr[] =
		{ 0x61/*'a'*/, 0x64/*'d'*/, 0x6c/*'l'*/, 0x72/*'r'*/ };

	TVPAddLog( TVPFormatMessage(TVPInfoTryingToReadXp3VirtualFileSystemInformationFrom, name) );

	int segmentcount = 0;
	try
	{
		// retrieve archive offset
		KRKRNS_STAGE("xp3: header");
		TVPGetXP3ArchiveOffset(st, name, offset, true);

		// read index position and seek
		KRKRNS_STAGE("xp3: seek index");
		st->SetPosition(11 + offset);

		// read all XP3 indices
		while(true)
		{
			if(indexdata) delete [] indexdata;

			tjs_uint64 index_ofs = st->ReadI64LE();
			st->SetPosition(index_ofs + offset);

			// read index to memory
			KRKRNS_STAGE("xp3: read index");
			tjs_uint8 index_flag;
			st->ReadBuffer(&index_flag, 1);
			tjs_uint index_size;

			if((index_flag & TVP_XP3_INDEX_ENCODE_METHOD_MASK) ==
				TVP_XP3_INDEX_ENCODE_ZLIB)
			{
				// compressed index
				tjs_uint64 compressed_size = st->ReadI64LE();
				tjs_uint64 r_index_size = st->ReadI64LE();

				if((tjs_uint)compressed_size != compressed_size ||
					(tjs_uint)r_index_size != r_index_size)
						TVPThrowExceptionMessage(TVPReadError);
						// too large to handle, or corrupted
				index_size = (tjs_int)r_index_size;
				indexdata = new tjs_uint8[index_size];
				tjs_uint8 *compressed = new tjs_uint8[(tjs_uint)compressed_size];
				try
				{
					KRKRNS_STAGE("xp3: inflate index");
					st->ReadBuffer(compressed, (tjs_uint)compressed_size);

					unsigned long destlen = (unsigned long)index_size;

					KrkrNSPerfScope perfInflate(KrkrNSPerfOp::Inflate);
					int result = TVPXP3ZlibDecompress(
						(unsigned char *)indexdata,
						&destlen, (unsigned char*)compressed,
							(unsigned long)compressed_size);
					perfInflate.Bytes(destlen);
					perfInflate.Finish();
					if(result != Z_OK ||
						destlen != (unsigned long)index_size)
							TVPThrowExceptionMessage(TVPUncompressionFailed);
				}
				catch(...)
				{
					delete [] compressed;
					throw;
				}
				delete [] compressed;
			}
			else if((index_flag & TVP_XP3_INDEX_ENCODE_METHOD_MASK) ==
				TVP_XP3_INDEX_ENCODE_RAW)
			{
				// uncompressed index
				tjs_uint64 r_index_size = st->ReadI64LE();
				if((tjs_uint)r_index_size != r_index_size)
					TVPThrowExceptionMessage(TVPReadError);
						// too large to handle or corrupted
				index_size = (tjs_uint)r_index_size;
				indexdata = new tjs_uint8[index_size];
				st->ReadBuffer(indexdata, index_size);
			}
			else
			{
				// unknown encode method
				TVPThrowExceptionMessage(TVPReadError);
			}


			// read index information from memory
			KRKRNS_STAGE("xp3: parse entries");
			tjs_uint ch_file_start = 0;
			tjs_uint ch_file_size = index_size;
			//Count = 0;
			for(;;)
			{
				// find 'File' chunk
				if(!FindChunk(indexdata, cn_File, ch_file_start, ch_file_size))
					break; // not found

				// find 'info' sub-chunk
				tjs_uint ch_info_start = ch_file_start;
				tjs_uint ch_info_size = ch_file_size;
				if(!FindChunk(indexdata, cn_info, ch_info_start, ch_info_size))
					TVPThrowExceptionMessage(TVPReadError);

				// read info sub-chunk
				tArchiveItem item;
				tjs_uint32 flags = ReadI32FromMem(indexdata + ch_info_start + 0);
				if(!TVPAllowExtractProtectedStorage && (flags & TVP_XP3_FILE_PROTECTED))
					TVPThrowExceptionMessage( TVPSpecifiedStorageHadBeenProtected );
				item.OrgSize = ReadI64FromMem(indexdata + ch_info_start + 4);
				item.ArcSize = ReadI64FromMem(indexdata + ch_info_start + 12);

				tjs_int len = ReadI16FromMem(indexdata + ch_info_start + 20);
#if TJS_HOST_IS_BIG_ENDIAN
				tjs_uint16 *buf = (tjs_uint16 *)(indexdata + ch_info_start + 22);
				// re-order input
				for(tjs_uint i = 0; i<len; i++)
				{
					tjs_char ch = buf[i];
					buf[i] = ((ch >> 8) & 0xff) + ((ch & 0xff) << 8);
				}
				ttstr name = TVPStringFromBMPUnicode(
						(const tjs_uint16 *)(buf), len);
#else
				ttstr name = TVPStringFromBMPUnicode(
						(const tjs_uint16 *)(indexdata + ch_info_start + 22), len);
#endif
				item.Name = name;
				NormalizeInArchiveStorageName(item.Name);

				// find 'segm' sub-chunk
				// Each of in-archive storages can be splitted into some segments.
				// Each segment can be compressed or uncompressed independently.
				// segments can share partial area of archive storage. ( this is used for
				// OggVorbis' VQ code book sharing )
				tjs_uint ch_segm_start = ch_file_start;
				tjs_uint ch_segm_size = ch_file_size;
				if(!FindChunk(indexdata, cn_segm, ch_segm_start, ch_segm_size))
					TVPThrowExceptionMessage(TVPReadError);

				// read segm sub-chunk
				tjs_int segment_count = ch_segm_size / 28;
				tjs_uint64 offset_in_archive = 0;
				for(tjs_int i = 0; i<segment_count; i++)
				{
					tjs_uint pos_base = i * 28 + ch_segm_start;
					tTVPXP3ArchiveSegment seg;
					tjs_uint32 flags = ReadI32FromMem(indexdata + pos_base);

					if((flags & TVP_XP3_SEGM_ENCODE_METHOD_MASK) ==
							TVP_XP3_SEGM_ENCODE_RAW)
						seg.IsCompressed = false;
					else if((flags & TVP_XP3_SEGM_ENCODE_METHOD_MASK) ==
							TVP_XP3_SEGM_ENCODE_ZLIB)
						seg.IsCompressed = true;
					else
						TVPThrowExceptionMessage(TVPReadError); // unknown encode method
						
					seg.Start = ReadI64FromMem(indexdata + pos_base + 4) + offset;
						// data offset in archive
					seg.Offset = offset_in_archive; // offset in in-archive storage
					seg.OrgSize = ReadI64FromMem(indexdata + pos_base + 12); // original size
					seg.ArcSize = ReadI64FromMem(indexdata + pos_base + 20); // archived size
					item.Segments.push_back(seg);
					offset_in_archive += seg.OrgSize;
					segmentcount ++;
				}

				// find 'aldr' sub-chunk
				tjs_uint ch_adlr_start = ch_file_start;
				tjs_uint ch_adlr_size = ch_file_size;
				if(!FindChunk(indexdata, cn_adlr, ch_adlr_start, ch_adlr_size))
					TVPThrowExceptionMessage(TVPReadError);

				// read 'aldr' sub-chunk
				item.FileHash = ReadI32FromMem(indexdata + ch_adlr_start);

				// push information
				ItemVector.push_back(item);

				// to next file
				ch_file_start += ch_file_size;
				ch_file_size = index_size - ch_file_start;
				Count++;
			}

			if(!(index_flag & TVP_XP3_INDEX_CONTINUE))
				break; // continue reading index when the bit sets
		}

		// sort item vector by its name (required for tTVPArchive specification)
		std::stable_sort(ItemVector.begin(), ItemVector.end());
	}
	catch(...)
	{
		if(indexdata) delete [] indexdata;
		delete st;
 		TVPAddLog( (const tjs_char*)TVPInfoFailed );
		throw;
	}
	if(indexdata) delete [] indexdata;
	delete st;

	KRKRNS_STAGE("xp3: done");
	TVPAddLog( TVPFormatMessage( TVPInfoDoneWithContains, ttstr(Count), ttstr(segmentcount) ) );
}
//---------------------------------------------------------------------------
tTVPXP3Archive::~tTVPXP3Archive()
{
	TVPFreeArchiveHandlePoolByPointer(this);
}
//---------------------------------------------------------------------------
tTJSBinaryStream * tTVPXP3Archive::CreateStreamByIndex(tjs_uint idx)
{
	if(idx >= ItemVector.size()) TVPThrowExceptionMessage(TVPReadError);

	tArchiveItem &item = ItemVector[idx];

	tTJSBinaryStream *stream = TVPGetCachedArchiveHandle(this, Name);

	tTVPXP3ArchiveStream *out = NULL;
	try
	{
		out = new tTVPXP3ArchiveStream(this, idx, &(item.Segments), stream,
			item.OrgSize);

		// Kirikiroid2's content filter runs once when an archive item is opened.
		// It may attach per-stream state for the extraction callback and may ask
		// the archive layer to materialize the fully filtered item in memory.
		if(TVPXP3ArchiveContentFilter)
		{
			const tjs_int filter_result = TVPXP3ArchiveContentFilter(
				item.Name, Name, item.OrgSize, &out->GetFilterContext());
			const tjs_int XP3_CONTENT_FILTER_FETCH_FULLDATA = 1;
			if(filter_result == XP3_CONTENT_FILTER_FETCH_FULLDATA)
			{
				tTVPMemoryStream *memory = new tTVPMemoryStream();
				try
				{
					memory->SetSize((tjs_uint)item.OrgSize);
					out->ReadBuffer(memory->GetInternalBuffer(), (tjs_uint)item.OrgSize);
				}
				catch(...)
				{
					delete memory;
					throw;
				}
				delete out;
				return memory;
			}
		}
#ifdef __SWITCH__
		// Decoders may issue many small reads, each of which invokes the
		// extraction filter. Materialize this opened item through the original
		// filtered stream once; large items stay streamed.
		if(TVPXP3ArchiveExtractionFilter && item.OrgSize > 0 &&
			item.OrgSize <= 8 * 1024 * 1024)
		{
			tTVPMemoryStream *memory = new tTVPMemoryStream();
			try
			{
				memory->SetSize((tjs_uint)item.OrgSize);
				out->ReadBuffer(memory->GetInternalBuffer(), (tjs_uint)item.OrgSize);
			}
			catch(...)
			{
				delete memory;
				throw;
			}
			delete out;
			return memory;
		}
#endif
	}
	catch(...)
	{
		if(out)
			delete out;
		else
			TVPReleaseCachedArchiveHandle(this, stream);
		throw;
	}

	return out;
}
//---------------------------------------------------------------------------
bool tTVPXP3Archive::FindChunk(const tjs_uint8 *data, const tjs_uint8 * name,
		tjs_uint &start, tjs_uint &size)
{
	tjs_uint start_save = start;
	tjs_uint size_save = size;

	tjs_uint pos = 0;
	while(pos < size)
	{
		bool found = !memcmp(data + start, name, 4);
		start += 4;
		tjs_uint64 r_size = ReadI64FromMem(data + start);
		start += 8;
		tjs_uint size_chunk = (tjs_uint)r_size;
		if(size_chunk != r_size)
			TVPThrowExceptionMessage(TVPReadError);
		if(found)
		{
			// found
			size = size_chunk;
			return true;
		}
		start += size_chunk;
		pos += size_chunk + 4 + 8;
	}

	start = start_save;
	size = size_save;
	return false;
}
//---------------------------------------------------------------------------
tjs_int16 tTVPXP3Archive::ReadI16FromMem(const tjs_uint8 *mem)
{
	tjs_uint16 ret = (tjs_uint16)mem[0] | ((tjs_uint16)mem[1] << 8);
	return (tjs_int16)ret;
}
//---------------------------------------------------------------------------
tjs_int32 tTVPXP3Archive::ReadI32FromMem(const tjs_uint8 *mem)
{
	tjs_uint32 ret =  (tjs_uint32)mem[0] | ((tjs_uint32)mem[1] << 8) |
		((tjs_uint32)mem[2] << 16) | ((tjs_uint32)mem[3] << 24);
	return (tjs_int32)ret;
}
//---------------------------------------------------------------------------
tjs_int64 tTVPXP3Archive::ReadI64FromMem(const tjs_uint8 *mem)
{
	tjs_uint64 ret = (tjs_uint64)mem[0] | ((tjs_uint64)mem[1] << 8) |
		((tjs_uint64)mem[2] << 16) | ((tjs_uint64)mem[3] << 24) |
		((tjs_uint64)mem[4] << 32) | ((tjs_uint64)mem[5] << 40) |
		((tjs_uint64)mem[6] << 48) | ((tjs_uint64)mem[7] << 56);
	return (tjs_int64)ret;
}
//---------------------------------------------------------------------------




//---------------------------------------------------------------------------
// Compressed segment cache related
//---------------------------------------------------------------------------
// KRKR-ns Phase 1: segment cache was 1MB total — on a 3GB-applet Switch this
// evicted hot segments (backgrounds/sprites) constantly during scene changes.
// 8MB per segment, 16MB total keeps the current scene's compressed data warm.
#define TVP_SEGCACHE_ONE_LIMIT (8*1024*1024)    // max size limit for each segment
#define TVP_SEGCACHE_TOTAL_LIMIT (16*1024*1024) // total segment cache size
tjs_uint TVPSegmentCacheLimit = TVP_SEGCACHE_TOTAL_LIMIT;
#ifdef __SWITCH__
// Game sessions select the reference's one-megabyte threshold while the
// launcher keeps its own budget. Readers may run on the image worker.
static std::atomic<tjs_uint> TVPSegmentCacheOneLimit{TVP_SEGCACHE_ONE_LIMIT};
#endif
//---------------------------------------------------------------------------
struct tTVPSegmentCacheSearchData
{
	ttstr Name; // archive name
	tjs_int StorageIndex; // storage index in archive
	tjs_int SegmentIndex; // segment index in storage

	bool operator == (const tTVPSegmentCacheSearchData &rhs) const
	{
		return Name == rhs.Name && StorageIndex == rhs.StorageIndex &&
			SegmentIndex == rhs.SegmentIndex;
	}
};
//---------------------------------------------------------------------------
class tTVPSegmentCacheSearchHashFunc
{
public:
	static tjs_uint32 Make(const tTVPSegmentCacheSearchData &val)
	{
		tjs_uint32 v = tTJSHashFunc<ttstr>::Make(val.Name);

		v ^= val.StorageIndex;
		v ^= (val.SegmentIndex<<2);
		return v;
	}
};
//---------------------------------------------------------------------------
class tTVPSegmentData
{
	std::atomic<tjs_int> RefCount;
	tjs_uint Size;
	tjs_uint8 *Data;

public:
	tTVPSegmentData() { RefCount = 1; Size = 0; Data = NULL; }
	~tTVPSegmentData() { if(Data) delete [] Data; }

	void SetData(unsigned long outsize, tTJSBinaryStream *instream,
		unsigned long insize)
	{
		std::unique_ptr<tjs_uint8[]> indata(new tjs_uint8[insize]);
		instream->Read(indata.get(), insize);
		if (!SetCompressedData(outsize, indata.get(), insize))
			TVPThrowExceptionMessage(TVPUncompressionFailed);
	}

	bool SetCompressedData(unsigned long outsize, const tjs_uint8 *indata,
		unsigned long insize)
	{
		Data = new tjs_uint8[outsize];
		unsigned long actual = outsize;
		KrkrNSPerfScope perfInflate(KrkrNSPerfOp::Inflate, outsize);
		const int result = TVPXP3ZlibDecompress(Data, &actual, indata, insize);
		perfInflate.Bytes(actual);
		perfInflate.Finish();
		if (result != Z_OK || actual != outsize) return false;
		Size = actual;
		return true;
	}

	const tjs_uint8 * GetData() const { return Data; }
	tjs_uint GetSize() const { return Size; }

	void AddRef() { RefCount.fetch_add(1, std::memory_order_relaxed); }
	void Release()
	{
		if(RefCount.fetch_sub(1, std::memory_order_acq_rel) == 1)
		{
			delete this;
		}
	}
};
//---------------------------------------------------------------------------
typedef tTJSRefHolder<tTVPSegmentData> tTVPSegmentDataHolder;

typedef
tTJSHashTable<tTVPSegmentCacheSearchData, tTVPSegmentDataHolder, tTVPSegmentCacheSearchHashFunc>
	tTVPSegmentCache;
static tTVPSegmentCache TVPSegmentCache;
static tjs_uint TVPSegmentCacheTotalBytes = 0;

static tTJSCriticalSection TVPSegmentCacheCS;
#ifdef __SWITCH__
static std::uint64_t TVPSharedEntryGeneration = 0;
#endif
//---------------------------------------------------------------------------
// Caller holds TVPSegmentCacheCS.
static void TVPCheckSegmentCacheLimitLocked()
{
	while(TVPSegmentCacheTotalBytes > TVPSegmentCacheLimit)
	{
		// chop last segment
		tTVPSegmentCache::tIterator i;
		i = TVPSegmentCache.GetLast();
		if(!i.IsNull())
		{
			tjs_uint size = i.GetValue().GetObjectNoAddRef()->GetSize();
			TVPSegmentCacheTotalBytes -= size;
			TVPSegmentCache.ChopLast(1);
		}
		else
		{
			break;
		}
	}
}
#ifdef __SWITCH__
tjs_uint TVPGetXP3SegmentCacheOneLimit()
{
	return TVPSegmentCacheOneLimit.load(std::memory_order_relaxed);
}
void TVPSetXP3SegmentCacheOneLimit(tjs_uint limit)
{
	TVPSegmentCacheOneLimit.store(limit, std::memory_order_relaxed);
}
tjs_uint TVPGetXP3SegmentCacheLimit()
{
	tTJSCriticalSectionHolder lock(TVPSegmentCacheCS);
	return TVPSegmentCacheLimit;
}
void TVPSetXP3SegmentCacheLimit(tjs_uint limit)
{
	tTJSCriticalSectionHolder lock(TVPSegmentCacheCS);
	TVPSegmentCacheLimit = limit;
	TVPCheckSegmentCacheLimitLocked();
}
#endif
//---------------------------------------------------------------------------
void TVPClearXP3SegmentCache()
{
	tTJSCriticalSectionHolder cs_holder(TVPSegmentCacheCS);

	TVPSegmentCache.Clear();
	TVPSegmentCacheTotalBytes = 0;
#ifdef __SWITCH__
	++TVPSharedEntryGeneration;
#endif
}
//---------------------------------------------------------------------------
struct tTVPClearSegmentCacheCallback : public tTVPCompactEventCallbackIntf
{
	virtual void TJS_INTF_METHOD OnCompact(tjs_int level)
	{
		if(level >= TVP_COMPACT_LEVEL_DEACTIVATE)
		{
			// clear the segment cache on application deactivate
			TVPClearXP3SegmentCache();
			// also free archive handle pool
			TVPFreeArchiveHandlePool();
		}
	}
} static TVPClearSegmentCacheCallback;
static std::once_flag TVPClearSegmentCacheCallbackInit;
//---------------------------------------------------------------------------
static tTVPSegmentData * TVPSearchFromSegmentCache(
	const tTVPSegmentCacheSearchData &sdata, tjs_uint32 hash)
{
	tTJSCriticalSectionHolder cs_holder(TVPSegmentCacheCS);

	tTVPSegmentDataHolder * ptr =
		TVPSegmentCache.FindAndTouchWithHash(sdata, hash);
	if(ptr)
	{
		// found in cache
		return ptr->GetObject(); // add-refed
	}

	return NULL; // not found in cache
}
//---------------------------------------------------------------------------
static void TVPPushToSegmentCache(const tTVPSegmentCacheSearchData &sdata, tjs_uint32 hash,
	tTVPSegmentData *data)
{
	// Register outside the cache lock: compact callbacks may clear this cache.
	std::call_once(TVPClearSegmentCacheCallbackInit, [] {
		TVPAddCompactEventHook(&TVPClearSegmentCacheCallback);
	});

	tTJSCriticalSectionHolder cs_holder(TVPSegmentCacheCS);

	tTVPSegmentDataHolder *previous = TVPSegmentCache.FindWithHash(sdata, hash);
	const tjs_uint previous_size = previous ? previous->GetObjectNoAddRef()->GetSize() : 0;
	tTVPSegmentDataHolder holder(data);
	TVPSegmentCache.AddWithHash(sdata, hash, holder);
	TVPSegmentCacheTotalBytes = TVPSegmentCacheTotalBytes - previous_size + data->GetSize();

	TVPCheckSegmentCacheLimitLocked();
}
//---------------------------------------------------------------------------






#ifdef __SWITCH__
namespace
{
using Bgm27Clock = std::chrono::steady_clock;
constexpr tjs_uint Bgm27PackedSize = 4539734;
constexpr tjs_uint Bgm27DecodedSize = 4540587;

struct Bgm27SegmentSource
{
	std::uint64_t Generation;
	tjs_uint64 Start;
	tjs_int Member;
	tjs_uint32 Hash;

	bool operator==(const Bgm27SegmentSource &rhs) const
	{
		return Generation == rhs.Generation && Start == rhs.Start &&
			Member == rhs.Member && Hash == rhs.Hash;
	}
};

double Bgm27Ms(Bgm27Clock::duration elapsed)
{
	return std::chrono::duration<double, std::milli>(elapsed).count();
}

bool Bgm27PreparationEnabled()
{
	static const bool enabled = [] {
		FILE *marker = std::fopen(KRKRNS_BASE_A "/bgm27-segment-prepare.txt", "rb");
		if (!marker) return false;
		std::fclose(marker);
		return true;
	}();
	return enabled;
}

struct Bgm27PreparationJob
{
	enum class Status { Pending, Ready, Rejected };
	const Bgm27SegmentSource Source;
	const std::string Path;
	std::unique_ptr<tjs_uint8[]> Packed;
	tTVPSegmentData *Decoded = nullptr;
	double ReadMs = 0;
	double InflateMs = 0;
	Bgm27Clock::time_point ReadyAt{};
	std::atomic<Status> State{Status::Pending};
	mutable std::atomic<bool> Confirmed{false};

	Bgm27PreparationJob(Bgm27SegmentSource source, std::string path)
		: Source(source), Path(std::move(path)) {}
	~Bgm27PreparationJob() { if (Decoded) Decoded->Release(); }

	bool ReadAndInflate()
	{
		Packed.reset(new tjs_uint8[Bgm27PackedSize]);
		const auto start = Bgm27Clock::now();
		std::unique_ptr<FILE, decltype(&std::fclose)> file(std::fopen(Path.c_str(), "rb"), std::fclose);
		if (!file || ::fseeko(file.get(), static_cast<off_t>(Source.Start), SEEK_SET) != 0 ||
			std::fread(Packed.get(), 1, Bgm27PackedSize, file.get()) != Bgm27PackedSize)
			return false;
		const auto loaded = Bgm27Clock::now();
		ReadMs = Bgm27Ms(loaded - start);
		Decoded = new tTVPSegmentData;
		const bool ok = Decoded->SetCompressedData(Bgm27DecodedSize, Packed.get(), Bgm27PackedSize);
		InflateMs = Bgm27Ms(Bgm27Clock::now() - loaded);
		return ok;
	}

	static int SDLCALL Run(void *context) noexcept
	{
		auto &job = *static_cast<Bgm27PreparationJob *>(context);
		SDL_SetThreadPriority(SDL_THREAD_PRIORITY_LOW);
		bool ok = false;
		try { ok = job.ReadAndInflate(); } catch (...) {}
		if (!ok)
		{
			job.Packed.reset();
			if (job.Decoded) std::exchange(job.Decoded, nullptr)->Release();
		}
		else job.ReadyAt = Bgm27Clock::now();
		job.State.store(ok ? Status::Ready : Status::Rejected, std::memory_order_release);
		KRKRNS_LOG("[bgm27-segment-prepare] %s archive=%s member=bgm27.opus generation=%llu member-index=%d start=%llu packed=%u decoded=%u resident=%u read-ms=%.3f inflate-ms=%.3f",
			ok ? "ready" : "rejected", job.Path.c_str(),
			static_cast<unsigned long long>(job.Source.Generation), job.Source.Member,
			static_cast<unsigned long long>(job.Source.Start), Bgm27PackedSize, Bgm27DecodedSize,
			ok ? Bgm27PackedSize + Bgm27DecodedSize : 0, job.ReadMs, job.InflateMs);
		return 0;
	}
};

struct Bgm27PreparationState
{
	std::mutex Mutex;
	std::shared_ptr<Bgm27PreparationJob> Job;
	SDL_Thread *Worker = nullptr;

	~Bgm27PreparationState() { if (Worker) SDL_WaitThread(Worker, nullptr); }
};

Bgm27PreparationState &Bgm27Preparation()
{
	static Bgm27PreparationState state;
	return state;
}

struct Bgm27CompactHook : public tTVPCompactEventCallbackIntf
{
	void TJS_INTF_METHOD OnCompact(tjs_int level) override
	{
		// Ordinary script compact does not invalidate the byte-checked member.
		if (level >= TVP_COMPACT_LEVEL_CRITICAL) TVPClearBgm27SegmentPreparation();
	}
};
Bgm27CompactHook Bgm27Compact;
std::once_flag Bgm27CompactRegistered;
}

void TVPClearBgm27SegmentPreparation() noexcept
{
	auto &state = Bgm27Preparation();
	std::shared_ptr<Bgm27PreparationJob> job;
	SDL_Thread *worker;
	{
		std::lock_guard<std::mutex> lock(state.Mutex);
		worker = std::exchange(state.Worker, nullptr);
		job = std::move(state.Job);
	}
	if (worker) SDL_WaitThread(worker, nullptr);
}
#endif

//---------------------------------------------------------------------------
// tTVPXP3ArchiveStream : stream class for in-archive storage
//---------------------------------------------------------------------------
tTVPXP3ArchiveStream::tTVPXP3ArchiveStream(tTVPXP3Archive *owner,
	tjs_int storageindex,
	std::vector<tTVPXP3ArchiveSegment> *segments, tTJSBinaryStream * stream,
		tjs_uint64 orgsize)
{
	StorageIndex = storageindex;
	Segments = segments;
	SegmentData = NULL;
	CurSegmentNum = 0;
	CurSegment = &(Segments->operator [](0));
	SegmentPos = 0;
	SegmentRemain = CurSegment->OrgSize;
	SegmentOpened = false;
	CurPos = 0;

	LastOpenedSegmentNum = -1;

	Owner = owner;
	Owner->AddRef(); // hook
	Stream = stream;
	OrgSize = orgsize;
}
//---------------------------------------------------------------------------
tTVPXP3ArchiveStream::~tTVPXP3ArchiveStream()
{
	TVPReleaseCachedArchiveHandle(Owner, Stream);
	Owner->Release(); // unhook
	if(SegmentData) SegmentData->Release();
}
#ifdef __SWITCH__
KrkrSharedBytes tTVPXP3ArchiveStream::ShareUnfilteredCompressedEntry()
{
	if(TVPHasXP3ArchiveFilters() || Segments->size() != 1 ||
		!CurSegment->IsCompressed || CurSegment->Offset != 0 ||
		CurSegment->OrgSize != OrgSize || OrgSize == 0 ||
		OrgSize > std::numeric_limits<tjs_uint>::max())
		return {};

	std::uint64_t generation;
	{
		tTJSCriticalSectionHolder lock(TVPSegmentCacheCS);
		generation = TVPSharedEntryGeneration;
		if(Owner->SharedEntryGeneration == generation &&
			Owner->SharedEntryIndex == StorageIndex)
		{
			if(auto bytes = Owner->SharedEntry.lock())
				return {bytes, bytes.get(), static_cast<size_t>(OrgSize)};
		}
	}

	EnsureSegment();
	auto *segment = SegmentData;
	segment->AddRef();
	std::shared_ptr<const tjs_uint8> bytes(segment->GetData(),
		[segment](const tjs_uint8 *) { segment->Release(); });
	{
		tTJSCriticalSectionHolder lock(TVPSegmentCacheCS);
		if(generation == TVPSharedEntryGeneration)
		{
			Owner->SharedEntry = bytes;
			Owner->SharedEntryIndex = StorageIndex;
			Owner->SharedEntryGeneration = generation;
		}
	}
	return {bytes, bytes.get(), static_cast<size_t>(OrgSize)};
}

bool tTVPXP3ArchiveStream::IsBgm27Segment() const
{
	return Segments->size() == 1 && CurSegmentNum == 0 && CurSegment->IsCompressed &&
		CurSegment->Offset == 0 && OrgSize == Bgm27DecodedSize &&
		CurSegment->OrgSize == Bgm27DecodedSize && CurSegment->ArcSize == Bgm27PackedSize &&
		static_cast<const tTVPXP3Archive *>(Owner)->GetName(StorageIndex) == TJS_W("bgm27.opus");
}

void tTVPXP3ArchiveStream::PrepareBgm27Segment()
{
	if (!IsBgm27Segment() ||
		CurSegment->Start > static_cast<tjs_uint64>(std::numeric_limits<off_t>::max()) ||
		CurSegment->OrgSize < TVPGetXP3SegmentCacheOneLimit())
	{
		KRKRNS_LOG_DEFERRED("[bgm27-segment-prepare] skipped reason=segment-shape-or-cache-limit");
		return;
	}
	if (TVPHasXP3ArchiveFilters())
	{
		KRKRNS_LOG_DEFERRED("[bgm27-segment-prepare] skipped reason=filter");
		return;
	}

	const auto local = TVPGetLocallyAccessibleName(Owner->GetName());
	std::string path;
	if (!TVPUtf16ToUtf8(path, local.AsStdString()))
	{
		KRKRNS_LOG_DEFERRED("[bgm27-segment-prepare] skipped reason=local-path-encoding");
		return;
	}
	// Match tTVPFileMedia::GetLocalName's fsdev normalization for real opens.
	if (path.compare(0, 7, "/sdmc:/") == 0) path.erase(0, 1);
	if (path.compare(0, 6, "sdmc:/") != 0)
	{
		KRKRNS_LOG_DEFERRED("[bgm27-segment-prepare] skipped reason=local-path path=%s", path.c_str());
		return;
	}

	std::call_once(Bgm27CompactRegistered, [] { TVPAddCompactEventHook(&Bgm27Compact); });
	auto &state = Bgm27Preparation();
	std::lock_guard<std::mutex> lock(state.Mutex);
	if (state.Job) return;
	const Bgm27SegmentSource source{Owner->ContentGeneration, CurSegment->Start, StorageIndex, GetFileHash()};
	auto job = std::make_shared<Bgm27PreparationJob>(source, std::move(path));
	state.Worker = SDL_CreateThread(Bgm27PreparationJob::Run, "bgm27-segment", job.get());
	if (state.Worker)
	{
		state.Job = std::move(job);
		KRKRNS_LOG_DEFERRED("[bgm27-segment-prepare] scheduled archive=%s generation=%llu member-index=%d",
			state.Job->Path.c_str(), static_cast<unsigned long long>(source.Generation), source.Member);
	}
	else KRKRNS_LOG_DEFERRED("[bgm27-segment-prepare] worker unavailable");
}

void TVPPrepareBgm27Segment() noexcept
{
	if (!Bgm27PreparationEnabled()) return;
	if (TVPHasXP3ArchiveFilters())
	{
		KRKRNS_LOG_DEFERRED("[bgm27-segment-prepare] skipped reason=filter");
		return;
	}
	try
	{
		// Ownership stays on this thread. The worker only receives a plain
		// path and immutable segment coordinates, and opens its own file.
		std::unique_ptr<tTJSBinaryStream> stream(TVPCreateStream(TJS_W("bgm27.opus"), TJS_BS_READ));
		if (auto *archive = dynamic_cast<tTVPXP3ArchiveStream *>(stream.get()))
			archive->PrepareBgm27Segment();
		else KRKRNS_LOG_DEFERRED("[bgm27-segment-prepare] skipped reason=not-xp3");
	}
	catch (...) { KRKRNS_LOG_DEFERRED("[bgm27-segment-prepare] skipped reason=source-open-or-schedule-exception"); }
}

void tTVPXP3ArchiveStream::OpenBgm27Segment(bool trace)
{
	const Bgm27SegmentSource source{Owner->ContentGeneration, CurSegment->Start, StorageIndex, GetFileHash()};
	const bool enabled = Bgm27PreparationEnabled();
	std::shared_ptr<const Bgm27PreparationJob> job;
	if (enabled && !TVPHasXP3ArchiveFilters())
	{
		auto &state = Bgm27Preparation();
		std::lock_guard<std::mutex> lock(state.Mutex);
		job = state.Job;
	}

	std::unique_ptr<tjs_uint8[]> packed(new tjs_uint8[Bgm27PackedSize]);
	const auto start = trace ? Bgm27Clock::now() : Bgm27Clock::time_point{};
	Stream->SetPosition(CurSegment->Start);
	const bool full = Stream->Read(packed.get(), Bgm27PackedSize) == Bgm27PackedSize;
	const auto loaded = trace ? Bgm27Clock::now() : start;
	const char *match = enabled ? "unavailable" : "off";
	if (job && full)
	{
		const auto status = job->State.load(std::memory_order_acquire);
		if (!(job->Source == source)) match = "source-changed";
		else if (status == Bgm27PreparationJob::Status::Pending) match = "pending";
		else if (status == Bgm27PreparationJob::Status::Rejected) match = "rejected";
		else if (!std::memcmp(job->Packed.get(), packed.get(), Bgm27PackedSize))
		{
			// Current virtual storage wins and its bytes are authoritative.
			// Share only decoded data. Each XP3/Opus stream has its own cursor.
			SegmentData = job->Decoded;
			SegmentData->AddRef();
			match = "hit";
		}
		else match = "bytes-changed";
	}
	const auto matched = trace ? Bgm27Clock::now() : loaded;
	const bool reused = SegmentData != nullptr;
	bool ok = reused;
	if (!reused && full)
	{
		SegmentData = new tTVPSegmentData;
		ok = SegmentData->SetCompressedData(Bgm27DecodedSize, packed.get(), Bgm27PackedSize);
	}
	const double inflate = trace && !reused ? Bgm27Ms(Bgm27Clock::now() - matched) : 0;
	if (trace)
	{
		try
		{
			if (reused && job && !job->Confirmed.exchange(true, std::memory_order_relaxed))
				KRKRNS_LOG_DEFERRED("[bgm27-segment-prepare] confirmed generation=%llu member-index=%d resident=%u worker-read-ms=%.3f worker-inflate-ms=%.3f ready-lead-ms=%.3f",
					static_cast<unsigned long long>(source.Generation), source.Member,
					Bgm27PackedSize + Bgm27DecodedSize, job->ReadMs, job->InflateMs,
					Bgm27Ms(matched - job->ReadyAt));
			std::string path;
			TVPUtf16ToUtf8(path, Owner->GetName().AsStdString());
			KRKRNS_LOG_DEFERRED("[bgm27-xp3-segment] archive=%s member=bgm27.opus generation=%llu member-index=%d start=%llu packed=%u decoded=%u match=%s read-ms=%.3f match-ms=%.3f inflate-ms=%.3f ok=%d",
				path.c_str(), static_cast<unsigned long long>(source.Generation), source.Member,
				static_cast<unsigned long long>(source.Start), Bgm27PackedSize, Bgm27DecodedSize, match,
				Bgm27Ms(loaded - start), Bgm27Ms(matched - loaded), inflate, ok ? 1 : 0);
		}
		catch (...) {}
	}
	if (!ok) TVPThrowExceptionMessage(TVPUncompressionFailed);
}
#endif
//---------------------------------------------------------------------------
void tTVPXP3ArchiveStream::EnsureSegment()
{
	// ensure accessing to current segment
	if(SegmentOpened) return;

	if(LastOpenedSegmentNum == CurSegmentNum)
	{
		if(!CurSegment->IsCompressed)
			Stream->SetPosition(CurSegment->Start + SegmentPos);
		return;
	}

	// erase buffer
	if(SegmentData) SegmentData->Release(), SegmentData = NULL;

	// is compressed segment ?
	if(CurSegment->IsCompressed)
	{
		// a compressed segment

#ifdef __SWITCH__
		if(CurSegment->OrgSize >= TVPGetXP3SegmentCacheOneLimit())
#else
		if(CurSegment->OrgSize >= TVP_SEGCACHE_ONE_LIMIT)
#endif
		{
			// too large to cache
#ifdef __SWITCH__
			const bool bgm27 = IsBgm27Segment();
			const bool traceBgm27 = bgm27 && krkrsdl2_perf_enabled();
			if (bgm27 && (traceBgm27 || Bgm27PreparationEnabled()))
				OpenBgm27Segment(traceBgm27);
			else
#endif
			{
				Stream->SetPosition(CurSegment->Start);
				SegmentData = new tTVPSegmentData;
				SegmentData->SetData((tjs_uint)CurSegment->OrgSize,
					Stream, (tjs_uint)CurSegment->ArcSize);
			}
		}
		else
		{
			// search thru segment cache
			tTVPSegmentCacheSearchData sdata;
			sdata.Name = Owner->GetName();
			sdata.StorageIndex = StorageIndex;
			sdata.SegmentIndex = CurSegmentNum;

			tjs_uint32 hash;
			hash = tTVPSegmentCacheSearchHashFunc::Make(sdata);

			SegmentData = TVPSearchFromSegmentCache(sdata, hash);
			if(!SegmentData)
			{
				// not found in cache
				Stream->SetPosition(CurSegment->Start);
				SegmentData = new tTVPSegmentData;
				SegmentData->SetData((tjs_uint)CurSegment->OrgSize,
					Stream, (tjs_uint)CurSegment->ArcSize);

				// add to cache
				TVPPushToSegmentCache(sdata, hash, SegmentData);
			}
		}
	}
	else
	{
		// not a compressed segment

		Stream->SetPosition(CurSegment->Start + SegmentPos);
	}

	SegmentOpened = true;
	LastOpenedSegmentNum = CurSegmentNum;
}
//---------------------------------------------------------------------------
void tTVPXP3ArchiveStream::SeekToPosition(tjs_uint64 pos)
{
	// open segment at 'pos' and seek
	// pos must between zero thru OrgSize
	if(CurPos == pos) return;

	// do binary search to determine current segment number
	tjs_int st = 0;
	tjs_int et = (tjs_int)Segments->size();
	tjs_int seg_num;

	while(true)
	{
		if(et-st <= 1) { seg_num = st; break; }
		tjs_int m = st + (et-st)/2;
		if(Segments->operator[](m).Offset > pos)
			et = m;
		else
			st = m;
	}

	CurSegmentNum = seg_num;
	CurSegment = &(Segments->operator [](CurSegmentNum));
	SegmentOpened = false;

	SegmentPos = pos - CurSegment->Offset;
	SegmentRemain = CurSegment->OrgSize - SegmentPos;
	CurPos = pos;
}
//---------------------------------------------------------------------------
bool tTVPXP3ArchiveStream::OpenNextSegment()
{
	// open next segment
	if(CurSegmentNum == (tjs_int)(Segments->size() -1))
		return false; // no more segments
	CurSegmentNum ++;
	CurSegment = &(Segments->operator [](CurSegmentNum));
	SegmentOpened = false;
	SegmentPos = 0;
	SegmentRemain = CurSegment->OrgSize;
	CurPos = CurSegment->Offset;
	EnsureSegment();
	return true;
}
//---------------------------------------------------------------------------
tjs_uint64 TJS_INTF_METHOD tTVPXP3ArchiveStream::Seek(tjs_int64 offset, tjs_int whence)
{
	tjs_int64 newpos;
	switch(whence)
	{
	case TJS_BS_SEEK_SET:
		newpos = offset;
		if(newpos >= 0 && newpos <= static_cast<tjs_int64>(OrgSize) )
		{
			SeekToPosition(newpos);
		}
		return CurPos;

	case TJS_BS_SEEK_CUR:
		newpos = offset + CurPos;
		if(newpos >= 0 && newpos <= static_cast<tjs_int64>(OrgSize) )
		{
			SeekToPosition(newpos);
		}
		return CurPos;

	case TJS_BS_SEEK_END:
		newpos = offset + OrgSize;
		if(newpos >= 0 && newpos <= static_cast<tjs_int64>(OrgSize) )
		{
			SeekToPosition(newpos);
		}
		return CurPos;
	}
	return CurPos;
}
//---------------------------------------------------------------------------
tjs_uint TJS_INTF_METHOD tTVPXP3ArchiveStream::Read(void *buffer, tjs_uint read_size)
{
	KrkrNSPerfScope perfRead(KrkrNSPerfOp::XP3Read);
	EnsureSegment();

	tjs_uint write_size = 0;
	while(read_size)
	{
		while(SegmentRemain == 0)
		{
			// must go next segment
			if(!OpenNextSegment()) // open next segment
				return write_size; // could not read more
		}

		tjs_uint one_size =
			read_size > SegmentRemain ? (tjs_uint)SegmentRemain : read_size;

		if(CurSegment->IsCompressed)
		{
			// compressed segment; read from uncompressed data in memory
			memcpy((tjs_uint8*)buffer + write_size,
				SegmentData->GetData() + (tjs_uint)SegmentPos, one_size);
		}
		else
		{
			// read directly from stream
			Stream->ReadBuffer((tjs_uint8*)buffer + write_size, one_size);
		}

		// execute filter (for encryption method)
		if(TVPXP3ArchiveExtractionFilter)
		{
			// Keep the referenced name alive across both info construction and the
			// callback.  The non-const GetName overload returns by value.
			const ttstr &filename = static_cast<const tTVPXP3Archive *>(Owner)->GetName(StorageIndex);
			tTVPXP3ExtractionFilterInfo info(CurPos, (tjs_uint8*)buffer + write_size,
				one_size, Owner->GetFileHash(StorageIndex), filename);
			TVPXP3ArchiveExtractionFilter
				( (tTVPXP3ExtractionFilterInfo*) &info, &FilterContext );
		}

		// adjust members
		SegmentPos += one_size;
		CurPos += one_size;
		SegmentRemain -= one_size;
		read_size -= one_size;
		write_size += one_size;
		perfRead.Bytes(write_size);
	}

	return write_size;
}
//---------------------------------------------------------------------------
tjs_uint TJS_INTF_METHOD tTVPXP3ArchiveStream::Write(const void *buffer, tjs_uint write_size)
{
	return 0;
}
//---------------------------------------------------------------------------
tjs_uint64 TJS_INTF_METHOD tTVPXP3ArchiveStream::GetSize()
{
	return OrgSize;
}
//---------------------------------------------------------------------------





//---------------------------------------------------------------------------
// Archive extraction utility
//---------------------------------------------------------------------------
#define TVP_LOCAL_TEMP_COPY_BLOCK_SIZE 65536*2
#if 0
// this routine is obsoleted because the Releaser includes over 256-characters
// file name if the user specifies "protect over the archive" option.
// Windows cannot handle such too long filename.
void TVPExtractArchive(const ttstr & name, const ttstr & _destdir, bool allowextractprotected)
{
	// extract file to
	bool TVPAllowExtractProtectedStorage_save =
		TVPAllowExtractProtectedStorage;
	TVPAllowExtractProtectedStorage = allowextractprotected;
	try
	{

		ttstr destdir(_destdir);
		tjs_char last = _destdir.GetLastChar();
		if(_destdir.GetLen() >= 1 && (last != TJS_W('/') && last != TJS_W('\\')))
			destdir += TJS_W('/');

		tTVPArchive *arc = TVPOpenArchive(name);
		try
		{
			tjs_int count = arc->GetCount();
			for(tjs_int i = 0; i < count; i++)
			{
				ttstr name = arc->GetName(i);

				tTJSBinaryStream *src = arc->CreateStreamByIndex(i);
				try
				{
					tTVPStreamHolder dest(destdir + name, TJS_BS_WRITE);
					tjs_uint8 * buffer = new tjs_uint8[TVP_LOCAL_TEMP_COPY_BLOCK_SIZE];
					try
					{
						tjs_uint read;
						while(true)
						{
							read = src->Read(buffer, TVP_LOCAL_TEMP_COPY_BLOCK_SIZE);
							if(read == 0) break;
							dest->WriteBuffer(buffer, read);
						}
					}
					catch(...)
					{
						delete [] buffer;
						throw;
					}
					delete [] buffer;
				}
				catch(...)
				{
//					delete src;
//					throw;
				}
				delete src;
			}

		}
		catch(...)
		{
			arc->Release();
			throw;
		}

		arc->Release();
	}
	catch(...)
	{
		TVPAllowExtractProtectedStorage =
			TVPAllowExtractProtectedStorage_save;
		throw;
	}
	TVPAllowExtractProtectedStorage =
		TVPAllowExtractProtectedStorage_save;
}
#endif
//---------------------------------------------------------------------------
