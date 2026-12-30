// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <cstddef>
#include <span>
#include <vector>

#include "core/convert.h"

namespace rt_meshtool {
	// Keep the original indices: a hidden layer still owns its choice.
	inline std::vector<size_t> visible_layers(const s_inspection& found, std::span<const int> options, bool appearance) {
		const auto& rows = found.m_variants;
		std::vector<size_t> visible;
		if (options.size() != rows.size())
			return visible;
		visible.reserve(rows.size());
		for (size_t i = 0; i < rows.size(); ++i) {
			const auto& row = rows[i];
			const size_t distance = row.m_parent_distance;
			if (row.m_options.empty() || distance > i)
				continue;
			if (distance) {
				const auto parent = i - distance;
				if (!std::binary_search(visible.begin(), visible.end(), parent) ||
					static_cast<size_t>(options[parent]) >= rows[parent].m_options.size() ||
					!row.applies_to(static_cast<uint32_t>(options[parent])))
					continue;
			}
			visible.push_back(i);
		}
		if (appearance && !visible.empty() && visible.front() == 0)
			visible.erase(visible.begin());
		return visible;
	}

	// Zero follows the selection through resizes. Browsing pins a one-based option instead.
	inline size_t layer_page(size_t count, size_t capacity, int selected, size_t first) {
		if (!capacity || !count)
			return 0;
		const auto anchor = first && first <= count ? first - 1 : static_cast<size_t>(selected);
		return anchor < count ? anchor / capacity * capacity : 0;
	}
}
