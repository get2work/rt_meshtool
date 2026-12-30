// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "core/game/hash.h"
#include "core/json.h"
#include "core/manifest.h"
#include "system/files.h"
#include "system/model_store.h"
#include "system/scripts_folder.h"
#include "system/wardrobe_export.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

namespace {
	using variants = std::vector<std::pair<std::string, std::string>>;
	using tree = std::map<fs::path, std::optional<std::string>>;

	tree snapshot(const fs::path& root) {
		tree files;
		if (!fs::is_directory(root)) {
			CHECK(fs::is_directory(root));
			return files;
		}
		for (const auto& entry : fs::recursive_directory_iterator(root)) {
			auto& content = files[entry.path().lexically_relative(root)];
			if (!entry.is_directory()) {
				content = read_file(entry.path(), 1 << 20);
				CHECK(content);
			}
		}
		return files;
	}

	std::string digest(const std::string& content) {
		return sha256(byte_view(reinterpret_cast<const uint8_t*>(content.data()), content.size()));
	}

	void put_model(const fs::path& folder, const std::string& name, const std::string& block, const variants& chosen = {}) {
		fs::create_directories(folder);
		const std::string card = "card-" + name;
		s_manifest manifest;
		manifest.m_app = "0.1.0";
		manifest.m_name = name;
		manifest.m_version = "7.3.0";
		manifest.m_character_id = "somebody";
		manifest.m_character = "Somebody";
		manifest.m_outfit_id = "default";
		manifest.m_outfit = "Default";
		manifest.m_prefab_hashes = { 0xaaaa };
		manifest.m_index_sha256 = std::string(64, 'b');
		manifest.m_variants = chosen;
		manifest.m_files = { { "model.blk", block.size(), digest(block) }, { "card.png", card.size(), digest(card) } };
		manifest.m_bundles = { { 11, "mesh", 0, block.size(), static_cast<uint32_t>(block.size()), 70, 900, 80, {} } };
		std::ofstream(folder / model_name, std::ios::binary) << block;
		std::ofstream(folder / card_name, std::ios::binary) << card;
		std::ofstream(folder / manifest_name, std::ios::binary) << manifest_text(manifest);
	}

	struct s_calls {
		fs::path m_models;
		std::vector<s_convert_request> m_conversions;
		int m_rebuilds = 0;
		size_t m_fail_at = 0;
		std::stop_source* m_stop_after_first = nullptr;
		bool m_bad_host = false;
		std::string m_suffix;
		tree m_placed;
	};

	s_calls calls;

	std::string block_for(const std::vector<uint32_t>& options) {
		std::string block;
		for (const auto option : options)
			block.push_back(static_cast<char>(option));
		return block + calls.m_suffix;
	}

	s_convert_result fake_convert(const s_convert_request& request, const progress_callback&, std::stop_token cancel) {
		calls.m_conversions.push_back(request);
		if (cancel.stop_requested())
			return { convert_status::cancelled, {} };
		if (request.m_output.parent_path() != calls.m_models || !fs::is_directory(request.m_output) || !fs::is_empty(request.m_output))
			return { convert_status::failed, { { problem_kind::internal, {}, 0, "not a new work folder" } } };
		if (calls.m_conversions.size() == calls.m_fail_at) {
			std::ofstream(request.m_output / model_name) << "partial";
			return { convert_status::failed, { { problem_kind::disk_full, "model.blk", 0, {}, true, "Test disk full." } } };
		}

		static const s_variant rows[] = {
			{ "Wardrobe", { "Everyday: Custom", "Everyday: Frostveil", "Everyday: Sapphire", "Everyday: Aurora", "Swim: Frostveil", "Swim: Sapphire",
				"Honor: Custom", "Honor: Frostveil", "Honor: Sapphire", "Honor: Aurora" } },
			{ "Upper", { "Full outfit", "Fur and sleeves off", "Cape off", "Sash off", "Bikini top", "Off" }, 0, 1, 0x41 },
			{ "Skirt", { "Full", "Narrow train", "Short", "Off" }, 0, 2, 0x41 },
			{ "Underwear", { "Original", "Ice Star", "Sapphire bottom", "Off" }, 0, 3, 0x41 },
			{ "Sapphire top", { "On", "Off" }, 0, 4, 0x124 },
			{ "Sapphire bottom", { "On", "Off" }, 0, 5, 0x124 },
			{ "Arms & gloves", { "Gloves and wraps", "Gloves only", "Wraps only", "Bare arms" }, 3, 6, 0x1f7 },
			{ "Stockings", { "With trim", "Plain", "Off" }, 2, 7, 0x1f7 },
			{ "Shoes", { "On", "Off" }, 1, 8, 0x1f7 },
			{ "Accessories", { "All", "Bow and jewelry", "Jewelry", "None", "Bow", "Crown and bow", "Crown", "Crown and jewelry" }, 3, 9, 0x1f7 },
			{ "Ears", { "On", "Off" } }
		};
		const auto& options = request.m_options;
		if (options.size() != std::size(rows))
			return { convert_status::failed, { { problem_kind::internal, {}, 0, "wrong row count" } } };
		variants chosen;
		for (size_t i = 0; i < options.size(); ++i) {
			if (options[i] >= rows[i].m_options.size())
				return { convert_status::failed, { { problem_kind::internal, {}, 0, "bad choice" } } };
			if (rows[i].applies_to(options[0]))
				chosen.emplace_back(rows[i].m_name, rows[i].m_options[options[i]]);
		}
		put_model(request.m_output, request.m_name, block_for(options), chosen);
		if (calls.m_stop_after_first && calls.m_conversions.size() == 1)
			calls.m_stop_after_first->request_stop();
		if (options[0] == 5)
			return { convert_status::done, { { problem_kind::not_supported, "bow", 0, {}, false, "The bow stays original." } } };
		return { convert_status::done, {} };
	}

