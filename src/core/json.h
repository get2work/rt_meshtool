// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rt_meshtool {
	/*
	* @brief One value of a json text. Asking for something that is not there gives an empty value, not an error.
	*/
	struct s_json {
		enum class kind : uint8_t { nothing, boolean, number, text, list, object };

		kind m_kind = kind::nothing;
		bool m_boolean = false;
		double m_number = 0.;
		std::string m_text;
		std::vector<s_json> m_list;
		std::vector<std::pair<std::string, s_json>> m_members;

		const s_json& operator[](std::string_view name) const;
		std::optional<uint64_t> whole() const; // a number without fraction, up to 2^53
	};

	/*
	* @return Nothing for a text that is not strict json or is nested deeper than 32 levels.
	*/
	std::optional<s_json> parse_json(std::string_view text);

	std::string json_text(std::string_view text); // with the quotes around it
}
