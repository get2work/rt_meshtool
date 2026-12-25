// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/convert.h"
#include "core/mod/ini.h"

// what the keys of an ini switch, as choices with names that people understand
namespace rt_meshtool {
	struct s_toggle {
		s_variant m_shown;
		std::vector<std::string> m_variables;        // one, or several that a key switches together
		std::vector<std::vector<double>> m_options;  // the values of m_variables for each of s_variant::m_options
	};

	ini_variables default_variables(const s_ini& ini);

	/*
	* @param used - whether what a section does can be seen in the converted model.
	* @brief Only variables that such a section asks for and that a key gives at least two values.
	*/
	std::vector<s_toggle> find_toggles(const s_ini& ini, const ini_variables& defaults, const std::function<bool(const std::string& lower_name)>& used);

	bool is_own_list(const s_ini& ini, const s_ini_item& item); // "run = CommandList.." with a list of the same file
}