	s_library_result counted_rebuild(const s_library_request& request, const progress_callback& progress, std::stop_token cancel) {
		++calls.m_rebuilds;
		CHECK(request.m_wardrobe && request.m_reviewed_bytes);
		CHECK(models_folder(request.m_scripts) == calls.m_models && request.m_game.empty());
		if (calls.m_bad_host) {
			calls.m_placed = snapshot(calls.m_models / "somebody");
			auto broken = request;
			broken.m_host.push_back(0);
			return rebuild_library(broken, progress, cancel);
		}
		return rebuild_library(request, progress, cancel);
	}

	s_wardrobe_request request_for(const fs::path& work) {
		calls = {};
		const auto scripts = fs::absolute(work);
		calls.m_models = models_folder(scripts);
		fs::create_directories(calls.m_models);
		s_wardrobe_request request;
		request.m_source.m_mod = work / "source";
		request.m_source.m_game_version = "7.3.0";
		request.m_source.m_name = "Not the preset";
		request.m_library.m_scripts = scripts;
		request.m_library.m_host.assign(library_host_bytes, 0xad);
		request.m_library.m_bundle_of = [](uint64_t hash) -> std::optional<uint32_t> {
			if (hash == 0xaaaa)
				return 84681u;
			return std::nullopt;
		};
		request.m_convert = fake_convert;
		request.m_rebuild = counted_rebuild;
		request.m_plan = { "looks", "Looks", "somebody", "default", {
			{ "day", "Day", { "everyday" }, { 0, 2, 0, 1, 1, 0, 3, 2, 1, 3, 0 } },
			{ "skip", "Skipped", { "swimming" }, { 4, 0, 0, 0, 0, 0, 3, 2, 1, 3, 0 }, false },
			{ "sea", "Sea", { "swimming" }, { 5, 2, 0, 0, 1, 0, 1, 1, 0, 6, 1 } },
			{ "dusk", "Dusk", { "everyday" }, { 3, 0, 0, 0, 0, 0, 3, 2, 1, 3, 1 } },
			{ "formal", "Formal", { "honor" }, { 9, 0, 0, 0, 0, 0, 3, 2, 1, 3, 0 } }
		}, { { "everyday", "dusk" }, { "swimming", "sea" } } };
		return request;
	}

	bool blocked(const std::vector<s_problem>& problems) {
		return std::ranges::any_of(problems, &s_problem::m_blocks);
	}

	void check_clean() {
		for (const auto& conversion : calls.m_conversions)
			CHECK(!fs::exists(conversion.m_output));
		for (const auto& entry : fs::directory_iterator(calls.m_models)) {
			const auto name = entry.path().filename().native();
			CHECK(!name.starts_with(L"_new-") && !name.starts_with(L"_wardrobe-old-"));
		}
	}

	s_wardrobe_entry published(const s_wardrobe_plan& plan, const s_library_result& result, size_t other_models = 0, const s_wardrobe_entry* other = nullptr) {
		const auto live = calls.m_models / "_live";
		const auto catalog = parse_wardrobe_catalog(read_file(live / "wardrobes.json", 1 << 20).value_or(""));
		const auto index = parse_json(read_file(live / "library.json", 1 << 20).value_or(""));
		CHECK(result.m_status == convert_status::done && !blocked(result.m_problems));
		const size_t count = other ? 2 : 1;
		CHECK(catalog && catalog->m_wardrobes.size() == count && catalog->m_library_sha256 == result.m_sha256);
		CHECK(index && (*index)["sha256"].m_text == result.m_sha256 && (*index)["bytes"].whole() == result.m_bytes);
		if (!catalog || catalog->m_wardrobes.size() != count || !index)
			return {};
		if (other) {
			const auto kept = std::ranges::find(catalog->m_wardrobes, other->m_id, &s_wardrobe_entry::m_id);
			const auto expected = wardrobe_catalog_text({ result.m_sha256, { *other } });
			CHECK(!expected.empty() && kept != catalog->m_wardrobes.end() && wardrobe_catalog_text({ result.m_sha256, { *kept } }) == expected);
			for (const auto& ref : other->m_presets)
				CHECK(std::ranges::any_of((*index)["models"].m_list, [&](const s_json& row) {
					return row["character"].m_text == other->m_character_id && row["model"].m_text == ref.m_model;
				}));
			other_models += other->m_presets.size();
		}
		const auto found = std::ranges::find(catalog->m_wardrobes, plan.m_id, &s_wardrobe_entry::m_id);
		CHECK(found != catalog->m_wardrobes.end());
		if (found == catalog->m_wardrobes.end())
			return {};
		const auto& entry = *found;
		CHECK(entry.m_id == plan.m_id && entry.m_name == plan.m_name);
		CHECK(entry.m_character_id == plan.m_character_id && entry.m_outfit_id == plan.m_outfit_id);
		const auto& models = (*index)["models"].m_list;
		const auto selected = static_cast<size_t>(std::ranges::count(plan.m_presets, true, &s_preset_choice::m_selected));
		CHECK(entry.m_presets.size() == selected && models.size() == selected + other_models);
		CHECK(list_models(calls.m_models).size() == selected + other_models);
		std::set<std::string> folders;
		for (const auto& choice : plan.m_presets) {
			const auto ref = std::ranges::find(entry.m_presets, choice.m_id, &s_wardrobe_reference::m_id);
			CHECK((ref != entry.m_presets.end()) == choice.m_selected);
			if (!choice.m_selected || ref == entry.m_presets.end())
				continue;
			CHECK(ref->m_name == choice.m_name && is_id(ref->m_model) && folders.insert(ref->m_model).second);
			const auto folder = calls.m_models / plan.m_character_id / ref->m_model;
			const auto manifest = parse_manifest(read_file(folder / manifest_name, 1 << 20).value_or(""));
			CHECK(manifest && manifest->m_game_id == game_id::genshin && manifest->m_name == choice.m_name);
			const auto block = block_for(choice.m_options);
			CHECK(read_file(folder / model_name, 1 << 20) == block);
			CHECK(std::ranges::any_of(models, [&](const s_json& model) {
				return model["model"].m_text == ref->m_model && model["character"].m_text == plan.m_character_id && model["sha256"].m_text == digest(block);
			}));
		}
		check_clean();
		return entry;
	}

