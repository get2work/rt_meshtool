// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace rt_meshtool {
	std::string to_utf8(std::wstring_view text);
	std::wstring from_utf8(std::string_view text); // what is no utf-8 becomes U+FFFD
	std::string to_text(const std::filesystem::path& path); // utf-8, to show

	/*
	* @brief A server or a network drive. Asks only for the kind of the drive: opening \\server would send it the user's login.
	*/
	bool is_remote(const std::filesystem::path& path);

	/*
	* @brief For small files. Everybody else can go on reading, writing and deleting it.
	* @return Nothing if it cannot be read or is larger than most.
	*/
	std::optional<std::string> read_file(const std::filesystem::path& path, size_t most);

	std::string random_name(); // eight letters and digits

	/*
	* @param fits - whether a text has room.
	* @return The path, or as many of its last folders as fit, with ... for those between. The last one stays in any case.
	*/
	std::string short_path(std::string_view path, const std::function<bool(std::string_view)>& fits);
}
