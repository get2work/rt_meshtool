// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/library.h"

#include <Windows.h>
#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <system_error>
#include <utility>

#include "core/build/guard.h"
#include "core/game/game.h"
#include "core/game/hash.h"
#include "core/json.h"
#include "core/manifest.h"
#include "core/version.h"
#include "system/files.h"
#include "system/model_store.h"
#include "system/scripts_folder.h"
#include "system/wardrobe_store.h"

namespace fs = std::filesystem;

namespace rt_meshtool {
	namespace {
		constexpr size_t piece = 16 * 1024 * 1024;

		struct s_entry {
			std::string m_character, m_model, m_sha;
			uint64_t m_bytes = 0;
			std::vector<uint32_t> m_prefabs;
			std::string m_data;
			std::string m_outfit;
		};

		constexpr size_t largest_json = 16 * 1024 * 1024;
		using file_handle = std::unique_ptr<void, decltype(&CloseHandle)>;

		byte_view bytes_of(std::string_view text) {
			return { reinterpret_cast<const uint8_t*>(text.data()), text.size() };
		}

		void ensure_folder(const fs::path& path) {
			std::error_code error;
			if (check_directory(path) == folder_state::gone)
				fs::create_directories(path, error);
			if (error || check_directory(path) != folder_state::good)
				throw s_refused{ { problem_kind::no_access, {}, 0, "the library folder cannot be made or is a link" } };
		}

		bool plain_file(const fs::path& path) {
			const DWORD attributes = GetFileAttributesW(path.c_str());
			std::error_code error;
			return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
				fs::hard_link_count(path, error) == 1 && !error;
		}

