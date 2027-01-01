// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/wardrobe_store.h"

#include <Windows.h>
#include <algorithm>
#include <memory>
#include <set>
#include <system_error>
#include <thread>
#include <utility>

#include "core/build/guard.h"
#include "core/game/hash.h"
#include "core/manifest.h"
#include "system/files.h"
#include "system/scripts_folder.h"
#include "system/wardrobe_catalog.h"
#include "system/wardrobe_export.h"

namespace fs = std::filesystem;

namespace rt_meshtool {
	c_library_lock::c_library_lock(const fs::path& models) {
		std::error_code error;
		const auto absolute = models.is_absolute() ? models : fs::absolute(models, error);
		if (error || models.empty() || check_directory(absolute) != folder_state::good)
			return;
		const HANDLE opened = CreateFileW(absolute.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
			OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
		if (opened == INVALID_HANDLE_VALUE)
			return;
		std::unique_ptr<void, decltype(&CloseHandle)> folder(opened, &CloseHandle);
		BY_HANDLE_FILE_INFORMATION info{};
		if (!GetFileInformationByHandle(opened, &info) || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
			return;
		// short and long paths to the same folder must take the same lock
		const auto name = L"Global\\rt_meshtool.models." + std::to_wstring(info.dwVolumeSerialNumber) + L"." +
			std::to_wstring(info.nFileIndexHigh) + L"." + std::to_wstring(info.nFileIndexLow);
		const HANDLE mutex = CreateMutexW(nullptr, FALSE, name.c_str());
		if (!mutex)
			return;
		// never wait for a second worker that might itself be waiting for this one
		const auto acquired = WaitForSingleObject(mutex, 0);
		if (acquired == WAIT_OBJECT_0 || acquired == WAIT_ABANDONED) {
			m_mutex = mutex;
			m_folder = folder.release();
		} else
			CloseHandle(mutex);
	}

	c_library_lock::~c_library_lock() {
		if (m_mutex) {
			CloseHandle(m_folder);
			ReleaseMutex(m_mutex);
			CloseHandle(m_mutex);
		}
	}

	bool wait_for_lock(std::optional<c_library_lock>& lock, const fs::path& models, std::chrono::milliseconds patience, std::stop_token cancel) {
		const auto last = std::chrono::steady_clock::now() + patience;
		while (!lock.emplace(models)) {
			if (cancel.stop_requested() || std::chrono::steady_clock::now() >= last)
				return false;
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}
		return true;
	}

	namespace {
		constexpr size_t largest_json = 16 * 1024 * 1024;
		using file_handle = std::unique_ptr<void, decltype(&CloseHandle)>;

		void require(bool ok, const char* why) {
			if (!ok)
				throw s_refused{ { problem_kind::no_access, {}, 0, {}, true, why } };
		}

		void check_stop(std::stop_token cancel) {
			if (cancel.stop_requested())
				throw s_cancelled{};
		}

		file_handle hold(const fs::path& path, bool directory, bool backup = false) {
			const HANDLE opened = CreateFileW(path.c_str(), directory ? FILE_READ_ATTRIBUTES : GENERIC_READ | (backup ? DELETE : 0),
				directory ? FILE_SHARE_READ | FILE_SHARE_WRITE : FILE_SHARE_READ, nullptr, OPEN_EXISTING,
				FILE_FLAG_OPEN_REPARSE_POINT | (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0), nullptr);
			require(opened != INVALID_HANDLE_VALUE, "A wardrobe file or folder is missing or in use.");
			file_handle handle(opened, &CloseHandle);
			BY_HANDLE_FILE_INFORMATION info{};
			require(GetFileInformationByHandle(opened, &info) && !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
				((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == directory && (directory || info.nNumberOfLinks == 1),
				"A wardrobe file or folder is a link or has changed.");
			return handle;
		}

		std::string read_json(const fs::path& path, size_t most) {
			const auto held = hold(path, false);
			auto text = read_file(path, most);
			require(text.has_value(), "A wardrobe description cannot be read.");
			return std::move(*text);
		}

		s_wardrobe_catalog current_catalog(const fs::path& live) {
			const auto state = check_directory(live);
			if (state == folder_state::gone)
				return {};
			require(state == folder_state::good, "The library folder is not accessible or is a link.");
			const auto path = live / "wardrobes.json";
			if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND)
				return {};
			auto catalog = parse_wardrobe_catalog(read_json(path, wardrobe_catalog_max_bytes));
			require(catalog.has_value(), "The wardrobe catalog cannot be read. Nothing was replaced.");
			return std::move(*catalog);
		}

		bool work_name(const fs::path& work) {
			const auto name = work.filename().native();
			return name.starts_with(L"_new-") && name.size() == 13 && name.find_first_not_of(L"abcdefghijklmnopqrstuvwxyz234567", 5) == name.npos;
		}

		struct s_checked_model {
			std::string m_digest;
			std::vector<s_manifest_file> m_files;
		};

		std::string digest(std::string_view data) {
			return sha256({ reinterpret_cast<const uint8_t*>(data.data()), data.size() });
		}

		s_checked_model check_model(const fs::path& folder, const s_wardrobe_entry& entry, const std::string& name) {
			require(check_directory(folder) == folder_state::good, "A preset folder is missing or is a link.");
			auto text = read_json(folder / manifest_name, largest_json);
			auto manifest = parse_manifest(text);
			require(manifest && manifest->m_game_id == game_id::genshin && manifest->m_character_id == entry.m_character_id &&
				manifest->m_outfit_id == entry.m_outfit_id && manifest->m_name == name, "A model does not match this wardrobe preset.");
			for (const auto& file : manifest->m_files)
				require(file.m_name == model_name || file.m_name == card_name || file.m_name == saved_preview_name, "A preset lists an unexpected file.");
			for (const auto& item : fs::directory_iterator(folder)) {
				const auto file = to_text(item.path().filename());
				require(file == manifest_name || std::ranges::find(manifest->m_files, file, &s_manifest_file::m_name) != manifest->m_files.end(),
					"A preset folder contains other files. Move them out before replacing it.");
				const auto held = hold(item.path(), false);
			}
			return { digest(text), std::move(manifest->m_files) };
		}

		// pin the published files against changes, and only ever delete the exact originals we checked
		void pin_model(const fs::path& folder, const s_checked_model& expected, bool backup, std::vector<file_handle>& files, std::stop_token cancel) {
			const auto description = folder / manifest_name;
			auto held = hold(description, false, backup);
			const auto text = read_file(description, largest_json);
			require(text && digest(*text) == expected.m_digest, "A preset description changed during placement.");
			for (const auto& file : expected.m_files) {
				check_stop(cancel);
				const auto path = folder / file.m_name;
				if (file.m_name == saved_preview_name && GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND)
					continue;
				files.push_back(hold(path, false, backup));
				require(file.m_bytes <= library_max_bytes && fs::file_size(path) == file.m_bytes, "A preset file has changed size.");
				if (backup) {
					const auto data = read_file(path, static_cast<size_t>(file.m_bytes));
					require(data && digest(*data) == file.m_sha256,
						"An existing preset has changed. It was not replaced.");
				}
			}
			files.push_back(std::move(held));
		}

		struct s_move {
			fs::path m_work, m_folder, m_backup;
			s_checked_model m_new, m_old;
			bool m_saved = false, m_placed = false;
		};

		std::vector<s_move> plan_moves(const fs::path& models, const fs::path& character, const s_wardrobe_entry& entry,
			std::span<const s_wardrobe_place> places, std::stop_token cancel) {
			auto catalog = current_catalog(models / "_live");
			std::vector<s_wardrobe_model> selected;
			for (const auto& preset : entry.m_presets)
				selected.push_back({ entry.m_character_id, entry.m_outfit_id, preset.m_model });
			auto proposed = catalog;
			require(reconcile_wardrobes(proposed, selected, &entry), "The selection is invalid or would replace another wardrobe.");
			const auto previous = std::ranges::find(catalog.m_wardrobes, entry.m_id, &s_wardrobe_entry::m_id);
			std::vector<s_move> moves;
			std::set<fs::path> works, destinations;
			for (const auto& place : places) {
				check_stop(cancel);
				const auto model = to_text(place.m_folder.filename());
				const auto preset = std::ranges::find(entry.m_presets, model, &s_wardrobe_reference::m_model);
				require(is_id(model) && place.m_folder == character / model && destinations.insert(place.m_folder).second,
					"A wardrobe destination is invalid or repeated.");
				auto& move = moves.emplace_back();
				move.m_folder = place.m_folder;
				move.m_work = place.m_work;
				if (move.m_work.empty()) {
					require(place.m_replace && preset == entry.m_presets.end() && works.size() == entry.m_presets.size(),
						"Only an omitted preset can be retired after the selection.");
				} else {
					require(preset != entry.m_presets.end() && model == wardrobe_model_id(entry.m_id, preset->m_id) &&
						move.m_work.parent_path() == models && work_name(move.m_work) && works.insert(move.m_work).second,
						"A wardrobe source is invalid or repeated.");
					move.m_new = check_model(move.m_work, entry, preset->m_name);
				}
				if (!place.m_replace) {
					require(check_directory(move.m_folder) == folder_state::gone, "A preset destination is already taken or inaccessible.");
					continue;
				}
				require(previous != catalog.m_wardrobes.end() && previous->m_character_id == entry.m_character_id && previous->m_outfit_id == entry.m_outfit_id,
					"This wardrobe is no longer in the catalog for this character and outfit.");
				const auto old = std::ranges::find(previous->m_presets, model, &s_wardrobe_reference::m_model);
				require(old != previous->m_presets.end() && model == wardrobe_model_id(previous->m_id, old->m_id) &&
					std::ranges::find(entry.m_presets, old->m_id, &s_wardrobe_reference::m_id) == preset,
					"This destination does not belong to the preset.");
				move.m_old = check_model(move.m_folder, entry, old->m_name);
				// not an _old- folder: ordinary single-model recovery must never decide a batch's fate
				move.m_backup = models / ("_wardrobe-old-" + random_name() + "-" + model.substr(model.size() - 8));
			}
			require(works.size() == entry.m_presets.size(), "Each selected preset needs a model.");
			if (previous != catalog.m_wardrobes.end()) {
				for (const auto& old : previous->m_presets) {
					const auto folder = character / old.m_model;
					require(destinations.contains(folder) || check_directory(folder) == folder_state::gone,
						"A previous preset was not reviewed for replacement or removal.");
				}
			}
			return moves;
		}

		bool restore(const fs::path& from, const fs::path& to) noexcept {
			for (int attempt = 0; ; ++attempt) {
				if (MoveFileExW(from.c_str(), to.c_str(), 0))
					return true;
				const auto error = GetLastError();
				if (attempt >= 20 || (error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION))
					return false;
				Sleep(100);
			}
		}

		struct s_placement {
			const fs::path& m_character;
			std::vector<s_move> m_moves;
			bool& m_restore_failed;
			bool m_created = false, m_committed = false;
			file_handle m_parent{ nullptr, &CloseHandle };
			std::vector<file_handle> m_folders, m_installed, m_originals;

			void stage(std::stop_token cancel) {
				m_created = CreateDirectoryW(m_character.c_str(), nullptr) != FALSE;
				m_parent = hold(m_character, true);
				for (auto& move : m_moves) {
					check_stop(cancel);
					if (!move.m_backup.empty()) {
						require(MoveFileExW(move.m_folder.c_str(), move.m_backup.c_str(), 0) != FALSE, "An existing preset is in use or cannot be moved.");
						move.m_saved = true;
						m_folders.push_back(hold(move.m_backup, true));
						pin_model(move.m_backup, move.m_old, true, m_originals, cancel);
					}
					if (move.m_work.empty())
						continue;
					require(MoveFileExW(move.m_work.c_str(), move.m_folder.c_str(), 0) != FALSE, "A new preset is in use or cannot be placed.");
					move.m_placed = true;
					m_folders.push_back(hold(move.m_folder, true));
					pin_model(move.m_folder, move.m_new, false, m_installed, cancel);
				}
			}

			~s_placement() {
				if (m_committed) {
					FILE_DISPOSITION_INFO remove{ TRUE };
					for (auto& file : m_originals)
						SetFileInformationByHandle(file.get(), FileDispositionInfo, &remove, sizeof(remove));
				}
				m_originals.clear();
				m_installed.clear();
				m_folders.clear();
				for (auto it = m_moves.rbegin(); it != m_moves.rend(); ++it) {
					if (m_committed) {
						if (it->m_saved)
							RemoveDirectoryW(it->m_backup.c_str());
						continue;
					}
					if (it->m_placed && !restore(it->m_folder, it->m_work))
						m_restore_failed = true;
					if (it->m_saved && !restore(it->m_backup, it->m_folder))
						m_restore_failed = true;
				}
				m_parent.reset();
				if (m_created && !m_committed)
					RemoveDirectoryW(m_character.c_str());
			}
		};
	}

	std::optional<s_wardrobe_catalog> model_wardrobes(const fs::path& models) {
		std::error_code error;
		const auto absolute = models.is_absolute() ? models : fs::absolute(models, error);
		if (error)
			return std::nullopt;
		try {
			return current_catalog(absolute / "_live");
		} catch (const s_refused&) {
			return std::nullopt;
		}
	}

	s_library_result install_wardrobe(const s_library_request& request, std::span<const s_wardrobe_place> places,
		library_function* library, const progress_callback& progress, std::stop_token cancel) {
		s_library_result result;
		bool restore_failed = false;
		try {
			check_stop(cancel);
			require(library && request.m_wardrobe && !request.m_wardrobe->m_presets.empty() &&
				request.m_wardrobe->m_presets.size() <= wardrobe_max_presets && places.size() >= request.m_wardrobe->m_presets.size(),
				"The wardrobe export is incomplete.");
			const auto& entry = *request.m_wardrobe;
			const auto models = models_folder(request.m_scripts);
			require(check_directory(models) == folder_state::good && is_id(entry.m_character_id) && is_plain_name(entry.m_character_id) &&
				entry.m_character_id.front() != '_', "The wardrobe needs a local Genshin models folder and a valid character.");
			for (const auto& part : models.relative_path())
				require(_wcsicmp(part.c_str(), L"rt_sp") != 0, "Choose the Genshin scripts folder.");
			const c_library_lock writer(models);
			require(bool(writer), "Another writer is using the library. Try again later.");
			const auto character = models / entry.m_character_id;
			s_placement placement{ character, plan_moves(models, character, entry, places, cancel), restore_failed };
			placement.stage(cancel);
			check_stop(cancel);
			result = library(request, progress, cancel);
			// a late cancellation must not undo folders already referenced by the published index
			placement.m_committed = result.m_status == convert_status::done;
		} catch (const s_cancelled&) {
			result.m_status = convert_status::cancelled;
		} catch (const s_refused& failure) {
			result.m_problems.push_back(failure.m_problem);
		} catch (const std::bad_alloc&) {
			throw;
		} catch (...) {
			result.m_status = cancel.stop_requested() ? convert_status::cancelled : convert_status::failed;
		}
		if (restore_failed) {
			result.m_status = convert_status::failed;
			result.m_problems.insert(result.m_problems.begin(), { problem_kind::no_access, {}, 0, {}, true,
				"Windows blocked a rollback. Check the models folder and any _wardrobe-old- backups before trying again." });
		} else if (result.m_status == convert_status::failed && std::ranges::none_of(result.m_problems, &s_problem::m_blocks)) {
			result.m_problems.push_back({ problem_kind::internal, {}, 0, {}, true, "The wardrobe could not be published." });
		}
		return result;
	}
}
