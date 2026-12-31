// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <optional>
#include <stop_token>
#include <string_view>
#include <vector>

#include "core/game/game.h"
#include "core/mod/recognise.h"

namespace rt_meshtool {
	/*
	* @brief Finds the characters of the installed game by the content of their meshes. There is no table of them: all prefabs
	* that need the same few bundles as two known ones are looked at, on several threads.
	*/
	class c_model_search final : public c_model_source {
	public:
		explicit c_model_search(const c_game& game) : m_game(game) {} // the game has to stay

		std::optional<s_game_model> find(const s_replaced_mesh& mesh, std::stop_token cancel, s_problem& problem) override;
		std::optional<s_game_model> find_best(std::span<const s_replaced_mesh> meshes, std::stop_token cancel, s_problem& problem) override;

	private:
		s_game_model describe(uint32_t prefab) const;

		const c_game& m_game;
	};

	/*
	* @param mesh - its object id.
	* @return The prefabs that show this mesh, sorted.
	*/
	std::vector<uint32_t> prefabs_with(const c_game& game, uint32_t mesh_bundle, int64_t mesh);

	/*
	* The Traveler's element forms ship the same body under other bundle ids, with their own object ids and cab.
	* @return The mesh bundles (other than base_bundles) whose Body mesh matches `body` and whose character is
	* character_id. Empty for every other character, so their output stays the same.
	*/
	std::vector<uint32_t> traveler_variants(const c_game& game, std::string_view character_id,
		const s_replaced_mesh& body, const std::vector<uint32_t>& base_bundles, std::stop_token cancel);
}
