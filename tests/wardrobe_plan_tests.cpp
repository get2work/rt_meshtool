// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/wardrobe_plans.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <fstream>
#include <system_error>

#include "core/json.h"
#include "system/files.h"
#include "test.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

namespace {
	constexpr std::array<uint32_t, 11> counts{ 10, 6, 4, 4, 2, 2, 4, 3, 2, 8, 2 };

	s_inspection inspected() {
		constexpr const char* names[]{ "Wardrobe", "Upper", "Skirt", "Underwear", "Sapphire top", "Sapphire bottom",
			"Arms & gloves", "Stockings", "Shoes", "Accessories", "Ears" };
		constexpr uint32_t masks[]{ 0, 0x41, 0x41, 0x41, 0x124, 0x124, 0x1f7, 0x1f7, 0x1f7, 0x1f7, 0 };
		s_inspection found;
		found.m_character_id = "somebody";
		found.m_outfit_id = "default";
		found.m_name = "private source name";
		for (size_t i = 0; i < counts.size(); ++i) {
			auto& row = found.m_variants.emplace_back();
			row.m_name = names[i];
			row.m_parent_mask = masks[i];
			row.m_parent_distance = masks[i] ? static_cast<uint32_t>(i) : 0;
			for (uint32_t j = 0; j < counts[i]; ++j)
				row.m_options.push_back("Option " + std::to_string(j));
		}
		return found;
	}

	s_wardrobe_plan choices() {
		return { "layers", "Mes tenues", "somebody", "default", {
			{ "sun", "Été \"日\"", { "everyday" }, { 3, 5, 3, 2, 1, 1, 2, 1, 1, 7, 1 } },
			{ "water", "泳ぎ", { "swimming" }, { 5, 4, 1, 3, 1, 0, 3, 2, 1, 5, 0 }, false },
			{ "ice", "Ice", { "honor" }, { 6, 5, 2, 3, 0, 1, 3, 0, 1, 6, 1 } }
		}, { { "everyday", "sun" }, { "swimming", "water" }, { "honor", "@original" } } };
	}

	fs::path make_models(const fs::path& work) {
		const auto models = fs::absolute(work) / "rt_genshin" / "models";
		fs::create_directories(models);
		return models;
	}

	fs::path draft(const fs::path& models) {
		return models / "_wardrobes" / "draft-somebody-default.json";
	}
}

TEST(wardrobe_plan_options) {
	for (uint32_t i = 0; i < 10; ++i)
		CHECK(wardrobe_context(i) == (i < 4 ? "everyday" : i < 6 ? "swimming" : "honor"));
	CHECK(wardrobe_context(10).empty() && wardrobe_context(UINT32_MAX).empty());
	std::vector<uint32_t> options;
	CHECK(!valid_wardrobe_options(options));
	for (auto count : counts)
		options.push_back(count - 1);
	CHECK(valid_wardrobe_options(options));
	for (auto& option : options) {
		++option;
		CHECK(!valid_wardrobe_options(options));
		--option;
	}
	options.push_back(0);
	CHECK(!valid_wardrobe_options(options));
}