	std::map<std::string, std::string> folders_of(const s_wardrobe_entry& entry) {
		std::map<std::string, std::string> folders;
		for (const auto& ref : entry.m_presets)
			folders[ref.m_id] = ref.m_model;
		return folders;
	}

	bool context_is(const s_wardrobe_entry& entry, const std::string& id, const std::string& selected, const std::vector<std::string>& choices) {
		const auto found = std::ranges::find(entry.m_contexts, id, &s_wardrobe_context::m_id);
		return found != entry.m_contexts.end() && found->m_default == selected && found->m_presets == choices;
	}
}

TEST(wardrobe_export_review_publish) {
	auto request = request_for(work);
	const auto plan = request.m_plan;
	const auto review = prepare_wardrobe(request, {}, {});
	CHECK(review.m_batch && !blocked(review.m_problems));
	CHECK(review.m_removal_count == 0);
	CHECK(review.m_bytes == library_host_bytes + 4 * 11);
	CHECK(std::ranges::any_of(review.m_problems, [](const s_problem& problem) {
		return !problem.m_blocks && problem.m_text.find("Sea") != std::string::npos && problem.m_text.find("The bow stays original.") != std::string::npos;
	}));
	CHECK(std::ranges::any_of(review.m_problems, [](const s_problem& problem) {
		return !problem.m_blocks && problem.m_text.find("shader") != std::string::npos;
	}));
	CHECK(calls.m_conversions.size() == 4 && calls.m_rebuilds == 0);
	CHECK(list_models(calls.m_models).empty() && !fs::exists(calls.m_models / "_live" / "library.json"));
	CHECK(!fs::exists(calls.m_models / "_live" / "wardrobes.json"));
	if (!review.m_batch)
		return;
	std::set<fs::path> outputs;
	for (const auto& choice : plan.m_presets) {
		const auto found = std::ranges::find(calls.m_conversions, choice.m_name, &s_convert_request::m_name);
		CHECK((found != calls.m_conversions.end()) == choice.m_selected);
		if (found == calls.m_conversions.end())
			continue;
		CHECK(found->m_options == choice.m_options && found->m_mod == request.m_source.m_mod);
		CHECK(found->m_game_version == request.m_source.m_game_version);
		CHECK(outputs.insert(found->m_output).second && fs::is_regular_file(found->m_output / manifest_name));
	}

	// edits to the form must not change what the user reviewed
	request.m_plan.m_presets.clear();
	request.m_plan.m_name = "Not reviewed";
	const auto result = publish_wardrobe(*review.m_batch, {}, {});
	CHECK(result.m_bytes == review.m_bytes && calls.m_rebuilds == 1 && calls.m_conversions.size() == 4);
	const auto entry = published(plan, result);
	CHECK(entry.m_contexts.size() == 3);
	CHECK(context_is(entry, "everyday", "dusk", { "day", "dusk" }));
	CHECK(context_is(entry, "swimming", "sea", { "sea" }));
	const auto json = parse_json(read_file(calls.m_models / "_live" / "wardrobes.json", 1 << 20).value_or(""));
	CHECK(json && (*json)["wardrobes"].m_list.size() == 1 &&
		std::ranges::any_of((*json)["wardrobes"].m_list.front()["contexts"].m_list, [](const s_json& context) {
			return context["id"].m_text == "swimming" && context["return_delay_ms"].whole() == 5000;
		}));
	CHECK(context_is(entry, "honor", "@original", { "@original", "formal" }));
	const std::map<std::string, variants> expected{
		{ "day", { { "Wardrobe", "Everyday: Custom" }, { "Upper", "Cape off" }, { "Skirt", "Full" }, { "Underwear", "Ice Star" },
			{ "Arms & gloves", "Bare arms" }, { "Stockings", "Off" }, { "Shoes", "Off" }, { "Accessories", "None" }, { "Ears", "On" } } },
		{ "sea", { { "Wardrobe", "Swim: Sapphire" }, { "Sapphire top", "Off" }, { "Sapphire bottom", "On" },
			{ "Arms & gloves", "Gloves only" }, { "Stockings", "Plain" }, { "Shoes", "On" }, { "Accessories", "Crown" }, { "Ears", "Off" } } },
		{ "dusk", { { "Wardrobe", "Everyday: Aurora" }, { "Ears", "Off" } } },
		{ "formal", { { "Wardrobe", "Honor: Aurora" }, { "Ears", "On" } } }
	};
	for (const auto& ref : entry.m_presets) {
		const auto folder = calls.m_models / entry.m_character_id / ref.m_model;
		const auto manifest = parse_manifest(read_file(folder / manifest_name, 1 << 20).value_or(""));
		CHECK(manifest && expected.contains(ref.m_id) && manifest->m_variants == expected.at(ref.m_id));
	}
	const auto after = snapshot(calls.m_models);
	CHECK(publish_wardrobe(*review.m_batch, {}, {}).m_status == convert_status::failed);
	CHECK(calls.m_rebuilds == 1 && snapshot(calls.m_models) == after);
}

