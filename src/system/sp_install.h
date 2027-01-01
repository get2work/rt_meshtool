// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <filesystem>
#include <functional>
#include <stop_token>
#include <string>
#include <vector>

#include "system/game_folder.h"
#include "system/sp_fit.h"

namespace rt_meshtool::sp {
	enum class install_action { status, install, switch_model, remove, remove_all, erase };
	enum class presence { absent, linked, copied, partial, foreign };

	struct s_install_row {
		std::filesystem::path m_folder, m_target; // exact library folder and the game's .pak
		presence m_presence = presence::absent;
		fit m_fit = fit::unchecked;
		bool m_can_install = false, m_can_remove = false, m_switch = false;
		std::string m_reason;
		bool m_can_replace = false; // validated uninstalled library files, independent of game fit
	};

	struct s_install_result {
		bool m_ok = false;
		std::string m_message;
		std::vector<s_install_row> m_rows;
	};

	/*
	* @param folder - full model folder, omitted for status and remove_all.
	* @brief Reads the library and Saved/Paks. Changes require a closed game.
	* Receipts: <scripts>\rt_sp\installed\<model-id>.receipt. Without one only same-file links are ours.
	*/
	s_install_result manage(install_action action, const std::filesystem::path& scripts, const s_game& game,
		const std::filesystem::path& folder = {}, std::stop_token cancel = {});

	namespace testing {
		struct s_install_hooks {
			std::size_t m_fail_after = 0; // 1-based game and library changes, not receipts; 0 disables
			bool m_force_copy = false;
			std::function<bool()> m_running; // empty uses game_running; checked at entry and again before writes
			std::function<void(const std::filesystem::path&)> m_after_file; // original name after each change, before m_fail_after
		};

		s_install_result manage_with_hooks(install_action action, const std::filesystem::path& scripts, const s_game& game,
			const std::filesystem::path& folder, const s_install_hooks& hooks, std::stop_token cancel = {});
	}
}
