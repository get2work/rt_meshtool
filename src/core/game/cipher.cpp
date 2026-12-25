// SPDX-License-Identifier: GPL-3.0-or-later
// After AnimeStudio (MIT), see THIRD_PARTY.md.
#include "core/game/cipher.h"

#include <algorithm>

#include "core/game/cipher_tables.h"

namespace rt_meshtool {
	using namespace cipher_tables;
	using cipher_block = std::array<uint8_t, 16>;
	using round_keys = std::array<uint8_t, 176>;

	static constexpr size_t changed_size = 128;

	static constexpr uint8_t twice(uint8_t value) {
		return static_cast<uint8_t>((value << 1) ^ (value & 0x80 ? 0x1b : 0));
	}

	static constexpr uint8_t product(uint8_t a, uint8_t b) {
		return a && b ? powers[(logarithms[a] + logarithms[b]) % 255] : uint8_t{ 0 };
	}

	static constexpr auto aes_box_back = [] {
		std::array<uint8_t, 256> back{};
		for (size_t i = 0; i < 256; ++i)
			back[aes_box[i]] = static_cast<uint8_t>(i);
		return back;
	}();

	namespace {
		// what the last three rounds make of a byte, for each of the eight pairs of factor and box, and the way back
		struct s_last_rounds {
			std::array<std::array<uint8_t, 256>, 8> m_forward{};
			std::array<std::array<uint8_t, 256>, 8> m_back{};
		};
	}
	static constexpr s_last_rounds last_rounds = [] {
		s_last_rounds rounds;
		for (size_t j = 0; j < 8; ++j)
			for (size_t i = 0; i < 256; ++i) {
				const auto made = static_cast<uint8_t>(last_key[j] ^ boxes[(j % 4) * 256 + product(factors[j], static_cast<uint8_t>(i))]);
				rounds.m_forward[j][i] = made;
				rounds.m_back[j][made] = static_cast<uint8_t>(i);
			}
		return rounds;
	}();

	static void add_key(cipher_block& block, const round_keys& keys, size_t round) {
		for (size_t i = 0; i < 16; ++i)
			block[i] ^= keys[round * 16 + i];
	}

	// aes-128 with the bytes of its state in another order
	static round_keys expand(const container_nonce& nonce) {
		round_keys keys{};
		std::copy(nonce.begin(), nonce.end(), keys.begin());
		uint8_t constant = 1;
		for (size_t at = 16; at < keys.size(); at += 4) {
			std::array<uint8_t, 4> word = { keys[at - 4], keys[at - 3], keys[at - 2], keys[at - 1] };
			if (at % 16 == 0) {
				word = { static_cast<uint8_t>(aes_box[word[1]] ^ constant), aes_box[word[2]], aes_box[word[3]], aes_box[word[0]] };
				constant = twice(constant);
			}
			for (size_t i = 0; i < 4; ++i)
				keys[at + i] = keys[at - 16 + i] ^ word[i];
		}
		return keys;
	}

	static void aes_encrypt(cipher_block& block, const round_keys& keys) {
		add_key(block, keys, 0);
		for (size_t round = 1; round <= 10; ++round) {
			cipher_block next;
			for (size_t i = 0; i < 16; ++i)
				next[i] = aes_box[block[(i + 4 * (i % 4)) % 16]];
			block = next;
			for (size_t column = 0; round < 10 && column < 16; column += 4) {
				const uint8_t* const a = &next[column];
				const uint8_t all = a[0] ^ a[1] ^ a[2] ^ a[3];
				for (size_t j = 0; j < 4; ++j)
					block[column + j] = a[j] ^ all ^ twice(a[j] ^ a[(j + 1) % 4]);
			}
			add_key(block, keys, round);
		}
	}

	static void aes_decrypt(cipher_block& block, const round_keys& keys) {
		add_key(block, keys, 10);
		for (size_t round = 10; round-- > 0;) {
			cipher_block next;
			for (size_t i = 0; i < 16; ++i)
				next[(i + 4 * (i % 4)) % 16] = aes_box_back[block[i]];
			block = next;
			add_key(block, keys, round);
			for (size_t column = 0; round && column < 16; column += 4) {
				const std::array<uint8_t, 4> a = { block[column], block[column + 1], block[column + 2], block[column + 3] };
				const uint8_t all = a[0] ^ a[1] ^ a[2] ^ a[3];
				const uint8_t high = twice(twice(twice(all)));
				for (size_t j = 0; j < 4; ++j)
					block[column + j] = a[j] ^ all ^ high ^ twice(a[j] ^ a[(j + 1) % 4]) ^ twice(twice(a[j] ^ a[(j + 2) % 4]));
			}
		}
	}

	// rc4 with a start of its own. how each byte is joined with the stream depends on the key
	static void change_stream(const cipher_block& key, std::span<uint8_t> data, bool encrypting) {
		auto state = stream_key;
		uint8_t j = 0;
		for (size_t i = 0; i < 256; ++i) {
			j += state[i] + key[i & (i & 1 ? 7 : 6)];
			std::swap(state[i], state[j]);
		}
		uint8_t i = 0;
		j = 0;
		for (uint8_t& each : data) {
			++i;
			j += state[i];
			std::swap(state[i], state[j]);
			const uint8_t stream = state[static_cast<uint8_t>(state[i] + state[j])];
			switch (key[i % 8 + 8] % 3) {
			case 0: each ^= stream; break;
			case 1: each += encrypting ? stream : static_cast<uint8_t>(0 - stream); break;
			default: each += encrypting ? static_cast<uint8_t>(0 - stream) : stream; break;
			}
		}
	}

	static std::span<uint8_t> behind_first_block(std::span<uint8_t> data) {
		return data.subspan(16, (std::min)(data.size(), changed_size) - 16);
	}

	void decrypt(const container_nonce& nonce, std::span<uint8_t> data) {
		if (data.size() < 16)
			return;
		cipher_block block;
		for (size_t i = 0; i < 16; ++i)
			block[i] = data[i] ^ nonce[i];
		aes_encrypt(block, expand(nonce));
		change_stream(block, behind_first_block(data), false);
		for (size_t round = 3; round-- > 0;) {
			cipher_block next;
			for (size_t j = 0; j < 16; ++j)
				next[j] = last_rounds.m_forward[j % 8][block[order[round * 16 + j]]];
			block = next;
		}
		std::copy(block.begin(), block.end(), data.begin());
	}

	void encrypt(const container_nonce& nonce, std::span<uint8_t> data) {
		if (data.size() < 16)
			return;
		cipher_block block;
		std::copy_n(data.begin(), 16, block.begin());
		for (size_t round = 0; round < 3; ++round) {
			cipher_block next;
			for (size_t j = 0; j < 16; ++j)
				next[order[round * 16 + j]] = last_rounds.m_back[j % 8][block[j]];
			block = next;
		}
		change_stream(block, behind_first_block(data), true);
		aes_decrypt(block, expand(nonce));
		for (size_t i = 0; i < 16; ++i)
			data[i] = block[i] ^ nonce[i];
	}
}