TEST(wardrobe_export_shared_contexts) {
	auto request = request_for(work);
	auto& plan = request.m_plan;
	auto& day = plan.m_presets.front();
	const auto options = day.m_options;
	request.m_library.m_max_bytes = library_host_bytes + 4 * 11;
	const auto publish = [&]() -> s_wardrobe_entry {
		const auto rebuilds = calls.m_rebuilds;
		calls.m_conversions.clear();
		const auto review = prepare_wardrobe(request, {}, {});
		CHECK(review.m_batch && !blocked(review.m_problems) && review.m_bytes == request.m_library.m_max_bytes);
		CHECK(std::ranges::none_of(review.m_problems, [](const s_problem& problem) {
			return problem.m_text.find("remove") != std::string::npos;
		}));
		CHECK(calls.m_rebuilds == rebuilds && calls.m_conversions.size() == 4);
		CHECK(std::ranges::count_if(calls.m_conversions, [&](const s_convert_request& conversion) {
			return conversion.m_name == day.m_name && conversion.m_options == options;
		}) == 1);
		if (!review.m_batch)
			return {};
		const auto result = publish_wardrobe(*review.m_batch, {}, {});
		CHECK(result.m_bytes == review.m_bytes && calls.m_rebuilds == rebuilds + 1 && calls.m_conversions.size() == 4);
		const auto library = read_file(calls.m_models / "_live" / result.m_file, 1 << 20);
		CHECK(library && library->size() == review.m_bytes && digest(*library) == result.m_sha256);
		if (library) {
			const auto block = block_for(options);
			const auto first = library->find(block, library_host_bytes);
			CHECK(first != std::string::npos && library->find(block, first + 1) == std::string::npos);
		}
		return published(plan, result);
	};
	const auto initial = publish();
	const auto folders = folders_of(initial);
	const auto character = calls.m_models / plan.m_character_id;
	if (!folders.contains("day"))
		return;
	const auto before = snapshot(character);

	day.m_contexts = { "everyday", "combat", "swimming", "honor" };
	plan.m_presets[3].m_contexts.push_back("combat");
	plan.m_defaults["combat"] = "day";
	plan.m_defaults["honor"] = "formal";
	const auto shared = publish();
	CHECK(shared.m_contexts.size() == 4 && folders_of(shared) == folders);
	CHECK(context_is(shared, "everyday", "dusk", { "day", "dusk" }));
	CHECK(context_is(shared, "combat", "day", { "day", "dusk" }));
	CHECK(context_is(shared, "swimming", "sea", { "day", "sea" }));
	CHECK(context_is(shared, "honor", "formal", { "@original", "day", "formal" }));
	CHECK(snapshot(character) == before);

	// keep only a usage unrelated to the selected appearance
	day.m_contexts = { "combat" };
	day.m_name = "New Day";
	CHECK(day.has_context("combat") && !day.has_context("everyday"));
	const auto reduced = publish();
	CHECK(reduced.m_contexts.size() == 4 && folders_of(reduced) == folders);
	CHECK(context_is(reduced, "everyday", "dusk", { "dusk" }));
	CHECK(context_is(reduced, "combat", "day", { "day", "dusk" }));
	CHECK(context_is(reduced, "swimming", "sea", { "sea" }));
	CHECK(context_is(reduced, "honor", "formal", { "@original", "formal" }));
}

