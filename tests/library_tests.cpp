// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <algorithm>
#include <fstream>
#include <functional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "core/game/hash.h"
#include "core/json.h"
#include "core/manifest.h"
#include "core/unity/bytes.h"
#include "demo/pretend.h"
#include "session/session.h"
#include "session/texts.h"
#include "system/files.h"
#include "system/library.h"
#include "system/model_store.h"
#include "system/scripts_folder.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

static byte_view bytes_of(const std::string& text) {
	return byte_view(reinterpret_cast<const uint8_t*>(text.data()), text.size());
}

static byte_buffer fake_host() {
	byte_buffer host(library_host_bytes);
	for (size_t i = 0; i < host.size(); ++i)
		host[i] = static_cast<uint8_t>(i * 7 + 1);
	return host;
}

// a prefab hash -> bundle mapping that needs no game. 0xcccc is in no index
static std::optional<uint32_t> fake_bundle(uint64_t hash) {
	if (hash == 0xaaaa)
		return 84681u;
	if (hash == 0xbbbb)
		return 84683u;
	return std::nullopt;
}

static s_library_request request_for(const fs::path& scripts, bool running = false) {
	s_library_request request;
	request.m_scripts = scripts;
	request.m_host = fake_host();
	request.m_bundle_of = fake_bundle;
	request.m_game_running = running;
	return request;
}

// corrupt: the size still matches the manifest, but the content (and so its hash) does not
static void put_model(const fs::path& models, const std::string& character, const std::string& name, const std::string& block, std::vector<uint64_t> hashes, bool corrupt = false) {
	const auto folder = models / character / name;
	fs::create_directories(folder);
	const std::string card = "card-" + name;
	s_manifest manifest;
	manifest.m_app = "0.1.0";
	manifest.m_name = name;
	manifest.m_version = "7.3.0";
	manifest.m_character_id = character;
	manifest.m_character = "Somebody";
	manifest.m_outfit_id = "default";
	manifest.m_outfit = "Default";
	manifest.m_index_sha256 = std::string(64, 'b');
	manifest.m_prefab_hashes = std::move(hashes);
	manifest.m_files = { { "model.blk", block.size(), sha256(bytes_of(block)) }, { "card.png", card.size(), sha256(bytes_of(card)) } };
	manifest.m_bundles = { { 11, "mesh", 0, block.size(), static_cast<uint32_t>(block.size()), 70, 900, 80, {} } };
	std::ofstream(folder / "model.blk", std::ios::binary) << (corrupt ? std::string(block.size(), 'z') : block);
	std::ofstream(folder / "card.png", std::ios::binary) << card;
	std::ofstream(folder / manifest_name, std::ios::binary) << manifest_text(manifest);
}

static const s_json* item_named(const s_json& json, const std::string& name) {
	for (const auto& item : json["models"].m_list)
		if (item["model"].m_text == name)
			return &item;
	return nullptr;
}

TEST(sp_library_excluded_from_genshin) {
	const auto models = models_folder(work);
	put_model(models, "somebody", "kept", "GI", { 0xaaaa });
	const auto folder = models / "hero" / "foreign";
	fs::create_directories(folder);
	s_manifest manifest;
	manifest.m_game_id = game_id::silver_palace;
	manifest.m_app = "0.2.0";
	manifest.m_name = "Foreign";
	manifest.m_version = "0.8.1";
	manifest.m_build_fingerprint = std::string(40, 'c');
	manifest.m_character_id = "hero";
	manifest.m_character = "Hero";
	manifest.m_outfit_id = "default";
	manifest.m_outfit = "Default";
	manifest.m_files = { { "model.blk", 3, sha256(bytes_of("SP!")) } };
	manifest.m_parts = { { "body", "model.blk", "Characters/hero/Body.uasset", "hero_skel" } };
	const auto text = manifest_text(manifest);
	std::ofstream(folder / manifest_name, std::ios::binary) << text;
	std::ofstream(folder / model_name, std::ios::binary) << "SP!";

	// even a foreign model.blk must be excluded before counting bytes against the limit
	auto request = request_for(work);
	request.m_max_bytes = library_host_bytes + 2;
	const auto result = rebuild_library(request, {}, {});
	CHECK(result.m_status == convert_status::done && result.m_bytes == request.m_max_bytes);
	CHECK(result.m_problems.size() == 1 && !result.m_problems[0].m_blocks && result.m_problems[0].m_subject == "foreign");
	const auto live = models / "_live";
	const auto index = parse_json(read_file(live / "library.json", 1 << 20).value_or(""));
	CHECK(index && (*index)["models"].m_list.size() == 1 && item_named(*index, "kept"));
	const auto block = read_file(live / result.m_file, library_host_bytes + 2);
	CHECK(block && block->size() == library_host_bytes + 2 && block->ends_with("GI"));
	CHECK(read_file(folder / manifest_name, 1 << 20) == text && read_file(folder / model_name, 3) == "SP!");
}

