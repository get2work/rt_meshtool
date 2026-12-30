// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <Windows.h>
#include <algorithm>
#include <fstream>
#include <memory>
#include <string>

#include "core/game/hash.h"
#include "core/json.h"
#include "core/manifest.h"
#include "system/files.h"
#include "system/library.h"
#include "system/model_store.h"
#include "system/scripts_folder.h"
#include "system/wardrobe_catalog.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

static std::string digest(const std::string& text) {
	return sha256(byte_view(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
}

static void put_model(const fs::path& folder, const std::string& block, const std::string& character = "anastasya", const std::string& outfit = "default") {
	fs::create_directories(folder);
	s_manifest manifest;
	manifest.m_app = "0.1.0";
	manifest.m_name = to_text(folder.filename());
	manifest.m_version = "7.3.0";
	manifest.m_character_id = character;
	manifest.m_character = "Somebody";
	manifest.m_outfit_id = outfit;
	manifest.m_outfit = "Default";
	manifest.m_index_sha256 = std::string(64, 'b');
	manifest.m_prefab_hashes = { 0xaaaa };
	manifest.m_files = { { "model.blk", block.size(), digest(block) } };
	manifest.m_bundles = { { 11, "mesh", 0, block.size(), static_cast<uint32_t>(block.size()), 70, 900, 80, {} } };
	CHECK(std::ofstream(folder / model_name, std::ios::binary) << block);
	CHECK(std::ofstream(folder / manifest_name, std::ios::binary) << manifest_text(manifest));
}

static s_library_request legacy_request(const fs::path& work) {
	s_library_request request;
	request.m_scripts = work;
	request.m_host.assign(library_host_bytes, 0x42);
	request.m_bundle_of = [](uint64_t hash) -> std::optional<uint32_t> {
		if (hash == 0xaaaa)
			return 84681u;
		return std::nullopt;
	};
	return request;
}

static s_library_request request_for(const fs::path& work) {
	auto request = legacy_request(work);
	put_model(models_folder(work) / "anastasya" / "ana_day", "DAY");
	request.m_wardrobe = s_wardrobe_entry{ "anastasya_layers", "Layers \"\u96ea\"", "anastasya", "default",
		{ { "everyday", "day", { "day" } } }, { { "day", "Custom \u00b7 Narrow train", "ana_day" } } };
	return request;
}

static std::string contents(const fs::path& path) {
	const auto text = read_file(path, 1 << 20);
	CHECK(text && !text->empty());
	return text.value_or("");
}

static s_json published(const fs::path& live, const s_library_result& result) {
	CHECK(result.m_status == convert_status::done);
	if (result.m_status != convert_status::done)
		return {};
	const auto block = contents(live / result.m_file);
	const auto sha = digest(block);
	CHECK(result.m_bytes == block.size() && result.m_sha256 == sha && sha.size() == 64);
	CHECK(result.m_file == sha.substr(0, 8) + ".blk");
	const auto index = parse_json(contents(live / "library.json"));
	CHECK(index && (*index)["sha256"].m_text == sha && (*index)["file"].m_text == result.m_file && (*index)["bytes"].whole() == block.size());
	const auto text = contents(live / "wardrobes.json");
	const auto root = parse_json(text);
	CHECK(root && root->m_members.size() == 3 && (*root)["format"].whole() == 1 && (*root)["library_sha256"].m_text == sha);
	CHECK(root && (*root)["wardrobes"].m_kind == s_json::kind::list && parse_wardrobe_catalog(text));
	return root.value_or(s_json{});
}

// compare all fields independently of the catalog reader, without imposing object key order
static bool matches(const s_json& actual, const s_json& expected) {
	if (actual.m_kind != expected.m_kind || actual.m_text != expected.m_text || actual.m_number != expected.m_number ||
		actual.m_boolean != expected.m_boolean || actual.m_members.size() != expected.m_members.size())
		return false;
	for (const auto& [key, value] : expected.m_members)
		if (!matches(actual[key], value))
			return false;
	return std::ranges::equal(actual.m_list, expected.m_list, matches);
}

TEST(wardrobe_library_catalog) {
	auto request = request_for(work);
	const auto models = models_folder(work), live = models / "_live";
	put_model(models / "anastasya" / "ana_swim", "SWIM");
	put_model(models / "anastasya" / "ana_honor", "HONOR");
	auto legacy = request;
	legacy.m_wardrobe.reset();
	const auto old = rebuild_library(legacy, {}, {});
	CHECK(old.m_status == convert_status::done && !fs::exists(live / "wardrobes.json"));
	request.m_wardrobe->m_contexts.push_back({ "swimming", "swim", { "swim" } });
	request.m_wardrobe->m_contexts.push_back({ "honor", "@original", { "@original", "honor" } });
	request.m_wardrobe->m_presets.push_back({ "swim", "Frostveil", "ana_swim" });
	request.m_wardrobe->m_presets.push_back({ "honor", "Aurora", "ana_honor" });
	const auto result = rebuild_library(request, {}, {});
	CHECK(result.m_file == old.m_file && result.m_bytes == library_host_bytes + 12);
	const auto root = published(live, result);
	const auto expected = parse_json(R"([{
		"id":"anastasya_layers", "name":"Layers \"\u96ea\"", "character_id":"anastasya", "outfit_id":"default",
		"contexts":[{"id":"everyday","default":"day","presets":["day"]},
			{"id":"swimming","default":"swim","presets":["swim"],"return_delay_ms":5000},
			{"id":"honor","default":"@original","presets":["@original","honor"]}],
		"presets":[{"id":"day","name":"Custom \u00b7 Narrow train","model":"ana_day"},
			{"id":"swim","name":"Frostveil","model":"ana_swim"},{"id":"honor","name":"Aurora","model":"ana_honor"}]
	}])");
	CHECK(expected && matches(root["wardrobes"], *expected));
}

