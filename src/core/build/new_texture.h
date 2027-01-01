// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <vector>

#include "core/game/game.h"
#include "core/image/texture.h"
#include "core/unity/texture.h"

namespace rt_meshtool {
	// a texture of the game with the bundle it lies in
	struct s_game_texture {
		s_bundle m_content;
		s_serialized_file m_file;
		int64_t m_id = 0;
		s_texture_object m_object;

		bool srgb() const { return m_object.m_color_space == 1; }
		byte_view level(uint32_t index) const; // the stored blocks
	};

	/*
	* @brief Throws c_data_error for a texture that is not BC7 or has its pixels in another place than those of the characters.
	*/
	s_game_texture load_texture(const c_game& game, uint32_t bundle);

	s_image game_texture_picture(const s_game_texture& texture, uint32_t most_side); // from load_texture, for the preview

	size_t matching_picture(std::span<const s_texture> pictures, const s_texture& texture); // one-based, zero if new
	// Only direct replacements may keep non-power-of-two levels. Packing passes no budget or pictures.
	std::optional<s_texture> read_replacement(byte_view file, std::string_view name, bool srgb, size_t budget, size_t& retained, s_problem& problem, std::stop_token cancel, std::span<const s_texture> pictures = {});
	s_image direct_texture_picture(std::shared_ptr<const s_bc_chain> detail);

	bool has_same_picture(const s_game_texture& original, const s_texture& texture); // size and first level

	/*
	* @param texture - with all levels.
	* @return The files of the bundle with other pixels, ready for pack_bundle.
	*/
	std::vector<s_bundle_file> replace_pixels(const s_game_texture& original, const s_texture& texture);
}
