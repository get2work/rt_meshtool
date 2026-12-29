// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <flashgui/ui.h>

#include <filesystem>
#include <functional>
#include <string>

#include "session/converter.h"
#include "session/status.h"

struct s_window_options {
	std::string m_title = "rt_meshtool";
	rt_meshtool::s_converter m_converter;
	rt_meshtool::open_preview_function* m_open_saved_preview = nullptr;
	std::filesystem::path m_start; // where to look for the scripts folder
	std::filesystem::path m_mod;   // opened at once, can be empty
	bool m_self_update = false;    // the real app checks for a newer release at its start, the demo leaves this off
	std::string m_updated;         // "vX.Y.Z" it was just updated to, shown once

	// for the demo, rt_meshtool.exe leaves these alone
	float m_scale = 0.f; // instead of that of the monitor
	fgui::s_pointf m_size{ 1160.f, 860.f }; // FlashGUI fits the frame to the work area
	// before the page is drawn. true: it shows what was written into the two, and what the user does has no effect
	std::function<bool(fgui::c_ui_context& ui, rt_meshtool::s_status& status, rt_meshtool::s_form& form)> m_instead;
};

/*
* @brief Opens the window and returns when it is closed.
* @return The exit code of the program.
*/
int run_window(const s_window_options& options);
