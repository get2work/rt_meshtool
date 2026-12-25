// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>
#include <vector>

#include "core/unity/bytes.h"

// what the fields of unity's objects have in common: a count of 32 bits, and zeros up to the next multiple of 4
namespace rt_meshtool::object_fields {
	inline byte_buffer read_blob(c_reader& in) {
		const auto data = in.view(in.read<uint32_t>());
		in.align(4);
		return { data.begin(), data.end() };
	}

	inline std::string read_text(c_reader& in) {
		const auto data = in.view(in.read<uint32_t>());
		in.align(4);
		return { data.begin(), data.end() };
	}

	inline uint8_t read_flag(c_reader& in) {
		const auto flag = in.read<uint8_t>();
		require_data(flag <= 1, "a flag is neither 0 nor 1");
		in.align(4);
		return flag;
	}

	inline void write_blob(c_writer& out, byte_view data) {
		out.write(static_cast<uint32_t>(data.size()));
		out.add(data);
		out.align(4);
	}

	inline void write_text(c_writer& out, std::string_view text) {
		out.write(static_cast<uint32_t>(text.size()));
		out.add(text);
		out.align(4);
	}

	inline void write_flag(c_writer& out, uint8_t flag) {
		out.write(flag);
		out.align(4);
	}

	template <typename type> void write_list(c_writer& out, const std::vector<type>& values) {
		out.write(static_cast<uint32_t>(values.size()));
		out.list(std::span<const type>(values));
	}
}