TEST(library_optional_preview) {
	const auto models = models_folder(work);
	const std::string preview = "preview";
	for (const auto* name : { "missing", "truncated" }) {
		put_model(models, "somebody", name, "ABCDE", { 0xaaaa });
		const auto folder = models / "somebody" / name;
		auto manifest = parse_manifest(read_file(folder / manifest_name, 1 << 20).value_or(""));
		CHECK(manifest);
		if (!manifest)
			return;
		manifest->m_files.push_back({ std::string(saved_preview_name), preview.size(), sha256(bytes_of(preview)) });
		std::ofstream(folder / manifest_name, std::ios::binary) << manifest_text(*manifest);
	}
	const auto missing = models / "somebody" / "missing", truncated = models / "somebody" / "truncated";
	std::ofstream(truncated / saved_preview_name, std::ios::binary) << "pre";
	const auto listed = list_models(models);
	CHECK(listed.size() == 2 && !listed[0].m_damaged && !listed[1].m_damaged);
	CHECK(listed.size() == 2 && listed[0].m_bytes == 5 + std::string("card-missing").size() && listed[1].m_bytes == 8 + std::string("card-truncated").size());
	const auto result = rebuild_library(request_for(work), {}, {});
	CHECK(result.m_status == convert_status::done && result.m_problems.empty() && result.m_bytes == library_host_bytes + 10);
	const auto json = parse_json(read_file(models / "_live" / "library.json", 1 << 20).value_or(""));
	CHECK(json && item_named(*json, "missing") && item_named(*json, "truncated"));
	CHECK(remove_model(models, missing) == store_result::done && !fs::exists(missing));
	CHECK(remove_model(models, truncated) == store_result::done && !fs::exists(truncated));
}

TEST(library) {
	CHECK(library_max_bytes == uint64_t{ 1 } << 30);
	const auto scripts = work; // the test's folder is the scripts folder
	const auto models = models_folder(scripts);
	fs::create_directories(models);

	// an empty models folder still gives a library of just the host block
	const auto empty = work / "empty";
	fs::create_directories(models_folder(empty));
	const auto none = rebuild_library(request_for(empty), {}, {});
	CHECK(none.m_status == convert_status::done && none.m_bytes == library_host_bytes);
	const auto empty_json = parse_json(*read_file(models_folder(empty) / "_live" / "library.json", 1 << 20));
	CHECK(empty_json && (*empty_json)["models"].m_list.empty());

	put_model(models, "somebody", "first", "AAAAA", { 0xaaaa, 0xbbbb });
	put_model(models, "somebody", "second", "BBBBBB", { 0xaaaa });
	const auto result = rebuild_library(request_for(scripts), {}, {});
	CHECK(result.m_status == convert_status::done && result.m_changed && !result.m_restart && result.m_problems.empty());

	const auto live = models / "_live";
	const auto blk = live / result.m_file;
	CHECK(fs::exists(blk) && fs::exists(live / "library.json"));
	const auto whole = read_file(blk, 1 << 20);
	CHECK(whole && whole->size() == result.m_bytes);
	const auto sha = sha256(bytes_of(*whole));
	CHECK(result.m_file == sha.substr(0, 8) + ".blk"); // the name is the first 8 of the hash
	const auto host = fake_host();
	CHECK(whole->size() >= library_host_bytes && std::equal(host.begin(), host.end(), reinterpret_cast<const uint8_t*>(whole->data()))); // host first
	for (const auto& entry : fs::directory_iterator(live))
		CHECK(!entry.path().filename().native().starts_with(L"_tmp-")); // nothing half-written is left

	const auto json = parse_json(*read_file(live / "library.json", 1 << 20));
	CHECK(json && (*json)["format"].whole() == 1 && (*json)["host_block"].whole() == library_host_block && (*json)["host_bytes"].whole() == library_host_bytes);
	CHECK(json && (*json)["sha256"].m_text == sha && (*json)["file"].m_text == result.m_file && (*json)["bytes"].whole() == result.m_bytes);
	CHECK(json && (*json)["root"].m_text == to_text(scripts));
	const auto* first = json ? item_named(*json, "first") : nullptr;
	const auto* second = json ? item_named(*json, "second") : nullptr;
	CHECK(first && (*first)["offset"].whole() == library_host_bytes && (*first)["bytes"].whole() == 5);
	CHECK(first && (*first)["sha256"].m_text == sha256(bytes_of("AAAAA")) && (*first)["character"].m_text == "somebody");
	CHECK(second && (*second)["offset"].whole() == library_host_bytes + 5 && (*second)["bytes"].whole() == 6);
	CHECK(first && (*first)["prefab_bundles"].m_list.size() == 2 && (*first)["prefab_bundles"].m_list[0].whole() == 84681 && (*first)["prefab_bundles"].m_list[1].whole() == 84683);
	CHECK(second && (*second)["prefab_bundles"].m_list.size() == 1 && (*second)["prefab_bundles"].m_list[0].whole() == 84681);
	// the bytes at each offset are the model's own
	CHECK(whole && whole->substr(library_host_bytes, 5) == "AAAAA" && whole->substr(library_host_bytes + 5, 6) == "BBBBBB");

	// an old library stays while the game runs, and goes when it does not. unchanged content keeps the name
	std::ofstream(live / "deadbeef.blk") << "old";
	const auto running = rebuild_library(request_for(scripts, true), {}, {});
	CHECK(running.m_status == convert_status::done && !running.m_changed && !running.m_restart && fs::exists(live / "deadbeef.blk"));
	const auto stopped = rebuild_library(request_for(scripts, false), {}, {});
	CHECK(stopped.m_status == convert_status::done && !fs::exists(live / "deadbeef.blk") && fs::exists(blk));

	// a changed model gives a new name; while the game runs the old one stays and a restart is needed
	put_model(models, "somebody", "first", "CCCCC", { 0xaaaa, 0xbbbb });
	const auto changed = rebuild_library(request_for(scripts, true), {}, {});
	CHECK(changed.m_status == convert_status::done && changed.m_changed && changed.m_restart && changed.m_file != result.m_file);
	CHECK(fs::exists(live / changed.m_file) && fs::exists(blk));

	// a model whose model.blk does not match its manifest is left out with a note, the library still works
	put_model(models, "other", "bad", "DDDDD", { 0xaaaa }, true);
	const auto skipped = rebuild_library(request_for(scripts, false), {}, {});
	CHECK(skipped.m_status == convert_status::done && skipped.m_problems.size() == 1 && !skipped.m_problems[0].m_blocks);
	CHECK(skipped.m_problems[0].m_text.find("bad") != std::string::npos);
	const auto skip_json = parse_json(*read_file(live / "library.json", 1 << 20));
	CHECK(skip_json && !item_named(*skip_json, "bad") && item_named(*skip_json, "first"));

	// a prefab hash that is in no index leaves the model out too
	put_model(models, "other", "nomap", "EEEEE", { 0xcccc });
	const auto nomap = rebuild_library(request_for(scripts, false), {}, {});
	CHECK(nomap.m_status == convert_status::done && nomap.m_problems.size() == 2);
	const auto nomap_json = parse_json(*read_file(live / "library.json", 1 << 20));
	CHECK(nomap_json && !item_named(*nomap_json, "nomap"));

	// over the limit: refused with a plain sentence, nothing new written
	auto small = request_for(scripts, false);
	small.m_max_bytes = library_host_bytes + 2;
	const auto over = rebuild_library(small, {}, {});
	CHECK(over.m_status == convert_status::failed && !over.m_problems.empty() && over.m_problems[0].m_blocks);
	CHECK(over.m_problems[0].m_text.find("Remove models") != std::string::npos);

	// a cancel before any work writes nothing
	std::stop_source source;
	source.request_stop();
	const auto cancelled = rebuild_library(request_for(scripts), {}, source.get_token());
	CHECK(cancelled.m_status == convert_status::cancelled);
}

