// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "core/image/bc7.h"

namespace rt_meshtool {
	inline constexpr uint32_t card_side = 512;

	// something to draw, all in one space: x to the figure's left, y up, z to the front, in metres
	struct s_card_part {
		std::span<const std::array<float, 3>> m_positions;
		std::span<const std::array<float, 3>> m_normals; // one for each position, or empty
		std::span<const std::array<float, 2>> m_uvs;     // one for each position, or empty
		std::span<const uint32_t> m_indices;             // a triangle with an index beyond m_positions is left out
		const s_image* m_picture = nullptr;              // the diffuse texture, a small level is enough. null: plain grey
	};

	/*
	* @brief The whole figure from the front in soft light on a transparent background. The same parts give the same pixels on every pc.
	* @param side - pixels, up to 4096.
	* @return side x side. All transparent if there is nothing to draw.
	*/
	s_image draw_card(std::span<const s_card_part> parts, uint32_t side = card_side);

	/*
	* @brief The same figure turned around its upright axis. Yaw and pitch are degrees, pitch is clamped to 60 either way.
	* The framing stays the same while only the yaw changes. Not for the byte comparisons: the turned path uses sine and cosine.
	*/
	s_image draw_card(std::span<const s_card_part> parts, uint32_t side, float yaw, float pitch);

	std::vector<uint8_t> write_png(const s_image& image); // the same bytes on every pc
}
