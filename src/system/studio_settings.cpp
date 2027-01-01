// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/studio_settings.h"

#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include "core/json.h"
#include "system/files.h"
#include "system/scripts_folder.h"

namespace fs = std::filesystem;

namespace rt_meshtool {
	namespace {
		constexpr auto filename = L"rt_meshtool_studio.json";
		constexpr std::string_view header = R"({"studio":1,)";
		constexpr size_t most_bytes = 4096;

		bool model_key(std::string_view key) {
			if (key.empty())
				return true;
			if (key.size() > 1536 || to_utf8(from_utf8(key)) != key)
				return false;
			const auto name = [](std::string_view part) {
				return !part.empty() && part.back() != '.' && part.back() != ' ' && part.find_first_of("/\\:<>\"|?*") == part.npos &&
					std::ranges::none_of(part, [](unsigned char c) { return c < 0x20 || c == 0x7f; });
			};
			const auto slash = key.find('/');
			return slash != key.npos && name(key.substr(0, slash)) && name(key.substr(slash + 1));
		}

		bool supported(const s_studio_settings& s) {
			const int size = s.m_ui_size;
			const float pan = static_cast<float>(s.m_zoom) * .005f - .1f;
			return (size == 80 || size == 90 || size == 100 || size == 110 || size == 125) &&
				s.m_width >= 320 && s.m_width <= 16384 && s.m_height >= 240 && s.m_height <= 16384 &&
				(s.m_game == game_id::genshin || s.m_game == game_id::silver_palace) && model_key(s.m_model) &&
				s.m_zoom >= 50 && s.m_zoom <= 400 && std::abs(s.m_yaw) <= 180.f && std::abs(s.m_pitch) <= 35.f &&
				std::abs(s.m_pan_x) <= pan && std::abs(s.m_pan_y) <= pan;
		}

		std::string encode(const s_studio_settings& s) {
			return std::format(R"({}"ui_size":{},"width":{},"height":{},"game":"{}","model":{},)"
				R"("yaw":{},"pitch":{},"pan_x":{},"pan_y":{},"zoom":{},"playing":{},"has_camera":{}}})" "\n",
				header, s.m_ui_size, s.m_width, s.m_height, s.m_game == game_id::genshin ? "genshin" : "silver_palace",
				json_text(s.m_model), s.m_yaw, s.m_pitch, s.m_pan_x, s.m_pan_y, s.m_zoom, s.m_playing, s.m_has_camera);
		}

		std::optional<s_studio_settings> decode(std::string_view text) {
			const auto parsed = parse_json(text);
			if (!parsed)
				return {};
			const auto& data = *parsed;
			const auto integer = [&](const char* key) {
				const auto n = data[key].whole().value_or(0);
				return n <= 16384 ? static_cast<int>(n) : 0;
			};
			const auto coordinate = [&](const char* key) {
				const auto n = data[key].m_number;
				return std::abs(n) <= 180. ? static_cast<float>(n) : 0.f;
			};
			s_studio_settings s{ integer("ui_size"), integer("width"), integer("height"),
				data["game"].m_text == "genshin" ? game_id::genshin : game_id::silver_palace, data["model"].m_text,
				coordinate("yaw"), coordinate("pitch"), coordinate("pan_x"), coordinate("pan_y"), integer("zoom"),
				data["playing"].m_boolean, data["has_camera"].m_boolean };
			// private encoding: reject unknown versions, missing or repeated fields and lossy conversions
			if (!supported(s) || encode(s) != text)
				return {};
			return s;
		}

		using file_handle = std::unique_ptr<void, decltype(&CloseHandle)>;
		constexpr DWORD flags = FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL;