TEST(wardrobe_export_retire_shared) {
	auto request = request_for(work);
	auto& plan = request.m_plan;
	plan.m_presets = { plan.m_presets[0], plan.m_presets[3] };
	plan.m_presets.front().m_contexts = { "combat", "swimming", "honor", "everyday" };
	plan.m_defaults = { { "everyday", "day" }, { "combat", "day" }, { "swimming", "day" }, { "honor", "day" } };
	const auto first = prepare_wardrobe(request, {}, {});
	CHECK(first.m_batch && first.m_bytes == library_host_bytes + 2 * 11);
	if (!first.m_batch)
		return;
	const auto initial = published(plan, publish_wardrobe(*first.m_batch, {}, {}));
	CHECK(initial.m_contexts.size() == 4 && calls.m_rebuilds == 1);
	const auto folders = folders_of(initial);
	if (!folders.contains("day") || !folders.contains("dusk"))
		return;
	const auto installed = snapshot(calls.m_models);
	const auto character = calls.m_models / plan.m_character_id;
	const auto kept = snapshot(character / folders.at("dusk"));

	plan.m_presets.erase(plan.m_presets.begin());
	plan.m_defaults.clear();
	request.m_library.m_max_bytes = library_host_bytes + 11;
	const auto remove_day = [&] {
		const auto review = prepare_wardrobe(request, {}, {});
		CHECK(review.m_batch && !blocked(review.m_problems) && review.m_bytes == request.m_library.m_max_bytes);
		CHECK(review.m_removal_count == 1 && review.m_problems.size() > 1 && review.m_problems.front().m_subject == "day");
		CHECK(std::ranges::count_if(review.m_problems, [](const s_problem& problem) {
			return problem.m_subject == "day" && problem.m_text.find("remove") != std::string::npos;
		}) == 1);
		CHECK(fs::is_directory(character / folders.at("day")));
		return review;
	};
	const auto attempt = remove_day();
	if (!attempt.m_batch)
		return;
	calls.m_bad_host = true;
	const auto failed = publish_wardrobe(*attempt.m_batch, {}, {});
	calls.m_bad_host = false;
	CHECK(failed.m_status == convert_status::failed && blocked(failed.m_problems) && calls.m_rebuilds == 2);
	CHECK(!calls.m_placed.contains(fs::path(folders.at("day"))) && calls.m_placed.contains(fs::path(folders.at("dusk"))));
	CHECK(snapshot(calls.m_models) == installed);

	const auto retry = remove_day();
	if (!retry.m_batch)
		return;
	const auto result = publish_wardrobe(*retry.m_batch, {}, {});
	const auto reduced = published(plan, result);
	CHECK(result.m_bytes == retry.m_bytes && calls.m_rebuilds == 3);
	CHECK(reduced.m_contexts.size() == 1 && context_is(reduced, "everyday", "dusk", { "dusk" }));
	CHECK(!fs::exists(character / folders.at("day")) && snapshot(character / folders.at("dusk")) == kept);
}

TEST(wardrobe_export_replacement_budget) {
	auto request = request_for(work);
	const auto ordinary = calls.m_models / "somebody" / "ordinary";
	put_model(ordinary, "Day", "OTHER");
	const auto kept = snapshot(ordinary);
	const auto first = prepare_wardrobe(request, {}, {});
	CHECK(first.m_batch && first.m_bytes == library_host_bytes + 5 + 4 * 11);
	if (!first.m_batch)
		return;
	const auto initial = published(request.m_plan, publish_wardrobe(*first.m_batch, {}, {}), 1);
	CHECK(calls.m_rebuilds == 1 && snapshot(ordinary) == kept);
	const auto installed = snapshot(calls.m_models);
	const auto live = snapshot(calls.m_models / "_live");
	const auto models = snapshot(calls.m_models / "somebody");

	calls.m_suffix = "more";
	request.m_plan.m_name = "Renamed";
	request.m_plan.m_presets.front().m_name = "New Day";
	request.m_plan.m_defaults["honor"] = "formal";
	std::swap(request.m_plan.m_presets[0], request.m_plan.m_presets[3]);
	request.m_library.m_max_bytes = library_host_bytes + 5 + 4 * 15 - 1;
	const auto over = prepare_wardrobe(request, {}, {});
	CHECK(!over.m_batch && blocked(over.m_problems));
	CHECK(calls.m_rebuilds == 1 && snapshot(calls.m_models) == installed);

	++request.m_library.m_max_bytes;
	const auto exact = prepare_wardrobe(request, {}, {});
	CHECK(exact.m_batch && exact.m_bytes == request.m_library.m_max_bytes);
	CHECK(calls.m_rebuilds == 1 && snapshot(calls.m_models / "_live") == live && snapshot(calls.m_models / "somebody") == models);
	if (!exact.m_batch)
		return;
	const auto result = publish_wardrobe(*exact.m_batch, {}, {});
	const auto updated = published(request.m_plan, result, 1);
	CHECK(result.m_bytes == exact.m_bytes && calls.m_rebuilds == 2);
	CHECK(folders_of(updated) == folders_of(initial) && snapshot(ordinary) == kept);
	CHECK(context_is(updated, "honor", "formal", { "@original", "formal" }));
}

TEST(wardrobe_export_independent_ids) {
	auto request = request_for(work);
	request.m_plan.m_presets.resize(1);
	request.m_plan.m_defaults.clear();
	const auto first = prepare_wardrobe(request, {}, {});
	CHECK(first.m_batch);
	if (!first.m_batch)
		return;
	const auto initial = published(request.m_plan, publish_wardrobe(*first.m_batch, {}, {}));
	CHECK(initial.m_presets.size() == 1 && context_is(initial, "everyday", "day", { "day" }));
	if (initial.m_presets.size() != 1)
		return;
	const auto old = calls.m_models / "somebody" / initial.m_presets.front().m_model;
	const auto kept = snapshot(old);

	// same character, preset id and visible names, but a different wardrobe
	request.m_plan.m_id = "second";
	request.m_plan.m_presets.front().m_options[1] = 1;
	const auto second = prepare_wardrobe(request, {}, {});
	CHECK(second.m_batch && second.m_bytes == library_host_bytes + 2 * 11);
	if (!second.m_batch)
		return;
	const auto result = publish_wardrobe(*second.m_batch, {}, {});
	CHECK(result.m_status == convert_status::done && result.m_bytes == second.m_bytes && calls.m_rebuilds == 2);
	const auto catalog = parse_wardrobe_catalog(read_file(calls.m_models / "_live" / "wardrobes.json", 1 << 20).value_or(""));
	CHECK(catalog && catalog->m_wardrobes.size() == 2);
	if (!catalog || catalog->m_wardrobes.size() != 2)
		return;
	for (const auto& entry : catalog->m_wardrobes) {
		CHECK(entry.m_id == initial.m_id || entry.m_id == "second");
		CHECK(entry.m_presets.size() == 1 && entry.m_presets.front().m_id == "day");
		if (entry.m_presets.size() == 1)
			CHECK((entry.m_presets.front().m_model == initial.m_presets.front().m_model) == (entry.m_id == initial.m_id));
	}
	CHECK(snapshot(old) == kept && list_models(calls.m_models).size() == 2);
	check_clean();
}

