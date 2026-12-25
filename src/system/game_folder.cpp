// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/game_folder.h"

#include <Windows.h>
#include <TlHelp32.h>
#include <algorithm>
#include <memory>
#include <string_view>
#include <system_error>

#include "system/files.h"

namespace fs = std::filesystem;

namespace rt_meshtool {
	using registry_key = std::unique_ptr<HKEY__, decltype(&RegCloseKey)>;

	static registry_key open_key(HKEY parent, const std::wstring& name) {
		HKEY key = nullptr;
		if (RegOpenKeyExW(parent, name.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS)
			key = nullptr;
		return { key, &RegCloseKey };
	}

	static std::vector<std::wstring> names_below(HKEY key) {
		std::vector<std::wstring> names;
		wchar_t name[256]; // no key has a longer one
		for (DWORD i = 0;; ++i) {
			DWORD length = static_cast<DWORD>(std::size(name));
			if (RegEnumKeyExW(key, i, name, &length, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
				return names;
			names.emplace_back(name, length);
		}
	}

	static std::wstring read_value(HKEY key, const wchar_t* name) {
		DWORD bytes = 0;
		if (RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS)
			return {};
		std::wstring text(bytes / sizeof(wchar_t), L'\0');
		if (RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, text.data(), &bytes) != ERROR_SUCCESS)
			return {};
		text.resize(wcsnlen(text.c_str(), text.size()));
		return text;
	}

	static std::string read_version(const fs::path& folder) {
		constexpr std::string_view name = "game_version=";
		const auto config = read_file(folder / "config.ini", 64 * 1024);
		const size_t line = !config ? std::string::npos : config->starts_with(name) ? 0 : config->find("\n" + std::string(name));
		if (line == std::string::npos)
			return {};
		const size_t start = config->find('=', line) + 1;
		auto version = config->substr(start, 16);
		version.erase(std::find_if(version.begin(), version.end(), [](char c) { return c != '.' && (c < '0' || c > '9'); }), version.end());
		return version;
	}

	static std::optional<s_game> read_exact(const fs::path& folder) {
		std::error_code ignored;
		for (const auto& [exe, edition] : { std::pair(L"GenshinImpact", game_edition::global), std::pair(L"YuanShen", game_edition::china) })
			if (fs::is_regular_file(folder / (std::wstring(exe) + L".exe"), ignored) && fs::is_directory(folder / (std::wstring(exe) + L"_Data"), ignored))
				return s_game{ folder, edition, read_version(folder) };
		return std::nullopt;
	}

	std::optional<s_game> read_game(const fs::path& folder) {
		if (folder.empty())
			return std::nullopt;
		const auto game = read_exact(folder);
		return game ? game : read_exact(folder / "Genshin Impact game");
	}

	std::vector<s_game> find_games() {
		std::vector<s_game> games;
		// each version of the launcher has a key of its own, with one key per game below
		for (const auto* const launcher : { LR"(Software\Cognosphere\HYP)", LR"(Software\miHoYo\HYP)" }) {
			const auto versions = open_key(HKEY_CURRENT_USER, launcher);
			if (!versions)
				continue;
			for (const auto& version : names_below(versions.get())) {
				const auto entries = open_key(versions.get(), version);
				if (!entries)
					continue;
				for (const auto& entry : names_below(entries.get())) {
					const auto key = open_key(entries.get(), entry);
					if (!key || !read_value(key.get(), L"GameBiz").starts_with(L"hk4e_"))
						continue;
					const auto game = read_game(read_value(key.get(), L"GameInstallPath"));
					std::error_code ignored;
					if (game && std::none_of(games.begin(), games.end(), [&](const s_game& other) { return fs::equivalent(other.m_folder, game->m_folder, ignored); }))
						games.push_back(*game);
				}
			}
		}
		return games;
	}

	std::string edition_name(game_edition edition) {
		return edition == game_edition::china ? "China" : "Global";
	}

	std::string game_name(const s_game& game) {
		return edition_name(game.m_edition) + (game.m_version.empty() ? "" : " " + game.m_version);
	}

	bool game_running() {
		const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
		if (snapshot == INVALID_HANDLE_VALUE)
			return true; // cannot tell: keep everything
		const std::unique_ptr<void, decltype(&CloseHandle)> held(snapshot, &CloseHandle);
		PROCESSENTRY32W entry{};
		entry.dwSize = sizeof(entry);
		for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry))
			if (_wcsicmp(entry.szExeFile, L"GenshinImpact.exe") == 0 || _wcsicmp(entry.szExeFile, L"YuanShen.exe") == 0)
				return true;
		return false;
	}
}
