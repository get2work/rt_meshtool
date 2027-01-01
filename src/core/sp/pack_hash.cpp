// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/pack_hash.h"

#include <Windows.h>
#include <algorithm>
#include <utility>

namespace rt_meshtool::sp {
	namespace {
		constexpr uint64_t k0 = 0xc3a5c85c97cb3127, k1 = 0xb492b66fbe98f273, k2 = 0x9ae16a3b2f90404f, k_mul = 0x9ddfea08eb382d69;

		uint64_t mix(uint64_t value) { return value ^ (value >> 47); }

		uint64_t pair_hash(uint64_t u, uint64_t v, uint64_t mul = k_mul) {
			const uint64_t a = mix((u ^ v) * mul);
			return mix((v ^ a) * mul) * mul;
		}

		template <typename type>
		type load(const uint8_t* at) {
			type value;
			std::memcpy(&value, at, sizeof(value));
			return value;
		}

		using halves = std::pair<uint64_t, uint64_t>;

		halves weak_hash(const uint8_t* at, uint64_t a, uint64_t b) {
			const auto w = load<uint64_t>(at), x = load<uint64_t>(at + 8), y = load<uint64_t>(at + 16), z = load<uint64_t>(at + 24);
			a += w;
			b = std::rotr(b + a + z, 21);
			const uint64_t c = a;
			a += x + y;
			return { a + z, b + std::rotr(a, 44) + c };
		}

		uint64_t city_up_to_64(const uint8_t* s, size_t n) {
			const auto q = [&](size_t at) { return load<uint64_t>(s + at); };
			const auto d = [&](size_t at) { return uint64_t{ load<uint32_t>(s + at) }; };
			if (!n)
				return k2;
			if (n < 4) {
				const uint64_t y = s[0] + (uint64_t{ s[n >> 1] } << 8), z = n + (uint64_t{ s[n - 1] } << 2);
				return mix(y * k2 ^ z * k0) * k2;
			}
			const uint64_t mul = k2 + n * 2;
			if (n < 8)
				return pair_hash(n + (d(0) << 3), d(n - 4), mul);
			if (n <= 16) {
				const uint64_t a = q(0) + k2, b = q(n - 8);
				return pair_hash(std::rotr(b, 37) * mul + a, (std::rotr(a, 25) + b) * mul, mul);
			}
			if (n <= 32) {
				const uint64_t a = q(0) * k1, b = q(8), c = q(n - 8) * mul, e = q(n - 16) * k2;
				return pair_hash(std::rotr(a + b, 43) + std::rotr(c, 30) + e, a + std::rotr(b + k2, 18) + c, mul);
			}
			uint64_t a = q(0) * k2;
			const uint64_t b = q(8), c = q(n - 24), e = q(n - 32), f = q(16) * k2, g = q(24) * 9, h = q(n - 8), i = q(n - 16) * mul;
			const uint64_t u = std::rotr(a + h, 43) + (std::rotr(b, 30) + c) * 9, v = ((a + h) ^ e) + g + 1;
			const uint64_t w = _byteswap_uint64((u + v) * mul) + i, x = std::rotr(f + g, 42) + c;
			const uint64_t y = (_byteswap_uint64((v + w) * mul) + h) * mul, z = f + g + c;
			a = _byteswap_uint64((x + z) * mul + y) + b;
			return mix((z + a) * mul + e + i) * mul + x;
		}

