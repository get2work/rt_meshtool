// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "core/convert.h"
#include "core/image/texture.h"
#include "core/mod/mod.h"

// two sub-meshes that share one texture in the game but have two in the mod: the small one moves into unused rows of the big one
namespace rt_meshtool {
	// one rectangle that moves, in pixels, all multiples of 4
	struct s_band {
		uint32_t m_x = 0, m_y = 0, m_width = 0, m_height = 0;
		uint32_t m_to_x = 0, m_to_y = 0;

		bool operator==(const s_band&) const = default;
	};

	// the textures of one sub-mesh, only the first level of each is needed
	struct s_part_textures {
		s_texture m_diffuse;
		s_texture m_light_map;
	};

	struct s_shared_textures {
		s_part_textures m_textures; // with one level each, see complete_levels
		uint32_t m_into = 0;        // the sub-mesh whose textures were kept
		uint32_t m_moved = 0;
		std::vector<s_band> m_bands;
	};

	/*
	* @param sides - of the square pictures of the two.
	* @param sets - for each of the two a bit for each set of texture coordinates that the game reads.
	* @return If share_textures can put the one below the other, without a look at the pictures. For everything else there is pack.
	*/
	bool can_share_textures(const s_drawn_mesh& mesh, std::array<uint32_t, 2> sub_meshes, std::array<uint32_t, 2> sides, std::array<uint32_t, 2> sets);

	/*
	* @param mesh - the texture coordinates of the moved sub-mesh are changed, only after everything else went well.
	* @param sub_meshes - two of mesh, both drawn.
	* @param textures - for each of the two.
	* @brief Whole blocks are copied, no pixel is encoded again.
	* @return Nothing if there is no room or the pictures repeat, with the reason in problem.
	*/
	std::optional<s_shared_textures> share_textures(s_drawn_mesh& mesh, std::array<uint32_t, 2> sub_meshes, const std::array<s_part_textures, 2>& textures, s_problem& problem);
}
