// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>

#include "core/convert.h"

// models and temporary files stay below the scripts folder; Silver Palace installations use Saved/Paks
namespace rt_meshtool {
	/*
	* @param start - an absolute folder.
	* @return The nearest of start and its parents that holds rt_genshin or rt_sp, or nothing.
	*/
	std::optional<std::filesystem::path> find_scripts_folder(const std::filesystem::path& start);

	/*
	* @param id - the title whose scripts to find.
	* @return The nearest matching root, skipping folders that hold only the other title.
	*/
	std::optional<std::filesystem::path> find_scripts_folder(const std::filesystem::path& start, game_id id);

	/*
	* @return The full path of this program's exe, empty if windows does not tell.
	*/
	std::filesystem::path program_path();

	/*
	* @return The folder this program was started from, empty if windows does not tell.
	*/
	std::filesystem::path program_folder();

	enum class folder_state : uint8_t {
		empty,     // nobody has chosen one
		good,
		wrong,     // no scripts for this title
		gone,
		no_access, // nothing can be written there
		network
	};

	folder_state check_directory(const std::filesystem::path& path); // local and absolute, with no links in any parent

	struct s_scripts_folder {
		std::filesystem::path m_path; // as chosen, or the parent that holds the scripts
		folder_state m_state = folder_state::empty;
	};

	std::filesystem::path models_folder(const std::filesystem::path& scripts); // <scripts>\rt_genshin\models
	std::filesystem::path models_folder(const std::filesystem::path& scripts, game_id id); // Silver Palace: <scripts>\rt_sp\assets\models
	std::filesystem::path earlier_models_folder(const std::filesystem::path& scripts); // of Silver Palace, where unreleased versions put them

	/*
	* @param chosen - the scripts folder or anything in it.
	* @brief Creates the folder for the models if it is missing, and tries a file in it that is gone again at once.
	*/
	s_scripts_folder open_scripts_folder(const std::filesystem::path& chosen, game_id id = game_id::genshin);

	/*
	* @param game - the install folder, or empty when none is known.
	* @brief Accepts a local, absolute directory at or under rt_sp\assets\models, without redirects or overlap with the game.
	* Only rt_sp and its parents must already exist.
	*/
	bool is_sp_output(const std::filesystem::path& path, const std::filesystem::path& game);
}
