// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

#include "core/mod/mod.h"

// which mesh of which character a mod replaces. the part that reads the game implements c_model_source
namespace rt_meshtool {
	// one skinned mesh of a character of the installed game
	struct s_model_mesh {
		std::string m_name;       // of the object that shows it, like "Body"
		s_buffer_hashes m_hashes; // buffer_hash of the three vertex buffers, m_index stays empty
	};

	struct s_game_model {
		std::string m_character_id; // a-z, 0-9 and _ only
		std::string m_character;
		std::string m_outfit_id;
		std::string m_outfit;
		uint64_t m_prefab = 0;      // the bundle to go on with. nothing in this part looks at it
		std::vector<s_model_mesh> m_meshes;
	};

	class c_model_source {
	public:
		virtual ~c_model_source() = default;

		/*
		* @param mesh - the hashes that are set must all be equal. Where its parts start narrows the search first.
		* @param cancel - ends a long search with no model.
		* @param problem - set only for a game that cannot be read.
		* @return Nothing if no character has this mesh.
		*/
		virtual std::optional<s_game_model> find(const s_replaced_mesh& mesh, std::stop_token cancel, s_problem& problem) = 0;

		/*
		* @param meshes - all meshes of the mod.
		* @brief The character that fits the most of them; of equal ones the first found, so the result stays stable.
		* The default asks find for each mesh; a source that reads the game can look at all of them in one pass.
		* @return Nothing if no character has any of the meshes, with a blocking problem only for a game that cannot be read.
		*/
		virtual std::optional<s_game_model> find_best(std::span<const s_replaced_mesh> meshes, std::stop_token cancel, s_problem& problem);
	};

	struct s_recognised {
		s_game_model m_model;
		std::vector<size_t> m_meshes; // for each mesh of the mod its index in m_model.m_meshes, or left_out
		std::vector<s_problem> m_warnings;
	};

	inline constexpr size_t left_out = ~size_t{ 0 }; // a mesh of another character, it is not converted

	/*
	* @return Nothing if no mesh is known or the meshes belong to more than one character, with the reason in problem.
	*/
	std::optional<s_recognised> recognise(std::span<const s_replaced_mesh> meshes, c_model_source& source, std::stop_token cancel, s_problem& problem);
}
