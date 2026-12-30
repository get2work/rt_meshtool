// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/sp_package.h"

namespace rt_meshtool::sp {
	static s_problem disabled() {
		constexpr auto text = "Silver Palace conversion and library packaging are disabled. Only offline inspection and preview are supported.";
		return { problem_kind::not_supported, {}, 0, text, true, text };
	}

	s_convert_result convert(const s_convert_request&, const progress_callback&, std::stop_token cancel) {
		if (cancel.stop_requested())
			return { convert_status::cancelled };
		return { convert_status::failed, { disabled() } };
	}

	s_library_result package_library(const s_library_request&, const progress_callback&, std::stop_token cancel) {
		if (cancel.stop_requested())
			return { convert_status::cancelled };
		s_library_result result;
		result.m_problems.push_back(disabled());
		return result;
	}
}
