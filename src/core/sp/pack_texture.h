// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include "core/image/bc7.h"
#include "core/sp/cooked_package.h"
#include "core/unity/bytes.h"

// from the pictures of a glTF material to the game's textures, and the packages for them
namespace rt_meshtool::sp {
	using texture_levels = std::vector<s_image>; // from the largest down to 1 x 1

	uint32_t texture_side(uint32_t side); // what a side of a picture becomes: the nearest power of two, 128 to 2048

	texture_levels color_levels(const s_source_material& material); // srgb, alpha: what the game cuts away
	std::optional<texture_levels> normal_levels(const s_source_material& material); // green runs down, unlike in glTF. nothing: no normal map

	struct s_mask_levels {
		texture_levels m_levels; // red metal, green roughness, blue occlusion, alpha glow
		std::optional<std::array<float, 3>> m_glow; // the colour where the glow is full. nothing: it does not glow
	};

	s_mask_levels mask_levels(const s_source_material& material, bool skin); // skin has no metal and no glow
	std::optional<std::array<float, 3>> glow_color(const s_source_material& material, bool skin); // s_mask_levels::m_glow alone

	/*
	* @param sample - a texture package of the game with the settings that the new one should have, BC7 or BC5.
	* @param package - the new name, like "/Game/Folder/Name".
	* @return Levels above 64 pixels are in m_bulk, which the game streams. Nothing after a cancel.
	*/
	std::optional<s_cooked_package> make_texture(byte_view sample, const std::string& package, const texture_levels& levels, std::stop_token cancel);
}
