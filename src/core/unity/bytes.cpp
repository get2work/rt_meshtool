// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/unity/bytes.h"

#include <algorithm>

namespace rt_meshtool {
	void refuse_data(const char* detail, problem_kind kind) {
		throw c_data_error(kind, detail);
	}

	c_reader::c_reader(byte_view data, size_t position) : m_data(data), m_position(position) {
		require_data(position <= data.size(), "a position is behind the end of its file");
	}

	void c_reader::align(size_t to) {
		const auto skipped = view((to - m_position % to) % to);
		require_data(std::all_of(skipped.begin(), skipped.end(), [](uint8_t each) { return each == 0; }), "the bytes between two values are not zero");
	}

	std::string c_reader::text_to_zero() {
		const auto rest = m_data.subspan(m_position);
		const auto zero = std::find(rest.begin(), rest.end(), uint8_t{ 0 });
		require_data(zero != rest.end(), "a text has no end");
		std::string text(rest.begin(), zero);
		m_position += text.size() + 1;
		return text;
	}
}
