// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <optional>
#include <vector>

#include "core/mod/toggles.h"

namespace rt_meshtool {
	// indices into the parsed ini, which can still move with its folder
	struct s_wardrobe {
		size_t m_section, m_first, m_count;
	};

	std::optional<s_wardrobe> find_wardrobe(const s_ini& ini, const ini_variables& defaults, std::vector<s_toggle>& toggles);
	bool apply_wardrobe(const s_ini& ini, const s_wardrobe& wardrobe, ini_variables& variables);
}
