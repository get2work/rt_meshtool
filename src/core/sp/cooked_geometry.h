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
	// slots: optional, the material slot of each shape.
	std::vector<s_figure_shape> read_cooked_geometry(byte_view bytes, std::stop_token cancel, std::vector<uint32_t>* slots = nullptr);
	std::vector<s_figure_shape> read_cooked_geometry(const std::filesystem::path& path, std::stop_token cancel);

	struct s_cooked_model {
		std::vector<s_figure_shape> m_shapes;
		std::vector<std::string> m_materials; // package of the material of each shape, empty: none
		size_t m_hidden = 0; // sections whose triangles have no area. that is how mods take something away
	};
	s_cooked_model read_cooked_model(byte_view bytes, std::stop_token cancel);
}
