#include "tjsCommHead.h"
#include "DataPack.h"
#include "tjsError.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

#define XXH_INLINE_ALL
#include "../external/angle/src/common/third_party/xxhash/xxhash.h"

namespace
{
using Words = std::array<tjs_uint32, 16>;
using Hash = std::array<tjs_uint32, 8>;

tjs_uint32 ReadLE32(const tjs_uint8 *p)
{
	return tjs_uint32(p[0]) | (tjs_uint32(p[1]) << 8) |
		(tjs_uint32(p[2]) << 16) | (tjs_uint32(p[3]) << 24);
}

void WriteLE32(tjs_uint8 *p, tjs_uint32 word)
{
	for (unsigned i = 0; i < 4; ++i) p[i] = static_cast<tjs_uint8>(word >> (8 * i));
}

tjs_uint32 RotateLeft(tjs_uint32 word, unsigned bits)
{
	return (word << bits) | (word >> (32 - bits));
}

// Sequential BLAKE2s, RFC 7693 sections 2-3. PackinOne initializes different
// digest lengths for the bookmark digest (8) and the stream key (32).
constexpr Hash BlakeIV = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
	0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};

void BlakeBlock(Hash &hash, const tjs_uint8 *block, tjs_uint64 count, bool last)
{
	static constexpr tjs_uint8 order[10][16] = {
		{ 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,15},
		{14,10, 4, 8, 9,15,13, 6, 1,12, 0, 2,11, 7, 5, 3},
		{11, 8,12, 0, 5, 2,15,13,10,14, 3, 6, 7, 1, 9, 4},
		{ 7, 9, 3, 1,13,12,11,14, 2, 6, 5,10, 4, 0,15, 8},
		{ 9, 0, 5, 7, 2, 4,10,15,14, 1,11,12, 6, 8, 3,13},
		{ 2,12, 6,10, 0,11, 8, 3, 4,13, 7, 5,15,14, 1, 9},
		{12, 5, 1,15,14,13, 4,10, 0, 7, 6, 3, 9, 2, 8,11},
		{13,11, 7,14,12, 1, 3, 9, 5, 0,15, 4, 8, 6, 2,10},
		{ 6,15,14, 9,11, 3, 0, 8,12, 2,13, 7, 1, 4,10, 5},
		{10, 2, 8, 4, 7, 6, 1, 5,15,11, 9,14, 3,12,13, 0}
	};
	Words m, v;
	for (unsigned i = 0; i < 16; ++i) m[i] = ReadLE32(block + 4 * i);
	std::copy(hash.begin(), hash.end(), v.begin());
	std::copy(BlakeIV.begin(), BlakeIV.end(), v.begin() + 8);
	v[12] ^= static_cast<tjs_uint32>(count);
	v[13] ^= static_cast<tjs_uint32>(count >> 32);
	if (last) v[14] = ~v[14];
	for (const auto &s : order)
	{
		auto mix = [&](int a, int b, int c, int d, int i) {
			v[a] += v[b] + m[s[i]];
			v[d] = RotateLeft(v[d] ^ v[a], 16);
			v[c] += v[d];
			v[b] = RotateLeft(v[b] ^ v[c], 20);
			v[a] += v[b] + m[s[i + 1]];
			v[d] = RotateLeft(v[d] ^ v[a], 24);
			v[c] += v[d];
			v[b] = RotateLeft(v[b] ^ v[c], 25);
		};
		mix(0, 4,  8, 12, 0); mix(1, 5,  9, 13, 2);
		mix(2, 6, 10, 14, 4); mix(3, 7, 11, 15, 6);
		mix(0, 5, 10, 15, 8); mix(1, 6, 11, 12, 10);
		mix(2, 7,  8, 13, 12); mix(3, 4,  9, 14, 14);
	}
	for (unsigned i = 0; i < 8; ++i) hash[i] ^= v[i] ^ v[i + 8];
}

