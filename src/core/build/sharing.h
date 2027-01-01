// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

#include "core/build/prefab.h"
#include "core/image/packing.h"
#include "core/mod/mod.h"

// parts that the game draws with one texture, but for which the mod brings different pictures. the same answers for the converter and the preview
namespace rt_meshtool {
	inline constexpr uint32_t largest_texture = 2048; // a larger one costs much memory in the game and is hardly ever seen that close
	inline constexpr std::array carried_textures{ texture_kind::diffuse, texture_kind::light_map, texture_kind::normal_map };

	using picture_numbers = std::array<size_t, carried_textures.size()>; // one number for each different picture. 0: the game's own

	std::optional<uint32_t> texture_of(const s_material& material, texture_kind kind);
	uint32_t read_uv_sets(const s_material& material); // as s_pack_part::m_sets

	struct s_sharing_part {
		size_t m_mesh = 0;
		uint32_t m_sub_mesh = 0;
		const s_material* m_material = nullptr;
		picture_numbers m_pictures{};
	};

	/*
	* @return Indices of parts that hang together through textures of the game, in the order of the parts.
	*/
	std::vector<std::vector<size_t>> sharing_groups(std::span<const s_sharing_part> parts);

	bool want_different_pictures(std::span<const s_sharing_part> parts, std::span<const size_t> group);

	/*
	* @param replaced - what the mod brings itself.
	* @return The texture coordinates of everything else that is drawn with one of these textures, three for each triangle.
	*/
	std::vector<std::array<float, 2>> fixed_corners(const c_game& game, const s_prefab& prefab, std::span<const s_renderer* const> replaced, const std::set<uint32_t>& textures);

	struct s_shared_layout {
		struct s_source {
			std::array<std::optional<uint32_t>, carried_textures.size()> m_textures; // of the game
			picture_numbers m_pictures{};

			bool operator==(const s_source&) const = default;
		};
		struct s_texture_plan {
			uint32_t m_bundle = 0;
			size_t m_kind = 0;    // in carried_textures
			uint32_t m_shift = 0; // for packed_texture
		};
		std::vector<s_source> m_sources;
		std::vector<s_texture_plan> m_textures; // all of them have to be written
		std::vector<s_pack_part> m_parts;
		s_packing m_packing;
		bool m_fixed = false;
		std::vector<s_problem> m_notes;
	};

	/*
	* @param native - optional authored BC7 chains in the same order as pictures.
	* @brief Adds one full-density level above the legacy atlas if the layout and budget allow it. Leaves UVs and the lower levels unchanged.
	*/
	std::optional<s_texture> packed_replacement(const s_packing& packing, std::span<const s_texture* const> pictures, std::span<const s_texture* const> native,
		uint32_t shift, size_t& budget, std::stop_token cancel);

	using picture_size = std::function<s_pack_source(uint32_t bundle, size_t picture)>;

	s_pack_source limited_size(uint32_t width, uint32_t height); // halved until no side is larger than largest_texture

	/*
	* @param meshes - m_mesh of the parts counts in them. Not changed, see apply_packing.
	* @param fixed - from fixed_corners. Its pictures are the game's, or those in whole_pictures.
	* @param whole_pictures - textures that the mod replaces for everything that uses them, like the face's.
	* @param problem - why there is no result. Untouched after a cancel.
	*/
	std::optional<s_shared_layout> lay_out(std::span<const s_sharing_part> parts, std::span<const size_t> group, std::span<const s_drawn_mesh* const> meshes, std::vector<std::array<float, 2>> fixed,
		const std::map<uint32_t, size_t>& whole_pictures, const picture_size& size_of, std::stop_token cancel, s_problem& problem);
}
