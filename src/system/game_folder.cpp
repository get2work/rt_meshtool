// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/game_folder.h"

#include <Windows.h>
#include <TlHelp32.h>
#include <winternl.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string_view>
#include <system_error>

#include "core/json.h"
#include "system/files.h"

#pragma comment(lib, "ntdll.lib")

// winternl.h exposes NtCreateFile but not its same-directory rename counterpart.
extern "C" NTSYSAPI NTSTATUS NTAPI NtSetInformationFile(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, ULONG);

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

	using local_handle = std::unique_ptr<void, decltype(&CloseHandle)>;
	enum class entry_kind { directory, file, readable, pinned_directory, setting, update };

	// Open one name relative to its checked parent. A later path lookup could follow a replaced directory.
	static local_handle open_local(HANDLE parent, const wchar_t* name, entry_kind kind, bool* missing = nullptr) {
		if (missing)
			*missing = false;
		UNICODE_STRING text{};
		RtlInitUnicodeString(&text, name);
		OBJECT_ATTRIBUTES attributes{};
		InitializeObjectAttributes(&attributes, &text, OBJ_CASE_INSENSITIVE | OBJ_DONT_REPARSE, parent, nullptr);
		IO_STATUS_BLOCK io{};
		HANDLE opened = nullptr;
		const bool pin = kind == entry_kind::pinned_directory;
		const bool setting = kind == entry_kind::setting || kind == entry_kind::update;
		const auto access = FILE_READ_ATTRIBUTES | SYNCHRONIZE | (kind == entry_kind::readable || setting ? FILE_READ_DATA : 0) |
			(pin ? FILE_LIST_DIRECTORY : 0) | (kind == entry_kind::update ? FILE_WRITE_DATA | DELETE : 0);
		const auto share = FILE_SHARE_READ | (setting ? 0 : FILE_SHARE_WRITE) | (pin || setting ? 0 : FILE_SHARE_DELETE);
		const auto result = NtOpenFile(&opened, access, &attributes, &io, share,
			FILE_OPEN_REPARSE_POINT | FILE_OPEN_NO_RECALL | FILE_SYNCHRONOUS_IO_NONALERT);
		if (!NT_SUCCESS(result)) {
			if (missing)
				*missing = RtlNtStatusToDosError(result) == ERROR_FILE_NOT_FOUND;
			return { nullptr, &CloseHandle };
		}
		local_handle file(opened, &CloseHandle);
		BY_HANDLE_FILE_INFORMATION info{};
		constexpr DWORD unsafe = FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_OFFLINE |
			FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
		if (GetFileType(opened) != FILE_TYPE_DISK || !GetFileInformationByHandle(opened, &info) || (info.dwFileAttributes & unsafe) ||
			((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != (kind == entry_kind::directory || pin) ||
			(setting && info.nNumberOfLinks != 1) || (kind == entry_kind::update && (info.dwFileAttributes & FILE_ATTRIBUTE_READONLY)))
			file.reset();
		return file;
	}

	static std::vector<local_handle> open_folders(const fs::path& absolute, bool pin = false) {
		const auto kind = pin ? entry_kind::pinned_directory : entry_kind::directory;
		const auto drive = absolute.root_name();
		wchar_t target[1024];
		if (drive.native().size() != 2 || drive.native()[1] != L':' ||
			!QueryDosDeviceW(drive.c_str(), target, static_cast<DWORD>(std::size(target))))
			return {};
		// A mapped or substituted drive can hide a whole path before the first visible component.
		constexpr std::wstring_view prefix = LR"(\Device\)";
		const std::wstring_view device(target);
		if (!device.starts_with(prefix) || device.find(L'\\', prefix.size()) != device.npos)
			return {};
		const auto type = GetDriveTypeW(absolute.root_path().c_str());
		if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE && type != DRIVE_RAMDISK)
			return {};

		std::vector<local_handle> folders;
		folders.push_back(open_local(nullptr, (std::wstring(target) + L"\\").c_str(), kind));
		if (!folders.back())
			return {};
		for (const auto& part : absolute.relative_path()) {
			const auto& name = part.native();
			if (name.empty())
				continue;
			if (folders.size() >= 128 || name.size() > 255 || name.back() == L'.' || name.back() == L' ' || name.find_first_of(L":<>\"|?*") != name.npos)
				return {};
			folders.push_back(open_local(folders.back().get(), part.c_str(), kind));
			if (!folders.back())
				return {};
			if (pin) {
				std::wstring actual(32768, L'\0');
				const auto length = GetFinalPathNameByHandleW(folders.back().get(), actual.data(), static_cast<DWORD>(actual.size()), VOLUME_NAME_NT);
				if (!length || length >= actual.size() || _wcsicmp(fs::path(actual.c_str()).filename().c_str(), part.c_str()) != 0)
					return {}; // not a short-name alias
			}
		}
		return folders;
	}

	static std::string read_version(HANDLE folder) {
		constexpr std::string_view name = "game_version=";
		const auto file = open_local(folder, L"config.ini", entry_kind::readable);
		LARGE_INTEGER size{};
		if (!file || !GetFileSizeEx(file.get(), &size) || static_cast<uint64_t>(size.QuadPart) > 64 * 1024)
			return {};
		std::string config(static_cast<size_t>(size.QuadPart), '\0');
		DWORD read = 0;
		if (!ReadFile(file.get(), config.data(), static_cast<DWORD>(config.size()), &read, nullptr) || read != config.size())
			return {};
		const size_t line = config.starts_with(name) ? 0 : config.find("\n" + std::string(name));
		if (line == std::string::npos)
			return {};
		const size_t start = config.find('=', line) + 1;
		auto version = config.substr(start, 16);
		version.erase(std::find_if(version.begin(), version.end(), [](char c) { return c != '.' && (c < '0' || c > '9'); }), version.end());
		return version;
	}

	static std::optional<s_game> read_exact_genshin(HANDLE root, const fs::path& folder) {
		for (const auto& [exe, edition] : { std::pair(L"GenshinImpact", game_edition::global), std::pair(L"YuanShen", game_edition::china) })
			if (open_local(root, (std::wstring(exe) + L".exe").c_str(), entry_kind::file) &&
				open_local(root, (std::wstring(exe) + L"_Data").c_str(), entry_kind::directory))
				return s_game{ folder, edition, read_version(root), game_id::genshin };
		return std::nullopt;
	}

	static std::string read_pe_identity(HANDLE opened) {
		uint8_t buffer[4096];
		DWORD read = 0;
		if (!ReadFile(opened, buffer, sizeof(buffer), &read, nullptr) || read < 64)
			return {};
		if (buffer[0] != 'M' || buffer[1] != 'Z')
			return {};
		uint32_t pe_offset = 0;
		std::memcpy(&pe_offset, buffer + 0x3C, sizeof(pe_offset));
		if (pe_offset < sizeof(IMAGE_DOS_HEADER) || pe_offset % 8 != 0 || pe_offset > read || read - pe_offset < sizeof(IMAGE_NT_HEADERS64))
			return {};
		IMAGE_NT_HEADERS64 nt{};
		std::memcpy(&nt, buffer + pe_offset, sizeof(nt));
		const auto& file = nt.FileHeader;
		const auto& optional = nt.OptionalHeader;
		if (nt.Signature != IMAGE_NT_SIGNATURE || file.Machine != IMAGE_FILE_MACHINE_AMD64 ||
			file.SizeOfOptionalHeader != sizeof(optional) || optional.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
			optional.NumberOfRvaAndSizes > IMAGE_NUMBEROF_DIRECTORY_ENTRIES || !file.NumberOfSections || file.NumberOfSections > 96)
			return {};
		// The section table can extend beyond the prefix we read.
		const auto table_end = static_cast<uint64_t>(pe_offset) + sizeof(nt) + file.NumberOfSections * sizeof(IMAGE_SECTION_HEADER);
		LARGE_INTEGER size{};
		if (table_end > optional.SizeOfHeaders || !GetFileSizeEx(opened, &size) || optional.SizeOfHeaders > size.QuadPart)
			return {};
		char identity[32];
		snprintf(identity, sizeof(identity), "%08lX_%08lX", file.TimeDateStamp, optional.CheckSum);
		return identity;
	}

	static bool plain_wrapper_or_none(HANDLE folder) {
		bool missing = false;
		return open_local(folder, L"SilverPalaceClient.exe", entry_kind::file, &missing) || missing;
	}

	static bool has_packages(HANDLE root) {
		bool found = false;
		for (const auto* suffix : { L"Content/Paks", L"Saved/PersistentDownloadDir/Paks" }) {
			local_handle folder(nullptr, &CloseHandle);
			for (const auto& part : fs::path(suffix)) {
				bool missing = false;
				folder = open_local(folder ? folder.get() : root, part.c_str(), entry_kind::directory, &missing);
				if (missing)
					break;
				if (!folder)
					return false; // an unsafe second tree is not an absent one
			}
			if (folder)
				found = true;
		}
		return found;
	}

	bool in_packages(const s_game& game, const std::vector<std::string>& names) {
		if (game.m_id != game_id::silver_palace)
			return false;
		for (const auto* folder : { L"Saved/Paks", L"Content/Paks", L"Saved/PersistentDownloadDir/Paks" }) {
			std::error_code error;
			for (fs::recursive_directory_iterator entry(game.m_folder / folder, error), end; !error && entry != end; entry.increment(error))
				for (const auto& name : names)
					if (_wcsicmp(entry->path().filename().c_str(), from_utf8(name).c_str()) == 0)
						return true;
		}
		return false;
	}

	static std::optional<s_game> read_exact_silver_palace(HANDLE root, const fs::path& folder) {
		const auto binaries = open_local(root, L"Binaries", entry_kind::directory);
		if (!binaries || !plain_wrapper_or_none(root) || !has_packages(root))
			return std::nullopt;
		const auto win64 = open_local(binaries.get(), L"Win64", entry_kind::directory);
		if (!win64)
			return std::nullopt;
		const auto exe = open_local(win64.get(), L"SilverPalaceClient-Win64-Shipping.exe", entry_kind::readable);
		if (!exe)
			return std::nullopt;
		return s_game{ folder, game_edition::global, read_pe_identity(exe.get()), game_id::silver_palace };
	}

	std::optional<s_game> read_game(const fs::path& folder) {
		if (folder.empty() || folder.native().find(L'\0') != std::wstring::npos || folder.relative_path().native().find(L':') != std::wstring::npos ||
			(folder.has_root_name() && (!folder.is_absolute() || folder.root_name().native().size() != 2)))
			return std::nullopt;
		std::error_code error;
		auto absolute = fs::absolute(folder, error).lexically_normal();
		if (error || !absolute.is_absolute())
			return std::nullopt;
		if (!absolute.has_filename())
			absolute = absolute.parent_path();
		const auto folders = open_folders(absolute);
		if (folders.empty())
			return std::nullopt;
		const auto selected = folders.back().get();
		if (const auto game = read_exact_genshin(selected, folder))
			return game;
		if (const auto game = read_exact_silver_palace(selected, folder))
			return game;
		if (folders.size() >= 3 && _wcsicmp(absolute.filename().c_str(), L"Win64") == 0 &&
			_wcsicmp(absolute.parent_path().filename().c_str(), L"Binaries") == 0) {
			auto root = (folder / ".." / "..").lexically_normal();
			if (!root.has_filename())
				root = root.parent_path();
			if (const auto game = read_exact_silver_palace(folders[folders.size() - 3].get(), root))
				return game;
		}
		if (const auto genshin = open_local(selected, L"Genshin Impact game", entry_kind::directory)) {
			if (const auto game = read_exact_genshin(genshin.get(), folder / "Genshin Impact game"))
				return game;
		}
		const auto palace = open_local(selected, L"SilverPalace", entry_kind::directory);
		if (palace && plain_wrapper_or_none(selected))
			return read_exact_silver_palace(palace.get(), folder / "SilverPalace");
		return std::nullopt;
	}

	static std::optional<s_game> only_silver_palace(const std::string& folder) {
		const auto game = read_game(from_utf8(folder));
		return game && game->m_id == game_id::silver_palace ? game : std::nullopt;
	}

	std::optional<s_game> launcher_game(const fs::path& settings) {
		const auto text = read_file(settings, 64 * 1024);
		const auto json = text ? parse_json(text->substr(0, text->find('\n'))) : std::nullopt;
		if (!json)
			return std::nullopt;
		for (const auto& each : json->m_list)
			if (const auto& folder = each["SilverPalacerPath"].m_text; !folder.empty()) // the launcher spells it like this
				return only_silver_palace(folder);
		return std::nullopt;
	}

	static constexpr auto setting_name = L"game_folder.txt";
	static constexpr size_t setting_limit = 64 * 1024;

	static std::vector<local_handle> setting_folders(const fs::path& scripts) {
		if (!scripts.is_absolute() || scripts.native().find(L'\0') != std::wstring::npos)
			return {};
		return open_folders(scripts / L"rt_sp", true);
	}

	static bool plain_setting(HANDLE file) {
		alignas(FILE_STREAM_INFO) uint8_t buffer[1024];
		if (!GetFileInformationByHandleEx(file, FileStreamInfo, buffer, sizeof(buffer))) {
			DWORD flags = 0;
			return GetVolumeInformationByHandleW(file, nullptr, 0, nullptr, nullptr, &flags, nullptr, 0) && !(flags & FILE_NAMED_STREAMS);
		}
		const auto& stream = *reinterpret_cast<const FILE_STREAM_INFO*>(buffer);
		constexpr std::wstring_view unnamed = L"::$DATA";
		return !stream.NextEntryOffset && stream.StreamNameLength == unnamed.size() * sizeof(wchar_t) &&
			std::wstring_view(stream.StreamName, unnamed.size()) == unnamed;
	}

	// A stale installation can be replaced, but arbitrary contents at this name are not our setting.
	static bool setting_path(const fs::path& path) {
		if (!path.is_absolute() || path.root_name().native().size() != 2 ||
			std::ranges::any_of(path.native(), [](wchar_t ch) { return ch < L' '; }))
			return false;
		for (const auto& part : path.relative_path()) {
			const auto& name = part.native();
			if (!name.empty() && (name.size() > 255 || name.back() == L'.' || name.back() == L' ' || name.find_first_of(L":<>\"|?*") != name.npos))
				return false;
		}
		return true;
	}

	static std::optional<fs::path> read_setting(HANDLE file) {
		LARGE_INTEGER size{};
		if (!plain_setting(file) || !GetFileSizeEx(file, &size) || static_cast<uint64_t>(size.QuadPart) > setting_limit)
			return std::nullopt;
		std::string text(static_cast<size_t>(size.QuadPart), '\0');
		DWORD read = 0;
		if (!ReadFile(file, text.data(), static_cast<DWORD>(text.size()), &read, nullptr) || read != text.size())
			return std::nullopt;
		if (text.ends_with('\n')) {
			text.pop_back();
			if (text.ends_with('\r'))
				text.pop_back();
		}
		const fs::path path(from_utf8(text));
		if (!setting_path(path) || to_utf8(path.native()) != text)
			return std::nullopt;
		return path;
	}

	std::optional<s_game> remembered_game(const fs::path& scripts) {
		const auto folders = setting_folders(scripts);
		if (folders.empty())
			return std::nullopt;
		const auto file = open_local(folders.back().get(), setting_name, entry_kind::setting);
		const auto path = file ? read_setting(file.get()) : std::nullopt;
		const auto game = path ? read_game(*path) : std::nullopt;
		return game && game->m_id == game_id::silver_palace ? game : std::nullopt;
	}

	static local_handle create_setting(HANDLE parent, const std::wstring& name) {
		UNICODE_STRING text{};
		RtlInitUnicodeString(&text, name.c_str());
		OBJECT_ATTRIBUTES attributes{};
		InitializeObjectAttributes(&attributes, &text, OBJ_CASE_INSENSITIVE | OBJ_DONT_REPARSE, parent, nullptr);
		IO_STATUS_BLOCK io{};
		HANDLE file = nullptr;
		const auto result = NtCreateFile(&file, FILE_GENERIC_WRITE | DELETE, &attributes, &io, nullptr, FILE_ATTRIBUTE_NORMAL, 0, FILE_CREATE,
			FILE_NON_DIRECTORY_FILE | FILE_OPEN_REPARSE_POINT | FILE_OPEN_NO_RECALL | FILE_SYNCHRONOUS_IO_NONALERT, nullptr, 0);
		return { NT_SUCCESS(result) ? file : nullptr, &CloseHandle };
	}

	// A native leaf-only rename stays beside the open file and never replaces an occupied name.
	static bool rename_setting(HANDLE file, std::wstring_view name) {
		alignas(FILE_RENAME_INFO) uint8_t buffer[sizeof(FILE_RENAME_INFO) + 64 * sizeof(wchar_t)]{};
		if (name.size() > 64)
			return false;
		auto& info = *reinterpret_cast<FILE_RENAME_INFO*>(buffer);
		info.FileNameLength = static_cast<DWORD>(name.size() * sizeof(wchar_t));
		std::memcpy(info.FileName, name.data(), info.FileNameLength);
		IO_STATUS_BLOCK io{};
		constexpr ULONG rename_information = 10; // FileRenameInformation
		return NT_SUCCESS(NtSetInformationFile(file, &io, buffer, sizeof(buffer), rename_information));
	}

	void remember_game(const fs::path& scripts, const s_game& game) {
		if (game.m_id != game_id::silver_palace || !setting_path(game.m_folder))
			return;
		const auto folders = setting_folders(scripts);
		if (folders.empty())
			return;
		const auto parent = folders.back().get();
		bool missing = false;
		const auto old = open_local(parent, setting_name, entry_kind::update, &missing);
		if (!missing) {
			const auto path = old ? read_setting(old.get()) : std::nullopt;
			if (!path || *path == game.m_folder)
				return;
		}
		const auto text = to_text(game.m_folder) + "\n";
		if (text.size() > setting_limit)
			return;
		const auto temporary = L"_game_folder-" + from_utf8(random_name());
		const auto backup = temporary + L".old";
		const auto staged = create_setting(parent, temporary + L".tmp");
		if (!staged)
			return;
		DWORD written = 0;
		FILE_DISPOSITION_INFO discard{ TRUE };
		if (WriteFile(staged.get(), text.data(), static_cast<DWORD>(text.size()), &written, nullptr) && written == text.size() &&
			FlushFileBuffers(staged.get()) && (!old || rename_setting(old.get(), backup))) {
			if (rename_setting(staged.get(), setting_name)) {
				if (old)
					SetFileInformationByHandle(old.get(), FileDispositionInfo, &discard, sizeof(discard));
				return;
			}
			if (old)
				rename_setting(old.get(), setting_name); // keep the backup if another writer claimed the name
		}
		SetFileInformationByHandle(staged.get(), FileDispositionInfo, &discard, sizeof(discard));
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
		std::wstring settings(GetEnvironmentVariableW(L"APPDATA", nullptr, 0), L'\0');
		settings.resize(GetEnvironmentVariableW(L"APPDATA", settings.data(), static_cast<DWORD>(settings.size())));
		if (!settings.empty())
			if (const auto game = launcher_game(fs::path(settings) / "SilverPalaceLauncherGlobal" / "game_install_binding.conf.dat"))
				games.push_back(*game);
		return games;
	}

	std::string edition_name(game_edition edition) {
		return edition == game_edition::china ? "China" : "Global";
	}

	std::string game_name(const s_game& game) {
		if (game.m_id == game_id::silver_palace)
			return std::string("Silver Palace") + (game.m_version.empty() ? "" : " " + game.m_version);
		return edition_name(game.m_edition) + (game.m_version.empty() ? "" : " " + game.m_version);
	}

	static bool game_running_any(const std::initializer_list<const wchar_t*>& names) {
		const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
		if (snapshot == INVALID_HANDLE_VALUE)
			return true; // cannot tell: keep everything
		const std::unique_ptr<void, decltype(&CloseHandle)> held(snapshot, &CloseHandle);
		PROCESSENTRY32W entry{};
		entry.dwSize = sizeof(entry);
		if (!Process32FirstW(snapshot, &entry))
			return true;
		do {
			for (const auto* name : names)
				if (_wcsicmp(entry.szExeFile, name) == 0)
					return true;
		} while (Process32NextW(snapshot, &entry));
		return GetLastError() != ERROR_NO_MORE_FILES;
	}

	bool game_running() {
		return game_running_any({ L"GenshinImpact.exe", L"YuanShen.exe" });
	}

	bool game_running(game_id id) {
		switch (id) {
		case game_id::genshin:        return game_running();
		case game_id::silver_palace:  return game_running_any({ L"SilverPalaceClient.exe", L"SilverPalaceClient-Win64-Shipping.exe" });
		}
		return true; // fail closed on unknown title
	}
}
