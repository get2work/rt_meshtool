// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <stop_token>
#include <vector>

namespace rt_meshtool {
	using bc7_block = std::array<uint8_t, 16>;
	using rgba_block = std::array<std::array<uint8_t, 4>, 16>; // row by row

	// BC1 to BC5 or BC7 UNORM, tightly packed from the preview level down to 1 x 1
	struct s_bc_chain {
		uint32_t m_format = 0, m_width = 0, m_height = 0;
		std::vector<uint8_t> m_blocks;
	};

	bool valid_bc_chain(const s_bc_chain& chain) noexcept;
	bool valid_preview_detail(const s_bc_chain& chain) noexcept;

	// 8 bits for each channel, row by row from the top
	struct s_image {
		uint32_t m_width = 0;
		uint32_t m_height = 0;
		std::vector<std::array<uint8_t, 4>> m_pixels;
		std::shared_ptr<const s_bc_chain> m_bc; // reset before changing pixels or sides
		std::shared_ptr<const s_bc_chain> m_detail; // independent diffuse mips from the same source, for live and saved v3 previews
	};

	// all eight modes. a reserved block decodes to zeros, as graphics cards do
	rgba_block decode_bc7(const bc7_block& block) noexcept;

	// modes 1, 3, 5, 6 and 7, the same bytes on every pc
	bc7_block encode_bc7(const rgba_block& pixels) noexcept;

	constexpr uint64_t bc7_size(uint32_t width, uint32_t height) noexcept {
		return (uint64_t{ width } + 3) / 4 * ((uint64_t{ height } + 3) / 4) * 16;
	}

	/*
	* @param blocks - bc7_size(width, height) bytes, else the result is empty.
	* @brief Uses several threads.
	*/
	s_image decode_bc7(std::span<const uint8_t> blocks, uint32_t width, uint32_t height);

	/*
	* @param threads - 0: one for each processor. Their number does not change the bytes.
	* @brief A side that is no multiple of 4 is continued with its last pixel.
	* @return Empty after a cancel.
	*/
	std::vector<uint8_t> encode_bc7(const s_image& image, std::stop_token cancel = {}, uint32_t threads = 0);
}
