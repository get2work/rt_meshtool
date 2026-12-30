// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/model_store.h"

#include <Windows.h>
#include <algorithm>
#include <memory>
#include <optional>
#include <system_error>
#include <thread>
#include <tuple>

#include "system/files.h"
#include "system/wardrobe_store.h"

namespace fs = std::filesystem;

namespace rt_meshtool {
	static constexpr size_t largest_manifest = 16 * 1024 * 1024;
	static constexpr std::wstring_view work_prefix = L"_new-", old_prefix = L"_old-";
	static constexpr size_t random_length = 8;

	using file_handle = std::unique_ptr<void, decltype(&CloseHandle)>;

	// a link would lead somewhere else
	static bool is_real_folder(const fs::path& path) {
		const DWORD attributes = GetFileAttributesW(path.c_str());
		return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT);
	}

	static std::vector<fs::path> folders_in(const fs::path& parent) {
		std::vector<fs::path> folders;
		std::error_code error;
		for (fs::directory_iterator entry(parent, error), end; !error && entry != end; entry.increment(error))
			if (is_real_folder(entry->path()))
				folders.push_back(entry->path());
		return folders;
	}

	static bool is_ours(const fs::path& folder) {
		const auto name = folder.filename().native();
		return !name.empty() && name.front() != L'_' && name.back() != L'.' && name.back() != L' ' && name.find(L':') == name.npos && name.find(L'\0') == name.npos;
	}

	static std::optional<s_manifest> read_manifest(const fs::path& folder) {
		const auto path = folder / manifest_name;
		const DWORD attributes = GetFileAttributesW(path.c_str());
		if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
			return std::nullopt;
		const auto text = read_file(path, largest_manifest);
		return text ? parse_manifest(*text) : std::nullopt;
	}

	static bool belongs_to(const fs::path& folder, game_id id) {
		const auto manifest = read_manifest(folder);
		return manifest && manifest->m_game_id == id;
	}

	static store_result result_of(DWORD error) {
		switch (error) {
		case ERROR_SHARING_VIOLATION:
		case ERROR_LOCK_VIOLATION:
		case ERROR_USER_MAPPED_FILE:
			return store_result::in_use;
		default:
			return store_result::no_access;
		}
	}

	// again for a while, as long as somebody has it open
	template <typename fn>
	static store_result patiently(std::chrono::milliseconds patience, fn&& attempt) {
		const auto last = std::chrono::steady_clock::now() + patience;
		for (;;) {
			const auto result = attempt();
			if (result != store_result::in_use || std::chrono::steady_clock::now() >= last)
				return result;
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}
	}

	static bool mark_deleted(HANDLE file) {
		// at once, also while somebody who allows it has the file open. before windows 10 1809 only the second call exists
		FILE_DISPOSITION_INFO_EX now{ FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_POSIX_SEMANTICS | FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE };
		FILE_DISPOSITION_INFO later{ TRUE };
		return SetFileInformationByHandle(file, FileDispositionInfoEx, &now, sizeof(now)) || SetFileInformationByHandle(file, FileDispositionInfo, &later, sizeof(later));
	}

	static store_result delete_listed(const fs::path& folder, game_id id) {
		if (!is_real_folder(folder))
			return store_result::refused;
		const auto manifest = read_manifest(folder);
		if (!manifest || manifest->m_game_id != id)
			return store_result::refused;

		// all of them are open before the first one goes. the manifest is the last, so what goes wrong stays in the list
		std::vector<file_handle> files;
		std::vector<fs::path> names;
		for (const auto& file : manifest->m_files)
			names.push_back(folder / file.m_name);
		names.push_back(folder / manifest_name);
		for (const auto& name : names) {
			const HANDLE file = CreateFileW(name.c_str(), DELETE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
				FILE_FLAG_OPEN_REPARSE_POINT, nullptr); // a link goes itself, not what it leads to
			if (file != INVALID_HANDLE_VALUE)
				files.emplace_back(file, &CloseHandle);
			else if (const DWORD error = GetLastError(); error != ERROR_FILE_NOT_FOUND)
				return result_of(error);
		}
		for (auto& file : files) {
			if (!mark_deleted(file.get()))
				return result_of(GetLastError());
			file.reset();
		}
		RemoveDirectoryW(folder.c_str()); // refused while anything else is in it
		return store_result::done;
	}

	std::vector<s_model> list_models(const fs::path& models) {
		std::vector<s_model> result;
		for (const auto& character : folders_in(models)) {
			if (!is_ours(character))
				continue;
			for (const auto& folder : folders_in(character)) {
				auto manifest = is_ours(folder) ? read_manifest(folder) : std::nullopt;
				if (!manifest)
					continue;
				s_model model{ folder, std::move(*manifest) };
				for (const auto& file : model.m_manifest.m_files) {
					std::error_code error;
					const uint64_t bytes = fs::file_size(folder / file.m_name, error);
					if (file.m_name != saved_preview_name)
						model.m_damaged |= error || bytes != file.m_bytes;
					model.m_bytes += error ? 0 : bytes;
				}
				result.push_back(std::move(model));
			}
		}
		const auto order = [](const s_model& model) { return std::tie(model.m_manifest.m_character, model.m_manifest.m_name, model.m_folder); };
		std::sort(result.begin(), result.end(), [&](const s_model& a, const s_model& b) { return order(a) < order(b); });
		return result;
	}

	store_result remove_model(const fs::path& models, const fs::path& folder, std::chrono::milliseconds patience, game_id id) {
		const auto character = folder.parent_path();
		if (!is_real_folder(models) || character.parent_path() != models || !is_ours(character) || !is_ours(folder) || !is_real_folder(character))
			return store_result::refused;
		std::optional<c_library_lock> writer;
		if (id == game_id::genshin && !writer.emplace(models))
			return store_result::in_use;
		const auto result = patiently(patience, [&] { return delete_listed(folder, id); });
		if (result == store_result::done)
			RemoveDirectoryW(character.c_str()); // only if that was its last model
		return result;
	}

	static std::string folder_name(std::string_view name) {
		std::string result;
		for (const char c : name.substr(0, 60)) {
			const char letter = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 'a' - 'A') : c;
			if ((letter >= 'a' && letter <= 'z') || (letter >= '0' && letter <= '9'))
				result += letter;
			else if (!result.empty() && result.back() != '_')
				result += '_';
		}
		while (!result.empty() && result.back() == '_')
			result.pop_back();
		return is_plain_name(result) ? result : "model" + (result.empty() ? "" : "_" + result);
	}

	bool wardrobe_destination(const fs::path& folder, const s_wardrobe_catalog& catalog) {
		const auto model = to_text(folder.filename());
		constexpr std::string_view prefix = "wardrobe_";
		if (model.size() == prefix.size() + 64 && _strnicmp(model.c_str(), prefix.data(), prefix.size()) == 0 &&
			model.find_first_not_of("0123456" "789abcdefABCDEF", prefix.size()) == model.npos)
			return true;
		const auto character = to_text(folder.parent_path().filename());
		for (const auto& entry : catalog.m_wardrobes)
			if (_stricmp(character.c_str(), entry.m_character_id.c_str()) == 0)
				for (const auto& preset : entry.m_presets)
					if (_stricmp(model.c_str(), preset.m_model.c_str()) == 0)
						return true;
		return false;
	}

	s_model_place find_place(const fs::path& models, std::string_view character_id, std::string_view name, game_id id) {
		if (!is_id(character_id))
			return {};
		const auto character = models / character_id;
		const auto catalog = id == game_id::genshin ? model_wardrobes(models) : std::nullopt;
		if (id == game_id::genshin && !catalog)
			return {};
		const auto reserved = [&](const fs::path& folder) { return catalog && wardrobe_destination(folder, *catalog); };
		for (const auto& folder : folders_in(character)) {
			const auto manifest = is_ours(folder) ? read_manifest(folder) : std::nullopt;
			if (manifest && manifest->m_game_id == id && manifest->m_name == name && !reserved(folder))
				return { folder, true };
		}

		const auto wanted = folder_name(name);
		auto folder = character / wanted;
		std::error_code ignored;
		for (int number = 2; fs::exists(fs::symlink_status(folder, ignored)) || reserved(folder); ++number)
			folder = character / (wanted + "_" + std::to_string(number));
		return { folder, false };
	}

	fs::path make_work_folder(const fs::path& models) {
		for (int i = 0; i < 10; ++i) {
			const auto work = models / (std::wstring(work_prefix) + from_utf8(random_name()));
			if (CreateDirectoryW(work.c_str(), nullptr))
				return work;
			if (GetLastError() != ERROR_ALREADY_EXISTS)
				break;
		}
		return {};
	}

	void drop_work_folder(const fs::path& work) {
		if (!work.filename().native().starts_with(work_prefix) || !is_real_folder(work))
			return;
		std::error_code error;
		std::vector<fs::path> files;
		for (fs::directory_iterator entry(work, error), end; !error && entry != end; entry.increment(error))
			files.push_back(entry->path());
		for (const auto& file : files)
			DeleteFileW(file.c_str()); // refuses folders
		RemoveDirectoryW(work.c_str());
	}

	static store_result move_folder(const fs::path& from, const fs::path& to, game_id id) {
		if (!is_real_folder(from) || !belongs_to(from, id))
			return store_result::refused;
		if (MoveFileExW(from.c_str(), to.c_str(), 0))
			return store_result::done;
		// windows also calls it "access denied" when a file in the folder is open
		const DWORD error = GetLastError();
		return error == ERROR_ACCESS_DENIED ? store_result::in_use : result_of(error);
	}

	store_result place_model(const fs::path& models, const fs::path& work, const fs::path& place, std::chrono::milliseconds patience, game_id id) {
		const auto character = place.parent_path();
		if (!is_real_folder(models) || character.parent_path() != models || !is_ours(character) || !is_ours(place) ||
			work.parent_path() != models || !work.filename().native().starts_with(work_prefix) || !is_real_folder(work) || !belongs_to(work, id))
			return store_result::refused;
		std::optional<c_library_lock> writer;
		if (id == game_id::genshin) {
			if (!writer.emplace(models))
				return store_result::in_use;
			// the catalog can change between the name lookup and the end of conversion
			const auto catalog = model_wardrobes(models);
			if (!catalog || wardrobe_destination(place, *catalog))
				return store_result::refused;
		}
		CreateDirectoryW(character.c_str(), nullptr);
		if (!is_real_folder(character))
			return store_result::no_access;

		if (!is_real_folder(place))
			return patiently(patience, [&] { return move_folder(work, place, id); });

		const auto old = models / (std::wstring(old_prefix) + from_utf8(random_name()) + L"-" + place.filename().native());
		if (const auto result = patiently(patience, [&] { return move_folder(place, old, id); }); result != store_result::done)
			return result;
		if (const auto result = patiently(patience, [&] { return move_folder(work, place, id); }); result != store_result::done) {
			patiently(patience, [&] { return move_folder(old, place, id); });
			return result;
		}
		delete_listed(old, id); // what is left of it goes at the next start
		return store_result::done;
	}

	void tidy_models(const fs::path& models, game_id id) {
		if (!is_real_folder(models))
			return;
		std::optional<c_library_lock> writer;
		if (id == game_id::genshin && !writer.emplace(models))
			return;
		for (const auto& folder : folders_in(models)) {
			const auto name = folder.filename().native();
			if (name.starts_with(old_prefix) && name.size() > old_prefix.size() + random_length + 1) {
				const auto manifest = read_manifest(folder);
				if (!manifest || manifest->m_game_id != id)
					continue;
				const auto character = models / manifest->m_character_id;
				const auto place = character / name.substr(old_prefix.size() + random_length + 1);
				if (!is_ours(character) || !is_ours(place))
					continue;
				CreateDirectoryW(character.c_str(), nullptr);
				if (!is_real_folder(character))
					continue;
				if (!is_real_folder(place))
					move_folder(folder, place, id);
				else if (belongs_to(place, id))
					delete_listed(folder, id);
			} else if (name.starts_with(work_prefix)) {
				std::error_code error;
				const auto changed = fs::last_write_time(folder, error);
				if (!error && fs::file_time_type::clock::now() - changed > std::chrono::hours(24) && belongs_to(folder, id))
					drop_work_folder(folder); // a younger one can belong to a second window
			}
		}
	}
}
