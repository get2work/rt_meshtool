// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/files.h"

#include <Windows.h>
#include <cstdint>
#include <memory>
#include <random>
#include <vector>

namespace rt_meshtool {
	std::string to_utf8(std::wstring_view text) {
		const int length = static_cast<int>(text.size());
		std::string result(length ? WideCharToMultiByte(CP_UTF8, 0, text.data(), length, nullptr, 0, nullptr, nullptr) : 0, '\0');
		if (!result.empty())
			WideCharToMultiByte(CP_UTF8, 0, text.data(), length, result.data(), static_cast<int>(result.size()), nullptr, nullptr);
		return result;
	}

	std::wstring from_utf8(std::string_view text) {
		const int length = static_cast<int>(text.size());
		std::wstring result(length ? MultiByteToWideChar(CP_UTF8, 0, text.data(), length, nullptr, 0) : 0, L'\0');
		if (!result.empty())
			MultiByteToWideChar(CP_UTF8, 0, text.data(), length, result.data(), static_cast<int>(result.size()));
		return result;
	}

	std::string to_text(const std::filesystem::path& path) {
		auto preferred = path;
		return to_utf8(preferred.make_preferred().native());
	}

	bool is_remote(const std::filesystem::path& path) {
		const auto text = std::filesystem::path(path).make_preferred().native();
		const bool local_prefix = text.starts_with(LR"(\\?\)") && text.size() > 5 && text[5] == L':';
		if (text.starts_with(LR"(\\)") && !local_prefix)
			return true;
		return GetDriveTypeW(path.root_path().c_str()) == DRIVE_REMOTE;
	}

	std::optional<std::string> read_file(const std::filesystem::path& path, size_t most) {
		const HANDLE opened = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (opened == INVALID_HANDLE_VALUE)
			return std::nullopt;
		const std::unique_ptr<void, decltype(&CloseHandle)> file(opened, &CloseHandle);

		LARGE_INTEGER size{};
		if (GetFileType(opened) != FILE_TYPE_DISK || !GetFileSizeEx(opened, &size) || static_cast<uint64_t>(size.QuadPart) > most || size.QuadPart > MAXINT32)
			return std::nullopt;
		std::string content(static_cast<size_t>(size.QuadPart), '\0');
		DWORD read = 0;
		if (!ReadFile(opened, content.data(), static_cast<DWORD>(content.size()), &read, nullptr) || read != content.size())
			return std::nullopt;
		return content;
	}

	std::string random_name() {
		static constexpr std::string_view letters = "abcdefghijklmnopqrstuvwxyz234567";
		std::random_device random;
		std::uniform_int_distribution<size_t> letter(0, letters.size() - 1);
		std::string name(8, ' ');
		for (char& each : name)
			each = letters[letter(random)];
		return name;
	}

	std::string short_path(std::string_view path, const std::function<bool(std::string_view)>& fits) {
		std::vector<size_t> separators;
		for (size_t i = 0; i < path.size(); ++i)
			if (path[i] == '\\')
				separators.push_back(i);
		if (fits(path) || separators.size() < 2)
			return std::string(path);

		const std::string start = std::string(path.substr(0, separators[0] + 1)) + "...";
		std::string shown;
		for (size_t i = 1; i < separators.size(); ++i) {
			shown = start + std::string(path.substr(separators[i]));
			if (fits(shown))
				return shown;
		}
		return shown;
	}
}