TEST(wardrobe_plan_migration) {
	// bytes from the format 1 writer, including its schema digest and hidden choices
	constexpr std::string_view original = R"({
  "format": 1, "schema_sha256": "2955fb30d9e2fb9d36f502b05214297696ac455ffadee116dcbff3384a95b8ff",
  "character_id": "somebody", "outfit_id": "default",
  "id": "layers", "name": "Mes tenues",
  "presets": [
    { "id": "sun", "name": "Été \"日\"", "context": "everyday", "selected": true, "options": [3, 5, 3, 2, 1, 1, 2, 1, 1, 7, 1] },
    { "id": "water", "name": "泳ぎ", "context": "swimming", "selected": false, "options": [5, 4, 1, 3, 1, 0, 3, 2, 1, 5, 0] },
    { "id": "ice", "name": "Ice", "context": "honor", "selected": true, "options": [6, 5, 2, 3, 0, 1, 3, 0, 1, 6, 1] }
  ],
  "defaults": {"everyday": "sun", "honor": "@original", "swimming": "water"}
}
)";
	const auto models = make_models(work);
	const auto path = draft(models);
	fs::create_directory(path.parent_path());
	const auto found = inspected();
	s_problem problem;
	// in format 1 the scalar had to agree with the outfit, even with valid options
	std::string mismatched(original);
	mismatched.at(mismatched.find("3, 5, 3, 2")) = '4';
	std::ofstream(path, std::ios::binary) << mismatched;
	CHECK(!load_wardrobe_plan(models, found, problem) && !problem.m_text.empty());
	std::ofstream(path, std::ios::binary) << original << ' ';
	CHECK(!load_wardrobe_plan(models, found, problem) && !problem.m_text.empty());

	std::ofstream(path, std::ios::binary) << original;
	auto stale = found;
	std::swap(stale.m_variants[4].m_options[0], stale.m_variants[4].m_options[1]);
	CHECK(!load_wardrobe_plan(models, stale, problem) && !problem.m_text.empty());
	const auto loaded = load_wardrobe_plan(models, found, problem);
	const auto expected = choices();
	CHECK(loaded == expected && problem.m_text.empty());
	CHECK(read_file(path, 65536) == original);
	if (!loaded)
		return;

	CHECK(save_wardrobe_plan(models, *loaded, found, problem));
	const auto bytes = read_file(path, 65536);
	const auto before = parse_json(original);
	const auto after = bytes ? parse_json(*bytes) : std::nullopt;
	CHECK(before && after);
	if (!before || !after)
		return;
	CHECK((*after)["format"].whole() == 2);
	CHECK((*after)["schema_sha256"].m_text == (*before)["schema_sha256"].m_text);
	const auto& presets = (*after)["presets"].m_list;
	CHECK(presets.size() == expected.m_presets.size());
	for (size_t i = 0; i < presets.size() && i < expected.m_presets.size(); ++i) {
		CHECK(presets[i]["context"].m_kind == s_json::kind::nothing);
		const auto& contexts = presets[i]["contexts"].m_list;
		CHECK(contexts.size() == 1 && contexts.front().m_text == expected.m_presets[i].m_contexts.front());
	}
	CHECK(load_wardrobe_plan(models, found, problem) == expected);
	CHECK(!fs::exists(models / "_live"));
}

TEST(wardrobe_plan_contexts) {
	CHECK(wardrobe_transformation("anastasya") == "Blessing of Honor");
	CHECK(wardrobe_transformation("somebody").empty());
	auto plan = choices();
	CHECK(!set_preset_context(plan, 0, "honor", true));
	CHECK(plan == choices());

	const auto models = make_models(work);
	auto found = inspected();
	found.m_character_id = plan.m_character_id = "anastasya";
	auto expected = plan;
	CHECK(!set_preset_context(plan, plan.m_presets.size(), "combat", true));
	CHECK(!set_preset_context(plan, 0, "other", true));
	CHECK(!set_preset_context(plan, 0, "everyday", false));
	CHECK(!set_preset_context(plan, 0, "combat", false));
	CHECK(plan == expected);
	for (const auto context : { "combat", "swimming", "honor" }) {
		CHECK(!plan.m_presets[0].has_context(context));
		CHECK(set_preset_context(plan, 0, context, true));
		CHECK(plan.m_presets[0].has_context(context));
		CHECK(!set_preset_context(plan, 0, context, true));
	}
	expected.m_presets[0].m_contexts = { "everyday", "combat", "swimming", "honor" };
	CHECK(plan == expected);
	plan.m_defaults["combat"] = "sun";
	expected.m_defaults["combat"] = "sun";
	s_problem problem;
	CHECK(save_wardrobe_plan(models, plan, found, problem));
	CHECK(load_wardrobe_plan(models, found, problem) == expected);

	// only the everyday default points at the preset being removed from that context
	CHECK(set_preset_context(plan, 0, "swimming", false));
	CHECK(set_preset_context(plan, 0, "honor", false));
	CHECK(set_preset_context(plan, 0, "everyday", false));
	expected.m_presets[0].m_contexts = { "combat" };
	expected.m_defaults.erase("everyday");
	CHECK(!set_preset_context(plan, 0, "combat", false));
	CHECK(plan == expected);
	CHECK(save_wardrobe_plan(models, plan, found, problem));
	CHECK(load_wardrobe_plan(models, found, problem) == expected);
}

