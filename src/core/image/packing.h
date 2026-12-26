// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <stop_token>
#include <vector>

#include "core/image/texture.h"
#include "core/mod/mod.h"

// any number of parts that share one texture in the game but have their own in the mod: what they use of theirs goes into one picture
namespace rt_meshtool {
	/*
	* 4096 x 2048 is what two parts with 2048 x 2048 each need, and with all levels it takes the 11 MB that their two textures would take.
	* The game has textures that are twice as wide as high, and some that are 4096 wide.
	*/
	inline constexpr uint32_t largest_shared_side = 4096, largest_shared_pixels = 4096 * 2048;

	// textures that lie over each other: diffuse, light map and normal map of one part count as one, with the largest size of them
	struct s_pack_source {
		uint32_t m_width = 0; // both a power of two and a multiple of the unit
		uint32_t m_height = 0;

		bool operator==(const s_pack_source&) const = default;
	};

	struct s_pack_part {
		size_t m_mesh = 0;
		uint32_t m_sub_mesh = 0;
		size_t m_source = 0;
		uint32_t m_sets = 1; // a bit for each set of texture coordinates that the game reads for it
	};

	// what the game draws with the same texture and nobody can change: its picture fills the new one, whatever the size
	struct s_pack_fixed {
		uint32_t m_width = 0;
		uint32_t m_height = 0;
		std::vector<std::array<float, 2>> m_corners; // three for each triangle
	};

	struct s_packing {
		static constexpr uint32_t nothing = ~0u;
		struct s_cell {
			uint32_t m_source = nothing; // the number of sources: the fixed picture
			uint32_t m_x = 0, m_y = 0;   // in it, in units
		};
		struct s_shift {
			int64_t m_x = 0, m_y = 0; // pixels

			auto operator<=>(const s_shift&) const = default;
		};

		uint32_t m_width = 0, m_height = 0;
		uint32_t m_unit = 0;                         // pixels of a cell along each side
		std::vector<s_pack_source> m_sources;        // smaller than before: that one has to be scaled
		std::vector<s_cell> m_cells;                 // row by row
		std::vector<std::vector<s_shift>> m_shifts;  // for each part: for each triangle one for each set, what is added after the source's size was multiplied
	};

	enum class pack_failure : uint8_t { none, repeats, no_room, too_many_pieces };

	/*
	* @param fixed - can be null. Then the largest source stays where it is, if everything fits without scaling.
	* @param unit - 4 for each time that a texture is only half as large as its source: a cell has to be whole blocks in all of them.
	* @param failed - why there is no result, untouched after a cancel. repeats: refused_source is drawn so often side by side that it cannot be held.
	* too_many_pieces: finding a place for each would take too long.
	* @brief Finds the smallest picture that holds all that is used, and scales sources down only if the largest one does not. Looks at no pixel.
	*/
	std::optional<s_packing> pack(std::span<const s_drawn_mesh* const> meshes, std::span<const s_pack_part> parts, std::span<const s_pack_source> sources,
		const s_pack_fixed* fixed, uint32_t unit, std::stop_token cancel, pack_failure& failed, size_t& refused_source);

	/*
	* @brief Moves the texture coordinates. A vertex that is needed at two places becomes two, the new ones come after all others.
	* A set that the game does not read moves along where it is a copy of the first, and else stays.
	*/
	void apply_packing(const s_packing& packing, std::span<s_drawn_mesh* const> meshes, std::span<const s_pack_part> parts);

	/*
	* @param pictures - one for each source, then the fixed one. Null: that one has no part in this texture.
	* @param shift - how often the texture is halved against the packing.
	* @brief Whole blocks are copied, only what has another size than it should is encoded again. What nothing uses is filled with its neighbours.
	* @return A texture with one level, nothing after a cancel.
	*/
	std::optional<s_texture> packed_texture(const s_packing& packing, std::span<const s_texture* const> pictures, uint32_t shift, std::stop_token cancel);
}