// the session asks for a rebuild after a conversion and after a removal, and shows the line
static int library_calls = 0;
static s_library_result stub_library(const s_library_request&, const progress_callback&, std::stop_token) {
	++library_calls;
	s_library_result result;
	result.m_status = convert_status::done;
	result.m_changed = true;
	result.m_file = "abcd1234.blk";
	result.m_bytes = library_host_bytes;
	return result;
}

static bool run_until(c_session& session, const std::function<bool()>& reached) {
	for (int i = 0; i < 2000; ++i) {
		session.update();
		if (reached())
			return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	return false;
}

TEST(library_session) {
	const auto world = make_pretended_world(work / "world");
	const auto game = work / "game";
	fs::create_directories(game / "GenshinImpact_Data");
	std::ofstream(game / "GenshinImpact.exe") << "invented";
	std::ofstream(game / "config.ini") << "game_version=7.3.0\n";
	auto converter = pretended_converter(false);
	converter.m_library = &stub_library;
	c_session session(converter, world.m_scripts);
	session.choose_game(game);
	const auto& status = session.status();
	session.open_mod(world.m_mods / "Crimson Frost");
	CHECK(run_until(session, [&] { return status.m_mod_state == mod_state::ready; }));
	session.form().m_name = "Library test";
	library_calls = 0;
	session.convert();
	CHECK(run_until(session, [&] { return status.m_convert_state == convert_state::done && !session.busy(); }));
	CHECK(library_calls == 1 && status.m_library_message.m_text == "The library was updated.");

	int index = -1;
	for (int i = 0; i < static_cast<int>(status.m_models.size()); ++i)
		if (status.m_models[i].m_model.m_manifest.m_name == "Library test")
			index = i;
	CHECK(index >= 0);
	session.remove(index);
	CHECK(run_until(session, [&] { return !session.busy(); }));
	CHECK(library_calls == 2);

	// the restart line, and a failure line
	CHECK(library_message({ convert_status::done, true, true, {}, 0, {} }).m_text == "New models are in the library. Restart the game to use them.");
	s_library_result failed;
	failed.m_problems.push_back({ problem_kind::no_access, {}, 0, {}, true, "Windows does not allow writing into the scripts folder." });
	CHECK(library_message(failed).m_level == message_level::error);
}