TEST(wardrobe_export_ordinary_name) {
	auto request = request_for(work);
	request.m_plan.m_presets.resize(1);
	request.m_plan.m_defaults.clear();
	const auto review = prepare_wardrobe(request, {}, {});
	CHECK(review.m_batch);
	if (!review.m_batch)
		return;
	const auto entry = published(request.m_plan, publish_wardrobe(*review.m_batch, {}, {}));
	if (entry.m_presets.size() != 1)
		return;
	const auto& preset = entry.m_presets.front();
	const auto character = calls.m_models / entry.m_character_id;
	const auto destination = character / preset.m_model;
	const auto ordinary = find_place(calls.m_models, entry.m_character_id, preset.m_name);
	CHECK(!ordinary.m_taken && ordinary.m_folder.parent_path() == character && ordinary.m_folder != destination && !fs::exists(ordinary.m_folder));
	if (ordinary.m_folder.parent_path() != character || fs::exists(ordinary.m_folder))
		return;
	put_model(ordinary.m_folder, preset.m_name, "ORDINARY");
	const auto again = find_place(calls.m_models, entry.m_character_id, preset.m_name);
	CHECK(again.m_taken && again.m_folder == ordinary.m_folder);
}

TEST(wardrobe_export_reselect) {
	auto request = request_for(work);
	auto& plan = request.m_plan;
	plan.m_presets = { plan.m_presets[0], plan.m_presets[3] };
	plan.m_defaults.clear();
	const auto character = calls.m_models / plan.m_character_id;
	const auto live = calls.m_models / "_live";

	// the other wardrobe owns a different model with the same preset id and name
	auto other = request;
	other.m_plan.m_id = "other";
	other.m_plan.m_presets.erase(other.m_plan.m_presets.begin());
	other.m_plan.m_presets.front().m_options.back() = 0;
	calls.m_suffix = "other";
	const auto seed = prepare_wardrobe(other, {}, {});
	CHECK(seed.m_batch);
	if (!seed.m_batch)
		return;
	const auto kept = published(other.m_plan, publish_wardrobe(*seed.m_batch, {}, {}));
	if (kept.m_presets.size() != 1)
		return;
	const auto kept_folder = character / kept.m_presets.front().m_model;
	const auto unchanged = snapshot(kept_folder);
	CHECK(seed.m_bytes == library_host_bytes + 16);
	calls.m_suffix.clear();
	constexpr auto with_day = library_host_bytes + 16 + 11;

	const auto both = prepare_wardrobe(request, {}, {});
	CHECK(both.m_batch && both.m_bytes == with_day + 11);
	if (!both.m_batch)
		return;
	const auto initial = published(plan, publish_wardrobe(*both.m_batch, {}, {}), 0, &kept);
	const auto folders = folders_of(initial);
	if (!folders.contains("day") || !folders.contains("dusk"))
		return;
	const auto& day = folders.at("day");
	const auto& dusk = folders.at("dusk");
	const auto installed = snapshot(calls.m_models);
	const auto previous_models = snapshot(character);
	const auto previous_live = snapshot(live);

	plan.m_presets.back().m_selected = false;
	plan.m_presets.front().m_options[1] = 1;
	const auto alone = [&] {
		const auto before = calls.m_conversions.size();
		const auto review = prepare_wardrobe(request, {}, {});
		CHECK(review.m_batch && !blocked(review.m_problems) && review.m_bytes == with_day);
		CHECK(calls.m_conversions.size() == before + 1 && calls.m_conversions.back().m_name == "Day");
		CHECK(std::ranges::any_of(review.m_problems, [](const s_problem& problem) {
			return !problem.m_blocks && problem.m_text.find("remove") != std::string::npos && problem.m_text.find("Dusk") != std::string::npos;
		}));
		CHECK(snapshot(character) == previous_models && snapshot(live) == previous_live);
		return review;
	};
	const auto attempt = alone();
	CHECK(calls.m_rebuilds == 2);
	if (!attempt.m_batch)
		return;
	calls.m_bad_host = true;
	const auto failed = publish_wardrobe(*attempt.m_batch, {}, {});
	calls.m_bad_host = false;
	CHECK(failed.m_status == convert_status::failed && blocked(failed.m_problems) && calls.m_rebuilds == 3);
	const auto placed = calls.m_placed.find(fs::path(day) / model_name);
	CHECK(placed != calls.m_placed.end() && placed->second == block_for(plan.m_presets.front().m_options));
	CHECK(!calls.m_placed.contains(fs::path(dusk)));
	CHECK(snapshot(calls.m_models) == installed);

	request.m_library.m_max_bytes = with_day;
	const auto retry = alone();
	if (!retry.m_batch)
		return;
	const auto result = publish_wardrobe(*retry.m_batch, {}, {});
	const auto reduced = published(plan, result, 0, &kept);
	CHECK(result.m_bytes == retry.m_bytes && calls.m_rebuilds == 4);
	CHECK(reduced.m_presets.size() == 1 && reduced.m_presets.front().m_model == day && !fs::exists(character / dusk));
	CHECK(context_is(reduced, "everyday", "day", { "day" }) && snapshot(kept_folder) == unchanged);

	request.m_library.m_max_bytes += 11;
	plan.m_presets.back().m_selected = true;
	const auto again = prepare_wardrobe(request, {}, {});
	CHECK(again.m_batch && again.m_bytes == both.m_bytes);
	if (!again.m_batch)
		return;
	const auto restored = publish_wardrobe(*again.m_batch, {}, {});
	const auto final_entry = published(plan, restored, 0, &kept);
	CHECK(restored.m_bytes == both.m_bytes && calls.m_rebuilds == 5 && folders_of(final_entry) == folders);
	CHECK(context_is(final_entry, "everyday", "day", { "day", "dusk" }) && snapshot(kept_folder) == unchanged);
}

