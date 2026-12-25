// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/build/new_texture.h"

#include <algorithm>
#include <numeric>

namespace rt_meshtool {
	static constexpr int32_t largest_side = 16384;

	byte_view s_game_texture::level(uint32_t index) const {
		const auto sizes = bc7_level_sizes(static_cast<uint32_t>(m_object.m_width), static_cast<uint32_t>(m_object.m_height), static_cast<uint32_t>(m_object.m_levels));
		require_data(index < sizes.size(), "a texture has less levels than expected");
		const size_t before = std::accumulate(sizes.begin(), sizes.begin() + index, size_t{ m_object.m_stream_offset });
		return byte_view(m_content.m_files[1].m_data).subspan(before, sizes[index]);
	}

	s_game_texture load_texture(const c_game& game, uint32_t bundle) {
		s_game_texture result;
		result.m_content = game.load(bundle);
		const auto& files = result.m_content.m_files;
		require_data(files.size() == 2, "a texture does not have its pixels in a second file");
		result.m_file = parse_serialized_file(files[0].m_data);
		const auto* const object = result.m_file.first_of(class_id::texture);
		require_data(object, "the bundle of a texture holds none");
		result.m_id = object->m_id;
		result.m_object = parse_texture(object->m_data);

		const auto& texture = result.m_object;
		const bool sides = texture.m_width > 0 && texture.m_height > 0 && texture.m_width <= largest_side && texture.m_height <= largest_side;
		require_data(sides && texture.m_format == texture_format_bc7 && texture.m_pixels.empty(), "a texture of the game is not a BC7 one");
		require_data(texture.m_levels > 0 && static_cast<uint32_t>(texture.m_levels) <= full_level_count(static_cast<uint32_t>(texture.m_width), static_cast<uint32_t>(texture.m_height)), "a texture has too many levels");
		require_data(texture.m_stream_path.substr(texture.m_stream_path.rfind('/') + 1) == files[1].m_name, "a texture names another file for its pixels");
		const auto sizes = bc7_level_sizes(static_cast<uint32_t>(texture.m_width), static_cast<uint32_t>(texture.m_height), static_cast<uint32_t>(texture.m_levels));
		const size_t size = std::accumulate(sizes.begin(), sizes.end(), size_t{ 0 });
		require_data(texture.m_stream_offset <= files[1].m_data.size() && size <= files[1].m_data.size() - texture.m_stream_offset, "a texture is larger than its file");
		return result;
	}

	bool has_same_picture(const s_game_texture& original, const s_texture& texture) {
		const auto first = original.level(0);
		return static_cast<uint32_t>(original.m_object.m_width) == texture.m_width && static_cast<uint32_t>(original.m_object.m_height) == texture.m_height &&
			std::equal(first.begin(), first.end(), texture.m_levels[0].begin(), texture.m_levels[0].end());
	}

	std::vector<s_bundle_file> replace_pixels(const s_game_texture& original, const s_texture& texture) {
		byte_buffer pixels;
		for (const auto& level : texture.m_levels)
			pixels.insert(pixels.end(), level.begin(), level.end());

		auto object = original.m_object;
		object.m_width = static_cast<int32_t>(texture.m_width);
		object.m_height = static_cast<int32_t>(texture.m_height);
		object.m_levels = static_cast<int32_t>(texture.m_levels.size());
		object.m_image_size = static_cast<int32_t>(pixels.size());
		object.m_stream_offset = 0;
		object.m_stream_size = static_cast<uint32_t>(pixels.size());

		auto file = original.m_file;
		file.find(original.m_id)->m_data = build_texture(object);
		auto files = original.m_content.m_files;
		files[0].m_data = build_serialized_file(file);
		files[1].m_data = std::move(pixels);
		return files;
	}
}