TEST(wardrobe_library_reconcile) {
	auto request = request_for(work);
	const auto models = models_folder(work), live = models / "_live";
	const auto first = published(live, rebuild_library(request, {}, {}));
	auto stale = parse_wardrobe_catalog(contents(live / "wardrobes.json"));
	CHECK(stale);
	if (!stale)
		return;
	stale->m_library_sha256 = std::string(64, 'a');
	stale->m_wardrobes.push_back({ "gone", "Gone", "other", "default",
		{ { "everyday", "lost", { "lost" } } }, { { "lost", "Lost", "missing" } } });
	CHECK(std::ofstream(live / "wardrobes.json", std::ios::binary) << wardrobe_catalog_text(*stale));
	const auto written = parse_wardrobe_catalog(contents(live / "wardrobes.json"));
	CHECK(written && written->m_library_sha256 == stale->m_library_sha256 && written->m_wardrobes.size() == 2);
	put_model(models / "other" / "blue", "BLUE", "other");
	request.m_wardrobe = s_wardrobe_entry{ "second", "Second", "other", "default",
		{ { "everyday", "blue", { "blue" } } }, { { "blue", "Blue", "blue" } } };
	const auto both = published(live, rebuild_library(request, {}, {}));
	const auto& entries = both["wardrobes"].m_list;
	CHECK(entries.size() == 2 && first["wardrobes"].m_list.size() == 1);
	CHECK(std::ranges::any_of(entries, [](const s_json& item) { return item["id"].m_text == "second"; }));
	if (first["wardrobes"].m_list.size() == 1)
		CHECK(std::ranges::any_of(entries, [&](const s_json& item) { return matches(item, first["wardrobes"].m_list.front()); }));
}

TEST(wardrobe_library_unverifiable) {
	for (const bool missing : { true, false }) {
		auto request = request_for(work / (missing ? "missing" : "malformed"));
		const auto models = models_folder(request.m_scripts), live = models / "_live", index = live / "library.json";
		const auto old = rebuild_library(request, {}, {});
		CHECK(published(live, old)["wardrobes"].m_list.size() == 1);
		const auto catalog = contents(live / "wardrobes.json");
		if (missing)
			CHECK(fs::remove(index));
		else
			CHECK(std::ofstream(index, std::ios::binary) << "{broken");

		// a new, valid model at the same location is not an explicit preset selection
		request.m_wardrobe.reset();
		put_model(models / "anastasya" / "ana_day", "NEW");
		const auto result = rebuild_library(request, {}, {});
		CHECK(result.m_status == convert_status::failed);
		CHECK(std::ranges::any_of(result.m_problems, [](const s_problem& problem) { return problem.m_blocks; }));
		CHECK(missing ? !fs::exists(index) : contents(index) == "{broken");
		CHECK(contents(live / "wardrobes.json") == catalog);
		CHECK(digest(contents(live / old.m_file)) == old.m_sha256);
		for (const auto& file : fs::directory_iterator(live))
			CHECK(file.path().extension() != ".blk" || file.path().filename() == old.m_file);
	}
}

