// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "core/build/prefab.h"
#include "core/image/bc7.h"
#include "core/image/card.h"
#include "core/mod/mod.h"

// the picture of a model in the list and in the preview, from the game's meshes and the mod's
namespace rt_meshtool {
	struct s_figure_shape {
		std::vector<std::array<float, 3>> m_positions, m_normals; // turned the way draw_card wants them
		std::vector<std::array<float, 2>> m_uvs;
		struct s_piece {
			std::vector<uint32_t> m_indices;
			uint32_t m_bundle = 0;               // of the game's diffuse texture, 0: none
			const s_image* m_picture = nullptr;  // set before drawing. null: grey
			std::optional<s_surface> m_surface;  // nothing: closed
			std::optional<uint32_t> m_normal_bundle; // live preview only
		};
		std::vector<s_piece> m_pieces;
		std::vector<std::array<float, 4>> m_arms; // preview only: shoulder x, y, weight, radians from outward horizontal
	};

	/*
	* @param hidden - one bit per original sub-mesh slot, before leaving out missing textures.
	* @return Nothing if the mesh cannot be read or has no visible pieces.
	*/
	std::optional<s_figure_shape> game_shape(const c_game& game, const s_prefab& prefab, const s_renderer& renderer, uint32_t hidden = 0);
	s_figure_shape mod_shape(const s_drawn_mesh& drawn, std::span<const s_material> materials); // one material for each sub-mesh

	s_image draw_shapes(std::span<const s_figure_shape* const> shapes, uint32_t side);
	s_image draw_shapes(std::span<const s_figure_shape* const> shapes, uint32_t side, float yaw, float pitch); // degrees, as draw_card
}
