// SPDX-License-Identifier: GPL-3.0-or-later
// The order of the fields follows AnimeStudio (MIT), see THIRD_PARTY.md.
#include "core/unity/texture.h"

#include <algorithm>
#include <bit>

#include "core/unity/object_fields.h"

namespace rt_meshtool {
	using namespace object_fields;

	// calls for each field between the name and the pixels, in the order of the file
	template <typename type, typename function> static void each_number(type& texture, const function& use) {
		use(texture.m_fallback_format);
		use(texture.m_downscale_fallback);
		use(texture.m_width);
		use(texture.m_height);
		use(texture.m_image_size);
		use(texture.m_format);
		use(texture.m_levels);
		use(texture.m_readable);
		use(texture.m_gnf);
		use(texture.m_flag2);
		use(texture.m_flag3);
		use(texture.m_group);
		use(texture.m_images);
		use(texture.m_dimension);
		use(texture.m_filter);
		use(texture.m_aniso);
		use(texture.m_level_bias);
		use(texture.m_wrap_u);
		use(texture.m_wrap_v);
		use(texture.m_wrap_w);
		use(texture.m_lightmap_format);
		use(texture.m_color_space);
	}

	s_texture_object parse_texture(byte_view object) {
		c_reader in(object);
		s_texture_object texture;
		texture.m_name = read_text(in);
		each_number(texture, [&](auto& field) { field = in.read<std::remove_reference_t<decltype(field)>>(); });
		texture.m_pixels = read_blob(in);
		texture.m_level_offset = in.read<uint32_t>();
		texture.m_stream_offset = in.read<uint32_t>();
		texture.m_stream_size = in.read<uint32_t>();
		texture.m_stream_path = read_text(in);
		require_data(in.left() == 0, "a texture goes on behind its last field");
		return texture;
	}

	byte_buffer build_texture(const s_texture_object& texture) {
		c_writer out;
		write_text(out, texture.m_name);
		each_number(texture, [&](const auto& field) { out.write(field); });
		write_blob(out, texture.m_pixels);
		out.write(texture.m_level_offset);
		out.write(texture.m_stream_offset);
		out.write(texture.m_stream_size);
		write_text(out, texture.m_stream_path);
		return out.take();
	}

	uint32_t full_level_count(uint32_t width, uint32_t height) {
		return static_cast<uint32_t>(std::bit_width((std::max)(width, height)));
	}

	std::vector<size_t> bc7_level_sizes(uint32_t width, uint32_t height, uint32_t levels) {
		static constexpr uint32_t largest = 16384;
		if (!width || !height || width > largest || height > largest || levels > full_level_count(width, height))
			throw std::invalid_argument("bc7_level_sizes");
		const auto blocks = [](uint32_t side) { return size_t{ (std::max)(side, 1u) + 3 } / 4; };
		std::vector<size_t> sizes;
		for (uint32_t i = 0; i < levels; ++i)
			sizes.push_back(blocks(width >> i) * blocks(height >> i) * 16);
		return sizes;
	}
}