TEST(wardrobe_export_retire_changed) {
	auto request = request_for(work);
	auto& plan = request.m_plan;
	plan.m_presets = { plan.m_presets[0], plan.m_presets[3] };
	plan.m_defaults.clear();
	const auto both = prepare_wardrobe(request, {}, {});
	CHECK(both.m_batch);
	if (!both.m_batch)
		return;
	const auto initial = published(plan, publish_wardrobe(*both.m_batch, {}, {}));
	const auto folders = folders_of(initial);
	if (!folders.contains("dusk"))
		return;
	plan.m_presets.back().m_selected = false;
	const auto review = prepare_wardrobe(request, {}, {});
	CHECK(review.m_batch);
	if (!review.m_batch)
		return;

	// the omitted model changed after review, without changing its size
	const auto character = calls.m_models / plan.m_character_id;
	const auto block = character / folders.at("dusk") / model_name;
	CHECK(fs::file_size(block) == 11);
	CHECK(std::ofstream(block, std::ios::binary) << std::string(11, 'x'));
	const auto edited = snapshot(character);
	const auto live = snapshot(calls.m_models / "_live");
	const auto result = publish_wardrobe(*review.m_batch, {}, {});
	CHECK(result.m_status == convert_status::failed && blocked(result.m_problems));
	CHECK(snapshot(character) == edited && snapshot(calls.m_models / "_live") == live);
	check_clean();
}

TEST(wardrobe_export_rollback) {
	auto request = request_for(work);
	request.m_plan.m_presets.back().m_selected = false;
	put_model(calls.m_models / "somebody" / "ordinary", "Other", "KEEP");
	const auto first = prepare_wardrobe(request, {}, {});
	CHECK(first.m_batch);
	if (!first.m_batch)
		return;
	const auto initial = published(request.m_plan, publish_wardrobe(*first.m_batch, {}, {}), 1);
	CHECK(initial.m_contexts.size() == 2 && calls.m_rebuilds == 1);
	const auto old = folders_of(initial);
	const auto installed = snapshot(calls.m_models);

	// replace three models and add one. the bad host fails the real rebuild after placement
	request.m_plan.m_presets.back().m_selected = true;
	request.m_plan.m_presets.front().m_name = "Replacement";
	calls.m_suffix = "changed";
	calls.m_bad_host = true;
	const auto review = prepare_wardrobe(request, {}, {});
	CHECK(review.m_batch && calls.m_rebuilds == 1);
	if (!review.m_batch)
		return;
	const auto result = publish_wardrobe(*review.m_batch, {}, {});
	CHECK(result.m_status == convert_status::failed && blocked(result.m_problems) && calls.m_rebuilds == 2);
	for (const auto& preset : request.m_plan.m_presets) {
		if (!preset.m_selected)
			continue;
		const auto block = block_for(preset.m_options);
		if (const auto previous = old.find(preset.m_id); previous != old.end()) {
			const auto placed = calls.m_placed.find(fs::path(previous->second) / model_name);
			CHECK(placed != calls.m_placed.end() && placed->second == block);
		} else {
			CHECK(std::ranges::any_of(calls.m_placed, [&](const auto& part) { return part.first.filename() == "model.blk" && part.second == block; }));
		}
	}
	CHECK(snapshot(calls.m_models) == installed);
	CHECK(publish_wardrobe(*review.m_batch, {}, {}).m_status == convert_status::failed && calls.m_rebuilds == 2);
	CHECK(snapshot(calls.m_models) == installed);
}

TEST(wardrobe_export_growth_after_review) {
	const auto request = request_for(work);
	const auto review = prepare_wardrobe(request, {}, {});
	CHECK(review.m_batch && review.m_bytes == library_host_bytes + 4 * 11);
	if (!review.m_batch)
		return;
	const auto other = calls.m_models / "somebody" / "other";
	put_model(other, "Late addition", "X");
	const auto kept = snapshot(other);
	const auto result = publish_wardrobe(*review.m_batch, {}, {});
	CHECK(result.m_status == convert_status::failed && blocked(result.m_problems));
	CHECK(calls.m_rebuilds == 1 && snapshot(other) == kept && list_models(calls.m_models).size() == 1);
	CHECK(!fs::exists(calls.m_models / "_live" / "library.json") && !fs::exists(calls.m_models / "_live" / "wardrobes.json"));
	check_clean();
}

