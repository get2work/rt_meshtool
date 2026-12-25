// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/convert.h"

// the text of a mod's ini, before anybody asks what it means
namespace rt_meshtool {
	struct s_ini_branch;

	// "key = value", or an if with all its branches
	struct s_ini_item {
		uint32_t m_line = 0;
		std::string m_key;     // lower case, one blank between words. the whole line if it has no =
		std::string m_value;
		std::string m_comment; // the one right above, authors write there what a draw shows
		std::vector<s_ini_branch> m_branches; // not empty: an if, all texts above are empty
	};

	struct s_ini_branch {
		uint32_t m_line = 0;
		std::optional<std::string> m_condition; // nothing: else
		std::vector<s_ini_item> m_body;
	};

	struct s_ini_section {
		std::string m_name;
		uint32_t m_line = 0;
		std::vector<s_ini_item> m_body;
	};

	struct s_ini {
		std::vector<s_ini_section> m_sections;
		std::map<std::string, size_t, std::less<>> m_by_name; // lower case
		std::vector<std::string> m_merged; // of a merged mod: the folder of each part, in the order of $swapvar

		const s_ini_section* find(std::string_view lower_name) const;
	};

	/*
	* @param text - as in the file. What is no utf-8 becomes U+FFFD.
	* @param name - of the file, for problem.
	*/
	std::optional<s_ini> parse_ini(std::string_view text, std::string_view name, s_problem& problem);

	using ini_variables = std::map<std::string, double, std::less<>>; // lower case, with the $

	/*
	* @param error - why there is no result.
	* @return The value of a condition or an expression of numbers and variables. 0 is false.
	*/
	std::optional<double> evaluate(std::string_view expression, const ini_variables& variables, std::string& error);
	std::vector<std::string> variables_in(std::string_view expression); // as written, with the $

	// for ascii letters, others stay as they are
	std::string lower_case(std::string_view text);
	std::string_view trimmed(std::string_view text);
	std::string shortened(std::string_view text, size_t most = 80); // to show, cut between two letters
	std::optional<double> number_in(std::string_view text);        // nothing if anything else stands there too
	std::optional<uint32_t> whole_number_in(std::string_view text);
}
