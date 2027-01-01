// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>
#include <optional>
#include <string>

#include "core/convert.h"

namespace rt_meshtool {
	struct s_studio_settings {
		int m_ui_size = 100;
		int m_width = 1120, m_height = 750; // logical units
		game_id m_game = game_id::genshin;
		std::string m_model; // empty or character/folder in utf-8, for comparison only
		float m_yaw = 0.f, m_pitch = 0.f, m_pan_x = 0.f, m_pan_y = 0.f;
		int m_zoom = 100;
		bool m_playing = false;
		bool m_has_camera = false;
	};

	struct s_studio_start {
		std::filesystem::path m_scripts;
		s_studio_settings m_settings;
	};

	// Only the nearest scripts root can supply the initial game, before opening a library.
	std::optional<s_studio_start> find_studio_settings(const std::filesystem::path& start);

	/*
	* @param scripts - the known local scripts root, not a game or model folder.
	* @return Defaults if the preferences are missing, inaccessible or invalid.
	*/
	s_studio_settings read_studio_settings(const std::filesystem::path& scripts);

	/*
	* @brief Saves all preferences together under the same scripts root. False leaves the previous file intact.
	*/
	bool write_studio_settings(const std::filesystem::path& scripts, const s_studio_settings& settings);
}
