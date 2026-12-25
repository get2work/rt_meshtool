// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "core/unity/bytes.h"

namespace rt_meshtool {
	inline constexpr int32_t texture_format_bc7 = 25;

	// every field of the object, in the order of the file
	struct s_texture_object {
		std::string m_name;
		int32_t m_fallback_format = 0;
		int32_t m_downscale_fallback = 0;
		int32_t m_width = 0;
		int32_t m_height = 0;
		int32_t m_image_size = 0; // bytes of all levels
		int32_t m_format = 0;
		int32_t m_levels = 0;
		uint8_t m_readable = 0;
		uint8_t m_gnf = 0;
		uint8_t m_flag2 = 0;
		uint8_t m_flag3 = 0;
		int32_t m_group = 0;
		int32_t m_images = 0;
		int32_t m_dimension = 0;
		int32_t m_filter = 0;
		int32_t m_aniso = 0;
		float m_level_bias = 0.f;
		int32_t m_wrap_u = 0;
		int32_t m_wrap_v = 0;
		int32_t m_wrap_w = 0;
		int32_t m_lightmap_format = 0;
		int32_t m_color_space = 0; // 1: srgb, 0: linear
		byte_buffer m_pixels;            // empty: they are in the bundle's second file
		uint32_t m_level_offset = 0;
		uint32_t m_stream_offset = 0;
		uint32_t m_stream_size = 0;
		std::string m_stream_path;
	};

	/*
	* @brief Refuses an object that build_texture would not give back byte for byte. The numbers themselves are not checked.
	*/
	s_texture_object parse_texture(byte_view object);
	byte_buffer build_texture(const s_texture_object& texture);

	uint32_t full_level_count(uint32_t width, uint32_t height); // down to 1 x 1

	/*
	* @brief For sides up to 16384 and full_level_count levels at most, throws std::invalid_argument for others.
	* @return Bytes of each level, largest first.
	*/
	std::vector<size_t> bc7_level_sizes(uint32_t width, uint32_t height, uint32_t levels);
}
