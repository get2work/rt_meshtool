// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/wardrobe_restore.h"

#include <fstream>
#include <utility>

#include "core/game/hash.h"
#include "system/files.h"
#include "system/scripts_folder.h"
#include "system/wardrobe_groups.h"
#include "system/wardrobe_plans.h"
#include "system/wardrobe_store.h"
#include "test.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

namespace {
	s_inspection inspected() {
		s_inspection found;
		found.m_character_id = "anastasya";
		found.m_outfit_id = "default";
		found.m_variants = {
			{ "Wardrobe", { "Everyday: Custom", "B", "C", "D", "E", "F", "G", "H", "I", "J" } },
			{ "Upper", { "Full", "Light", "Short", "Open", "Long", "Off" }, 0, 1, 0x41 },
			{ "Skirt", { "Full", "Narrow", "Short", "Off" }, 0, 2, 0x41 },
			{ "Inner", { "Original", "Ice", "Blue", "Off" }, 0, 3, 0x41 },
			{ "Sapphire top", { "On", "Off" }, 1, 4, 0x124 },
			{ "Sapphire bottom", { "On", "Off" }, 0, 5, 0x124 },
			{ "Arms", { "All", "Gloves", "Wraps", "Bare" }, 3, 6, 0x1f7 },
			{ "Stockings", { "Trim", "Plain", "Off" }, 2, 7, 0x1f7 },
			{ "Shoes", { "On", "Off" }, 1, 8, 0x1f7 },
			{ "Accessories", { "All", "Bow", "Jewelry", "None", "A", "B", "C", "D" }, 3, 9, 0x1f7 },
			{ "Ears", { "On", "Off" } }
		};
		return found;
	}

	s_wardrobe_plan expected() {
		return { "anastasya_layers", "My Layers", "anastasya", "default", {
			{ "water", "Swimming", { "swimming" }, { 0, 5, 2, 2, 1, 0, 3, 2, 1, 3, 1 } },
			{ "heavy", "Full Kit", { "combat", "honor" }, { 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0 } },
			{ "light", "Relaxed Kit", { "everyday" }, { 0, 1, 1, 1, 1, 0, 1, 1, 1, 7, 0 } }
		}, { { "everyday", "light" }, { "combat", "heavy" }, { "swimming", "water" }, { "honor", "@original" } } };
	}

	fs::path preset_folder(const fs::path& models, const std::string& id) {
		return models / "anastasya" / wardrobe_model_id("anastasya_layers", id);
	}

	fs::path published(const fs::path& work) {
		const auto plan = expected();
		const auto found = inspected();
		s_library_request request;
		request.m_scripts = fs::absolute(work);
		request.m_host.assign(library_host_bytes, 0x42);
		request.m_bundle_of = [](uint64_t) { return 37u; };
		const auto models = models_folder(request.m_scripts);
		s_wardrobe_entry entry{ plan.m_id, plan.m_name, plan.m_character_id, plan.m_outfit_id, {
			{ "everyday", "light", { "light" } }, { "combat", "heavy", { "heavy" } },
			{ "swimming", "water", { "water" } }, { "honor", "@original", { "@original", "heavy" } }
		} };
		for (const auto& preset : plan.m_presets) {
			const auto folder = preset_folder(models, preset.m_id);
			fs::create_directories(folder);
			entry.m_presets.push_back({ preset.m_id, preset.m_name, to_text(folder.filename()) });
			s_manifest saved;
			saved.m_app = "0.2.0";
			saved.m_version = "7.3.0";
			saved.m_name = preset.m_name;
			saved.m_character_id = plan.m_character_id;
			saved.m_character = "Anastasya";
			saved.m_outfit_id = plan.m_outfit_id;
			saved.m_outfit = "Default";
			saved.m_index_sha256.assign(64, 'a');
			saved.m_prefab_hashes = { 123 };
			// nine recorded choices, with two visible rows in a different order
			for (const auto index : { 0, 2, 1, 3, 6, 7, 8, 9, 10 }) {
				const auto& row = found.m_variants.at(index);
				saved.m_variants.emplace_back(row.m_name, row.m_options.at(preset.m_options.at(index)));
			}
			const byte_buffer block(preset.m_id.begin(), preset.m_id.end());
			saved.m_files = { { "model.blk", block.size(), sha256(block) } };
			saved.m_bundles = { { 11, "mesh", 0, block.size(), 1, 70, 900, 80, {} } };
			CHECK(std::ofstream(folder / model_name, std::ios::binary) << preset.m_id);
			CHECK(std::ofstream(folder / manifest_name, std::ios::binary) << manifest_text(saved));
		}
		request.m_wardrobe = entry;
		CHECK(rebuild_library(request, {}, {}).m_status == convert_status::done);
		return models;
	}

