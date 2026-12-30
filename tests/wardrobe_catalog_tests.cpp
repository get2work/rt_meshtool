// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <string>
#include <string_view>

#include "core/json.h"
#include "system/wardrobe_catalog.h"

using namespace rt_meshtool;

static constexpr std::string_view digest = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
static constexpr std::string_view example = R"({
	"format":1,
	"library_sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
	"wardrobes":[{
		"id":"anastasya_layers","name":"Anastasya Layers","character_id":"anastasya","outfit_id":"default",
		"contexts":[
			{"id":"everyday","default":"day","presets":["day"]},
			{"id":"swimming","default":"swim","presets":["swim"],"return_delay_ms":5000},
			{"id":"honor","default":"@original","presets":["@original","honor"]}
		],
		"presets":[
			{"id":"day","name":"Custom · Narrow train","model":"ana_day"},
			{"id":"swim","name":"Frostveil","model":"ana_swim"},
			{"id":"honor","name":"Aurora","model":"ana_honor"}
		]
	}]
})";

static bool refused(std::string_view from, std::string_view to) {
	std::string text(example);
	const auto at = text.find(from);
	return at != text.npos && !parse_wardrobe_catalog(text.replace(at, from.size(), to));
}

static void check_example(const s_wardrobe_catalog& catalog) {
	CHECK(catalog.m_library_sha256 == digest);
	CHECK(catalog.m_wardrobes.size() == 1);
	if (catalog.m_wardrobes.size() != 1)
		return;
	const auto& entry = catalog.m_wardrobes.front();
	CHECK(entry.m_id == "anastasya_layers" && entry.m_name == "Anastasya Layers");
	CHECK(entry.m_character_id == "anastasya" && entry.m_outfit_id == "default");
	const auto& contexts = entry.m_contexts;
	const auto& presets = entry.m_presets;
	CHECK(contexts.size() == 3 && presets.size() == 3);
	if (contexts.size() != 3 || presets.size() != 3)
		return;
	CHECK(contexts[0].m_id == "everyday" && contexts[0].m_default == "day" && contexts[0].m_presets == std::vector<std::string>{ "day" });
	CHECK(contexts[1].m_id == "swimming" && contexts[1].m_default == "swim" && contexts[1].m_presets == std::vector<std::string>{ "swim" });
	CHECK(contexts[2].m_id == "honor" && contexts[2].m_default == "@original");
	CHECK(contexts[2].m_presets == std::vector<std::string>({ "@original", "honor" }));
	CHECK(presets[0].m_id == "day" && presets[0].m_name == "Custom · Narrow train" && presets[0].m_model == "ana_day");
	CHECK(presets[1].m_id == "swim" && presets[1].m_name == "Frostveil" && presets[1].m_model == "ana_swim");
	CHECK(presets[2].m_id == "honor" && presets[2].m_name == "Aurora" && presets[2].m_model == "ana_honor");
}

TEST(wardrobe_catalog_format_one) {
	const auto catalog = parse_wardrobe_catalog(example);
	CHECK(catalog);
	if (!catalog)
		return;
	check_example(*catalog);
	const auto text = wardrobe_catalog_text(*catalog);
	const auto json = parse_json(text);
	CHECK(json && (*json)["format"].whole() == 1 && (*json)["library_sha256"].m_text == digest);
	CHECK(json && (*json)["wardrobes"].m_list.size() == 1);
	if (json && (*json)["wardrobes"].m_list.size() == 1) {
		const auto& contexts = (*json)["wardrobes"].m_list.front()["contexts"].m_list;
		CHECK(contexts.size() == 3);
		for (const auto& context : contexts) {
			if (context["id"].m_text == "swimming")
				CHECK(context["return_delay_ms"].whole() == 5000);
			else
				CHECK(context.m_members.size() == 3);
		}
	}
	const auto again = parse_wardrobe_catalog(text);
	CHECK(again && wardrobe_catalog_text(*again) == text);
	if (again)
		check_example(*again);
}

TEST(wardrobe_catalog_envelope) {
	CHECK(!parse_wardrobe_catalog(""));
	CHECK(!parse_wardrobe_catalog("[]"));
	CHECK(!parse_wardrobe_catalog(example.substr(0, example.size() - 1)));
	CHECK(!parse_wardrobe_catalog(std::string(example) + "{}"));
	CHECK(refused(R"("format":1,)", ""));
	CHECK(refused(R"("format":1)", R"("format":"1")"));
	CHECK(refused(R"("format":1)", R"("format":2)"));
	CHECK(refused(R"("format":1)", R"("format":01)"));
	CHECK(refused(R"("format":1)", R"("format":1.)" + std::string(16, '0') + "1"));
	CHECK(refused("library_sha256", "sha256"));
	CHECK(refused("wardrobes", "entries"));
	for (const auto& hash : { std::string(), std::string(digest.substr(0, 8)), std::string(63, 'a'), std::string(65, '0'),
			std::string(63, '0') + "A", std::string(63, '0') + "g" }) {
		CHECK(refused(digest, hash));
		CHECK(wardrobe_catalog_text({ hash, {} }).empty());
	}
}

