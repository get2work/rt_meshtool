// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/image/bc7.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <utility>

#include "core/image/bc7_tables.h"
#include "core/image/parallel.h"

namespace rt_meshtool {
	namespace {
		struct s_mode {
			uint32_t m_subsets;
			uint32_t m_partition_bits;
			uint32_t m_rotation_bits;
			uint32_t m_selector_bits;
			uint32_t m_color_bits;
			uint32_t m_alpha_bits;
			uint32_t m_end_bits;    // low bits, one for each end
			uint32_t m_shared_bits; // low bits, one for each subset
			uint32_t m_index_bits;
			uint32_t m_second_bits; // of the second index of each pixel
		};
		constexpr std::array<s_mode, 8> modes = { {
			{ 3, 4, 0, 0, 4, 0, 1, 0, 3, 0 },
			{ 2, 6, 0, 0, 6, 0, 0, 1, 3, 0 },
			{ 3, 6, 0, 0, 5, 0, 0, 0, 2, 0 },
			{ 2, 6, 0, 0, 7, 0, 1, 0, 2, 0 },
			{ 1, 0, 2, 1, 5, 6, 0, 0, 2, 3 },
			{ 1, 0, 2, 0, 7, 8, 0, 0, 2, 2 },
			{ 1, 0, 0, 0, 7, 7, 1, 0, 4, 0 },
			{ 2, 6, 0, 0, 5, 5, 1, 0, 2, 0 },
		} };

		class c_bits {
		public:
			explicit c_bits(const bc7_block& block) {
				std::memcpy(m_words, block.data(), sizeof(m_words));
			}

			uint32_t take(uint32_t count) {
				if (!count)
					return 0;
				const uint32_t word = m_at / 64, shift = m_at % 64;
				uint64_t value = m_words[word] >> shift;
				if (shift + count > 64)
					value |= m_words[1] << (64 - shift);
				m_at += count;
				return static_cast<uint32_t>(value & ((uint64_t{ 1 } << count) - 1));
			}

		private:
			uint64_t m_words[2]{};
			uint32_t m_at = 0;
		};

		int weight(uint32_t index, uint32_t bits) {
			return bits == 2 ? bc7_tables::weights_2[index] : bits == 3 ? bc7_tables::weights_3[index] : bc7_tables::weights_4[index];
		}

		uint32_t subset_of(const s_mode& mode, uint32_t partition, uint32_t pixel) {
			return mode.m_subsets == 1 ? 0u : mode.m_subsets == 2 ? bc7_tables::two_subsets[partition] >> pixel & 1u : bc7_tables::three_subsets[partition] >> (2 * pixel) & 3u;
		}

		bool is_anchor(const s_mode& mode, uint32_t partition, uint32_t pixel) {
			if (!pixel || mode.m_subsets == 1)
				return !pixel;
			if (mode.m_subsets == 2)
				return pixel == bc7_tables::second_of_two[partition];
			return pixel == bc7_tables::second_of_three[partition] || pixel == bc7_tables::third_of_three[partition];
		}
	}

	rgba_block decode_bc7(const bc7_block& block) noexcept {
		rgba_block pixels{};
		const int number = std::countr_zero(block[0]);
		if (number > 7)
			return pixels;
		const s_mode& mode = modes[static_cast<size_t>(number)];
		c_bits bits(block);
		bits.take(static_cast<uint32_t>(number) + 1);
		const uint32_t partition = bits.take(mode.m_partition_bits);
		const uint32_t rotation = bits.take(mode.m_rotation_bits);
		const bool swapped = bits.take(mode.m_selector_bits) != 0;

		uint32_t ends[6][4]{};
		const uint32_t end_count = mode.m_subsets * 2;
		for (uint32_t channel = 0; channel < 4; ++channel)
			for (uint32_t end = 0; end < end_count; ++end)
				ends[end][channel] = bits.take(channel < 3 ? mode.m_color_bits : mode.m_alpha_bits);

		uint32_t low[6]{};
		for (uint32_t end = 0; end < end_count; ++end)
			low[end] = mode.m_shared_bits ? (end % 2 ? low[end - 1] : bits.take(1)) : bits.take(mode.m_end_bits);
		const uint32_t low_bits = mode.m_shared_bits | mode.m_end_bits;
		for (uint32_t end = 0; end < end_count; ++end)
			for (uint32_t channel = 0; channel < 4; ++channel) {
				uint32_t have = channel < 3 ? mode.m_color_bits : mode.m_alpha_bits;
				if (!have) {
					ends[end][channel] = 255;
					continue;
				}
				uint32_t value = ends[end][channel] << low_bits | low[end];
				have += low_bits;
				value <<= 8 - have;
				ends[end][channel] = value | value >> have;
			}

		uint32_t first[16], second[16];
		for (uint32_t i = 0; i < 16; ++i)
			first[i] = bits.take(mode.m_index_bits - (is_anchor(mode, partition, i) ? 1 : 0));
		for (uint32_t i = 0; i < 16; ++i)
			second[i] = mode.m_second_bits ? bits.take(mode.m_second_bits - (i ? 0 : 1)) : first[i];

		uint32_t color_bits = mode.m_index_bits, alpha_bits = mode.m_second_bits ? mode.m_second_bits : mode.m_index_bits;
		if (swapped)
			std::swap(color_bits, alpha_bits);
		for (uint32_t i = 0; i < 16; ++i) {
			const uint32_t subset = subset_of(mode, partition, i);
			const int color = weight(swapped ? second[i] : first[i], color_bits), alpha = weight(swapped ? first[i] : second[i], alpha_bits);
			for (uint32_t channel = 0; channel < 4; ++channel) {
				const int part = channel < 3 ? color : alpha;
				pixels[i][channel] = static_cast<uint8_t>(((64 - part) * static_cast<int>(ends[2 * subset][channel]) + part * static_cast<int>(ends[2 * subset + 1][channel]) + 32) >> 6);
			}
			if (rotation)
				std::swap(pixels[i][rotation - 1], pixels[i][3]);
		}
		return pixels;
	}

	s_image decode_bc7(std::span<const uint8_t> blocks, uint32_t width, uint32_t height) {
		s_image image;
		if (!width || !height || blocks.size() != bc7_size(width, height))
			return image;
		image.m_width = width;
		image.m_height = height;
		image.m_pixels.resize(size_t{ width } * height);
		const size_t across = (size_t{ width } + 3) / 4, down = (size_t{ height } + 3) / 4;
		in_parallel(down, 0, {}, [&](size_t row) {
			bc7_block block;
			for (size_t column = 0; column < across; ++column) {
				std::memcpy(block.data(), blocks.data() + (row * across + column) * 16, 16);
				const auto pixels = decode_bc7(block);
				const size_t inside = (std::min)(size_t{ 4 }, width - column * 4);
				for (size_t y = 0; y < 4 && row * 4 + y < height; ++y)
					std::copy_n(pixels.begin() + static_cast<ptrdiff_t>(y * 4), inside, image.m_pixels.begin() + static_cast<ptrdiff_t>((row * 4 + y) * width + column * 4));
			}
		});
		return image;
	}
}
