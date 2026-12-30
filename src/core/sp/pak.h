// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

#include "core/sp/catalog.h"

namespace rt_meshtool::sp {
	/*
	* @param stems - optional exact file stems, ignoring ASCII case. Empty lists paths and package names only, without reading payloads.
	* @brief Reads v11 Pak hero packages. Encrypted indexes and selected encrypted entries require a matching key in RT_MESHTOOL_SP_KEYS.
	* Throws c_data_error on invalid or unsupported data, returns nothing on cancellation.
	*/
	std::vector<s_asset> read_pak(const std::filesystem::path& pak, std::stop_token cancel, std::span<const std::string> stems = {});
}
