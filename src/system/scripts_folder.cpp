// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/scripts_folder.h"

#include <Windows.h>
#include <string>
#include <system_error>

#include "system/files.h"

namespace rt_meshtool {
	std::optional<std::filesystem::path> find_scripts_folder(const std::filesystem::path& start) {
		for (auto folder = start; !folder.empty(); folder = folder.parent_path()) {
			std::error_code ignored; // a folder that cannot be read is not the one
			if (std::filesystem::is_directory(folder / "rt_genshin", ignored))
				return folder;
			if (folder == folder.parent_path())
				break;
		}
		return std::nullopt;
	}

	std::filesystem::path program_path() {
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

	std::filesystem::path program_folder() {
		return program_path().parent_path();
	}

	std::filesystem::path models_folder(const std::filesystem::path& scripts) {
		return scripts / "rt_genshin" / "models";
	}

	// the rights of a folder do not tell everything: windows security can refuse single programs
	static bool can_write(const std::filesystem::path& folder) {
		const auto name = folder / ("_test-" + random_name());
		const HANDLE file = CreateFileW(name.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
		if (file == INVALID_HANDLE_VALUE)
			return false;
		CloseHandle(file);
		return true;
	}

	s_scripts_folder open_scripts_folder(const std::filesystem::path& chosen) {
		if (chosen.empty())
			return {};
		if (is_remote(chosen))
			return { chosen, folder_state::network };

		std::error_code error;
		const auto kind = std::filesystem::status(chosen, error).type();
		if (kind == std::filesystem::file_type::not_found)
			return { chosen, folder_state::gone };
		if (kind != std::filesystem::file_type::directory)
			return { chosen, kind == std::filesystem::file_type::regular ? folder_state::wrong : folder_state::no_access };

		const auto found = find_scripts_folder(chosen);
		if (!found)
			return { chosen, folder_state::wrong };

		const auto models = models_folder(*found);
		std::filesystem::create_directory(models, error);
		return { *found, can_write(models) ? folder_state::good : folder_state::no_access };
	}
}