	void rejected(const fs::path& models, const s_inspection& found = inspected()) {
		s_problem problem;
		CHECK(!restore_wardrobe(models, found, problem));
		CHECK(problem.m_blocks && !problem.m_text.empty());
	}
}

TEST(wardrobe_restore_published) {
	const auto models = published(work);
	const auto found = inspected();
	const auto path = models / "_live" / "wardrobes.json";
	const auto before = read_file(path, wardrobe_catalog_max_bytes);
	s_problem problem;
	problem.m_text = problem.m_detail = "old";
	auto plan = restore_wardrobe(models, found, problem);
	CHECK(plan == expected() && problem.m_text.empty() && problem.m_detail.empty());
	CHECK(!fs::exists(models / "_wardrobes"));
	if (!plan || plan != expected())
		return;
	plan->m_presets[1].m_name = "New name";
	plan->m_presets[1].m_options[1] = 4;
	CHECK(save_wardrobe_plan(models, *plan, found, problem));
	CHECK(load_wardrobe_plan(models, found, problem) == plan);
	CHECK(read_file(path, wardrobe_catalog_max_bytes) == before);
}

TEST(wardrobe_restore_shared_defaults) {
	const auto models = published(work);
	auto catalog = model_wardrobes(models).value();
	auto& contexts = catalog.m_wardrobes.at(0).m_contexts;
	contexts.at(0).m_presets = { "heavy", "light" };
	contexts.at(1).m_presets = { "heavy", "light" };
	CHECK(std::ofstream(models / "_live" / "wardrobes.json", std::ios::binary) << wardrobe_catalog_text(catalog));
	auto plan = expected();
	plan.m_presets.at(1).m_contexts = { "everyday", "combat", "honor" };
	plan.m_presets.at(2).m_contexts = { "everyday", "combat" };
	s_problem problem;
	CHECK(restore_wardrobe(models, inspected(), problem) == plan && problem.m_text.empty());
}

TEST(wardrobe_restore_unrelated) {
	const auto root = fs::absolute(work);
	const auto models = models_folder(root);
	fs::create_directories(models);
	s_problem problem;
	problem.m_text = problem.m_detail = "old";
	CHECK(!restore_wardrobe(models, inspected(), problem) && problem.m_text.empty() && problem.m_detail.empty());
	CHECK(fs::is_empty(models));
	CHECK(published(root) == models);
	fs::remove(models / "_live" / "library.json");
	rejected(models);
	auto other = inspected();
	other.m_character_id = "other";
	CHECK(!restore_wardrobe(models, other, problem) && problem.m_text.empty());
	other = inspected();
	other.m_outfit_id = "summer";
	CHECK(!restore_wardrobe(models, other, problem) && problem.m_text.empty());
	fs::remove(models / "_live" / "wardrobes.json");
	CHECK(!restore_wardrobe(models, inspected(), problem) && problem.m_text.empty());
}

TEST(wardrobe_restore_partial) {
	const auto models = published(work);
	const auto folder = preset_folder(models, "light");
	const auto path = folder / manifest_name;
	const auto saved = parse_manifest(read_file(path, 65536).value()).value();
	const auto altered = [&](auto change) {
		auto copy = saved;
		change(copy);
		CHECK(std::ofstream(path, std::ios::binary) << manifest_text(copy));
		rejected(models);
	};
	altered([](auto& copy) { copy.m_variants.pop_back(); });
	altered([](auto& copy) { copy.m_variants.back() = copy.m_variants.front(); });
	altered([](auto& copy) { copy.m_variants.emplace_back("Sapphire top", "On"); });
	altered([](auto& copy) { copy.m_variants.back().second = "Unknown"; });
	altered([](auto& copy) { copy.m_character_id = "other"; });
	altered([](auto& copy) { copy.m_outfit_id = "other"; });
	altered([](auto& copy) { copy.m_name = "Another preset"; });
	altered([](auto& copy) { copy.m_files.front().m_sha256.assign(64, 'b'); });
	CHECK(std::ofstream(path, std::ios::binary) << manifest_text(saved));
	auto ambiguous = inspected();
	ambiguous.m_variants[1].m_options[3] = "Light";
	rejected(models, ambiguous);
	s_problem problem;
	CHECK(restore_wardrobe(models, inspected(), problem) == expected());
	fs::resize_file(folder / model_name, 1);
	rejected(models);
	CHECK(std::ofstream(folder / model_name, std::ios::binary) << "lights");
	altered([](auto& copy) { ++copy.m_files.front().m_bytes; });
	CHECK(std::ofstream(folder / model_name, std::ios::binary) << "light");
	fs::remove(path);
	rejected(models);
}

