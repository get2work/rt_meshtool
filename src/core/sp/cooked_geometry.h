// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>
#include <stop_token>
#include <vector>

#include "core/build/figure.h"
#include "core/sp/rig.h"
#include "core/sp/zen.h"

namespace rt_meshtool::sp {
	/* @brief Reads slots and reference bones from an already checked Zen layout, not LOD buffers. Throws c_data_error on unsupported or invalid data. */
	s_rig read_cooked_rig(byte_view bytes, const s_zen_package& package);

	// One versioned UE 5.4 Zen skeletal mesh. Inline LOD0 in its reference pose, no external resources.
	std::vector<s_figure_shape> read_cooked_geometry(byte_view bytes, std::stop_token cancel);
	std::vector<s_figure_shape> read_cooked_geometry(const std::filesystem::path& path, std::stop_token cancel);
}