TEST(wardrobe_catalog_closed_objects) {
	CHECK(refused(R"("format":1)", R"("format":1,"format":1)"));
	CHECK(refused(R"("id":"anastasya_layers")", R"("id":"anastasya_layers","\u0069d":"other")"));
	CHECK(refused(R"("default":"day")", R"("default":"day","default":"day")"));
	CHECK(refused(R"("model":"ana_day")", R"("model":"ana_day","model":"ana_day")"));
	CHECK(refused(R"("format":1)", R"("format":1,"script":"unused")"));
	CHECK(refused(R"("name":"Anastasya Layers")", R"("name":"Anastasya Layers","command":null)"));
	CHECK(refused(R"("default":"day")", R"("default":"day","on_enter":[])"));
	CHECK(refused(R"("model":"ana_day")", R"("model":"ana_day","run":{"file":"unused"})"));
	CHECK(refused(R"("name":"Aurora")", R"("name":true)"));
	CHECK(refused(R"("name":"Anastasya Layers",)", ""));
	CHECK(refused(R"("presets":["day"])", R"("presets":"day")"));
	CHECK(refused(R"("presets":["day"])", R"("presets":["day",null])"));
}

TEST(wardrobe_catalog_contexts) {
	CHECK(refused("everyday", "unknown"));
	CHECK(refused("everyday", "honor"));
	CHECK(refused(R"(,"return_delay_ms":5000)", ""));
	CHECK(refused("5000", "4999"));
	CHECK(refused("5000", "05000"));
	CHECK(refused("5000", "5000." + std::string(13, '0') + "1"));
	CHECK(refused("5000", R"("5000")"));
	CHECK(refused(R"("id":"everyday")", R"("id":"everyday","return_delay_ms":5000)"));
	CHECK(refused(R"("default":"day",)", ""));
	CHECK(refused(R"("default":"day")", R"("default":"swim")"));
	CHECK(refused(R"("default":"day")", R"("default":"@original")"));
	CHECK(refused(R"(["day"])", R"(["day","missing"])"));
	CHECK(refused(R"(["day"])", R"(["day","day"])"));
	CHECK(refused(R"(["day"])", "[]"));
	CHECK(refused(R"(["@original","honor"])", R"(["@original","@original","honor"])"));
	CHECK(refused(R"("model":"ana_day"})", R"("model":"ana_day"},{"id":"day","name":"Other","model":"extra"})"));
	CHECK(refused(R"("model":"ana_day"})", R"("model":"ana_day"},{"id":"unused","name":"Other","model":"extra"})"));
	CHECK(refused(R"("id":"honor","name")", R"("id":"@original","name")"));
	CHECK(refused("ana_day", "ana_swim"));
	CHECK(refused("ana_day", "ANA_SWIM"));
}

TEST(wardrobe_catalog_ids_and_folders) {
	for (const auto* id : { "", "Upper", "with space", "../parent", "bad-id", "@original" }) {
		CHECK(refused("anastasya_layers", id));
		CHECK(refused(R"("character_id":"anastasya")", R"("character_id":)" + json_text(id)));
		CHECK(refused(R"("outfit_id":"default")", R"("outfit_id":)" + json_text(id)));
	}
	for (const auto* model : { "", "@original", ".", "..", "../other", "a/b", "a\\b", "C:other", "\\\\server\\share", "a:stream",
			"a.", "a ", "_live", "nul", "con", "com1", "lpt9", "COM1.txt", ".hidden", "夜" })
		CHECK(refused(R"("ana_day")", json_text(model)));
}

static s_wardrobe_entry single() {
	return { "layers", "夜 \"雪\"", "hero", "default", { { "honor", "blue", { "@original", "blue" } } }, { { "blue", "Bleu 🌊", "coat_1" } } };
}