TEST(wardrobe_plan_round_trip) {
	const auto models = make_models(work);
	const auto found = inspected();
	auto plan = choices();
	s_problem problem;
	problem.m_text = problem.m_detail = "earlier error";
	CHECK(!load_wardrobe_plan(models, found, problem) && problem.m_text.empty() && problem.m_detail.empty());
	CHECK(fs::is_empty(models));
	CHECK(save_wardrobe_plan(models, plan, found, problem) && problem.m_text.empty());
	CHECK(load_wardrobe_plan(models, found, problem) == plan);
	const auto bytes = read_file(draft(models), 65536);
	CHECK(bytes && parse_json(*bytes) && bytes->find(found.m_name) == bytes->npos && bytes->find("泳ぎ") != bytes->npos);
	CHECK(!fs::exists(models / "_live"));

	auto other = found;
	other.m_outfit_id = "summer";
	CHECK(!load_wardrobe_plan(models, other, problem) && problem.m_text.empty());
	auto second = plan;
	second.m_outfit_id = other.m_outfit_id;
	CHECK(save_wardrobe_plan(models, second, other, problem));
	for (auto& preset : plan.m_presets)
		preset.m_selected = false;
	CHECK(save_wardrobe_plan(models, plan, found, problem));
	CHECK(load_wardrobe_plan(models, found, problem) == plan);
	plan.m_presets.clear();
	plan.m_defaults.clear();
	CHECK(save_wardrobe_plan(models, plan, found, problem));
	CHECK(load_wardrobe_plan(models, found, problem) == plan);
	CHECK(load_wardrobe_plan(models, other, problem) == second);
}

TEST(wardrobe_plan_rejected_save) {
	const auto models = make_models(work);
	const auto found = inspected();
	const auto plan = choices();
	s_problem problem;
	CHECK(save_wardrobe_plan(models, plan, found, problem));
	const auto refused = [&](auto change) {
		auto copy = plan;
		change(copy);
		CHECK(!save_wardrobe_plan(models, copy, found, problem) && !problem.m_text.empty());
		CHECK(load_wardrobe_plan(models, found, problem) == plan && problem.m_text.empty());
	};
	refused([](auto& p) { p.m_character_id = "other"; });
	refused([](auto& p) { p.m_outfit_id = "../other"; });
	refused([](auto& p) { p.m_id = std::string(65, 'a'); });
	refused([](auto& p) { p.m_presets[1].m_id = "sun"; });
	refused([](auto& p) { p.m_presets[1].m_options[1] = 6; });
	refused([](auto& p) { p.m_presets[1].m_options.pop_back(); });
	refused([](auto& p) { p.m_presets[1].m_contexts = { "honor" }; });
	refused([](auto& p) { p.m_presets[2].m_contexts.clear(); });
	refused([](auto& p) { p.m_presets[0].m_contexts.push_back("other"); });
	refused([](auto& p) { p.m_presets[0].m_contexts = { "everyday", "combat", "everyday" }; });
	refused([](auto& p) { p.m_defaults["combat"] = "water"; });
	refused([](auto& p) { p.m_defaults["everyday"] = "water"; });
	refused([](auto& p) { p.m_defaults["swimming"] = "@original"; });
	refused([](auto& p) { p.m_defaults["honor"] = "unknown"; });
	refused([](auto& p) { p.m_name = "../private"; });
	refused([](auto& p) { p.m_name = "   "; });
	refused([](auto& p) { p.m_presets[0].m_name = "bad\nname"; });
	refused([](auto& p) { p.m_presets[0].m_name = "\xc0\x80"; });
	refused([](auto& p) { p.m_presets[0].m_name = std::string(201, 'x'); });
	refused([](auto& p) {
		while (p.m_presets.size() < 65) {
			auto extra = p.m_presets.front();
			extra.m_id = "copy_" + std::to_string(p.m_presets.size());
			p.m_presets.push_back(extra);
		}
	});
}

TEST(wardrobe_plan_stale) {
	const auto models = make_models(work);
	const auto found = inspected();
	const auto plan = choices();
	s_problem problem;
	CHECK(save_wardrobe_plan(models, plan, found, problem));
	const auto stale = [&](auto change) {
		auto copy = found;
		change(copy.m_variants);
		CHECK(!load_wardrobe_plan(models, copy, problem) && !problem.m_text.empty());
	};
	stale([](auto& rows) { std::swap(rows[4].m_options[0], rows[4].m_options[1]); });
	stale([](auto& rows) { rows[7].m_name = "Changed"; });
	stale([](auto& rows) { rows[1].m_parent_mask ^= 1; });
	stale([](auto& rows) { rows[3].m_default = 1; });
	const auto unsupported = [&](auto change) {
		auto copy = found;
		change(copy);
		CHECK(!save_wardrobe_plan(models, plan, copy, problem) && !problem.m_text.empty());
		CHECK(!load_wardrobe_plan(models, copy, problem) && !problem.m_text.empty());
	};
	unsupported([](auto& f) { f.m_character_id = ".."; });
	unsupported([](auto& f) { f.m_variants[0].m_name = "Other"; });
	unsupported([](auto& f) { f.m_variants.pop_back(); });
	unsupported([](auto& f) { f.m_variants[4].m_options.pop_back(); });
	unsupported([](auto& f) { f.m_variants[4].m_parent_mask = 1u << 10; });
	unsupported([](auto& f) { f.m_variants[1].m_parent_distance = 2; });
	CHECK(load_wardrobe_plan(models, found, problem) == plan);
}