TEST(wardrobe_export_changed_work) {
	const auto request = request_for(work);
	const auto before = snapshot(calls.m_models);
	const auto review = prepare_wardrobe(request, {}, {});
	CHECK(review.m_batch && calls.m_conversions.size() == 4);
	if (!review.m_batch || calls.m_conversions.empty())
		return;
	const auto& last = calls.m_conversions.back();
	const auto card = last.m_output / card_name;
	const auto size = fs::file_size(card);
	CHECK(size > 0 && (std::ofstream(card, std::ios::binary) << std::string(size, 'z')));
	const auto result = publish_wardrobe(*review.m_batch, {}, {});
	CHECK(result.m_status == convert_status::failed && blocked(result.m_problems));
	CHECK(calls.m_rebuilds == 0 && snapshot(calls.m_models) == before);
}

TEST(wardrobe_export_discard) {
	const auto request = request_for(work);
	const auto before = snapshot(calls.m_models);
	auto review = prepare_wardrobe(request, {}, {});
	CHECK(review.m_batch && calls.m_conversions.size() == 4);
	auto held = review.m_batch;
	review.m_batch.reset();
	for (const auto& conversion : calls.m_conversions)
		CHECK(fs::is_regular_file(conversion.m_output / model_name));
	held.reset();
	CHECK(calls.m_rebuilds == 0 && snapshot(calls.m_models) == before);
}

TEST(wardrobe_export_cancel) {
	const auto request = request_for(work);
	const auto before = snapshot(calls.m_models);
	std::stop_source cancelled;
	cancelled.request_stop();
	CHECK(!prepare_wardrobe(request, {}, cancelled.get_token()).m_batch);
	CHECK(calls.m_conversions.empty() && calls.m_rebuilds == 0 && snapshot(calls.m_models) == before);

	std::stop_source during;
	calls.m_stop_after_first = &during;
	const auto interrupted = prepare_wardrobe(request, {}, during.get_token());
	CHECK(!interrupted.m_batch && during.stop_requested() && calls.m_conversions.size() == 1);
	CHECK(calls.m_rebuilds == 0 && snapshot(calls.m_models) == before);
	calls.m_stop_after_first = nullptr;
	const auto review = prepare_wardrobe(request, {}, {});
	CHECK(review.m_batch);
	if (!review.m_batch)
		return;
	CHECK(publish_wardrobe(*review.m_batch, {}, cancelled.get_token()).m_status == convert_status::cancelled);
	CHECK(calls.m_rebuilds == 0 && snapshot(calls.m_models) == before);
	CHECK(publish_wardrobe(*review.m_batch, {}, {}).m_status == convert_status::failed);
	CHECK(calls.m_rebuilds == 0 && snapshot(calls.m_models) == before);
}

TEST(wardrobe_export_stage_failure) {
	const auto request = request_for(work);
	put_model(calls.m_models / "somebody" / "kept", "Kept", "KEEP");
	CHECK(rebuild_library(request.m_library, {}, {}).m_status == convert_status::done);
	const auto installed = snapshot(calls.m_models);
	calls.m_fail_at = 2;
	const auto failed = prepare_wardrobe(request, {}, {});
	CHECK(!failed.m_batch && calls.m_conversions.size() == 2 && calls.m_rebuilds == 0);
	CHECK(std::ranges::any_of(failed.m_problems, [](const s_problem& problem) { return problem.m_blocks && problem.m_kind == problem_kind::disk_full; }));
	CHECK(snapshot(calls.m_models) == installed);
}

TEST(wardrobe_export_invalid_plan) {
	const auto request = request_for(work);
	const auto refused = [&](auto change) {
		auto invalid = request;
		change(invalid.m_plan);
		const auto review = prepare_wardrobe(invalid, {}, {});
		return !review.m_batch && blocked(review.m_problems) && calls.m_conversions.empty() && calls.m_rebuilds == 0 && fs::is_empty(calls.m_models);
	};
	CHECK(refused([](auto& plan) { plan.m_id = "bad/id"; }));
	CHECK(refused([](auto& plan) { plan.m_character_id = "_live"; }));
	CHECK(refused([](auto& plan) { plan.m_outfit_id.clear(); }));
	CHECK(refused([](auto& plan) { plan.m_presets.back().m_id = "day"; }));
	CHECK(refused([](auto& plan) { plan.m_presets.front().m_id = "@original"; }));
	CHECK(refused([](auto& plan) { plan.m_presets.front().m_contexts.clear(); }));
	CHECK(refused([](auto& plan) { plan.m_presets.front().m_contexts = { "everyday", "combat", "everyday" }; }));
	CHECK(refused([](auto& plan) { plan.m_presets.front().m_contexts.push_back("unknown"); }));
	CHECK(refused([](auto& plan) { plan.m_defaults["everyday"] = "sea"; }));
	CHECK(refused([](auto& plan) { plan.m_defaults["swimming"] = "@original"; }));
	CHECK(refused([](auto& plan) { plan.m_presets.front().m_options.pop_back(); }));
	CHECK(refused([](auto& plan) { plan.m_presets.front().m_options[4] = 2; }));
	CHECK(refused([](auto& plan) {
		for (auto& preset : plan.m_presets)
			preset.m_selected = false;
	}));
}
