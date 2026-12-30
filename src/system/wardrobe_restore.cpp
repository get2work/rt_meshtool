// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/wardrobe_restore.h"

#include <Windows.h>
#include <climits>
#include <map>
#include <memory>
#include <stdexcept>
#include <system_error>
#include <utility>

#include "core/build/guard.h"
#include "core/json.h"
#include "system/files.h"
#include "system/wardrobe_groups.h"
#include "system/scripts_folder.h"
#include "system/wardrobe_plans.h"
#include "system/wardrobe_store.h"

namespace fs = std::filesystem;

namespace rt_meshtool {
	namespace {
		constexpr size_t largest_index = 16 * 1024 * 1024;
		using file_handle = std::unique_ptr<void, decltype(&CloseHandle)>;

		[[noreturn]] void refuse(std::string message, problem_kind kind = problem_kind::file_damaged) {
			throw s_refused{ { kind, {}, 0, message, true, std::move(message) } };
		}

		file_handle hold(const fs::path& path, bool directory = false, bool optional = false) {
			const HANDLE opened = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, directory ? FILE_SHARE_READ | FILE_SHARE_WRITE : FILE_SHARE_READ,
				nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0), nullptr);
			if (opened == INVALID_HANDLE_VALUE) {
				if (optional && GetLastError() == ERROR_FILE_NOT_FOUND)
					return file_handle(nullptr, &CloseHandle);
				refuse("A published wardrobe file or folder is missing or in use. Check the models folder and try again.", problem_kind::no_access);
			}
			file_handle file(opened, &CloseHandle);
			BY_HANDLE_FILE_INFORMATION info{};
			if (GetFileType(opened) != FILE_TYPE_DISK || !GetFileInformationByHandle(opened, &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
				((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != directory || (!directory && info.nNumberOfLinks != 1))
				refuse("A published wardrobe file or folder is redirected. Restore the original files before editing.", problem_kind::no_access);
			return file;
		}

		bool models_available(const fs::path& models) {
			const auto state = check_directory(models);
			if (state == folder_state::gone)
				return false;
			if (state != folder_state::good || _wcsicmp(models.filename().c_str(), L"models") || _wcsicmp(models.parent_path().filename().c_str(), L"rt_genshin") ||
				std::ranges::any_of(models, [](const auto& part) { return !_wcsicmp(part.c_str(), L"rt_sp") || !_wcsicmp(part.c_str(), L"_live"); }))
				refuse("Choose a local Genshin scripts folder without links.", problem_kind::no_access);
			return true;
		}

		using model_blocks = std::map<std::pair<std::string, std::string>, s_manifest_file>;

		model_blocks read_blocks(const fs::path& live, const std::string& digest, std::string_view character = {}) {
			const auto path = live / "library.json";
			const auto index_file = hold(path);
			const auto text = read_file(path, largest_index);
			const auto parsed = text ? parse_json(*text) : std::nullopt;
			if (!parsed)
				refuse("The library index is invalid or too large. Restore library.json before editing.");
			const auto& index = *parsed;
			const auto file = digest.substr(0, 8) + ".blk";
			if (index.m_members.size() != 9 || index["format"].whole() != 1 || index["app"].m_text.empty() || index["root"].m_text.empty() ||
				index["sha256"].m_text != digest || index["file"].m_text != file || index["models"].m_kind != s_json::kind::list ||
				index["host_block"].whole() != library_host_block || index["host_bytes"].whole() != library_host_bytes)
				refuse("The wardrobe catalog and library do not match. Restore the matching library before editing.");

			model_blocks blocks;
			uint64_t offset = library_host_bytes;
			for (const auto& row : index["models"].m_list) {
				const auto& id = row["character"].m_text;
				const auto& name = row["model"].m_text;
				const auto& sha = row["sha256"].m_text;
				const auto bytes = row["bytes"].whole();
				const auto& prefabs = row["prefab_bundles"].m_list;
				if (row.m_members.size() != 6 || !is_id(id) || id.starts_with('_') || !is_plain_name(name) || name.starts_with('_') ||
					sha.size() != 64 || sha.find_first_not_of("0123456" "789abcdef") != sha.npos || row["offset"].whole() != offset ||
					!bytes || !*bytes || *bytes > library_max_bytes - offset || prefabs.empty() ||
					std::ranges::any_of(prefabs, [](const auto& prefab) { return prefab.whole().value_or(UINT64_MAX) > UINT32_MAX; }))
					refuse("A library entry is invalid. Restore the matching library index before editing.");
				offset += *bytes;
				if (!character.empty() && id != character)
					continue;
				// windows folder aliases must not give a preset two different library entries
				auto key = name;
				for (auto& c : key)
					if (c >= 'A' && c <= 'Z')
						c += 'a' - 'A';
				auto [row_at, inserted] = blocks.emplace(std::pair{ id, key }, s_manifest_file{ name, *bytes, sha });
				if (!inserted) {
					if (!character.empty())
						refuse("A model appears twice in the library. Repair the library index before editing.");
					row_at->second.m_name.clear(); // leave just the affected wardrobes ungrouped
				}
			}
			// only check metadata here; review verifies model contents on a worker
			const auto block = hold(live / file);
			if (index["bytes"].whole() != offset || fs::file_size(live / file) != offset)
				refuse("The published library has changed size. Restore the matching library before editing.");
			return blocks;
		}

		std::vector<file_handle> hold_entry(const fs::path& models, const s_wardrobe_entry& entry) {
			if (entry.m_id.size() > 64 || entry.m_name.find_first_of("/\\") != entry.m_name.npos || entry.m_character_id.size() > 64 ||
				entry.m_outfit_id.size() > 64 || !is_plain_name(entry.m_character_id) || entry.m_character_id.starts_with('_'))
				refuse("Check the published wardrobe name and IDs before editing.");
			const auto character = models / entry.m_character_id;
			std::vector<file_handle> held;
			held.push_back(hold(character, true));
			for (const auto& ref : entry.m_presets) {
				if (ref.m_id.size() > 64 || ref.m_name.find_first_of("/\\") != ref.m_name.npos || ref.m_model != wardrobe_model_id(entry.m_id, ref.m_id))
					refuse("A preset does not match its published folder. Check the wardrobe catalog before editing.");
				const auto folder = character / ref.m_model;
				held.push_back(hold(folder, true));
				held.push_back(hold(folder / manifest_name));
				held.push_back(hold(folder / model_name));
				held.push_back(hold(folder / card_name, false, true));
				held.push_back(hold(folder / saved_preview_name, false, true));
			}
			return held;
		}

		const s_manifest& check_preset(const s_model& model, const s_wardrobe_entry& entry, const s_wardrobe_reference& ref, const model_blocks& blocks) {
			const auto& saved = model.m_manifest;
			const auto block = std::ranges::find(saved.m_files, model_name, &s_manifest_file::m_name);
			const auto row = blocks.find({ entry.m_character_id, ref.m_model });
			std::error_code error;
			if (model.m_damaged || saved.m_game_id != game_id::genshin || saved.m_prefab_hashes.empty() || saved.m_name != ref.m_name ||
				saved.m_character_id != entry.m_character_id || saved.m_outfit_id != entry.m_outfit_id || block == saved.m_files.end() ||
				row == blocks.end() || row->second.m_name != ref.m_model || row->second.m_sha256 != block->m_sha256 || row->second.m_bytes != block->m_bytes ||
				fs::file_size(model.m_folder / model_name, error) != block->m_bytes || error)
				refuse(ref.m_name + ": the model and library no longer match. Restore the published model before editing.");
			for (const auto& file : saved.m_files)
				if (file.m_name != model_name && file.m_name != card_name && file.m_name != saved_preview_name)
					refuse(ref.m_name + ": check the unexpected files listed in the preset manifest.");
			return saved;
		}

		s_wardrobe_plan restore_entry(const fs::path& models, const s_inspection& found, const s_wardrobe_entry& entry, const model_blocks& blocks) {
			if (!found.m_parts.empty() || found.m_variants.empty() || found.m_variants.front().m_name != "Wardrobe")
				refuse("Open the original wardrobe mod to edit these presets.", problem_kind::not_supported);

			const auto held = hold_entry(models, entry);
			const auto character = models / entry.m_character_id;
			const auto listed = list_models(models);
			s_wardrobe_plan plan{ entry.m_id, entry.m_name, entry.m_character_id, entry.m_outfit_id };
			for (const auto& ref : entry.m_presets) {
				const auto model = std::ranges::find(listed, character / ref.m_model, &s_model::m_folder);
				if (model == listed.end())
					refuse(ref.m_name + ": restore the missing or damaged preset files before editing.");
				const auto& saved = check_preset(*model, entry, ref, blocks);

				auto& preset = plan.m_presets.emplace_back();
				preset.m_id = ref.m_id;
				preset.m_name = ref.m_name;
				const auto options = linked_options(saved, found);
				if (options)
					preset.m_options.assign(options->begin(), options->end());
				if (!valid_wardrobe_options(preset.m_options))
					refuse(ref.m_name + ": the saved choices are missing or ambiguous. Open the original wardrobe mod.", problem_kind::not_supported);
			}
			for (const auto& context : entry.m_contexts) {
				plan.m_defaults.emplace(context.m_id, context.m_default);
				for (const auto& id : context.m_presets) {
					if (id == "@original" && context.m_id == "honor")
						continue;
					const auto preset = std::ranges::find(plan.m_presets, id, &s_preset_choice::m_id);
					if (preset == plan.m_presets.end())
						refuse("Check the published context assignments before editing. Only Transformation supports the original outfit.");
					preset->m_contexts.push_back(context.m_id);
				}
			}
			return plan;
		}
	}

	std::vector<s_model_group> wardrobe_groups(const fs::path& models, std::span<const s_model* const> listed) try {
		if (listed.empty() || listed.size() > INT_MAX || !models_available(models))
			return {};
		const c_library_lock lock(models);
		const auto live = models / "_live";
		if (!lock || check_directory(live) != folder_state::good)
			return {};
		const auto directory = hold(live, true);
		const auto catalog = model_wardrobes(models);
		if (!catalog || catalog->m_wardrobes.empty())
			return {};
		const auto blocks = read_blocks(live, catalog->m_library_sha256);
		std::map<fs::path, int> indices;
		for (size_t i = 0; i < listed.size(); ++i) {
			if (!listed[i])
				continue;
			auto [row, inserted] = indices.emplace(listed[i]->m_folder, static_cast<int>(i));
			if (!inserted)
				row->second = -1;
		}

		std::vector<s_model_group> groups;
		for (const auto& entry : catalog->m_wardrobes) {
			try {
				const auto held = hold_entry(models, entry);
				s_model_group group{ entry.m_id, entry.m_name, entry.m_character_id, entry.m_outfit_id };
				for (const auto& ref : entry.m_presets) {
					const auto row = indices.find(models / entry.m_character_id / ref.m_model);
					if (row == indices.end() || row->second < 0)
						break;
					const auto& saved = check_preset(*listed[row->second], entry, ref, blocks);
					if (saved.m_variants.empty() || saved.m_variants.front().first != "Wardrobe")
						break;
					group.m_indices.push_back(row->second);
				}
				if (group.m_indices.size() == entry.m_presets.size())
					groups.push_back(std::move(group));
			} catch (const s_refused&) {
				// a missing or changed sibling leaves every member of this wardrobe in the ordinary list
			}
		}
		return groups;
	} catch (const s_refused&) {
		return {};
	} catch (const std::runtime_error&) {
		return {};
	}

	std::optional<s_wardrobe_plan> restore_wardrobe(const fs::path& models, const s_inspection& found, s_problem& problem,
		std::string_view wardrobe_id) try {
		problem = {};
		if (!models_available(models))
			return std::nullopt;
		const c_library_lock lock(models);
		if (!lock)
			refuse("The models folder is busy or inaccessible. Reopen the mod to try again.", problem_kind::no_access);
		const auto live = models / "_live";
		if (check_directory(live) == folder_state::gone)
			return std::nullopt;
		const auto directory = hold(live, true);
		const auto catalog = model_wardrobes(models);
		if (!catalog)
			refuse("The published wardrobe catalog is invalid or inaccessible. Check wardrobes.json before editing.");
		const s_wardrobe_entry* match = nullptr;
		for (const auto& entry : catalog->m_wardrobes) {
			if (entry.m_character_id != found.m_character_id || entry.m_outfit_id != found.m_outfit_id ||
				(!wardrobe_id.empty() && entry.m_id != wardrobe_id))
				continue;
			if (match)
				refuse("More than one wardrobe matches this character and outfit. Open the saved draft or choose another scripts folder.");
			match = &entry;
		}
		if (!match)
			return std::nullopt;
		return restore_entry(models, found, *match, read_blocks(live, catalog->m_library_sha256, match->m_character_id));
	} catch (const s_refused& failure) {
		problem = failure.m_problem;
		return std::nullopt;
	} catch (const std::runtime_error&) {
		problem = { problem_kind::internal, {}, 0, {}, true, "Could not read the published wardrobe. Check the models folder and try again." };
		return std::nullopt;
	}
}
