// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>

// the program writes only below the scripts folder, temporary files too: no settings folder, no registry
namespace rt_meshtool {
	/*
	* @param start - an absolute folder.
	* @return The nearest of start and its parents that holds a folder rt_genshin, or nothing.
	*/
	std::optional<std::filesystem::path> find_scripts_folder(const std::filesystem::path& start);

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
		wrong,     // no rt_genshin in it
		gone,
		no_access, // nothing can be written there
		network
	};

	struct s_scripts_folder {
		std::filesystem::path m_path; // as chosen, or the parent that holds rt_genshin
		folder_state m_state = folder_state::empty;
	};

	std::filesystem::path models_folder(const std::filesystem::path& scripts); // <scripts>\rt_genshin\models

	/*
	* @param chosen - the scripts folder or anything in it.
	* @brief Creates the folder for the models if it is missing, and tries a file in it that is gone again at once.
	*/
	s_scripts_folder open_scripts_folder(const std::filesystem::path& chosen);
}