TEST(wardrobe_library_removal) {
	auto request = request_for(work);
	const auto models = models_folder(work), live = models / "_live", character = models / "anastasya";
	put_model(character / "backup", "B");
	put_model(character / "formal", "F");
	request.m_wardrobe->m_contexts.front().m_presets.push_back("next");
	request.m_wardrobe->m_contexts.push_back({ "honor", "@original", { "@original", "formal" } });
	request.m_wardrobe->m_presets.push_back({ "next", "Next", "backup" });
	request.m_wardrobe->m_presets.push_back({ "formal", "Formal", "formal" });
	published(live, rebuild_library(request, {}, {}));
	request.m_wardrobe.reset();
	CHECK(remove_model(models, character / "ana_day") == store_result::done);
	CHECK(remove_model(models, character / "formal") == store_result::done);
	const auto result = rebuild_library(request, {}, {});
	const auto root = published(live, result);
	CHECK(result.m_bytes == library_host_bytes + 1 && contents(live / result.m_file).ends_with("B"));
	const auto& entries = root["wardrobes"].m_list;
	const auto contexts = parse_json(R"([{"id":"everyday","default":"next","presets":["next"]}])");
	const auto presets = parse_json(R"([{"id":"next","name":"Next","model":"backup"}])");
	CHECK(entries.size() == 1 && contexts && matches(entries.front()["contexts"], *contexts));
	CHECK(entries.size() == 1 && presets && matches(entries.front()["presets"], *presets));
	CHECK(remove_model(models, character / "backup") == store_result::done);
	const auto empty = rebuild_library(request, {}, {});
	CHECK(empty.m_status == convert_status::done && empty.m_bytes == library_host_bytes);
	if (fs::exists(live / "wardrobes.json"))
		CHECK(published(live, empty)["wardrobes"].m_list.empty());
}

static bool refused(const s_library_request& request, const s_library_result& old, std::optional<problem_kind> reason = {}) {
	const auto live = models_folder(request.m_scripts) / "_live";
	const auto index = contents(live / "library.json"), catalog = contents(live / "wardrobes.json");
	const auto result = rebuild_library(request, {}, {});
	CHECK(contents(live / "library.json") == index);
	CHECK(contents(live / "wardrobes.json") == catalog);
	CHECK(digest(contents(live / old.m_file)) == old.m_sha256);
	for (const auto& file : fs::directory_iterator(live)) {
		CHECK(!file.path().filename().native().starts_with(L"_tmp-"));
		CHECK(file.path().extension() != ".blk" || file.path().filename() == old.m_file);
	}
	return result.m_status == convert_status::failed && std::ranges::any_of(result.m_problems, [&](const s_problem& problem) {
		return problem.m_blocks && (!reason || problem.m_kind == *reason);
	});
}

TEST(wardrobe_library_recovery_locked_source) {
	for (const bool manifest : { true, false }) {
		auto request = request_for(work / (manifest ? "manifest" : "block"));
		const auto models = models_folder(request.m_scripts), live = models / "_live", folder = models / "anastasya" / "ana_day";
		for (const auto* id : { "combat", "swimming", "honor" })
			request.m_wardrobe->m_contexts.push_back({ id, "day", { "day", "@original" } });
		const auto old = rebuild_library(request, {}, {});
		const auto first = published(live, old);
		const auto& entries = first["wardrobes"].m_list;
		CHECK(entries.size() == 1 && entries.front()["contexts"].m_list.size() == 4);
		request.m_wardrobe.reset();
		const auto path = manifest ? folder / manifest_name : folder / model_name;
		const HANDLE reader = CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
		CHECK(reader != INVALID_HANDLE_VALUE);
		if (reader == INVALID_HANDLE_VALUE)
			continue;
		{
			const std::unique_ptr<void, decltype(&CloseHandle)> lock(reader, &CloseHandle);
			CHECK(refused(request, old));
		}
		CHECK(matches(published(live, rebuild_library(request, {}, {})), first));
		CHECK(remove_model(models, folder) == store_result::done);
		const auto empty = rebuild_library(request, {}, {});
		CHECK(empty.m_status == convert_status::done && empty.m_bytes == library_host_bytes);
		if (fs::exists(live / "wardrobes.json"))
			CHECK(published(live, empty)["wardrobes"].m_list.empty());
	}
}

