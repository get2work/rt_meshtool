// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>
#include <stop_token>
#include <vector>

#include "core/build/figure.h"
#include "core/sp/rig.h"

namespace rt_meshtool::sp {
	/*
	* @brief Static mesh control points, without transforms, skinning, materials or external files.
	* @param rig - optional named hierarchy for a single skin and mesh; empty if absent or ambiguous. No weights or slots.
	*/
	std::vector<s_figure_shape> read_fbx(const std::filesystem::path& path, std::stop_token cancel, s_rig* rig = nullptr);
}