TEST(wardrobe_restore_catalog) {
	const auto models = published(work);
	const auto path = models / "_live" / "wardrobes.json";
	const auto original = model_wardrobes(models).value();
	const auto altered = [&](auto change) {
		auto copy = original;
		change(copy);
		const auto text = wardrobe_catalog_text(copy);
		CHECK(!text.empty() && parse_wardrobe_catalog(text));
		CHECK(std::ofstream(path, std::ios::binary) << text);
		rejected(models);
	};
	altered([](auto& catalog) { catalog.m_library_sha256.assign(64, '0'); });
	altered([](auto& catalog) { catalog.m_wardrobes.front().m_id = "other"; });
	altered([](auto& catalog) {
		auto other = catalog.m_wardrobes.front();
		other.m_id = "other";
		for (auto& ref : other.m_presets)
			ref.m_model = wardrobe_model_id(other.m_id, ref.m_id);
		catalog.m_wardrobes.push_back(std::move(other));
	});
	CHECK(std::ofstream(path, std::ios::binary) << "{}");
	rejected(models);
}

TEST(wardrobe_restore_index) {
	const auto models = published(work);
	const auto live = models / "_live";
	const auto path = live / "library.json";
	const auto original = read_file(path, 65536).value();
	const auto missing = wardrobe_model_id("anastasya_layers", "light");
	const auto duplicate = wardrobe_model_id("anastasya_layers", "heavy");
	for (const auto& name : { std::string("unrelated"), duplicate }) {
		auto text = original;
		text.replace(text.find(missing), missing.size(), name);
		CHECK(std::ofstream(path, std::ios::binary) << text);
		rejected(models);
	}
	CHECK(std::ofstream(path, std::ios::binary) << original);
	const auto digest = model_wardrobes(models).value().m_library_sha256;
	fs::resize_file(live / (digest.substr(0, 8) + ".blk"), 1);
	rejected(models);
}

TEST(wardrobe_restore_links) {
	const auto models = published(work);
	const auto folder = preset_folder(models, "heavy");
	for (const auto& path : { folder / model_name, folder / manifest_name, models / "_live" / "library.json", models / "_live" / "wardrobes.json" }) {
		const auto alias = models / "alias";
		fs::create_hard_link(path, alias);
		rejected(models);
		fs::remove(alias);
	}
	s_problem problem;
	CHECK(restore_wardrobe(models, inspected(), problem) == expected());
}

namespace {
	struct s_row {
		s_model m_model;
	};

	std::vector<s_row> grouped_rows(const fs::path& models) {
		const auto folder = preset_folder(models, "heavy");
		const auto other = wardrobe_model_id("another_set", "heavy");
		// one ordinary copy and another wardrobe with identical names, variants and block hashes
		fs::copy(folder, folder.parent_path() / "ordinary");
		fs::copy(folder, folder.parent_path() / other);
		s_library_request request;
		request.m_scripts = models.parent_path().parent_path();
		request.m_host.assign(library_host_bytes, 0x42);
		request.m_bundle_of = [](uint64_t) { return 37u; };
		request.m_wardrobe = s_wardrobe_entry{ "another_set", "My Layers", "anastasya", "default",
			{ { "combat", "heavy", { "heavy" } } }, { { "heavy", "Full Kit", other } } };
		CHECK(rebuild_library(request, {}, {}).m_status == convert_status::done);
		std::vector<s_row> rows;
		const auto listed = list_models(models);
		CHECK(listed.size() == 5);
		for (const auto& path : { folder.parent_path() / other, folder, folder.parent_path() / "ordinary",
			preset_folder(models, "water"), preset_folder(models, "light") }) {
			const auto found = std::ranges::find(listed, path, &s_model::m_folder);
			CHECK(found != listed.end());
			if (found != listed.end())
				rows.push_back({ *found });
		}
		return rows;
	}
}

