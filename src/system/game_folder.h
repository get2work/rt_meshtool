// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "core/convert.h"

// genshin's folder is only read, and its process is never touched
namespace rt_meshtool {
	struct s_game {
		std::filesystem::path m_folder; // the one with the exe
		game_edition m_edition = game_edition::global;
		std::string m_version;          // like "1.2.3". empty: config.ini does not tell
	};

	/*
	* @param folder - the folder of the exe, or the launcher's folder around it.
	* @return Nothing without the exe and its data folder.
	*/
	std::optional<s_game> read_game(const std::filesystem::path& folder);

	/*
	* @brief What the launcher noted in the registry, which is only read. Without folders that hold no game any more.
	*/
	std::vector<s_game> find_games();

	std::string edition_name(game_edition edition); // "Global", "China"
	std::string game_name(const s_game& game);      // "Global 1.2.3"

	/*
	* @brief Whether the game's process is in the list, which is only read; no process is ever touched. An unreadable list counts
	* as running, so nothing of the game's is deleted while it cannot be told.
	*/
	bool game_running();
}
