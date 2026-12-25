// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/mod/mod_files.h"

#include <Windows.h>
#include <algorithm>
#include <memory>
#include <system_error>

#include "core/mod/ini.h"
#include "core/mod/mod.h"

namespace rt_meshtool::mod_files {
	namespace fs = std::filesystem;

	std::string shown(const fs::path& path) {
		auto preferred = path;
		const auto& text = preferred.make_preferred().native();
		const int length = static_cast<int>((std::min)(text.size(), size_t{ 4096 }));
		std::string result(length ? static_cast<size_t>(WideCharToMultiByte(CP_UTF8, 0, text.data(), length, nullptr, 0, nullptr, nullptr)) : 0, '\0');
		if (!result.empty())
			WideCharToMultiByte(CP_UTF8, 0, text.data(), length, result.data(), static_cast<int>(result.size()), nullptr, nullptr);
		return result;
	}

	std::optional<fs::path> inside(const fs::path& ini, std::string_view name) {
		constexpr size_t longest = 1024;
		name = trimmed(name);
		if (name.empty() || name.size() > longest || name.find(':') != name.npos || std::ranges::any_of(name, [](char each) { return static_cast<uint8_t>(each) < 0x20; }))
			return std::nullopt;
		const int length = static_cast<int>(name.size());
		std::wstring wide(static_cast<size_t>(MultiByteToWideChar(CP_UTF8, 0, name.data(), length, nullptr, 0)), L'\0');
		MultiByteToWideChar(CP_UTF8, 0, name.data(), length, wide.data(), static_cast<int>(wide.size()));

		const fs::path file(wide);
		if (file.has_root_path())
			return std::nullopt;
		auto result = (ini.parent_path() / file).lexically_normal();
		if (result.empty() || *result.begin() == L".." || !result.has_filename() || result == L".")
			return std::nullopt;
		return result;
	}

	file_state state_of(const fs::path& folder, const fs::path& relative) {
		fs::path at = folder;
		auto type = fs::file_type::directory;
		for (const auto& each : relative) {
			if (type != fs::file_type::directory)
				return file_state::missing;
			at /= each;
			std::error_code error;
			type = fs::symlink_status(at, error).type();
			if (error || type == fs::file_type::not_found || type == fs::file_type::none)
				return file_state::missing;
			if (type != fs::file_type::directory && type != fs::file_type::regular)
				return file_state::link; // opening it could send the user's login to a server
		}
		return type == fs::file_type::regular ? file_state::good : file_state::missing;
	}

	std::optional<std::vector<uint8_t>> read(const fs::path& folder, const fs::path& relative, uint64_t largest, s_problem& problem, file_cache* cache) {
		if (cache) {
			if (const auto known = cache->find(relative); known != cache->end())
				return known->second;
			auto content = read(folder, relative, largest, problem);
			if (content)
				cache->emplace(relative, *content);
			return content;
		}
		const auto refuse = [&](problem_kind kind, std::string detail) {
			problem = { kind, shown(relative), 0, std::move(detail) };
			return std::nullopt;
		};
		switch (state_of(folder, relative)) {
		case file_state::missing: return refuse(problem_kind::file_missing, "the file is not there");
		case file_state::link: return refuse(problem_kind::not_supported, shown(relative) + " is a link and not a file");
		case file_state::good: break;
		}
		const HANDLE opened = CreateFileW((folder / relative).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (opened == INVALID_HANDLE_VALUE) {
			const DWORD error = GetLastError();
			return refuse(error == ERROR_ACCESS_DENIED ? problem_kind::no_access : problem_kind::file_damaged, "opening it failed with error " + std::to_string(error));
		}
		const std::unique_ptr<void, decltype(&CloseHandle)> file(opened, &CloseHandle);

		LARGE_INTEGER size{};
		if (GetFileType(opened) != FILE_TYPE_DISK || !GetFileSizeEx(opened, &size))
			return refuse(problem_kind::file_damaged, "it is no normal file");
		if (static_cast<uint64_t>(size.QuadPart) > largest)
			return refuse(problem_kind::not_supported, shown(relative) + " is larger than " + std::to_string(largest >> 20) + " MB");
		std::vector<uint8_t> content(static_cast<size_t>(size.QuadPart)); // a dword holds largest_file
		DWORD done = 0;
		if (!content.empty() && (!ReadFile(opened, content.data(), static_cast<DWORD>(content.size()), &done, nullptr) || done != content.size()))
			return refuse(problem_kind::file_damaged, "reading it failed with error " + std::to_string(GetLastError()));
		return content;
	}

	static bool is_off(const fs::path& name) {
		return lower_case(shown(name)).starts_with("disabled");
	}

	static std::vector<std::string> sort_key(const fs::path& path) {
		std::vector<std::string> parts;
		for (const auto& each : path)
			parts.push_back(lower_case(shown(each)));
		return parts;
	}

	std::optional<std::vector<fs::path>> find_inis(const fs::path& folder, s_problem& problem) {
		constexpr size_t most_entries = 200'000, most_inis = 256;
		constexpr int deepest = 16;
		const auto refuse = [&](problem_kind kind, std::string detail) {
			problem = { kind, {}, 0, std::move(detail) };
			return std::nullopt;
		};

		std::error_code error;
		fs::recursive_directory_iterator each(folder, error);
		if (error)
			return refuse(error == std::errc::permission_denied ? problem_kind::no_access : problem_kind::no_mod, "the folder cannot be read");
		std::vector<fs::path> found;
		size_t entries = 0;
		for (const fs::recursive_directory_iterator end; each != end; each.increment(error)) {
			if (error)
				return refuse(error == std::errc::permission_denied ? problem_kind::no_access : problem_kind::no_mod, "a folder in it cannot be read");
			if (++entries > most_entries)
				return refuse(problem_kind::not_supported, "the folder has too many files, choose the folder of one mod");
			const auto type = each->symlink_status(error).type();
			const auto name = each->path().filename();
			if (type == fs::file_type::directory) {
				if (is_off(name) || each.depth() >= deepest)
					each.disable_recursion_pending();
				continue;
			}
			const auto lower = lower_case(shown(name));
			if (type != fs::file_type::regular || !lower.ends_with(".ini") || lower == "desktop.ini" || is_off(name))
				continue;
			if (found.size() == most_inis)
				return refuse(problem_kind::not_supported, "the folder has too many ini files, choose the folder of one mod");
			found.push_back(each->path().lexically_relative(folder));
		}
		if (error)
			return refuse(problem_kind::no_mod, "a folder in it cannot be read");
		std::ranges::sort(found, {}, sort_key);
		return found;
	}
}

namespace rt_meshtool {
	std::optional<std::vector<uint8_t>> read_mod_file(const std::filesystem::path& folder, const std::filesystem::path& file, s_problem& problem) {
		const auto relative = file.lexically_normal();
		if (relative.empty() || relative.has_root_path() || *relative.begin() == L"..") {
			problem = { problem_kind::not_supported, mod_files::shown(file.filename()), 0, "a file lies outside of the mod's folder" };
			return std::nullopt;
		}
		return mod_files::read(folder, relative, mod_files::largest_file, problem);
	}
}
