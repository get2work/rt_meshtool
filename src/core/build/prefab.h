// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/game/game.h"
#include "core/unity/serialized_file.h"

// what a character of the game is put together from. nothing here is known by a number, everything is followed from the prefab
namespace rt_meshtool {
	struct s_reference {
		int32_t m_file = 0; // from 1: in s_serialized_file::m_externals. 0: the same file
		int64_t m_id = 0;

		bool operator==(const s_reference&) const = default;
	};

	struct s_arm_rig {
		std::array<uint16_t, 2> m_shoulders{}, m_elbows{}, m_wrists{}; // indices in the renderer's bone list
		std::vector<uint8_t> m_sides; // one per bone: 0 for the body, 1 or 2 for an arm. empty: unsupported
		bool m_partial = false; // the palette reaches Body's arms but omits joints
		std::optional<std::array<std::array<float, 4>, 2>> m_body_rest;
	};

	// something that is drawn with a skeleton
	struct s_renderer {
		std::string m_name; // of its object, like "Body"
		s_reference m_mesh;
		std::vector<s_reference> m_materials; // one for each sub-mesh
		bool m_shown = false;                 // false: it waits for an effect or a skill
		s_arm_rig m_arm_rig;
	};

	struct s_prefab {
		uint32_t m_bundle = 0;
		s_serialized_file m_file;
		std::vector<std::optional<uint32_t>> m_externals; // the bundle of each external file. nothing: not among the dependencies
		std::vector<s_renderer> m_renderers;              // no name twice

		std::optional<uint32_t> bundle_of(const s_reference& reference) const;
		const s_renderer* find(std::string_view name) const; // nullptr: there is none
	};

	std::vector<s_renderer> read_renderers(const s_serialized_file& file);
	s_prefab read_prefab(const c_game& game, uint32_t bundle); // throws c_data_error

	/*
	* @return The object ids of the mesh and its versions for a larger distance, the mesh itself first. All lie in the same bundle.
	*/
	std::vector<int64_t> detail_levels(const s_prefab& prefab, const s_reference& mesh);

	struct s_material {
		std::string m_name;
		std::optional<uint32_t> m_diffuse; // bundles of the textures
		std::optional<uint32_t> m_light_map;
		std::optional<uint32_t> m_normal_map;
		bool m_second_uvs = true; // the back of its triangles is drawn with the second set of texture coordinates

		bool operator==(const s_material&) const = default;
	};
	s_material read_material(const c_game& game, uint32_t bundle);

	// which character a prefab shows, from the names of its materials
	struct s_identity {
		std::string m_character_id; // a-z, 0-9 and _ only
		std::string m_character;
		std::string m_outfit_id;
		std::string m_outfit;
	};

	/*
	* @param material - like "Avatar_Lady_Pole_Name_Mat_Hair".
	* @return Nothing if the name is built in another way.
	*/
	std::optional<s_identity> identity_of(std::string_view material);

	std::string shown_name(std::string_view internal); // "PlayerBoy" to "Aether", others with blanks between their words
}
