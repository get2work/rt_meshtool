// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>
#include <string_view>
#include <vector>

#include "session/converter.h"
#include "session/status.h"

// every sentence that depends on a state, in one place
namespace rt_meshtool {
	s_message scripts_message(folder_state state);
	s_message scripts_message(folder_state state, game_id id); // game-aware overload
	s_message keys_message(key_state state); // empty if they were found
	s_message game_message(game_state state, std::string_view version); // empty if it was found, genshin wording
	s_message game_message(game_state state, std::string_view version, game_id id); // game-aware overload
	std::string stage_text(convert_stage stage);
	std::string size_text(uint64_t bytes); // "32 MB"

	/*
	* @brief What the user reads about a mod that cannot be used.
	*/
	s_message mod_message(const s_problem& problem);
	s_message mod_message(unpack_status status);
	std::string place_text(const s_problem& problem); // "mod.ini, line 12", empty without a line

	/*
	* @param drive - of the scripts folder, like "D:".
	* @brief What the user reads about a conversion that failed.
	*/
	s_message convert_message(const s_problem& problem, std::string_view drive);
	s_message convert_message(const s_problem& problem, std::string_view drive, game_id id); // game-aware overload

	std::string note_text(const s_problem& problem); // of a warning, a whole sentence

	/*
	* @param found - of a Silver Palace file that can only be looked at.
	* @brief Why it cannot be converted.
	*/
	std::string preview_only_text(const s_inspection& found);
	std::string finished_set_text(const s_finished_set& set); // "Name, 3 MB, replaces Hero, Outfit: body"

	std::string_view kind_name(problem_kind kind); // short, for details and for json
	std::string removed_text(store_result result); // empty: it worked
	std::string presence_text(const sp::s_install_row& row);
	std::string fit_text(const sp::s_install_row& row);
	std::string left_models_text(size_t count); // of Silver Palace, that could not be moved from rt_sp\models

	/*
	* @brief What the user reads about the library the script opens, after a conversion or a removal.
	*/
	s_message library_message(const s_library_result& result);
	s_message library_message(const s_library_result& result, game_id id); // Silver Palace has no library: only damaged models are worth a word

	s_message updating_text(std::string_view tag); // the verified new version is put in place
	s_message updated_text(std::string_view tag);  // at the first start of the new one

	/*
	* @brief For somebody who helps. Everything that looks like a path is taken out, whoever wrote it.
	*/
	std::string details_text(const std::vector<s_problem>& problems, std::string_view game, game_id id = game_id::genshin);
	std::string without_paths(std::string_view text);

	/*
	* @param markdown - THIRD_PARTY.md. What is only planned is left out.
	* @brief Tables become lines, links their names.
	*/
	std::string credits_text(std::string_view markdown);

	inline constexpr std::string_view cannot_convert_yet = "This version cannot convert yet.";
	inline constexpr std::string_view sp_rules_text = "Converts one rigged .glb in a T or A pose, with its images inside, at most 5 materials and no mesh compression. "
		"It replaces Susan's default body, her head stays. Finished sets can be added directly.";
	inline constexpr std::string_view sp_unproven_text = "The game does not load added models yet.";
	inline constexpr std::string_view sp_install_off = "Not available yet";
	inline constexpr std::string_view sp_copy_text = "A file with the same name remains in the game folder.";
	inline constexpr std::string_view in_use_text = "The model is in use. Unload the script, then try again.";
}
