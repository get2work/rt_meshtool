// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "core/convert.h"

// discovery only reads the game folders. only sp::manage changes Saved/Paks, never a process
namespace rt_meshtool {
	struct s_game {
		std::filesystem::path m_folder; // genshin: folder of the exe. silver palace: the install root (holds Binaries and Saved)
		game_edition m_edition = game_edition::global; // genshin only
		std::string m_version;          // genshin: "1.2.3" from config.ini. silver palace: "TIMESTAMP_CHECKSUM" from PE, or empty
		game_id m_id = game_id::genshin;
	};

	/*
	* @param folder - genshin: the folder of the exe, or the launcher's folder around it.
	*                 silver palace: the install root, its Binaries\Win64 folder, or the wrapper's folder.
	* @return Nothing without the exe and its data folder.
	*/
	std::optional<s_game> read_game(const std::filesystem::path& folder);

	/*
	* @brief What the launchers noted in the registry and in their settings, which are only read. Without folders that hold no game any more.
	* Genshin first.
	*/
	std::vector<s_game> find_games();

	/*
	* @param settings - game_install_binding.conf.dat of the Silver Palace launcher, one line of json and one with its checksum.
	*/
	std::optional<s_game> launcher_game(const std::filesystem::path& settings);

	// a Silver Palace folder chosen by hand, in <scripts>\rt_sp\game_folder.txt
	std::optional<s_game> remembered_game(const std::filesystem::path& scripts);
	void remember_game(const std::filesystem::path& scripts, const s_game& game);

	/*
	* @param names - file names without a folder.
	* @brief Whether one of them lies somewhere in the package folders of Silver Palace, which are only listed.
	*/
	bool in_packages(const s_game& game, const std::vector<std::string>& names);

	std::string edition_name(game_edition edition); // "Global", "China"
	std::string game_name(const s_game& game);      // "Global 1.2.3", "Silver Palace TIMESTAMP_CHECKSUM"

	/*
	* @brief Whether the game's process is in the list, which is only read; no process is ever touched. An unreadable list counts
	* as running, so nothing of the game's is deleted while it cannot be told. No-arg overload: genshin.
	*/
	bool game_running();
	bool game_running(game_id id);
}
