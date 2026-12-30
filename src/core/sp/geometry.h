// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>
#include <stop_token>
#include <vector>

#include "core/build/figure.h"
#include "core/sp/rig.h"

namespace rt_meshtool::sp {
	// The default pose, in draw_card's axes and metres. No external resources.
	// Optional rig is cleared first and stays empty without a single named skeleton.
	std::vector<s_figure_shape> read_geometry(const std::filesystem::path& path, std::stop_token cancel, s_rig* rig = nullptr);
}