TEST(wardrobe_plan_damaged) {
	const auto models = make_models(work);
	const auto found = inspected();
	s_problem problem;
	CHECK(save_wardrobe_plan(models, choices(), found, problem));
	const auto bytes = read_file(draft(models), 65536);
	CHECK(bytes);
	if (!bytes)
		return;
	const auto rejected = [&](const std::string& text) {
		std::ofstream(draft(models), std::ios::binary) << text;
		CHECK(!load_wardrobe_plan(models, found, problem) && !problem.m_text.empty());
	};
	const auto altered = [&](const std::string& from, const std::string& to) {
		auto text = *bytes;
		const auto at = text.find(from);
		CHECK(at != text.npos);
		if (at != text.npos)
			rejected(text.replace(at, from.size(), to));
	};
	altered("\"format\": 2", "\"format\": 1");
	altered("\"format\": 2", "\"format\": 3");
	altered("\"format\": 2", "\"format\": 2, \"format\": 2");
	altered("\"contexts\":", "\"context\": \"everyday\", \"contexts\":");
	altered("[\"honor\"]", "[]");
	altered("\"everyday\"", "\"everyday\", \"everyday\"");
	altered("\"everyday\"", "\"everyday\", \"other\"");
	altered("\"presets\":", "\"source\": \"other\", \"presets\":");
	altered("\"water\"", "\"sun\"");
	altered("\"somebody\"", "\"other\"");
	altered("\"everyday\"", "\"honor\"");
	altered("\"sun\"", "\"../sun\"");
	altered("false", "0");
	altered("[3, 5,", "[3, 6,");
	altered("[3, 5,", "[3, 05,");
	altered("Mes tenues", "\xff");
	rejected(bytes->substr(0, bytes->size() / 2));
	rejected(std::string(65537, ' '));
}

TEST(wardrobe_plan_locked) {
	const auto models = make_models(work);
	const auto found = inspected();
	const auto plan = choices();
	s_problem problem;
	CHECK(save_wardrobe_plan(models, plan, found, problem));
	const HANDLE file = CreateFileW(draft(models).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	CHECK(file != INVALID_HANDLE_VALUE);
	if (file == INVALID_HANDLE_VALUE)
		return;
	auto changed = plan;
	changed.m_name = "New";
	CHECK(!save_wardrobe_plan(models, changed, found, problem) && !problem.m_text.empty());
	CloseHandle(file);
	CHECK(load_wardrobe_plan(models, found, problem) == plan);
	for (const auto& entry : fs::directory_iterator(models / "_wardrobes"))
		CHECK(entry.path() == draft(models));
	CHECK(save_wardrobe_plan(models, changed, found, problem));
	CHECK(load_wardrobe_plan(models, found, problem) == changed);
}

TEST(wardrobe_plan_locations) {
	const auto models = make_models(work);
	const auto found = inspected();
	const auto plan = choices();
	s_problem problem;
	const auto refused = [&](const fs::path& where) {
		CHECK(!save_wardrobe_plan(where, plan, found, problem) && !problem.m_text.empty());
		CHECK(!load_wardrobe_plan(where, found, problem) && !problem.m_text.empty());
	};
	refused(models / "_live");
	refused(make_models(models / "_live"));
	refused(make_models(models / "rt_sp"));
	refused(models / ".." / "models");
	const auto sp = models.parent_path().parent_path() / "rt_sp" / "models";
	fs::create_directories(sp);
	refused(sp);
	CHECK(fs::is_empty(sp));
	CHECK(!fs::exists(models / "_wardrobes"));
	const auto elsewhere = models / "other";
	fs::create_directory(elsewhere);
	std::error_code error;
	fs::create_directory_symlink(elsewhere, models / "_wardrobes", error);
	CHECK(!error || error.value() == ERROR_PRIVILEGE_NOT_HELD);
	if (!error) {
		refused(models);
		CHECK(fs::is_empty(elsewhere));
		fs::remove(models / "_wardrobes");
	}
	fs::create_directory(models / "_wardrobes");
	const auto original = elsewhere / "original";
	std::ofstream(original) << "untouched";
	fs::create_symlink(original, draft(models), error);
	CHECK(!error || error.value() == ERROR_PRIVILEGE_NOT_HELD);
	if (!error) {
		refused(models);
		CHECK(fs::is_symlink(draft(models)));
		fs::remove(draft(models));
	}
	fs::create_hard_link(original, draft(models));
	refused(models);
	CHECK(fs::equivalent(original, draft(models)) && read_file(original, 32) == "untouched");
}