TEST(wardrobe_catalog_shared_presets) {
	auto entry = single();
	entry.m_contexts = {
		{ "everyday", "blue", { "blue", "@original" } },
		{ "combat", "blue", { "@original", "blue" } },
		{ "swimming", "@original", { "blue", "@original" } },
		{ "honor", "blue", { "@original", "blue" } }
	};
	const auto text = wardrobe_catalog_text({ std::string(digest), { entry } });
	const auto parsed = parse_wardrobe_catalog(text);
	CHECK(parsed && parsed->m_wardrobes.size() == 1 && wardrobe_catalog_text(*parsed) == text);
	if (parsed && parsed->m_wardrobes.size() == 1) {
		const auto& saved = parsed->m_wardrobes.front();
		CHECK(saved.m_presets.size() == 1 && saved.m_presets.front().m_model == "coat_1");
		CHECK(saved.m_contexts.size() == entry.m_contexts.size());
		if (saved.m_contexts.size() == entry.m_contexts.size()) {
			for (size_t i = 0; i < saved.m_contexts.size(); ++i) {
				CHECK(saved.m_contexts[i].m_id == entry.m_contexts[i].m_id);
				CHECK(saved.m_contexts[i].m_default == entry.m_contexts[i].m_default);
				CHECK(saved.m_contexts[i].m_presets == entry.m_contexts[i].m_presets);
			}
		}
	}
	for (auto& context : entry.m_contexts) {
		for (const auto* repeat : { "blue", "@original" }) {
			context.m_presets.push_back(repeat);
			CHECK(wardrobe_catalog_text({ std::string(digest), { entry } }).empty());
			context.m_presets.pop_back();
		}
	}
	CHECK(refused(R"("id":"everyday")", R"("id":"combat","return_delay_ms":5000)"));
	CHECK(refused(R"("id":"everyday")", R"("id":"combat","default":"day","presets":["day"]},{"id":"combat")"));
	CHECK(refused(R"("id":"everyday","default":"day","presets":["day"])", R"("id":"combat","default":"day","presets":["day","day"])"));
}

// construct input independently: the writer must not produce the over-limit documents
static std::string catalog_input(size_t entries, size_t presets) {
	std::string choices = R"("@original")", definitions;
	for (size_t i = 0; i < presets; ++i) {
		const auto id = json_text("p" + std::to_string(i));
		choices += "," + id;
		if (i)
			definitions += ",";
		definitions += R"({"id":)" + id + R"(,"name":"雪","model":)" + id + "}";
	}
	std::string text = R"({"format":1,"library_sha256":)" + json_text(digest) + R"(,"wardrobes":[)";
	for (size_t i = 0; i < entries; ++i) {
		const auto id = json_text("w" + std::to_string(i));
		if (i)
			text += ",";
		text += R"({"id":)" + id + R"(,"name":"Layers","character_id":)" + id + R"(,"outfit_id":"default",)";
		text += R"("contexts":[{"id":"everyday","default":"p0","presets":[)" + choices + R"(]}],"presets":[)" + definitions + "]}";
	}
	return text + "]}";
}

TEST(wardrobe_catalog_count_limits) {
	auto entries = parse_wardrobe_catalog(catalog_input(64, 1));
	CHECK(entries && entries->m_wardrobes.size() == 64);
	if (entries) {
		const auto saved = parse_wardrobe_catalog(wardrobe_catalog_text(*entries));
		CHECK(saved && saved->m_wardrobes.size() == 64);
		entries->m_wardrobes.push_back(single());
		CHECK(wardrobe_catalog_text(*entries).empty());
	}
	CHECK(!parse_wardrobe_catalog(catalog_input(65, 1)));

	auto presets = parse_wardrobe_catalog(catalog_input(1, 64));
	CHECK(presets && presets->m_wardrobes.size() == 1);
	if (presets && presets->m_wardrobes.size() == 1) {
		const auto saved = parse_wardrobe_catalog(wardrobe_catalog_text(*presets));
		CHECK(saved && saved->m_wardrobes.size() == 1 && saved->m_wardrobes.front().m_presets.size() == 64);
		if (saved && saved->m_wardrobes.size() == 1) {
			const auto& contexts = saved->m_wardrobes.front().m_contexts;
			CHECK(contexts.size() == 1 && contexts.front().m_presets.size() == 65 && contexts.front().m_presets.front() == "@original");
		}
		auto& entry = presets->m_wardrobes.front();
		entry.m_presets.push_back({ "extra", "Extra", "extra" });
		entry.m_contexts.push_back({ "honor", "extra", { "extra" } });
		CHECK(wardrobe_catalog_text(*presets).empty());
	}
	CHECK(!parse_wardrobe_catalog(catalog_input(1, 65)));
}