TEST(wardrobe_restore_groups) {
	const auto models = published(work);
	const auto rows = grouped_rows(models);
	const auto groups = wardrobe_groups(models, rows);
	CHECK(groups.size() == 2);
	if (groups.size() != 2)
		return;
	CHECK(groups[0].m_id == "anastasya_layers" && groups[0].m_name == "My Layers");
	CHECK(groups[0].m_character_id == "anastasya" && groups[0].m_outfit_id == "default");
	CHECK(groups[0].m_indices == std::vector<int>({ 3, 1, 4 }));
	CHECK(groups[1].m_id == "another_set" && groups[1].m_name == groups[0].m_name);
	CHECK(groups[1].m_indices == std::vector<int>({ 0 }));

	const auto found = inspected();
	s_problem problem;
	CHECK(!restore_wardrobe(models, found, problem) && !problem.m_text.empty());
	CHECK(restore_wardrobe(models, found, problem, groups[0].m_id) == expected() && problem.m_text.empty());
	auto second = expected();
	second.m_id = "another_set";
	second.m_presets = { second.m_presets.at(1) };
	second.m_presets.front().m_contexts = { "combat" };
	second.m_defaults = { { "combat", "heavy" } };
	CHECK(restore_wardrobe(models, found, problem, groups[1].m_id) == second && problem.m_text.empty());
	CHECK(!restore_wardrobe(models, found, problem, "missing") && problem.m_text.empty());
	auto other = found;
	other.m_outfit_id = "other";
	CHECK(!restore_wardrobe(models, other, problem, groups[1].m_id) && problem.m_text.empty());
	CHECK(!fs::exists(models / "_wardrobes"));
}

TEST(wardrobe_restore_groups_stale) {
	const auto models = published(work);
	const auto rows = grouped_rows(models);
	if (rows.size() != 5)
		return;
	const auto incomplete = [&](auto change) {
		auto copy = rows;
		change(copy);
		const auto groups = wardrobe_groups(models, copy);
		CHECK(groups.size() == 1 && groups.front().m_id == "another_set" && groups.front().m_indices == std::vector<int>({ 0 }));
	};
	incomplete([](auto& copy) { copy.pop_back(); });
	incomplete([](auto& copy) { copy.push_back(copy[1]); });
	incomplete([](auto& copy) { copy[1].m_model.m_folder = copy[2].m_model.m_folder; });
	incomplete([](auto& copy) { copy[1].m_model.m_damaged = true; });
	incomplete([](auto& copy) { copy[1].m_model.m_manifest.m_files.at(0).m_sha256.assign(64, 'b'); });
	incomplete([](auto& copy) { copy[1].m_model.m_manifest.m_name = "Changed"; });
	incomplete([](auto& copy) { copy[1].m_model.m_manifest.m_character_id = "other"; });
	incomplete([](auto& copy) { copy[1].m_model.m_manifest.m_outfit_id = "other"; });
	incomplete([](auto& copy) { copy[1].m_model.m_manifest.m_variants.clear(); });
	const s_model* listed[]{ &rows[0].m_model, nullptr, &rows[2].m_model, &rows[3].m_model, &rows[4].m_model };
	const auto partial = wardrobe_groups(models, listed);
	CHECK(partial.size() == 1 && partial.front().m_id == "another_set");
	// the list can predate the library lock
	fs::resize_file(preset_folder(models, "heavy") / model_name, 1);
	const auto changed = wardrobe_groups(models, rows);
	CHECK(changed.size() == 1 && changed.front().m_id == "another_set");
	const auto path = models / "_live" / "wardrobes.json";
	auto catalog = model_wardrobes(models).value();
	catalog.m_library_sha256.assign(64, '0');
	CHECK(std::ofstream(path, std::ios::binary) << wardrobe_catalog_text(catalog));
	CHECK(wardrobe_groups(models, rows).empty());
}