		bool ordinary(HANDLE file, bool directory) {
			constexpr DWORD unsafe = FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_OFFLINE |
				FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
			BY_HANDLE_FILE_INFORMATION info{};
			return GetFileType(file) == FILE_TYPE_DISK && GetFileInformationByHandle(file, &info) && !(info.dwFileAttributes & unsafe) &&
				bool(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == directory && (directory || info.nNumberOfLinks == 1);
		}

		// Pin each parent without delete sharing until the file is closed or renamed.
		std::vector<file_handle> hold_scripts(const fs::path& scripts) {
			wchar_t device[1024];
			constexpr std::wstring_view prefix = LR"(\Device\)";
			if (check_directory(scripts) != folder_state::good || !QueryDosDeviceW(scripts.root_name().c_str(), device, 1024) ||
				!std::wstring_view(device).starts_with(prefix) || std::wstring_view(device).find(L'\\', prefix.size()) != prefix.npos)
				return {};
			std::vector<file_handle> held;
			auto folder = scripts.root_path();
			for (const auto& part : scripts.relative_path()) {
				if (part.empty())
					continue;
				if (held.size() >= 128)
					return {};
				folder /= part;
				const auto file = CreateFileW(folder.c_str(), FILE_READ_ATTRIBUTES | FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE,
					nullptr, OPEN_EXISTING, flags | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
				if (file == INVALID_HANDLE_VALUE)
					return {};
				file_handle pin(file, &CloseHandle);
				if (!ordinary(file, true))
					return {};
				held.push_back(std::move(pin));
			}
			if (check_directory(scripts / "rt_genshin") != folder_state::good && check_directory(scripts / "rt_sp") != folder_state::good)
				return {};
			return held;
		}

		// Empty means missing. Do not replace another file or a newer version at this name.
		std::optional<std::string> current(const fs::path& path) {
			const auto opened = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, flags, nullptr);
			if (opened == INVALID_HANDLE_VALUE) {
				if (GetLastError() == ERROR_FILE_NOT_FOUND)
					return std::string();
				return std::nullopt;
			}
			const file_handle file(opened, &CloseHandle);
			LARGE_INTEGER size{};
			if (!ordinary(opened, false) || !GetFileSizeEx(opened, &size) || static_cast<uint64_t>(size.QuadPart) > most_bytes)
				return std::nullopt;
			std::string text(static_cast<size_t>(size.QuadPart), '\0');
			DWORD read = 0;
			if (!ReadFile(opened, text.data(), static_cast<DWORD>(text.size()), &read, nullptr) || read != text.size() || !text.starts_with(header))
				return std::nullopt;
			return text;
		}

		std::optional<s_studio_settings> load_settings(const fs::path& scripts) {
			const auto held = hold_scripts(scripts);
			if (held.empty())
				return {};
			const auto text = current(scripts / filename);
			return text && !text->empty() ? decode(*text) : std::nullopt;
		}
	}

	std::optional<s_studio_start> find_studio_settings(const fs::path& start) {
		if (check_directory(start) != folder_state::good)
			return {};
		const auto scripts = find_scripts_folder(start);
		if (!scripts)
			return {};
		const auto settings = load_settings(*scripts);
		if (!settings || check_directory(*scripts / (settings->m_game == game_id::genshin ? "rt_genshin" : "rt_sp")) != folder_state::good)
			return {};
		return s_studio_start{ *scripts, *settings };
	}

	s_studio_settings read_studio_settings(const fs::path& scripts) {
		return load_settings(scripts).value_or(s_studio_settings{});
	}

	bool write_studio_settings(const fs::path& scripts, const s_studio_settings& settings) try {
		if (!supported(settings))
			return false;
		const auto held = hold_scripts(scripts);
		if (held.empty())
			return false;
		const auto path = scripts / filename;
		const auto previous = current(path);
		if (!previous)
			return false;
		const auto text = encode(settings);
		if (text.size() > most_bytes)
			return false;
		if (*previous == text)
			return true;

		const auto name = fs::path(path).make_preferred().native();
		std::vector<uint8_t> buffer(sizeof(FILE_RENAME_INFO) + name.size() * sizeof(wchar_t));
		auto& info = *reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
		info.ReplaceIfExists = !previous->empty();
		info.FileNameLength = static_cast<DWORD>(name.size() * sizeof(wchar_t));
		std::memcpy(info.FileName, name.data(), info.FileNameLength);
		const auto temp = scripts / ("_studio-" + random_name() + ".tmp");
		const auto opened = CreateFileW(temp.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW, flags, nullptr);
		if (opened == INVALID_HANDLE_VALUE)
			return false;
		const file_handle staged(opened, &CloseHandle);
		DWORD written = 0;
		if (WriteFile(opened, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) && written == text.size() &&
			FlushFileBuffers(opened) && SetFileInformationByHandle(opened, FileRenameInfo, &info, static_cast<DWORD>(buffer.size())))
			return true;
		FILE_DISPOSITION_INFO discard{ TRUE };
		SetFileInformationByHandle(opened, FileDispositionInfo, &discard, sizeof(discard));
		return false;
	} catch (const std::runtime_error&) {
		return false;
	}
}
