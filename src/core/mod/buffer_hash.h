// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

// header only, so that the part that reads the game can use it without linking the part that reads mods
namespace rt_meshtool {
	namespace detail {
		constexpr std::array<uint32_t, 256> make_crc32c_table() {
			std::array<uint32_t, 256> table{};
			for (uint32_t i = 0; i < 256; ++i) {
				uint32_t value = i;
				for (int bit = 0; bit < 8; ++bit)
					value = value >> 1 ^ (value & 1 ? 0x82f63b78u : 0u);
				table[i] = value;
			}
			return table;
		}
		inline constexpr auto crc32c_table = make_crc32c_table();
	}

	/*
	* @param crc - the result for the bytes before these, to continue it.
	* @brief CRC-32C (Castagnoli).
	*/
	inline uint32_t crc32c(std::span<const uint8_t> bytes, uint32_t crc = 0) noexcept {
		crc = ~crc;
		for (const uint8_t each : bytes)
			crc = detail::crc32c_table[(crc ^ each) & 0xff] ^ crc >> 8;
		return ~crc;
	}

	/*
	* @param bytes - content of a vertex buffer, less than 4 GB.
	* @brief The hash by which an ini names a buffer of the game: its bytes, then its description (size, usage 0, bind flags 1, three zeros).
	*/
	inline uint32_t buffer_hash(std::span<const uint8_t> bytes) noexcept {
		std::array<uint8_t, 24> description{};
		for (size_t i = 0; i < 4; ++i)
			description[i] = static_cast<uint8_t>(bytes.size() >> (8 * i));
		description[8] = 1;
		return crc32c(description, crc32c(bytes));
	}
}
