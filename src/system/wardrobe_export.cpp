// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/wardrobe_export.h"

#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <optional>
#include <set>
#include <string_view>
#include <utility>

#include "core/build/guard.h"
#include "core/game/hash.h"
#include "core/json.h"
#include "core/manifest.h"
#include "system/files.h"
#include "system/model_store.h"
#include "system/scripts_folder.h"
#include "system/wardrobe_catalog.h"
#include "system/wardrobe_plans.h"
#include "system/wardrobe_store.h"

namespace fs = std::filesystem;

namespace rt_meshtool {
	namespace {
		constexpr size_t most_text = 16 * 1024 * 1024;

		[[noreturn]] void refuse(std::string message, problem_kind kind = problem_kind::not_supported) {
			throw s_refused{ { kind, {}, 0, {}, true, std::move(message) } };
		}

		void check_cancel(std::stop_token cancel) {
			if (cancel.stop_requested())
				throw s_cancelled{};
		}

		std::string digest(std::string_view text) {
			return sha256(byte_view(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
		}

		bool valid_id(const std::string& id) {
			return is_id(id) && id.size() <= 64;
		}

		bool valid_name(const std::string& name) {
			return !name.empty() && name.size() <= 200 && name.find_first_not_of(' ') != name.npos && to_utf8(from_utf8(name)) == name &&
				std::ranges::none_of(name, [](unsigned char c) { return c < 0x20 || c == 0x7f || c == '/' || c == '\\'; });
		}

		s_wardrobe_entry selection(const s_wardrobe_plan& plan) {
			if (!valid_id(plan.m_id) || !valid_name(plan.m_name) || !valid_id(plan.m_character_id) || !valid_id(plan.m_outfit_id) ||
				plan.m_character_id.front() == '_' || !is_plain_name(plan.m_character_id) || plan.m_presets.size() > wardrobe_max_presets)
				refuse("Check the wardrobe name, character, outfit and number of presets.");

			s_wardrobe_entry entry{ plan.m_id, plan.m_name, plan.m_character_id, plan.m_outfit_id };
			std::set<std::string> ids, models;
			for (const auto& preset : plan.m_presets) {
				if (!valid_id(preset.m_id) || !ids.insert(preset.m_id).second || !valid_name(preset.m_name))
					refuse("Each preset needs a valid name and a unique ID.");
				if (!valid_wardrobe_options(preset.m_options))
					refuse(preset.m_name + ": check the wardrobe choices.");
				if (preset.m_contexts.empty())
					refuse(preset.m_name + ": choose at least one context.");
				std::set<std::string_view> contexts;
				for (const auto& context : preset.m_contexts)
					if (!valid_wardrobe_context(context) || !contexts.insert(context).second)
						refuse(preset.m_name + ": check for unknown or repeated contexts.");
				if (!preset.m_selected)
					continue;
				const auto folder = wardrobe_model_id(plan.m_id, preset.m_id);
				if (!models.insert(folder).second)
					refuse("Two presets would use the same model folder.");
				entry.m_presets.push_back({ preset.m_id, preset.m_name, folder });
			}
			if (entry.m_presets.empty())
				refuse("Select at least one preset to export.");
			for (const auto& [context, id] : plan.m_defaults) {
				if (context == "honor" && id == "@original")
					continue;
				const auto preset = std::ranges::find(plan.m_presets, id, &s_preset_choice::m_id);
				if (preset == plan.m_presets.end() || !preset->has_context(context))
					refuse("Choose a default that belongs to its context.");
			}
			for (const std::string context : { "everyday", "combat", "swimming", "honor" }) {
				s_wardrobe_context group{ context };
				for (const auto& preset : plan.m_presets)
					if (preset.m_selected && preset.has_context(context))
						group.m_presets.push_back(preset.m_id);
				if (group.m_presets.empty())
					continue;
				if (context == "honor")
					group.m_presets.insert(group.m_presets.begin(), "@original");
				const auto chosen = plan.m_defaults.find(context);
				if (chosen != plan.m_defaults.end() && std::ranges::find(group.m_presets, chosen->second) != group.m_presets.end())
					group.m_default = chosen->second;
				else
					group.m_default = group.m_presets.front();
				entry.m_contexts.push_back(std::move(group));
			}
			return entry;
		}

		// a link or an inaccessible destination is never a free place
		bool present(const fs::path& path, bool directory) {
			const DWORD attributes = GetFileAttributesW(path.c_str());
			if (attributes == INVALID_FILE_ATTRIBUTES) {
				const DWORD error = GetLastError();
				if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
					return false;
			} else if (!(attributes & FILE_ATTRIBUTE_REPARSE_POINT) && ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == directory) {
				return true;
			}
			refuse("A model or library file is inaccessible or redirected. Check the scripts folder.", problem_kind::no_access);
		}

		void check_root(const fs::path& scripts) {
			if (check_directory(models_folder(scripts)) != folder_state::good)
				refuse("Choose an accessible Genshin scripts folder.", problem_kind::no_access);
			for (const auto& part : scripts.relative_path())
				if (_wcsicmp(part.c_str(), L"rt_sp") == 0)
					refuse("Choose the Genshin scripts folder.");
		}

		struct s_previous {
			s_wardrobe_catalog m_catalog;
			s_json m_library;
			std::string m_digest;
		};

		s_previous previous_catalog(const fs::path& models, const s_wardrobe_entry& entry) {
			const auto live = models / "_live";
			if (!present(live, true) || !present(live / "wardrobes.json", false))
				return {};
			const auto text = read_file(live / "wardrobes.json", wardrobe_catalog_max_bytes);
			if (!text)
				refuse("The existing wardrobe catalog is unreadable or too large. Check it before exporting.", problem_kind::file_damaged);
			auto catalog = parse_wardrobe_catalog(*text);
			const auto index = present(live / "library.json", false) ? read_file(live / "library.json", most_text) : std::nullopt;
			auto library = index ? parse_json(*index) : std::nullopt;
			if (!catalog || !library || (*library)["format"].whole() != 1 || (*library)["models"].m_kind != s_json::kind::list ||
				(*library)["sha256"].m_text != catalog->m_library_sha256)
				refuse("The existing wardrobe catalog does not match the library. Repair it before exporting.", problem_kind::file_damaged);
			for (const auto& old : catalog->m_wardrobes)
				if (old.m_id == entry.m_id && (old.m_character_id != entry.m_character_id || old.m_outfit_id != entry.m_outfit_id))
					refuse("This wardrobe ID already belongs to another character or outfit.");
			return { std::move(*catalog), std::move(*library), digest(*text) };
		}

		void check_catalog_size(s_wardrobe_catalog catalog, const s_wardrobe_entry& entry) {
			// keep every other wardrobe in the estimate, even if the rebuild may prune some
			auto& entries = catalog.m_wardrobes;
			const auto previous = std::ranges::find(entries, entry.m_id, &s_wardrobe_entry::m_id);
			if (previous != entries.end())
				*previous = entry;
			else if (entries.size() < wardrobe_max_entries)
				entries.push_back(entry);
			else
				refuse("The wardrobe catalog is full. Replace an existing wardrobe instead.");
			if (catalog.m_library_sha256.empty())
				catalog.m_library_sha256.assign(64, '0');
			const auto text = wardrobe_catalog_text(catalog);
			if (text.empty() || text.size() > wardrobe_catalog_max_bytes)
				refuse("The wardrobe catalog is invalid or too large. Check the presets or select fewer of them.");
		}

		struct s_checked_model {
			std::string m_manifest_sha, m_block_sha;
			uint64_t m_bytes = 0;
		};

		s_checked_model check_model(const fs::path& folder, const s_wardrobe_entry& entry, const std::string& name, std::stop_token cancel) {
			check_cancel(cancel);
			const auto file = folder / manifest_name;
			const auto text = check_directory(folder) == folder_state::good && present(file, false) ? read_file(file, most_text) : std::nullopt;
			const auto manifest = text ? parse_manifest(*text) : std::nullopt;
			if (!manifest || manifest->m_game_id != game_id::genshin || manifest->m_name != name || manifest->m_character_id != entry.m_character_id ||
				manifest->m_outfit_id != entry.m_outfit_id || manifest->m_prefab_hashes.empty())
				refuse(name + ": expected a complete Genshin model of this character and outfit.", problem_kind::file_damaged);
			if (manifest->m_variants.empty() || manifest->m_variants.front().first != "Wardrobe" ||
				std::ranges::any_of(manifest->m_variants, [](const auto& row) { return !valid_name(row.first) || !valid_name(row.second); }))
				refuse(name + ": missing or unreadable wardrobe choices.", problem_kind::file_damaged);

			s_checked_model checked{ digest(*text) };
			for (const auto& part : manifest->m_files) {
				check_cancel(cancel);
				if (part.m_name != model_name && part.m_name != card_name && part.m_name != saved_preview_name)
					refuse(name + ": the manifest lists an unexpected file.", problem_kind::file_damaged);
				const auto path = folder / part.m_name;
				const bool exists = present(path, false);
				if (!exists && part.m_name == saved_preview_name)
					continue;
				if (part.m_bytes > library_max_bytes)
					refuse(name + ": the converted file is larger than 1 GB.");
				const auto content = exists ? read_file(path, static_cast<size_t>(part.m_bytes)) : std::nullopt;
				if (!content || content->size() != part.m_bytes || digest(*content) != part.m_sha256)
					refuse(name + ": " + part.m_name + " is missing or does not match its manifest.", problem_kind::file_damaged);
				if (part.m_name == model_name) {
					checked.m_block_sha = part.m_sha256;
					checked.m_bytes = part.m_bytes;
				}
			}
			return checked; // parse_manifest requires a nonempty model.blk and valid bundle ranges
		}

		std::string check_destination(const fs::path& folder, const s_previous& old, const s_wardrobe_entry& entry,
			const s_wardrobe_reference& preset, std::stop_token cancel) {
			const bool exists = present(folder.parent_path(), true) && present(folder, true);
			const s_wardrobe_reference* owner = nullptr;
			for (const auto& wardrobe : old.m_catalog.m_wardrobes) {
				if (wardrobe.m_character_id != entry.m_character_id)
					continue;
				for (const auto& ref : wardrobe.m_presets) {
					if (_stricmp(ref.m_model.c_str(), preset.m_model.c_str()) != 0)
						continue;
					if (wardrobe.m_id != entry.m_id || ref.m_id != preset.m_id || ref.m_model != preset.m_model)
						refuse(preset.m_name + ": the model folder belongs to another preset.");
					owner = &ref;
				}
			}
			if (!exists)
				return {};
			if (!owner)
				refuse(preset.m_name + ": the folder " + preset.m_model + " already exists outside this wardrobe. Save a new preset to keep both, or check and remove the old model first.");

			const auto model = check_model(folder, entry, owner->m_name, cancel);
			const auto& rows = old.m_library["models"].m_list;
			const auto matches = [&](const s_json& row) {
				return row["character"].m_text == entry.m_character_id && row["model"].m_text == preset.m_model;
			};
			const auto row = std::ranges::find_if(rows, matches);
			if (row == rows.end() || (*row)["sha256"].m_text != model.m_block_sha || (*row)["bytes"].whole() != model.m_bytes ||
				std::ranges::count_if(rows, matches) != 1)
				refuse(preset.m_name + ": the old model no longer matches its library entry. Check it before exporting again.");
			return model.m_manifest_sha;
		}

		struct s_retirement {
			fs::path m_folder;
			std::string m_signature, m_name, m_id;

			bool operator==(const s_retirement&) const = default;
		};

		std::vector<s_retirement> retirements(const fs::path& models, const s_previous& old, const s_wardrobe_entry& entry, std::stop_token cancel) {
			std::vector<s_retirement> result;
			const auto& wardrobes = old.m_catalog.m_wardrobes;
			const auto previous = std::ranges::find(wardrobes, entry.m_id, &s_wardrobe_entry::m_id);
			if (previous == wardrobes.end())
				return result;
			for (const auto& ref : previous->m_presets) {
				check_cancel(cancel);
				const auto folder = models / entry.m_character_id / ref.m_model;
				if (check_directory(folder) == folder_state::gone)
					continue;
				// the catalog alone must never authorize deletion of an ordinary model
				if (ref.m_model != wardrobe_model_id(entry.m_id, ref.m_id))
					refuse(ref.m_name + ": this model folder was not generated for the preset. Back it up and repair the wardrobe catalog before exporting.");
				if (std::ranges::find(entry.m_presets, ref.m_id, &s_wardrobe_reference::m_id) != entry.m_presets.end())
					continue;
				try {
					auto signature = check_destination(folder, old, entry, ref, cancel);
					if (signature.empty())
						refuse(ref.m_name + ": the model disappeared during review.");
					result.push_back({ folder, std::move(signature), ref.m_name, ref.m_id });
				} catch (s_refused& failure) {
					failure.m_problem.m_text += " Cannot verify removal of " + ref.m_name + ". Back up the folder and restore the previous model or repair the library before retrying.";
					throw;
				}
			}
			return result;
		}

		void add_bytes(uint64_t& total, uint64_t bytes) {
			if (bytes > UINT64_MAX - total)
				refuse("The library size cannot be represented.");
			total += bytes;
		}

		void count_existing(uint64_t& total, const s_library_request& request, const std::vector<s_wardrobe_place>& places, std::stop_token cancel) {
			for (const auto& model : list_models(models_folder(request.m_scripts))) {
				check_cancel(cancel);
				const auto& manifest = model.m_manifest;
				if (model.m_damaged || manifest.m_game_id != game_id::genshin || manifest.m_character_id != to_text(model.m_folder.parent_path().filename()))
					continue;
				if (std::ranges::any_of(places, [&](const auto& place) { return place.m_replace && place.m_folder == model.m_folder; }))
					continue;
				// the rebuild checks size before digest and prefab lookup; a skipped model may still need that headroom
				for (const auto& file : manifest.m_files)
					if (file.m_name == model_name)
						add_bytes(total, file.m_bytes);
			}
		}

		void note_problem(std::vector<s_problem>& problems, std::vector<std::string>& names, s_problem problem, const std::string& name) {
			explain(problem);
			for (size_t i = 0; i < problems.size(); ++i) {
				const auto& first = problems[i];
				if (first.m_kind == problem.m_kind && first.m_subject == problem.m_subject && first.m_line == problem.m_line &&
					first.m_blocks == problem.m_blocks && first.m_detail == problem.m_detail && first.m_text == problem.m_text) {
					names[i] += ", " + name;
					return;
				}
			}
			problems.push_back(std::move(problem));
			names.push_back(name);
		}
	}

	std::string wardrobe_model_id(std::string_view wardrobe_id, std::string_view preset_id) {
		// ':' cannot occur in either id
		return "wardrobe_" + digest(std::string(wardrobe_id) + ":" + std::string(preset_id));
	}

	class c_wardrobe_batch {
	public:
		s_library_request m_library;
		library_function* m_rebuild = nullptr;
		std::vector<s_wardrobe_place> m_places;
		std::vector<std::string> m_staged, m_previous;
		std::vector<s_retirement> m_retired;
		std::string m_catalog_digest;
		std::atomic_flag m_consumed{};

		void discard() noexcept {
			for (const auto& place : m_places) {
				try {
					if (!place.m_work.empty() && check_directory(place.m_work) == folder_state::good)
						drop_work_folder(place.m_work);
				} catch (...) {
					// tidy_models can retry abandoned work later
				}
			}
			m_places.clear();
		}

		~c_wardrobe_batch() { discard(); }
	};

	namespace {
		void convert_selected(c_wardrobe_batch& batch, s_wardrobe_review& review, const s_wardrobe_request& request,
			const progress_callback& progress, std::stop_token cancel) {
			const auto& entry = *batch.m_library.m_wardrobe;
			const auto models = models_folder(batch.m_library.m_scripts);
			auto old = previous_catalog(models, entry);
			batch.m_catalog_digest = old.m_digest;
			for (const auto& ref : entry.m_presets) {
				const auto folder = models / entry.m_character_id / ref.m_model;
				batch.m_previous.push_back(check_destination(folder, old, entry, ref, cancel));
				batch.m_places.push_back({ {}, folder, !batch.m_previous.back().empty() });
			}

			batch.m_retired = retirements(models, old, entry, cancel);
			check_catalog_size(std::move(old.m_catalog), entry);
			std::vector<std::string> names;
			size_t index = 0;
			review.m_bytes = library_host_bytes;
			for (const auto& preset : request.m_plan.m_presets) {
				if (!preset.m_selected)
					continue;
				check_cancel(cancel);
				auto& place = batch.m_places[index];
				check_root(batch.m_library.m_scripts);
				place.m_work = make_work_folder(models);
				if (place.m_work.empty())
					refuse(preset.m_name + ": could not make a work folder.", problem_kind::no_access);
				auto source = request.m_source;
				source.m_output = place.m_work;
				source.m_name = preset.m_name;
				source.m_options = preset.m_options;
				const auto report = [&](const s_progress& part) {
					if (progress)
						progress({ part.m_stage, (static_cast<float>(index) + part.m_fraction) / static_cast<float>(batch.m_places.size()) });
				};
				auto result = request.m_convert(source, report, cancel);
				check_cancel(cancel);
				if (result.m_status == convert_status::cancelled)
					throw s_cancelled{};
				for (auto& problem : result.m_problems) {
					if (problem.m_blocks) {
						explain(problem);
						problem.m_text = preset.m_name + ": " + problem.m_text;
						throw s_refused{ std::move(problem) };
					}
					note_problem(review.m_problems, names, std::move(problem), preset.m_name);
				}
				if (result.m_status != convert_status::done)
					refuse(preset.m_name + ": conversion failed.", problem_kind::internal);
				const auto model = check_model(place.m_work, entry, preset.m_name, cancel);
				batch.m_staged.push_back(model.m_manifest_sha);
				add_bytes(review.m_bytes, model.m_bytes);
				if (review.m_bytes > batch.m_library.m_max_bytes)
					refuse("The selected presets alone exceed the library size limit. Select fewer presets.");
				++index;
			}
			for (size_t i = 0; i < names.size(); ++i)
				review.m_problems[i].m_text = names[i] + ": " + review.m_problems[i].m_text;
			review.m_problems.push_back({ problem_kind::not_supported, {}, 0, {}, false,
				"Presets save a fixed look. Custom shaders, live rendering effects and unsupported texture overrides are not reproduced." });
			// only the trailing places have no work folder. count_existing excludes them just like replacements
			std::vector<s_problem> removals;
			for (const auto& retired : batch.m_retired) {
				batch.m_places.push_back({ {}, retired.m_folder, true });
				removals.push_back({ problem_kind::not_supported, retired.m_id, 0, {}, false,
					"Publish action: remove previously exported model " + retired.m_name + " (" + retired.m_id + ") from this wardrobe and the library." });
			}
			review.m_problems.insert(review.m_problems.begin(), removals.begin(), removals.end());
			check_cancel(cancel);
			check_root(batch.m_library.m_scripts);
			count_existing(review.m_bytes, batch.m_library, batch.m_places, cancel);
			if (review.m_bytes > batch.m_library.m_max_bytes)
				refuse("The library would exceed its size limit. Remove models or select fewer presets.");
			batch.m_library.m_reviewed_bytes = review.m_bytes;
		}
	}

	s_wardrobe_review prepare_wardrobe(const s_wardrobe_request& request, const progress_callback& progress, std::stop_token cancel) {
		s_wardrobe_review review;
		try {
			auto failure = guarded([&] {
				check_cancel(cancel);
				if (!request.m_convert || !request.m_rebuild)
					refuse("The Genshin converter and library builder are both needed.");
				auto batch = std::make_shared<c_wardrobe_batch>();
				batch->m_library = request.m_library;
				if (batch->m_library.m_scripts.empty())
					refuse("Choose the Genshin scripts folder.");
				batch->m_library.m_scripts = fs::absolute(batch->m_library.m_scripts);
				batch->m_rebuild = request.m_rebuild;
				batch->m_library.m_wardrobe = selection(request.m_plan);
				batch->m_library.m_max_bytes = (std::min)(library_max_bytes, request.m_library.m_max_bytes);
				check_root(batch->m_library.m_scripts);
				convert_selected(*batch, review, request, progress, cancel);
				check_cancel(cancel);
				review.m_removal_count = batch->m_retired.size();
				review.m_batch = std::move(batch);
			});
			if (failure) {
				explain(*failure);
				review.m_problems.insert(review.m_problems.begin(), std::move(*failure));
			}
		} catch (const s_cancelled&) {
			return {};
		}
		return review;
	}

	s_library_result publish_wardrobe(c_wardrobe_batch& batch, const progress_callback& progress, std::stop_token cancel) {
		s_library_result result;
		if (batch.m_consumed.test_and_set()) {
			result.m_problems.push_back({ problem_kind::not_supported, {}, 0, {}, true, "This review was already used. Prepare a new export." });
			return result;
		}
		struct s_cleanup {
			c_wardrobe_batch& m_batch;
			~s_cleanup() { m_batch.discard(); }
		} cleanup{ batch };
		try {
			auto failure = guarded([&] {
				check_cancel(cancel);
				const auto& entry = *batch.m_library.m_wardrobe;
				const auto models = models_folder(batch.m_library.m_scripts);
				// keep the catalog and destinations stable between revalidation and the store's transaction
				const c_library_lock lock(models);
				if (!lock)
					refuse("The library is busy or inaccessible. Review the export again later.", problem_kind::no_access);
				check_root(batch.m_library.m_scripts);
				const auto old = previous_catalog(models, entry);
				if (old.m_digest != batch.m_catalog_digest)
					refuse("The wardrobe catalog changed. Review the export again.");
				for (size_t i = 0; i < entry.m_presets.size(); ++i) {
					check_cancel(cancel);
					const auto& place = batch.m_places[i];
					const auto& ref = entry.m_presets[i];
					if (check_destination(place.m_folder, old, entry, ref, cancel) != batch.m_previous[i] ||
						check_model(place.m_work, entry, ref.m_name, cancel).m_manifest_sha != batch.m_staged[i])
						refuse(ref.m_name + ": a model changed. Review the export again.");
				}
				if (retirements(models, old, entry, cancel) != batch.m_retired)
					refuse("The models to remove changed. Review the export again.");
				check_cancel(cancel);
				result = install_wardrobe(batch.m_library, batch.m_places, batch.m_rebuild, progress, cancel);
				if (result.m_status == convert_status::done)
					batch.m_places.clear();
			});
			if (failure) {
				explain(*failure);
				result.m_problems.push_back(std::move(*failure));
			}
		} catch (const s_cancelled&) {
			result.m_status = convert_status::cancelled;
		}
		return result;
	}
}