		using state = std::array<uint32_t, 8>;
		constexpr state start{ 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
		constexpr uint32_t chunk_start = 1, chunk_end = 2, parent = 4, root = 8;
		constexpr size_t block_size = 64, chunk_size = 1024;

		state compress(const state& chain, std::array<uint32_t, 16> words, uint64_t counter, uint32_t length, uint32_t flags) {
			static constexpr std::array<uint8_t, 16> order{ 2, 6, 3, 10, 7, 0, 4, 13, 1, 11, 12, 5, 9, 14, 15, 8 };
			uint32_t v[16];
			std::copy(chain.begin(), chain.end(), v);
			std::copy_n(start.begin(), 4, v + 8);
			v[12] = static_cast<uint32_t>(counter);
			v[13] = static_cast<uint32_t>(counter >> 32);
			v[14] = length;
			v[15] = flags;
			const auto quarter = [&v](int a, int b, int c, int d, uint32_t x, uint32_t y) {
				v[a] += v[b] + x;
				v[d] = std::rotr(v[d] ^ v[a], 16);
				v[c] += v[d];
				v[b] = std::rotr(v[b] ^ v[c], 12);
				v[a] += v[b] + y;
				v[d] = std::rotr(v[d] ^ v[a], 8);
				v[c] += v[d];
				v[b] = std::rotr(v[b] ^ v[c], 7);
			};
			for (int round = 0; round < 7; ++round) {
				for (int i = 0; i < 4; ++i)
					quarter(i, 4 + i, 8 + i, 12 + i, words[2 * i], words[2 * i + 1]);
				for (int i = 0; i < 4; ++i)
					quarter(i, 4 + (i + 1) % 4, 8 + (i + 2) % 4, 12 + (i + 3) % 4, words[8 + 2 * i], words[9 + 2 * i]);
				const auto before = words;
				for (size_t i = 0; i < 16; ++i)
					words[i] = before[order[i]];
			}
			state result;
			for (size_t i = 0; i < 8; ++i)
				result[i] = v[i] ^ v[i + 8];
			return result;
		}

		state chunk_state(byte_view chunk, uint64_t number, uint32_t last_flags) {
			auto chain = start;
			uint32_t flags = chunk_start;
			do {
				const auto block = chunk.first((std::min)(chunk.size(), block_size));
				chunk = chunk.subspan(block.size());
				std::array<uint32_t, 16> words{};
				if (!block.empty())
					std::memcpy(words.data(), block.data(), block.size());
				if (chunk.empty())
					flags |= chunk_end | last_flags;
				chain = compress(chain, words, number, static_cast<uint32_t>(block.size()), flags);
				flags = 0;
			} while (!chunk.empty());
			return chain;
		}

		std::wstring folded(std::string_view name) {
			const int length = static_cast<int>(name.size());
			if (name.empty())
				return {};
			std::wstring wide(name.size(), L'\0');
			wide.resize(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), length, wide.data(), length));
			require_data(!wide.empty(), "a name is no utf-8");
			const int size = static_cast<int>(wide.size());
			require_data(LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, wide.data(), size, wide.data(), size, nullptr, nullptr, 0) == size, "a name has no lower case");
			return wide;
		}
	}

	uint64_t city_hash(byte_view data) {
		const size_t n = data.size();
		const auto* const s = data.data();
		if (n <= 64)
			return city_up_to_64(s, n);
		const auto q = [&](size_t at) { return load<uint64_t>(s + at); };
		uint64_t x = q(n - 40), y = q(n - 16) + q(n - 56), z = pair_hash(q(n - 48) + n, q(n - 24));
		auto v = weak_hash(s + n - 64, n, z), w = weak_hash(s + n - 32, y + k1, x);
		x = x * k1 + q(0);
		for (size_t at = 0; at < ((n - 1) & ~size_t{ 63 }); at += 64) {
			x = std::rotr(x + y + v.first + q(at + 8), 37) * k1;
			y = std::rotr(y + v.second + q(at + 48), 42) * k1;
			x ^= w.second;
			y += v.first + q(at + 40);
			z = std::rotr(z + w.first, 33) * k1;
			v = weak_hash(s + at, v.second * k1, x + w.first);
			w = weak_hash(s + at + 32, z + w.second, y + q(at + 16));
			std::swap(z, x);
		}
		return pair_hash(pair_hash(v.first, w.first) + mix(y) * k1 + z, pair_hash(v.second, w.second) + x);
	}

	uint64_t package_id(std::string_view name) {
		const auto wide = folded(name);
		return city_hash({ reinterpret_cast<const uint8_t*>(wide.data()), wide.size() * sizeof(wchar_t) });
	}

	uint64_t name_hash(std::string_view name) {
		if (!std::ranges::all_of(name, [](char c) { return static_cast<unsigned char>(c) < 0x80; }))
			return package_id(name);
		std::string lower(name);
		for (char& c : lower)
			if (c >= 'A' && c <= 'Z')
				c += 'a' - 'A';
		return city_hash({ reinterpret_cast<const uint8_t*>(lower.data()), lower.size() });
	}

	chunk_digest chunk_hash(byte_view data) {
		std::vector<state> states;
		states.reserve(data.size() / chunk_size + 1);
		const bool alone = data.size() <= chunk_size;
		do {
			const auto chunk = data.first((std::min)(data.size(), chunk_size));
			data = data.subspan(chunk.size());
			states.push_back(chunk_state(chunk, states.size(), alone ? root : 0));
		} while (!data.empty());
		while (states.size() > 1) {
			const size_t pairs = states.size() / 2;
			const uint32_t flags = parent | (states.size() == 2 ? root : 0);
			for (size_t i = 0; i < pairs; ++i) {
				std::array<uint32_t, 16> words;
				std::copy(states[2 * i].begin(), states[2 * i].end(), words.begin());
				std::copy(states[2 * i + 1].begin(), states[2 * i + 1].end(), words.begin() + 8);
				states[i] = compress(start, words, 0, block_size, flags);
			}
			if (states.size() % 2) // the one without a partner goes up as it is
				states[pairs] = states.back();
			states.resize((states.size() + 1) / 2);
		}
		chunk_digest digest;
		std::memcpy(digest.data(), states.front().data(), digest.size());
		return digest;
	}
}