TEST(wardrobe_catalog_byte_limit) {
	constexpr size_t limit = 256 * 1024;
	auto catalog = parse_wardrobe_catalog(catalog_input(24, 64));
	CHECK(catalog && catalog->m_wardrobes.size() == 24);
	if (!catalog || catalog->m_wardrobes.size() != 24)
		return;
	const auto initial = wardrobe_catalog_text(*catalog).size();
	CHECK(initial && initial < limit);
	if (!initial || initial >= limit)
		return;
	// pad the serialized UTF-8 bytes without approaching the limit on any one name
	std::vector<s_wardrobe_model> models;
	auto remaining = limit - initial;
	for (auto& entry : catalog->m_wardrobes) {
		for (auto& preset : entry.m_presets) {
			const auto add = remaining < 150 ? remaining : 150;
			preset.m_name.append(add, 'x');
			remaining -= add;
			models.push_back({ entry.m_character_id, entry.m_outfit_id, preset.m_model });
		}
	}
	const auto exact = wardrobe_catalog_text(*catalog);
	CHECK(remaining == 0 && exact.size() == limit && parse_wardrobe_catalog(exact));
	CHECK(!parse_wardrobe_catalog(exact + " "));
	auto replacement = catalog->m_wardrobes.front();
	CHECK(reconcile_wardrobes(*catalog, models, &replacement));
	replacement.m_name += 'x';
	CHECK(!reconcile_wardrobes(*catalog, models, &replacement));
	CHECK(wardrobe_catalog_text(*catalog) == exact);
	catalog->m_wardrobes.front() = replacement;
	CHECK(wardrobe_catalog_text(*catalog).empty());
}

TEST(wardrobe_catalog_utf8_and_named_default) {
	s_wardrobe_catalog catalog{ std::string(digest), { single() } };
	const auto text = wardrobe_catalog_text(catalog);
	const auto parsed = parse_wardrobe_catalog(text);
	CHECK(parsed && parsed->m_wardrobes.size() == 1);
	if (parsed && parsed->m_wardrobes.size() == 1) {
		const auto& entry = parsed->m_wardrobes.front();
		CHECK(entry.m_name == "夜 \"雪\"");
		CHECK(entry.m_contexts.size() == 1 && entry.m_contexts.front().m_id == "honor" && entry.m_contexts.front().m_default == "blue");
		CHECK(entry.m_presets.size() == 1 && entry.m_presets.front().m_name == "Bleu 🌊");
	}
	for (const auto* bad : { "\x80", "\xc0\xaf", "\xe2\x82", "\xed\xa0\x80", "\xf4\x90\x80\x80" }) {
		CHECK(refused("Anastasya Layers", bad));
		CHECK(refused("Aurora", bad));
		catalog.m_wardrobes.front().m_presets.front().m_name = bad;
		CHECK(wardrobe_catalog_text(catalog).empty());
	}
	CHECK(refused("Aurora", ""));
	CHECK(refused("Aurora", "   "));
	CHECK(refused("Aurora", R"(x\u0000y)"));
	CHECK(refused("Aurora", R"(\ud800)"));
}

TEST(wardrobe_catalog_invalid_entries) {
	auto entry = single();
	entry.m_contexts.push_back({ "everyday", "@original", { "@original" } });
	CHECK(wardrobe_catalog_text({ std::string(digest), { entry } }).empty());
	entry = single();
	entry.m_presets.push_back({ "@original", "Original", "fake" });
	CHECK(wardrobe_catalog_text({ std::string(digest), { entry } }).empty());
	entry = single();
	entry.m_presets.front().m_id = "bad-id";
	entry.m_contexts.front() = { "honor", "bad-id", { "bad-id" } };
	CHECK(wardrobe_catalog_text({ std::string(digest), { entry } }).empty());
	entry = single();
	entry.m_character_id = "someone_else";
	CHECK(wardrobe_catalog_text({ std::string(digest), { single(), entry } }).empty());
}

