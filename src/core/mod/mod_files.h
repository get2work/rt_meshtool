// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/convert.h"

// only for the files of this folder
namespace rt_meshtool::mod_files {
	std::string shown(const std::filesystem::path& path); // utf-8

	/*
	* @brief A name out of an ini becomes a path below the mod's folder. Whatever leads out of it is refused, also a server or a device.
	* @param ini - relative to the mod's folder.
	* @return Relative to the mod's folder.
	*/
	std::optional<std::filesystem::path> inside(const std::filesystem::path& ini, std::string_view name);

	enum class file_state : uint8_t { good, missing, link };
	file_state state_of(const std::filesystem::path& folder, const std::filesystem::path& relative); // of a normal file

	// lines, buffers and pictures
	inline constexpr uint64_t largest_ini = 4ull << 20, largest_file = 512ull << 20;

	using file_cache = std::map<std::filesystem::path, std::vector<uint8_t>>; // relative to the folder

	/*
	* @param cache - what was read before, the file is put into it. null: none.
	*/
	std::optional<std::vector<uint8_t>> read(const std::filesystem::path& folder, const std::filesystem::path& relative, uint64_t largest, s_problem& problem, file_cache* cache = nullptr);

	/*
	* @brief All .ini files that are not switched off, relative to the folder and sorted. Links are not followed.
	*/
	std::optional<std::vector<std::filesystem::path>> find_inis(const std::filesystem::path& folder, s_problem& problem);
}
