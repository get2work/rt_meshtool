// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/convert.h"

namespace rt_meshtool::sp {
	struct s_bone {
		std::string m_name;
		int32_t m_parent = -1;
	};

	struct s_rig {
		std::vector<s_bone> m_bones;
		std::vector<std::string> m_slots;
	};

	struct s_rig_comparison {
		rig_match m_match;
		std::string_view m_warning;
	};

	// A conflicting package reference can rule a rig out, never confirm it.
	s_rig_comparison compare_rigs(const s_rig& source, const s_rig& target,
		std::span<const std::string> source_skeletons = {}, std::span<const std::string> target_skeletons = {});
}
