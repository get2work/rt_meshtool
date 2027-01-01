// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "core/image/bc7.h"

namespace rt_meshtool {
	inline constexpr uint32_t card_side = 512;

	// how a part lets light through. a part without one is drawn closed, whatever the alpha of its picture is
	struct s_surface {
		enum class blend : uint8_t {
			closed,
			cutout,     // not drawn where alpha is below m_cutoff
			sheer,      // as much as alpha says
			multiplied, // darkens what is behind it, on the figure only
			added       // brightens it
		};

		blend m_blend = blend::closed;
		float m_cutoff = 0.f;
		float m_opacity = 1.f;           // sheer and added: with the alpha of the picture
		bool m_one_sided = false;        // not drawn from behind: counterclockwise corners are in front
		float m_gain = 1.f;              // brighter than its picture
		bool m_unlit = false;            // as bright as its picture from every side
		const s_image* m_normal = nullptr; // red goes with u, green with v, so it runs down. null: smooth
	};

	// something to draw, all in one space: x to the figure's left, y up, z to the front, in metres
	struct s_card_part {
		std::span<const std::array<float, 3>> m_positions;
		std::span<const std::array<float, 3>> m_normals; // one for each position, or empty
		std::span<const std::array<float, 2>> m_uvs;     // one for each position, or empty
		std::span<const uint32_t> m_indices;             // a triangle with an index beyond m_positions is left out
		const s_image* m_picture = nullptr;              // the diffuse texture, a small level is enough. null: plain grey
		const s_surface* m_surface = nullptr;            // null: closed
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
