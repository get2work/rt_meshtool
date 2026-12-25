// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string_view>

namespace rt_meshtool {
	/*
	* @return Like "0.1.0". The number stands in project() of the root CMakeLists.txt.
	*/
	std::string_view version() noexcept;

	/*
	* @return The first digits of the commit that was there when cmake configured, empty without one.
	*/
	std::string_view commit() noexcept;
}
