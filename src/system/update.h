// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

// the window app updates itself from the official GitHub release. the cli and the demo do not
namespace rt_meshtool {
	bool newer_version(std::string_view tag, std::string_view current); // vX.Y.Z against X.Y.Z, numbers only. garbage: false

	struct s_release {
		std::string m_tag;  // "v0.2.0"
		std::string m_exe;  // browser_download_url of rt_meshtool.exe
		std::string m_sums; // browser_download_url of SHA256SUMS.txt
	};
	std::optional<s_release> parse_release(std::string_view json); // only official release URLs for this tag and both assets

	bool allowed_url(std::string_view url); // https, github.com or a GitHub release asset host
	bool api_url(std::string_view url);     // https, api.github.com

	/*
	* @brief Only the latest release API or one of our two assets. Only assets may redirect, to GitHub storage.
	* @return Nothing on any failure, also when the answer is larger than most or cancel asks to stop.
	*/
	std::optional<std::string> http_get(std::string_view url, size_t most, std::stop_token cancel, bool api = false);

	std::string sums_hash(std::string_view sums, std::string_view name); // the 64 hex digits of one line of SHA256SUMS.txt, small letters. empty: no such line
	bool update_matches(std::string_view bytes, std::string_view sums);  // the sha-256 of the new exe is the one SHA256SUMS.txt names for it

	// the checkbox, in <scripts>\rt_meshtool.cfg. without a file: on
	bool update_enabled(const std::filesystem::path& scripts);
	void set_update_enabled(const std::filesystem::path& scripts, bool on);

	std::filesystem::path old_program(const std::filesystem::path& exe); // <exe>.old, the running one renamed aside
	std::filesystem::path new_program(const std::filesystem::path& exe); // <exe>.new, the verified download
	void tidy_program(const std::filesystem::path& exe); // deletes both leftovers, at the next start

	/*
	* @brief Renames the running exe to <exe>.old and puts <exe>.new in its place: same name, same path, so shortcuts keep working.
	* Puts the old one back if the second step fails.
	*/
	bool swap_program(const std::filesystem::path& exe);

	std::wstring relaunch_arguments(std::wstring_view command_line); // without the program itself and without a --updated pair
	bool relaunch(const std::filesystem::path& exe, std::wstring_view args);

	enum class update_state { check_failed, current, download_failed, ready };
	struct s_update {
		update_state m_state = update_state::check_failed;
		std::string m_tag;
		std::filesystem::path m_file; // the verified new exe, <exe>.new
		std::string m_hash;
	};
	/*
	* @brief Runs on a worker. Only a strictly newer release matching SHA256SUMS.txt is written to <exe>.new.
	*/
	s_update fetch_update(const std::filesystem::path& exe, std::string_view current, std::stop_token cancel);

	enum class install_result { failed, restore_failed, launched };
	/*
	* @brief Checks the staged file again, swaps, starts the new program and restores the old one if launch fails.
	*/
	install_result install_update(const std::filesystem::path& exe, const s_update& update, std::wstring_view args);
}