TEST(wardrobe_library_recovery_first_build) {
	const auto request = legacy_request(work);
	const auto models = models_folder(work), live = models / "_live";
	CHECK(!fs::exists(models));
	const auto result = rebuild_library(request, {}, {});
	CHECK(result.m_status == convert_status::done && result.m_bytes == library_host_bytes);
	CHECK(fs::is_directory(models) && !fs::exists(live / "wardrobes.json"));
	if (result.m_status != convert_status::done)
		return;
	const auto index = parse_json(contents(live / "library.json"));
	CHECK(index && (*index)["models"].m_kind == s_json::kind::list && (*index)["models"].m_list.empty());
	CHECK(index && (*index)["file"].m_text == result.m_file && (*index)["sha256"].m_text == result.m_sha256);
	CHECK(contents(live / result.m_file) == std::string(library_host_bytes, 'B'));
}

TEST(wardrobe_library_shared_removal) {
	auto request = request_for(work);
	const auto models = models_folder(work), live = models / "_live", character = models / "anastasya";
	put_model(character / "backup", "B");
	put_model(character / "formal", "F");
	request.m_wardrobe->m_presets.push_back({ "next", "Next", "backup" });
	request.m_wardrobe->m_presets.push_back({ "formal", "Formal", "formal" });
	request.m_wardrobe->m_contexts = {
		{ "everyday", "day", { "day", "next", "@original" } },
		{ "combat", "day", { "@original", "day", "next" } },
		{ "swimming", "day", { "formal", "next", "day" } },
		{ "honor", "day", { "day", "@original" } }
	};
	const auto old = rebuild_library(request, {}, {});
	const auto first = published(live, old);
	const auto original = parse_json(R"([
		{"id":"everyday","default":"day","presets":["day","next","@original"]},
		{"id":"combat","default":"day","presets":["@original","day","next"]},
		{"id":"swimming","default":"day","presets":["formal","next","day"],"return_delay_ms":5000},
		{"id":"honor","default":"day","presets":["day","@original"]}
	])");
	const auto& entries = first["wardrobes"].m_list;
	CHECK(entries.size() == 1 && original && matches(entries.front()["contexts"], *original));
	CHECK(entries.size() == 1 && entries.front()["presets"].m_list.size() == 3 && old.m_bytes == library_host_bytes + 5);
	request.m_wardrobe->m_contexts[1].m_presets.push_back("day");
	CHECK(refused(request, old));

	request.m_wardrobe.reset();
	CHECK(remove_model(models, character / "ana_day") == store_result::done);
	const auto result = rebuild_library(request, {}, {});
	const auto root = published(live, result);
	CHECK(result.m_bytes == library_host_bytes + 2 && result.m_file != old.m_file);
	const auto expected = parse_json(R"([{
		"id":"anastasya_layers", "name":"Layers \"\u96ea\"", "character_id":"anastasya", "outfit_id":"default",
		"contexts":[{"id":"everyday","default":"next","presets":["next","@original"]},
			{"id":"combat","default":"@original","presets":["@original","next"]},
			{"id":"swimming","default":"formal","presets":["formal","next"],"return_delay_ms":5000}],
		"presets":[{"id":"next","name":"Next","model":"backup"},{"id":"formal","name":"Formal","model":"formal"}]
	}])");
	CHECK(expected && matches(root["wardrobes"], *expected));
	CHECK(matches(published(live, rebuild_library(request, {}, {})), root));
}

TEST(wardrobe_library_oversized_input) {
	auto request = request_for(work);
	const auto models = models_folder(work), live = models / "_live", path = live / "wardrobes.json";
	const auto old = rebuild_library(request, {}, {});
	published(live, old);
	put_model(models / "anastasya" / "ana_day", "NEW");
	auto text = contents(path);
	text.resize(256 * 1024, ' ');
	CHECK(std::ofstream(path, std::ios::binary) << text << ' ');
	CHECK(refused(request, old));
	CHECK(std::ofstream(path, std::ios::binary) << text);
	const auto retry = rebuild_library(request, {}, {});
	published(live, retry);
	CHECK(retry.m_file != old.m_file && contents(live / retry.m_file).ends_with("NEW"));
}

