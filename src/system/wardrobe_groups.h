// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include "system/model_store.h"

namespace rt_meshtool {
	struct s_model_group {
		std::string m_id, m_name, m_character_id, m_outfit_id;
		std::vector<int> m_indices;
	};

	/*
	* @return Complete published wardrobes in catalog order. Indices refer to the supplied list, in preset order.
	*/
	std::vector<s_model_group> wardrobe_groups(const std::filesystem::path& models, std::span<const s_model* const> listed);

	template<class Row>
	inline std::vector<s_model_group> wardrobe_groups(const std::filesystem::path& models, const std::vector<Row>& rows) {
		std::vector<const s_model*> listed;
		listed.reserve(rows.size());
		for (const auto& row : rows)
			listed.push_back(&row.m_model);
		return wardrobe_groups(models, std::span<const s_model* const>(listed));
	}
}