		// Keep existing files stable through staging. Only a missing leaf is a new file.
		file_handle hold_existing(const fs::path& path, bool directory = false) {
			const HANDLE opened = CreateFileW(path.c_str(), directory ? FILE_READ_ATTRIBUTES : GENERIC_READ,
				directory ? FILE_SHARE_READ | FILE_SHARE_WRITE : FILE_SHARE_READ, nullptr, OPEN_EXISTING,
				FILE_FLAG_OPEN_REPARSE_POINT | (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0), nullptr);
			if (opened == INVALID_HANDLE_VALUE) {
				if (!directory && GetLastError() == ERROR_FILE_NOT_FOUND)
					return file_handle(nullptr, &CloseHandle);
				throw s_refused{ { problem_kind::no_access, to_text(path.filename()), 0, "cannot open the previous library" } };
			}
			file_handle handle(opened, &CloseHandle);
			BY_HANDLE_FILE_INFORMATION info{};
			if (!GetFileInformationByHandle(opened, &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
				((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != directory || (!directory && info.nNumberOfLinks != 1))
				throw s_refused{ { problem_kind::no_access, to_text(path.filename()), 0, "not a regular library file or folder" } };
			return handle;
		}

		std::string read_json(const fs::path& path, size_t most) {
			auto text = read_file(path, most);
			if (!text)
				throw s_refused{ { problem_kind::no_access, to_text(path.filename()), 0, "cannot read the previous file" } };
			return std::move(*text);
		}

		// Stage every write, including the old index for rollback, before the first rename.
		class c_pending_file {
		public:
			c_pending_file() = default;
			c_pending_file(const c_pending_file&) = delete;
			c_pending_file& operator=(const c_pending_file&) = delete;
			~c_pending_file() {
				if (m_owned)
					DeleteFileW(m_temp.c_str());
			}

			void write(const fs::path& target, byte_view data) {
				m_temp = target.parent_path() / (L"_tmp-" + from_utf8(random_name()) + target.extension().native());
				const HANDLE file = CreateFileW(m_temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
				if (file == INVALID_HANDLE_VALUE)
					throw s_refused{ { problem_kind::no_access, to_text(target.filename()), 0, "cannot make a temporary file" } };
				m_owned = true;
				DWORD error = 0;
				for (size_t done = 0; done < data.size() && !error;) {
					const auto count = static_cast<DWORD>((std::min)(piece, data.size() - done));
					DWORD written = 0;
					if (!WriteFile(file, data.data() + done, count, &written, nullptr))
						error = GetLastError();
					else if (written != count)
						error = ERROR_DISK_FULL;
					done += written;
				}
				if (!error && !FlushFileBuffers(file))
					error = GetLastError();
				if (!CloseHandle(file) && !error)
					error = GetLastError();
				if (error == ERROR_DISK_FULL || error == ERROR_HANDLE_DISK_FULL)
					throw s_refused{ { problem_kind::disk_full, std::to_string(data.size() / (1024 * 1024) + 1) + " MB" } };
				if (error)
					throw s_refused{ { problem_kind::no_access, to_text(target.filename()), 0, "windows error " + std::to_string(error) } };
			}

			bool publish(const fs::path& target, bool replace) noexcept {
				if (!MoveFileExW(m_temp.c_str(), target.c_str(), replace ? MOVEFILE_REPLACE_EXISTING : 0))
					return false;
				m_owned = false;
				return true;
			}

			void keep() noexcept { m_owned = false; }

		private:
			fs::path m_temp;
			bool m_owned = false;
		};

		// A reader may briefly hold the new index without delete sharing.
		bool restore_index(const fs::path& index, c_pending_file* rollback) noexcept {
			for (int attempt = 0; ; ++attempt) {
				if (rollback ? rollback->publish(index, true) : DeleteFileW(index.c_str()) != FALSE)
					return true;
				const auto error = GetLastError();
				if (attempt >= 20 || (error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION))
					return false;
				Sleep(100);
			}
		}

		void remove_old_blocks(const fs::path& live, const fs::path& target) {
			const auto current = target.filename().native();
			std::error_code error;
			for (fs::directory_iterator entry(live, error), end; !error && entry != end; entry.increment(error)) {
				const auto& path = entry->path();
				const auto name = path.filename().native();
				if (name != current && name.size() == 12 && name.ends_with(L".blk") && name.find_first_not_of(L"0123456" L"789abcdef") == 8 && plain_file(path))
					DeleteFileW(path.c_str());
			}
		}

		std::string library_text(const fs::path& scripts, const std::string& file, uint64_t bytes, const std::string& sha, const std::vector<s_entry>& entries, const std::vector<uint64_t>& offsets) {
			std::string models;
			for (size_t i = 0; i < entries.size(); ++i) {
				const auto& entry = entries[i];
				std::string prefabs;
				for (const auto id : entry.m_prefabs)
					prefabs += (prefabs.empty() ? "" : ", ") + std::to_string(id);
				models += (models.empty() ? "" : ", ") + std::string("{ \"character\": ") + json_text(entry.m_character) + ", \"model\": " + json_text(entry.m_model) +
					", \"offset\": " + std::to_string(offsets[i]) + ", \"bytes\": " + std::to_string(entry.m_bytes) + ", \"sha256\": " + json_text(entry.m_sha) +
					", \"prefab_bundles\": [" + prefabs + "] }";
			}
			return "{ \"format\": 1, \"app\": " + json_text(version()) + ", \"root\": " + json_text(to_text(scripts)) + ", \"file\": " + json_text(file) +
				", \"bytes\": " + std::to_string(bytes) + ", \"sha256\": " + json_text(sha) + ", \"host_block\": " + std::to_string(library_host_block) +
				", \"host_bytes\": " + std::to_string(library_host_bytes) + ", \"models\": [" + models + "] }";
		}

		enum class model_health { good, damaged, uncertain };

		model_health check_files(const s_model& model) {
			// list_models also sets m_damaged on a failed size query
			if (model.m_damaged || check_directory(model.m_folder) != folder_state::good || !plain_file(model.m_folder / manifest_name))
				return model_health::uncertain;
			for (const auto& file : model.m_manifest.m_files) {
				if (file.m_name == saved_preview_name)
					continue;
				const auto path = model.m_folder / file.m_name;
				if (!plain_file(path))
					return model_health::uncertain;
				if (file.m_name != model_name) {
					const auto content = read_file(path, static_cast<size_t>((std::min)(file.m_bytes, library_max_bytes)));
					if (!content)
						return model_health::uncertain;
					if (content->size() != file.m_bytes || sha256(bytes_of(*content)) != file.m_sha256)
						return model_health::damaged;
				}
			}
			return model_health::good;
		}

		// an incomplete listing or a transient read failure is not evidence of removal
		bool confirmed_loss(const fs::path& folder) {
			const auto state = check_directory(folder);
			if (state != folder_state::good)
				return state == folder_state::gone;
			const auto path = folder / manifest_name;
			const auto description = hold_existing(path);
			if (!description || fs::file_size(path) > largest_json)
				return true;
			const auto manifest = parse_manifest(read_json(path, largest_json));
			if (!manifest)
				return true;
			for (const auto& file : manifest->m_files) {
				if (file.m_name == saved_preview_name)
					continue;
				const auto source = folder / file.m_name;
				const auto held = hold_existing(source);
				if (!held || fs::file_size(source) != file.m_bytes)
					return true;
			}
			return false;
		}

		void check_size(uint64_t used, uint64_t extra, const s_library_request& request) {
			const auto maximum = (std::min)(library_max_bytes, request.m_max_bytes);
			if (used > maximum || extra > maximum - used) {
				const auto limit = maximum == library_max_bytes ? std::string("1 GB") : std::to_string(maximum / (1024 * 1024)) + " MB";
				throw s_refused{ { problem_kind::not_supported, {}, 0, {}, true, "The library would be over " + limit + ". Remove models you do not use, then try again." } };
			}
			if (request.m_reviewed_bytes && used + extra > *request.m_reviewed_bytes)
				throw s_refused{ { problem_kind::not_supported, {}, 0, {}, true, "The library would be larger than reviewed. Review the wardrobe again." } };
		}

		using previous_models = std::map<std::pair<std::string, std::string>, std::pair<std::string, uint64_t>>;

		bool valid_digest(std::string_view text) {
			return text.size() == 64 && text.find_first_not_of("0123456" "789abcdef") == text.npos;
		}

		bool read_previous_models(const s_json& index, previous_models& known) {
			const auto& digest = index["sha256"].m_text;
			const auto& models = index["models"];
			if (index.m_members.size() != 9 || index["format"].whole() != 1 || index["app"].m_text.empty() || index["root"].m_text.empty() ||
				!valid_digest(digest) || index["file"].m_text != digest.substr(0, 8) + ".blk" || models.m_kind != s_json::kind::list ||
				index["host_block"].whole() != library_host_block || index["host_bytes"].whole() != library_host_bytes)
				return false;

			uint64_t offset = library_host_bytes;
			for (const auto& item : models.m_list) {
				const auto& character = item["character"].m_text;
				const auto& model = item["model"].m_text;
				const auto& sha = item["sha256"].m_text;
				const auto bytes = item["bytes"].whole();
				const auto& prefabs = item["prefab_bundles"].m_list;
				if (item.m_members.size() != 6 || !is_id(character) || character.starts_with('_') || !is_plain_name(model) || model.starts_with('_') ||
					!valid_digest(sha) || !bytes || !*bytes || *bytes > library_max_bytes - offset || item["offset"].whole() != offset || prefabs.empty())
					return false;
				for (const auto& prefab : prefabs)
					if (prefab.whole().value_or(UINT64_MAX) > UINT32_MAX)
						return false;
				if (!known.emplace(std::pair{ character, model }, std::pair{ sha, *bytes }).second)
					return false;
				offset += *bytes;
			}
			return index["bytes"].whole() == offset;
		}

		std::string updated_catalog(const fs::path& path, bool existing, const std::optional<std::string>& previous, const s_wardrobe_entry* replacement,
			const std::vector<s_entry>& entries, const std::set<fs::path>& checked, const std::string& sha, std::vector<s_problem>& warnings) {
			s_wardrobe_catalog catalog;
			previous_models known;
			if (existing) {
				auto parsed = parse_wardrobe_catalog(read_json(path, wardrobe_catalog_max_bytes));
				if (!parsed)
					throw s_refused{ { problem_kind::file_damaged, "wardrobes.json", 0, "the wardrobe catalog is invalid and was left unchanged" } };
				catalog = std::move(*parsed);
			}
			if (!catalog.m_wardrobes.empty()) {
				const auto index = previous ? parse_json(*previous) : std::nullopt;
				if (!index || !read_previous_models(*index, known))
					throw s_refused{ { problem_kind::file_damaged, "library.json", 0, {}, true,
						"The previous library index is missing or invalid. Restore it before rebuilding so wardrobe presets can be verified." } };
				if ((*index)["sha256"].m_text != catalog.m_library_sha256)
					warnings.push_back({ problem_kind::file_damaged, "wardrobes.json", 0, {}, false,
						"The wardrobe catalog was out of date. Its presets were checked against the library." });
			}

			const auto models = path.parent_path().parent_path();
			for (const auto& wardrobe : catalog.m_wardrobes) {
				if (replacement && replacement->m_id == wardrobe.m_id)
					continue;
				for (const auto& preset : wardrobe.m_presets) {
					const auto folder = models / wardrobe.m_character_id / preset.m_model;
					if (!checked.contains(folder) && !confirmed_loss(folder))
						throw s_refused{ { problem_kind::no_access, preset.m_model, 0, {}, true,
							"A wardrobe preset could not be checked. Close other programs and rebuild the library again." } };
				}
			}

			// Even a matching catalog digest cannot tell whether a deleted preset's folder has been reused.
			std::vector<s_wardrobe_model> included;
			for (const auto& entry : entries) {
				const auto row = known.find({ entry.m_character, entry.m_model });
				if (row == known.end() || row->second.first != entry.m_sha || row->second.second != entry.m_bytes) {
					if (!replacement || replacement->m_character_id != entry.m_character || replacement->m_outfit_id != entry.m_outfit ||
						std::ranges::find(replacement->m_presets, entry.m_model, &s_wardrobe_reference::m_model) == replacement->m_presets.end())
						continue;
				}
				included.push_back({ entry.m_character, entry.m_outfit, entry.m_model });
			}
			catalog.m_library_sha256 = sha;
			if (!reconcile_wardrobes(catalog, included, replacement))
				throw s_refused{ { problem_kind::file_damaged, "wardrobes.json", 0, {}, true, "The wardrobe is invalid or a selected preset is missing from the library." } };
			auto text = wardrobe_catalog_text(catalog);
			if (text.empty() || text.size() > wardrobe_catalog_max_bytes)
				throw s_refused{ { problem_kind::not_supported, "wardrobes.json", 0, "the wardrobe catalog is invalid or too large" } };
			return text;
		}

		s_library_result build_library(const s_library_request& request, const progress_callback& progress, std::stop_token cancel) {
			const auto report = [&](convert_stage stage, float fraction) {
				if (cancel.stop_requested())
					throw s_cancelled{};
				if (progress) {
					progress({ stage, fraction });
					if (cancel.stop_requested())
						throw s_cancelled{};
				}
			};
			report(convert_stage::reading_game, 0.f);
			if (request.m_scripts.empty())
				throw s_refused{ { problem_kind::internal, {}, 0, "the scripts folder is not known" } };
			const auto models = fs::absolute(models_folder(request.m_scripts));
			if (!request.m_host.empty() && request.m_host.size() != library_host_bytes)
				throw s_refused{ { problem_kind::game_unreadable, {}, 0, "the supplied host block has another size than expected" } };

			// made-data tests give the host bytes and the mapping, so no game is needed
			std::unique_ptr<c_game> game;
			if (request.m_host.empty() || !request.m_bundle_of) {
				if (request.m_game.empty())
					throw s_refused{ { problem_kind::game_unknown, {}, 0, "the game's folder is needed to build the library" } };
				game = std::make_unique<c_game>(request.m_game);
			}
			byte_buffer host = request.m_host;
			if (host.empty()) {
				const auto rows = game->bundles();
				const auto found = std::find_if(rows.begin(), rows.end(), [](const s_bundle_row& row) { return row.m_block == library_host_block; });
				if (found == rows.end() || found->m_offset != 0)
					throw s_refused{ { problem_kind::game_unreadable, {}, 0, "the game's host block is not one bundle at its start" } };
				const auto content = read_file(game->block_file(library_host_block), 64 * 1024);
				if (!content)
					throw s_refused{ { problem_kind::game_unreadable, {}, 0, "the game's host block cannot be read" } };
				host.assign(content->begin(), content->end());
			}
			if (host.size() != library_host_bytes)
				throw s_refused{ { problem_kind::game_unreadable, {}, 0, "the game's host block has another size than expected" } };
			auto bundle_of = request.m_bundle_of;
			if (!bundle_of)
				bundle_of = [&game](uint64_t hash) { return game->bundle_of(hash); };
			report(convert_stage::reading_game, 0.1f);
			check_size(0, host.size(), request);
			ensure_folder(models);
			const c_library_lock lock(models);
			if (!lock)
				throw s_refused{ { problem_kind::no_access, {}, 0, {}, true, "The models folder is busy or unavailable. Try again." } };

			std::set<fs::path> checked;
			std::vector<s_entry> entries;
			std::vector<s_problem> warnings;
			uint64_t total = host.size();
			const auto listed = list_models(models);
			for (size_t i = 0; i < listed.size(); ++i) {
				report(convert_stage::building_model, 0.15f + 0.55f * static_cast<float>(i) / static_cast<float>((std::max)(size_t{ 1 }, listed.size())));
				const auto& model = listed[i];
				const auto& manifest = model.m_manifest;
				const auto name = to_utf8(model.m_folder.filename().native());
				const auto skip = [&](const std::string& text, bool confirmed = true) {
					if (confirmed)
						checked.insert(model.m_folder);
					warnings.push_back({ problem_kind::file_damaged, name, 0, {}, false, text });
				};
				if (manifest.m_game_id != game_id::genshin) {
					skip(name + " was left out of the library: it was made for another game.");
					continue;
				}
				if (manifest.m_character_id != to_text(model.m_folder.parent_path().filename())) {
					skip(name + " was left out of the library: its character does not match its folder.");
					continue;
				}
				if (const auto health = check_files(model); health != model_health::good) {
					skip(name + " was left out of the library: its files are missing or changed.", health == model_health::damaged);
					continue;
				}
				const auto& files = manifest.m_files;
				const auto file = std::find_if(files.begin(), files.end(), [](const s_manifest_file& each) { return each.m_name == model_name; });
				if (file == files.end()) {
					skip(name + " was left out of the library: its manifest names no model.blk.");
					continue;
				}
				const auto block = model.m_folder / model_name;
				std::error_code error;
				const auto size = fs::file_size(block, error);
				if (error || size != file->m_bytes) {
					skip(name + " was left out of the library: its model.blk is missing or changed.", !error);
					continue;
				}
				std::vector<uint32_t> prefabs;
				for (const auto hash : manifest.m_prefab_hashes)
					if (const auto bundle = bundle_of(hash))
						prefabs.push_back(*bundle);
				std::sort(prefabs.begin(), prefabs.end());
				prefabs.erase(std::unique(prefabs.begin(), prefabs.end()), prefabs.end());
				if (prefabs.empty()) {
					skip(name + " was left out of the library: it was made for another game version.");
					continue;
				}
				check_size(total, size, request);
				auto content = read_file(block, static_cast<size_t>(size));
				if (!content || content->size() != size) {
					skip(name + " was left out of the library: its model.blk cannot be read.", false);
					continue;
				}
				const auto sha = sha256(bytes_of(*content));
				if (sha != file->m_sha256) {
					skip(name + " was left out of the library: its model.blk does not match its manifest.");
					continue;
				}
				checked.insert(model.m_folder);
				total += size;
				entries.push_back({ manifest.m_character_id, name, sha, size, std::move(prefabs), std::move(*content), manifest.m_outfit_id });
			}

			report(convert_stage::saving, 0.75f);
			c_writer library;
			library.reserve(static_cast<size_t>(total));
			library.add(host);
			std::vector<uint64_t> offsets;
			for (auto& entry : entries) {
				offsets.push_back(library.size());
				library.add(bytes_of(entry.m_data));
				std::string{}.swap(entry.m_data);
			}
			const auto bytes = library.take();
			const auto sha = sha256(bytes);
			const auto file = sha.substr(0, 8) + ".blk";

			report(convert_stage::saving, 0.9f);
			const auto live = models / "_live";
			const auto target = live / from_utf8(file), index = live / "library.json", wardrobes = live / "wardrobes.json";
			const auto state = check_directory(live);
			if (state != folder_state::good && state != folder_state::gone)
				throw s_refused{ { problem_kind::no_access, "_live", 0, "the library folder is inaccessible or a link" } };
			file_handle directory(nullptr, &CloseHandle), old_index(nullptr, &CloseHandle), old_catalog(nullptr, &CloseHandle);
			if (state == folder_state::good) {
				directory = hold_existing(live, true);
				old_index = hold_existing(index);
				old_catalog = hold_existing(wardrobes);
			}
			const bool has_index = old_index != nullptr, has_catalog = old_catalog != nullptr;
			const bool sync = has_catalog || request.m_wardrobe.has_value();
			std::optional<std::string> previous;
			std::string catalog;
			if (sync) {
				if (has_index)
					previous = read_json(index, largest_json);
				catalog = updated_catalog(wardrobes, has_catalog, previous, request.m_wardrobe ? &*request.m_wardrobe : nullptr, entries, checked, sha, warnings);
			}
			const auto text = library_text(request.m_scripts, file, bytes.size(), sha, entries, offsets);
			if (!directory) {
				ensure_folder(live);
				directory = hold_existing(live, true);
			}
			c_pending_file block, next_index, next_catalog, rollback;
			const auto current_block = hold_existing(target);
			const bool wrote = !current_block;
			if (wrote) {
				block.write(target, bytes);
			} else {
				const auto current = read_file(target, bytes.size());
				if (!current || current->size() != bytes.size() || sha256(bytes_of(*current)) != sha)
					throw s_refused{ { problem_kind::file_damaged, file, 0, "the existing block does not match its full library hash" } };
			}
			next_index.write(index, bytes_of(text));
			if (sync) {
				next_catalog.write(wardrobes, bytes_of(catalog));
				if (previous)
					rollback.write(index, bytes_of(*previous));
			}

			s_library_result result;
			result.m_changed = wrote;
			result.m_restart = request.m_game_running && wrote;
			result.m_file = file;
			result.m_bytes = bytes.size();
			result.m_problems = std::move(warnings);
			result.m_sha256 = sha;
			explain(result.m_problems);

			// No callbacks or cancellation between the first rename and commit or rollback.
			if (cancel.stop_requested())
				throw s_cancelled{};
			if (wrote && !block.publish(target, false))
				throw s_refused{ { problem_kind::no_access, file, 0, "cannot publish the library block" } };
			old_index.reset();
			if (!next_index.publish(index, has_index)) {
				if (wrote)
					DeleteFileW(target.c_str());
				throw s_refused{ { problem_kind::no_access, "library.json", 0, "cannot publish the library index" } };
			}
			old_catalog.reset();
			if (sync && !next_catalog.publish(wardrobes, has_catalog)) {
				if (!restore_index(index, previous ? &rollback : nullptr)) {
					rollback.keep();
					throw s_refused{ { problem_kind::no_access, "library.json", 0, {}, true,
						"The wardrobe could not be saved and the library index could not be restored. Close other programs and rebuild the library." } };
				}
				if (wrote)
					DeleteFileW(target.c_str());
				throw s_refused{ { problem_kind::no_access, "wardrobes.json", 0, "cannot publish the wardrobe catalog" } };
			}

			// A late stop or a failing observer must not trigger a rollback of the installed models.
			try {
				if (!request.m_game_running)
					remove_old_blocks(live, target);
				if (progress)
					progress({ convert_stage::saving, 1.f });
			} catch (...) {
				// Already committed.
			}
			return result;
		}
	}

	s_library_result rebuild_library(const s_library_request& request, const progress_callback& progress, std::stop_token cancel) {
		s_library_result result;
		auto failure = guarded([&] {
			try {
				result = build_library(request, progress, cancel);
				result.m_status = convert_status::done;
			} catch (const s_cancelled&) {
				result.m_status = convert_status::cancelled;
			}
		});
		if (failure) {
			result.m_status = convert_status::failed;
			result.m_problems.insert(result.m_problems.begin(), std::move(*failure));
			explain(result.m_problems);
		}
		return result;
	}
}