TEST(wardrobe_catalog_ownership) {
	s_wardrobe_catalog catalog{ std::string(digest), { single() } };
	const auto before = wardrobe_catalog_text(catalog);
	CHECK(!before.empty());
	const s_wardrobe_model models[] = { { "hero", "default", "coat_1" }, { "other", "default", "coat_1" }, { "hero", "summer", "coat_2" } };
	auto replacement = single();
	replacement.m_character_id = "other";
	CHECK(!reconcile_wardrobes(catalog, models, &replacement));
	CHECK(wardrobe_catalog_text(catalog) == before);
	replacement = single();
	replacement.m_outfit_id = "summer";
	replacement.m_presets.front().m_model = "coat_2";
	CHECK(!reconcile_wardrobes(catalog, models, &replacement));
	CHECK(wardrobe_catalog_text(catalog) == before);

	// an outfit change cannot free another wardrobe's folder during pruning
	replacement.m_id = "new_layers";
	replacement.m_presets.front().m_model = "coat_1";
	const s_wardrobe_model moved[] = { { "hero", "summer", "coat_1" } };
	CHECK(!reconcile_wardrobes(catalog, moved, &replacement));
	CHECK(wardrobe_catalog_text(catalog) == before);
	const s_wardrobe_model aliases[] = { { "hero", "default", "coat_1" }, { "hero", "summer", "COAT_1" } };
	CHECK(!reconcile_wardrobes(catalog, aliases, nullptr));
	CHECK(wardrobe_catalog_text(catalog) == before);

	replacement = single();
	replacement.m_id = "other_layers";
	CHECK(!reconcile_wardrobes(catalog, models, &replacement));
	CHECK(wardrobe_catalog_text(catalog) == before);
	replacement.m_character_id = "other";
	CHECK(reconcile_wardrobes(catalog, models, &replacement));
	CHECK(catalog.m_wardrobes.size() == 2);
	auto both = wardrobe_catalog_text(catalog);
	CHECK(parse_wardrobe_catalog(both));
	const auto at = both.find(replacement.m_id);
	CHECK(at != both.npos && !parse_wardrobe_catalog(both.replace(at, replacement.m_id.size(), "layers")));
	replacement.m_name = "Updated";
	CHECK(reconcile_wardrobes(catalog, models, &replacement));
	CHECK(wardrobe_catalog_text(catalog) == wardrobe_catalog_text({ std::string(digest), { single(), replacement } }));
}

TEST(wardrobe_catalog_replacement_is_atomic) {
	s_wardrobe_catalog catalog{ std::string(digest), { single() } };
	const auto before = wardrobe_catalog_text(catalog);
	auto replacement = single();
	replacement.m_presets.push_back({ "green", "Green", "coat_2" });
	replacement.m_contexts.front().m_presets.push_back("green");
	const s_wardrobe_model partial[] = { { "hero", "default", "coat_1" }, { "hero", "summer", "coat_2" } };
	CHECK(!reconcile_wardrobes(catalog, partial, &replacement));
	CHECK(wardrobe_catalog_text(catalog) == before);
	const s_wardrobe_model complete[] = { { "hero", "default", "coat_1" }, { "hero", "default", "coat_2" } };
	CHECK(reconcile_wardrobes(catalog, complete, &replacement));
	CHECK(wardrobe_catalog_text(catalog) == wardrobe_catalog_text({ std::string(digest), { replacement } }));
}

TEST(wardrobe_catalog_prune) {
	auto entry = single();
	entry.m_presets.push_back({ "red", "Red", "coat_2" });
	entry.m_presets.push_back({ "swim", "Swim", "suit" });
	entry.m_presets.push_back({ "day", "Day", "dress" });
	entry.m_contexts.front() = { "honor", "blue", { "blue", "red", "@original" } };
	entry.m_contexts.push_back({ "swimming", "swim", { "swim" } });
	entry.m_contexts.push_back({ "everyday", "@original", { "@original", "day" } });
	s_wardrobe_catalog catalog{ std::string(digest), { entry } };
	CHECK(!wardrobe_catalog_text(catalog).empty());
	const s_wardrobe_model kept[] = { { "hero", "default", "coat_2" }, { "other", "default", "coat_1" }, { "hero", "summer", "suit" } };
	CHECK(reconcile_wardrobes(catalog, kept, nullptr));
	auto expected = single();
	expected.m_contexts = { { "honor", "red", { "red", "@original" } } };
	expected.m_presets = { { "red", "Red", "coat_2" } };
	const auto text = wardrobe_catalog_text(catalog);
	CHECK(!text.empty() && text == wardrobe_catalog_text({ std::string(digest), { expected } }));
	CHECK(text.find("swimming") == text.npos && text.find("everyday") == text.npos && text.find("return_delay_ms") == text.npos);
	CHECK(reconcile_wardrobes(catalog, kept, nullptr));
	CHECK(wardrobe_catalog_text(catalog) == text);
	CHECK(reconcile_wardrobes(catalog, {}, nullptr));
	CHECK(catalog.m_wardrobes.empty() && catalog.m_library_sha256 == digest);
	const auto empty = wardrobe_catalog_text(catalog);
	const auto json = parse_json(empty);
	CHECK(json && (*json)["wardrobes"].m_kind == s_json::kind::list && (*json)["wardrobes"].m_list.empty());
	CHECK(parse_wardrobe_catalog(empty));
}
