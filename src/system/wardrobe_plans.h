// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "system/wardrobe_export.h"

namespace rt_meshtool {
	/*
	* @brief Keeps one draft per character and outfit, separate from the published library.
	*/
	bool save_wardrobe_plan(const std::filesystem::path& models, const s_wardrobe_plan& plan, const s_inspection& inspection, s_problem& problem);

	/*
	* @return No value and no problem text when there is no draft for this inspection.
	*/
	std::optional<s_wardrobe_plan> load_wardrobe_plan(const std::filesystem::path& models, const s_inspection& inspection, s_problem& problem);

	std::string_view wardrobe_transformation(std::string_view character_id);

	/*
	* @return True if the preset's context assignments changed.
	*/
	bool set_preset_context(s_wardrobe_plan& plan, size_t index, std::string_view context, bool enabled);

	std::string wardrobe_context(uint32_t outfit); // suggested for new presets only
	bool valid_wardrobe_options(std::span<const uint32_t> options);
}
