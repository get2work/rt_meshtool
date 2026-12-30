// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/library.h"

#include <Windows.h>
#include <algorithm>
#include <system_error>

#include "core/build/guard.h"
#include "core/game/game.h"
#include "core/game/hash.h"
#include "core/json.h"
#include "core/manifest.h"
#include "core/version.h"
#include "system/files.h"
#include "system/model_store.h"
#include "system/scripts_folder.h"

namespace fs = std::filesystem;

namespace rt_meshtool {
	namespace {
		constexpr size_t piece = 16 * 1024 * 1024;

		struct s_entry {
			std::string m_character, m_model, m_sha;
			uint64_t m_bytes = 0;
			std::vector<uint32_t> m_prefabs;
			byte_buffer m_data;
		};

		// a new name, then rename over the old one, so nobody reads a half-written file
		std::optional<s_problem> write_renamed(const fs::path& target, byte_view data) {
			const auto temp = target.parent_path() / (L"_tmp-" + from_utf8(random_name()) + target.extension().native());
			const HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (file == INVALID_HANDLE_VALUE)
				return s_problem{ problem_kind::no_access, to_utf8(target.filename().native()), 0, "windows error " + std::to_string(GetLastError()) };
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
			if (!error && !MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING))
				error = GetLastError();
			if (!error)
				return std::nullopt;
			DeleteFileW(temp.c_str());
			if (error == ERROR_DISK_FULL || error == ERROR_HANDLE_DISK_FULL)
				return s_problem{ problem_kind::disk_full, std::to_string(data.size() / (1024 * 1024) + 1) + " MB" };
			return s_problem{ problem_kind::no_access, to_utf8(target.filename().native()), 0, "windows error " + std::to_string(error) };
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

		s_library_result build_library(const s_library_request& request, const progress_callback& progress, std::stop_token cancel) {
			const auto report = [&](convert_stage stage, float fraction) {
				if (cancel.stop_requested())
					throw s_cancelled{};
				if (progress)
					progress({ stage, fraction });
			};
			report(convert_stage::reading_game, 0.f);
			if (request.m_scripts.empty())
				throw s_refused{ { problem_kind::internal, {}, 0, "the scripts folder is not known" } };
			const auto models = models_folder(request.m_scripts);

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

			std::vector<s_entry> entries;
			std::vector<s_problem> warnings;
			uint64_t total = host.size();
			const auto listed = list_models(models);
			for (size_t i = 0; i < listed.size(); ++i) {
				report(convert_stage::building_model, 0.15f + 0.55f * static_cast<float>(i) / static_cast<float>((std::max)(size_t{ 1 }, listed.size())));
				const auto& model = listed[i];
				const auto& manifest = model.m_manifest;
				const auto name = to_utf8(model.m_folder.filename().native());
				const auto skip = [&](const std::string& text) { warnings.push_back({ problem_kind::file_damaged, name, 0, {}, false, text }); };
				if (manifest.m_game_id != game_id::genshin) {
					skip(name + " was left out of the library: it was made for another game.");
					continue;
				}
				if (model.m_damaged) {
					skip(name + " was left out of the library: its files are missing or changed.");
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
					skip(name + " was left out of the library: its model.blk is missing or changed.");
					continue;
				}
				if (total + size > request.m_max_bytes) {
					const auto limit = request.m_max_bytes == library_max_bytes ? std::string("1 GB") : std::to_string(request.m_max_bytes / (1024 * 1024)) + " MB";
					throw s_refused{ { problem_kind::not_supported, {}, 0, {}, true, "The library would be over " + limit + ". Remove models you do not use, then try again." } };
				}
				const auto content = read_file(block, static_cast<size_t>(size));
				if (!content || content->size() != size) {
					skip(name + " was left out of the library: its model.blk cannot be read.");
					continue;
				}
				const auto sha = sha256(byte_view(reinterpret_cast<const uint8_t*>(content->data()), content->size()));
				if (sha != file->m_sha256) {
					skip(name + " was left out of the library: its model.blk does not match its manifest.");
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
				total += size;
				entries.push_back({ to_utf8(model.m_folder.parent_path().filename().native()), name, sha, size, std::move(prefabs), byte_buffer(content->begin(), content->end()) });
			}

			report(convert_stage::saving, 0.75f);
			c_writer library;
			library.reserve(static_cast<size_t>(total));
			library.add(host);
			std::vector<uint64_t> offsets;
			for (const auto& entry : entries) {
				offsets.push_back(library.size());
				library.add(entry.m_data);
			}
			const auto bytes = library.take();
			const auto sha = sha256(bytes);
			const auto file = sha.substr(0, 8) + ".blk";

			const auto live = models / "_live";
			std::error_code error;
			fs::create_directories(live, error);
			if (error)
				throw s_refused{ { problem_kind::no_access, {}, 0, "the library folder cannot be made" } };
			const auto target = live / from_utf8(file);
			bool wrote = false;
			if (!fs::exists(target, error)) {
				if (const auto problem = write_renamed(target, bytes))
					throw s_refused{ *problem };
				wrote = true;
			}
			report(convert_stage::saving, 0.9f);
			// the last one: without it nobody knows which library is the current one
			const auto text = library_text(request.m_scripts, file, bytes.size(), sha, entries, offsets);
			if (const auto problem = write_renamed(live / "library.json", byte_view(reinterpret_cast<const uint8_t*>(text.data()), text.size())))
				throw s_refused{ *problem };
			if (!request.m_game_running) // the game keeps the file it opened
				for (const auto& entry : fs::directory_iterator(live, error)) {
					if (error)
						break;
					if (entry.path().extension() == ".blk" && entry.path().filename() != target.filename())
						fs::remove(entry.path(), error);
				}
			report(convert_stage::saving, 1.f);

			s_library_result result;
			result.m_changed = wrote;
			result.m_restart = request.m_game_running && wrote;
			result.m_file = file;
			result.m_bytes = bytes.size();
			result.m_problems = std::move(warnings);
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
			result.m_status = cancel.stop_requested() ? convert_status::cancelled : convert_status::failed;
			result.m_problems.insert(result.m_problems.begin(), std::move(*failure));
		}
		explain(result.m_problems);
		return result;
	}
}