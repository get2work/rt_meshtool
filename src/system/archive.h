// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "system/zip.h"

namespace rt_meshtool {
	bool is_archive(const std::filesystem::path& path); // by its ending: .zip, .7z or .rar

	/*
	* @param archive - a .zip, .7z or .rar. Its first bytes say which, not its name.
	* @brief As unpack_zip, with the same rules for all of them.
	*/
	s_unpacked unpack_archive(const std::filesystem::path& archive, const std::filesystem::path& models, std::stop_token cancel, const s_unpack_limits& limits);

	s_unpacked unpack_archive(const std::filesystem::path& archive, const std::filesystem::path& models, std::stop_token cancel); // the usual limits
}
