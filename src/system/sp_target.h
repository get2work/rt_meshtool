// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>
#include <string>
#include <string_view>

namespace rt_meshtool::sp {
	// The game did not open the test pack here. Keep Install and Switch off in Studio.
	inline constexpr bool install_available = false;

	inline std::filesystem::path target_folder(const std::filesystem::path& game) {
		return game / "Saved" / "Paks";
	}

	inline std::string pack_stem(std::string_view word) {
		return "pakchunk2-" + std::string(word) + "-WindowsClient_99_P";
	}
}
