// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>

#include "session/converter.h"

// a converter that only pretends, and an invented scripts folder for it. only the demo has it, rt_meshtool.exe does not
struct s_pretended_world {
	std::filesystem::path m_scripts;
	std::filesystem::path m_mods;
};

/*
* @param folder - created if missing. What an earlier demo left there is kept.
*/
s_pretended_world make_pretended_world(const std::filesystem::path& folder);

/*
* @brief Reads nothing of a mod, the name of its folder decides: "several", "unknown", "unsupported" and "incomplete" have those
* problems, "full disk", "update" and "strange" fail while they are converted, all others work.
* @param slow - takes some seconds like a real one, for the eye.
*/
rt_meshtool::s_converter pretended_converter(bool slow);
