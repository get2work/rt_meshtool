// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/build/new_texture.h"

#include <algorithm>
#include <numeric>

#include "core/build/sharing.h"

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

	s_image game_texture_picture(const s_game_texture& texture, uint32_t most_side) {
		const auto& object = texture.m_object;
		auto width = static_cast<uint32_t>(object.m_width), height = static_cast<uint32_t>(object.m_height);
		const auto levels = static_cast<uint32_t>(object.m_levels);
		const auto sizes = bc7_level_sizes(width, height, levels);
		require_data(levels && object.m_format == texture_format_bc7 && texture.m_content.m_files.size() == 2, "expected a BC7 texture");
		uint32_t level = 0;
		while (level + 1 < levels && (std::max)(width, height) > most_side) {
			width = (std::max)(width / 2, 1u);
			height = (std::max)(height / 2, 1u);
			++level;
		}
		const size_t skipped = std::accumulate(sizes.begin(), sizes.begin() + level, size_t{ 0 });
		const size_t tail = std::accumulate(sizes.begin() + level, sizes.end(), size_t{ 0 });
		c_reader stream(texture.m_content.m_files[1].m_data, object.m_stream_offset + skipped);
		const auto blocks = stream.view(tail);
		auto picture = decode_bc7(blocks.first(sizes[level]), width, height);
		// bytes after the declared stream can belong to another texture
		if (levels - level == full_level_count(width, height) && skipped + tail == object.m_stream_size && object.m_image_size == static_cast<int32_t>(object.m_stream_size))
			picture.m_bc = make_bc_chain(7, picture, blocks);
		return picture;
	}

	size_t matching_picture(std::span<const s_texture> pictures, const s_texture& texture) {
		for (size_t i = 0; i < pictures.size(); ++i) {
			const auto& each = pictures[i];
			if (each.m_srgb == texture.m_srgb && each.m_width == texture.m_width && each.m_height == texture.m_height && each.m_levels == texture.m_levels)
				return i + 1;
		}
		return 0;
	}

	std::optional<s_texture> read_replacement(byte_view file, std::string_view name, bool srgb, size_t budget, size_t& retained, s_problem& problem, std::stop_token cancel, std::span<const s_texture> pictures) {
		retained = 0;
		if (cancel.stop_requested())
			return std::nullopt;
		if (budget || !pictures.empty()) {
			auto native = read_native_bc7(file, srgb);
			if (native && (std::max)(native->m_width, native->m_height) > 512) {
				size_t bytes = 0;
				for (const auto& level : native->m_levels)
					bytes += level.size();
				if (bytes > budget && matching_picture(pictures, *native))
					return native; // the cached chain was already charged
				if (bytes <= budget) {
					retained = bytes;
					return native;
				}
			}
		}
		return read_dds(file, name, srgb, problem, false, cancel, largest_texture);
	}

	s_image direct_texture_picture(std::shared_ptr<const s_bc_chain> detail) {
		if (!detail || detail->m_format != 7 || !valid_preview_detail(*detail))
			return {};
		auto width = detail->m_width, height = detail->m_height;
		byte_view blocks(detail->m_blocks);
		while ((std::max)(width, height) > 512) {
			blocks = blocks.subspan(static_cast<size_t>(bc7_size(width, height)));
			width = (std::max)(width / 2, 1u);
			height = (std::max)(height / 2, 1u);
		}
		auto picture = decode_bc7(blocks.first(static_cast<size_t>(bc7_size(width, height))), width, height);
		picture.m_detail = std::move(detail);
		return picture;
	}

	bool has_same_picture(const s_game_texture& original, const s_texture& texture) {
		const auto first = original.level(0);
		return static_cast<uint32_t>(original.m_object.m_width) == texture.m_width && static_cast<uint32_t>(original.m_object.m_height) == texture.m_height &&
			std::equal(first.begin(), first.end(), texture.m_levels[0].begin(), texture.m_levels[0].end());
	}

	std::vector<s_bundle_file> replace_pixels(const s_game_texture& original, const s_texture& texture) {
		byte_buffer pixels;
		size_t bytes = 0;
		for (const auto& level : texture.m_levels)
			bytes += level.size();
		pixels.reserve(bytes);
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
		std::vector<s_bundle_file> files;
		for (const auto& each : original.m_content.m_files)
			files.push_back({ each.m_name, {}, each.m_serialized });
		files[0].m_data = build_serialized_file(file);
		files[1].m_data = std::move(pixels);
		return files;
	}
}