// Original ChaCha layout with a 64-bit block number and a 64-bit nonce.
Words ChaChaBlock(const Words &input, unsigned rounds)
{
	auto v = input;
	auto quarter = [&](int a, int b, int c, int d) {
		v[a] += v[b]; v[d] = RotateLeft(v[d] ^ v[a], 16);
		v[c] += v[d]; v[b] = RotateLeft(v[b] ^ v[c], 12);
		v[a] += v[b]; v[d] = RotateLeft(v[d] ^ v[a], 8);
		v[c] += v[d]; v[b] = RotateLeft(v[b] ^ v[c], 7);
	};
	for (unsigned i = 0; i < rounds; i += 2)
	{
		quarter(0, 4,  8, 12); quarter(1, 5,  9, 13);
		quarter(2, 6, 10, 14); quarter(3, 7, 11, 15);
		quarter(0, 5, 10, 15); quarter(1, 6, 11, 12);
		quarter(2, 7,  8, 13); quarter(3, 4,  9, 14);
	}
	for (unsigned i = 0; i < 16; ++i) v[i] += input[i];
	return v;
}
}

std::array<tjs_uint8, 32> TVPDataPackBlake(const tjs_uint8 *bytes, size_t size,
	const tjs_uint8 *key, size_t keySize, size_t digestSize)
{
	if (keySize > 32 || !digestSize || digestSize > 32)
		TJS_eTJSError(TJS_W("DataPack: invalid BLAKE2s parameters"));
	Hash hash = BlakeIV;
	hash[0] ^= 0x01010000u | static_cast<tjs_uint32>((keySize << 8) | digestSize);
	tjs_uint64 count = 0;
	if (keySize)
	{
		tjs_uint8 pad[64] = {};
		std::memcpy(pad, key, keySize);
		count = sizeof(pad);
		BlakeBlock(hash, pad, count, size == 0);
	}
	if (size || !keySize)
	{
		while (size > 64)
		{
			count += 64;
			BlakeBlock(hash, bytes, count, false);
			bytes += 64;
			size -= 64;
		}
		tjs_uint8 tail[64] = {};
		if (size) std::memcpy(tail, bytes, size);
		BlakeBlock(hash, tail, count + size, true);
	}
	std::array<tjs_uint8, 32> result{};
	for (size_t i = 0; i < digestSize; ++i)
		result[i] = static_cast<tjs_uint8>(hash[i / 4] >> (8 * (i % 4)));
	return result;
}

// PackinOne.dll (5a818e93) RVAs c100, eb90, bb80 and 154e0. Only the
// serialized body passes through this filter, after compression on save.
void TVPDataPackCrypt(tjs_uint8 *bytes, size_t size, tjs_uint32 seed, unsigned mode,
	const std::vector<tjs_uint8> &iv, const std::vector<tjs_uint8> &outerIV)
{
	if (mode == 0) return;
	if (mode > 6) TJS_eTJSError(TJS_W("DataPack: unsupported cryptmode"));
	static constexpr unsigned rounds[] = {0, 8, 12, 20, 8, 12, 20};
	static constexpr unsigned groups[] = {0, 16, 8, 4, 1, 1, 1};
	const auto &salt = outerIV.empty() ? iv : outerIV;
	tjs_uint8 seedBytes[4];
	WriteLE32(seedBytes, seed);
	const auto key = TVPDataPackBlake(salt.data(), salt.size(), seedBytes, 4, 32);
	Words state = {0x61707865, 0x3320646e, 0x79622d32, 0x6b206574};
	for (unsigned i = 0; i < 8; ++i) state[4 + i] = ReadLE32(key.data() + i * 4);
	state[14] = XXH32(salt.empty() ? seedBytes : salt.data(), salt.size(), seed);
	state[15] = seed;
	auto fallback = state[14] ^ seed;
	if (!fallback) fallback = seed ? seed : 0xffffffffu;
	while (size)
	{
		auto block = ChaChaBlock(state, rounds[mode]);
		if (++state[12] == 0) ++state[13];
		// Modes 1-3 extend each 64-byte block with xorshift32 per word.
		for (unsigned group = 0; group < groups[mode] && size; ++group)
		{
			for (auto &word : block)
			{
				if (group)
				{
					word ^= word << 13;
					word ^= word >> 17;
					word ^= word << 5;
					if (!word) word = fallback;
				}
				for (unsigned shift = 0; shift < 32 && size; shift += 8, --size)
					*bytes++ ^= static_cast<tjs_uint8>(word >> shift);
			}
		}
	}
}