TEST(wardrobe_library_oversized_update) {
	auto request = request_for(work);
	const auto models = models_folder(work), live = models / "_live";
	s_library_result old;
	for (int group = 0; group < 3; ++group) {
		const auto character = "hero" + std::to_string(group);
		s_wardrobe_entry entry{ character, "Layers", character, "default", {}, {} };
		std::vector<std::string> choices{ "@original" };
		// long shared IDs and escaped names fill the catalog without exceeding either count limit
		for (int i = 0; i < 64; ++i) {
			const auto model = "coat" + std::to_string(i);
			put_model(models / character / model, "B", character);
			choices.push_back(std::string(195, 'p') + std::to_string(i));
			entry.m_presets.push_back({ choices.back(), std::string(200, '"'), model });
		}
		for (const auto* id : { "everyday", "combat", "swimming", "honor" })
			entry.m_contexts.push_back({ id, "@original", choices });
		request.m_wardrobe = entry;
		if (group == 2) {
			CHECK(refused(request, old));
			for (auto& preset : request.m_wardrobe->m_presets)
				preset.m_name = "Short";
		}
		old = rebuild_library(request, {}, {});
		const auto root = published(live, old);
		CHECK(root["wardrobes"].m_list.size() == static_cast<size_t>(group + 1));
	}
}

TEST(wardrobe_library_selected) {
	auto request = request_for(work);
	const auto models = models_folder(work), folder = models / "anastasya" / "ana_day";
	const auto old = rebuild_library(request, {}, {});
	CHECK(old.m_status == convert_status::done);
	request.m_wardrobe->m_name = "Replacement";
	put_model(folder, "NEW", "other"); // correct folder, wrong manifest
	CHECK(refused(request, old));
	put_model(folder, "NEW", "anastasya", "festival");
	CHECK(refused(request, old));
	put_model(folder, "NEW");
	CHECK(std::ofstream(folder / model_name, std::ios::binary) << "BAD"); // same size, different hash
	CHECK(refused(request, old));
	CHECK(fs::remove(folder / model_name));
	CHECK(refused(request, old));
	put_model(folder, "NEW");
	CHECK(remove_model(models, folder) == store_result::done);
	put_model(models / "other" / "ana_day", "NEW", "other");
	CHECK(refused(request, old));
}

TEST(wardrobe_library_rollback) {
	const auto request = request_for(work);
	const auto models = models_folder(work), live = models / "_live";
	const auto old = rebuild_library(request, {}, {});
	CHECK(old.m_status == convert_status::done);
	put_model(models / "anastasya" / "ana_day", "NEW");
	// allow reading and staging, but deny the final replacement
	const HANDLE reader = CreateFileW((live / "wardrobes.json").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
	CHECK(reader != INVALID_HANDLE_VALUE);
	if (reader == INVALID_HANDLE_VALUE)
		return;
	{
		const std::unique_ptr<void, decltype(&CloseHandle)> lock(reader, &CloseHandle);
		CHECK(refused(request, old, problem_kind::no_access));
	}
	const auto retry = rebuild_library(request, {}, {});
	published(live, retry);
	CHECK(retry.m_file != old.m_file && contents(live / retry.m_file).ends_with("NEW"));
	CHECK(std::ofstream(live / "wardrobes.json", std::ios::binary) << "{broken");
	CHECK(refused(request, retry, problem_kind::file_damaged));
}

TEST(wardrobe_library_limits) {
	auto request = request_for(work);
	const auto models = models_folder(work);
	request.m_max_bytes = library_host_bytes + 3;
	request.m_reviewed_bytes = request.m_max_bytes;
	const auto old = rebuild_library(request, {}, {});
	CHECK(old.m_status == convert_status::done && old.m_bytes == request.m_max_bytes);
	put_model(models / "other" / "extra", "X", "other");
	++request.m_max_bytes;
	CHECK(refused(request, old, problem_kind::not_supported)); // one byte above the review, within the hard limit
	request.m_reviewed_bytes = request.m_max_bytes;
	--request.m_max_bytes;
	CHECK(refused(request, old, problem_kind::not_supported)); // within the review, one byte above the hard limit
	++request.m_max_bytes;
	const auto exact = rebuild_library(request, {}, {});
	CHECK(exact.m_bytes == request.m_max_bytes);
	published(models / "_live", exact);
}
