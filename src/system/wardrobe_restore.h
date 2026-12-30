// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

#include "core/manifest.h"
#include "system/wardrobe_export.h"

namespace rt_meshtool {
	/*
	* @param wardrobe_id - selected group ID, or empty to require an unambiguous character and outfit match.
	* @return No value and no problem text when no published wardrobe matches.
	*/
	std::optional<s_wardrobe_plan> restore_wardrobe(const std::filesystem::path& models, const s_inspection& found, s_problem& problem,
		std::string_view wardrobe_id = {});

	// Names are all an old conversion recorded. Do not infer an option from its position or the current form.
	inline std::optional<std::vector<int>> linked_options(const s_manifest& saved, const s_inspection& mod) {
		if (mod.m_character_id.empty() || mod.m_character_id != saved.m_character_id || mod.m_outfit_id.empty() ||
			mod.m_outfit_id != saved.m_outfit_id || saved.m_variants.size() > mod.m_variants.size())
			return {};
		std::vector<int> options;
		options.reserve(mod.m_variants.size());
		std::vector<bool> matched(saved.m_variants.size());
		for (const auto& variant : mod.m_variants) {
			const size_t distance = variant.m_parent_distance;
			if (distance > options.size())
				return {};
			const auto& values = variant.m_options;
			if (distance && !variant.applies_to(static_cast<uint32_t>(options[options.size() - distance]))) {
				if (variant.m_default >= values.size())
					return {};
				options.push_back(static_cast<int>(variant.m_default));
				continue;
			}
			const auto entry = std::find_if(saved.m_variants.begin(), saved.m_variants.end(), [&](const auto& each) { return each.first == variant.m_name; });
			if (variant.m_name.empty() || entry == saved.m_variants.end())
				return {};
			const auto index = static_cast<size_t>(entry - saved.m_variants.begin());
			if (matched[index])
				return {};
			matched[index] = true;
			const auto& name = entry->second;
			if (name.empty() || std::count(values.begin(), values.end(), name) != 1)
				return {};
			options.push_back(static_cast<int>(std::find(values.begin(), values.end(), name) - values.begin()));
		}
		if (std::find(matched.begin(), matched.end(), false) != matched.end())
			return {};
		return options;
	}
}
