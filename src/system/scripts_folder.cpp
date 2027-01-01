// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/scripts_folder.h"

#include <Windows.h>
#include <initializer_list>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>

#include "system/files.h"

namespace fs = std::filesystem;

namespace rt_meshtool {
	static bool device_name(const std::wstring& name) {
		auto stem = name.substr(0, name.find(L'.'));
		while (!stem.empty() && stem.back() == L' ')
			stem.pop_back();
		for (const auto* device : { L"CON", L"PRN", L"AUX", L"NUL", L"CONIN$", L"CONOUT$" })
			if (_wcsicmp(stem.c_str(), device) == 0)
				return true;
		return stem.size() == 4 && (_wcsnicmp(stem.c_str(), L"COM", 3) == 0 || _wcsnicmp(stem.c_str(), L"LPT", 3) == 0) &&
			((stem.back() >= L'0' && stem.back() <= L'9') || std::wstring_view(L"\u00b9\u00b2\u00b3").find(stem.back()) != std::wstring_view::npos);
	}

	// inspect each parent before looking below it, including when the destination is still missing
	folder_state check_directory(const fs::path& path) {
		if (!path.is_absolute() || path.root_name().native().size() != 2 || is_remote(path))
			return folder_state::network;
		auto folder = path.root_path();
		bool missing = false;
		for (const auto& part : path.relative_path()) {
			const auto& name = part.native();
			if (name.empty())
				continue;
			if (name.back() == L'.' || name.back() == L' ' || name.find_first_of(L":<>\"|?*") != name.npos || name.find(L'\0') != name.npos || device_name(name))
				return folder_state::wrong;
			if (missing)
				continue;
			folder /= part;
			const DWORD attributes = GetFileAttributesW(folder.c_str());
			if (attributes == INVALID_FILE_ATTRIBUTES) {
				if (const DWORD error = GetLastError(); error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND)
					return folder_state::no_access;
				missing = true;
			} else if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) {
				return folder_state::no_access;
			} else if (!(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
				return folder_state::wrong;
			}
		}
		return missing ? folder_state::gone : folder_state::good;
	}

	static bool contains(const fs::path& parent, const fs::path& path) {
		auto here = path.begin();
		for (const auto& part : parent) {
			if (part.empty())
				continue;
			if (here == path.end() || CompareStringOrdinal(part.c_str(), -1, here->c_str(), -1, TRUE) != CSTR_EQUAL)
				return false;
			++here;
		}
		return true;
	}

	// below the scripts folder. rt_sp has to be there, the rest is made
	static constexpr const wchar_t* sp_models[] = { L"rt_sp", L"assets", L"models" };

	static bool is_sp_models(fs::path folder) {
		for (size_t i = std::size(sp_models); i-- > 0; folder = folder.parent_path())
			if (_wcsicmp(folder.filename().c_str(), sp_models[i]) != 0)
				return false;
		return true;
	}

	bool is_sp_output(const fs::path& path, const fs::path& game) {
		const auto state = check_directory(path);
		if (state != folder_state::good && state != folder_state::gone)
			return false;
		fs::path models;
		for (auto folder = path; folder != folder.root_path(); folder = folder.parent_path()) {
			if (_wcsicmp(folder.filename().c_str(), L"rt_genshin") == 0)
				return false;
			if (is_sp_models(folder))
				models = folder;
		}
		if (models.empty() || check_directory(models.parent_path().parent_path()) != folder_state::good)
			return false;
		if (game.empty())
			return true;
		const auto installed = check_directory(game);
		if (installed != folder_state::good && installed != folder_state::gone)
			return false;
		std::error_code error;
		const auto root = fs::weakly_canonical(models, error);
		if (error)
			return false;
		const auto install = fs::weakly_canonical(game, error);
		return !error && !contains(install, root) && !contains(root, install);
	}

	static std::optional<fs::path> nearest_scripts_folder(const fs::path& start, std::initializer_list<const wchar_t*> titles) {
		for (auto folder = start; !folder.empty(); folder = folder.parent_path()) {
			for (const auto* title : titles) {
				const DWORD attributes = GetFileAttributesW((folder / title).c_str());
				if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY))
					return folder;
			}
			if (folder == folder.parent_path())
				break;
		}
		return std::nullopt;
	}

	std::optional<fs::path> find_scripts_folder(const fs::path& start) {
		return nearest_scripts_folder(start, { L"rt_genshin", L"rt_sp" });
	}

	std::optional<fs::path> find_scripts_folder(const fs::path& start, game_id id) {
		if (id == game_id::genshin)
			return nearest_scripts_folder(start, { L"rt_genshin" });
		if (id == game_id::silver_palace)
			return nearest_scripts_folder(start, { L"rt_sp" });
		return std::nullopt;
	}

	fs::path program_path() {
		std::wstring name(MAX_PATH, L'\0');
		for (;;) {
			const DWORD length = GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size()));
			if (!length)
				return {};
			if (length < name.size()) {
				name.resize(length);
				return name;
			}
			name.resize(name.size() * 2); // it was cut
		}
	}

	fs::path program_folder() {
		return program_path().parent_path();
	}

	fs::path models_folder(const fs::path& scripts) {
		return scripts / "rt_genshin" / "models";
	}

	fs::path models_folder(const fs::path& scripts, game_id id) {
		if (id != game_id::silver_palace)
			return models_folder(scripts);
		auto folder = scripts;
		for (const auto* const part : sp_models)
			folder /= part;
		return folder;
	}

	fs::path earlier_models_folder(const fs::path& scripts) {
		return scripts / sp_models[0] / "models";
	}

	// the rights of a folder do not tell everything: windows security can refuse single programs
	static bool can_write(const fs::path& folder) {
		const auto name = folder / ("_test-" + random_name());
		const HANDLE file = CreateFileW(name.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
		if (file == INVALID_HANDLE_VALUE)
			return false;
		CloseHandle(file);
		return true;
	}

	s_scripts_folder open_scripts_folder(const fs::path& chosen, game_id id) {
		if (chosen.empty())
			return {};
		if (is_remote(chosen))
			return { chosen, folder_state::network };
		std::error_code error;
		const auto absolute = chosen.is_absolute() ? chosen : fs::absolute(chosen, error);
		if (error)
			return { chosen, folder_state::no_access };
		if (const auto state = check_directory(absolute); state != folder_state::good)
			return { chosen, state };

		if (id != game_id::genshin && id != game_id::silver_palace)
			return { chosen, folder_state::wrong };
		const auto found = find_scripts_folder(chosen, id);
		if (!found)
			return { find_scripts_folder(chosen).value_or(chosen), folder_state::wrong };

		const auto models = models_folder(*found, id);
		const auto target = models.is_absolute() ? models : fs::absolute(models, error);
		if (error)
			return { *found, folder_state::no_access };
		const auto title = check_directory(id == game_id::silver_palace ? target.parent_path().parent_path() : target.parent_path());
		if (title != folder_state::good)
			return { *found, title == folder_state::gone ? folder_state::wrong : title };
		if (id == game_id::silver_palace && !is_sp_output(target, {}))
			return { *found, folder_state::no_access };
		if (id == game_id::genshin) {
			for (const auto& part : target.relative_path())
				if (_wcsicmp(part.c_str(), L"rt_sp") == 0)
					return { *found, folder_state::no_access };
		}
		if (check_directory(target) == folder_state::gone)
			fs::create_directories(target, error);
		const bool writable = !error && check_directory(target) == folder_state::good && can_write(target);
		return { *found, writable ? folder_state::good : folder_state::no_access };
	}
}
