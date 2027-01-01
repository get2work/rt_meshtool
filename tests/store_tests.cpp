// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <Windows.h>
#include <fstream>
#include <optional>
#include <string>
#include <thread>

#include "system/files.h"
#include "core/game/hash.h"
#include "core/json.h"
#include "core/manifest.h"
#include "system/model_store.h"
#include "system/wardrobe_store.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

static constexpr std::chrono::milliseconds at_once{ 0 };

static s_manifest invented(const std::string& name) {
	s_manifest manifest;
	manifest.m_app = "0.1.0";
	manifest.m_name = name;
	manifest.m_version = "1.2.3";
	manifest.m_character_id = "somebody";
	manifest.m_character = "Somebody";
	manifest.m_outfit_id = "default";
	manifest.m_outfit = "Default";
	manifest.m_variants = { { "Jacket", "On" } };
	manifest.m_files = { { "model.blk", 5, std::string(64, 'a') }, { "card.png", 3, std::string(64, '0') } };
	manifest.m_index_sha256 = std::string(64, 'b');
	manifest.m_prefab_hashes = { 0xfedcba9876543210, 1 };
	manifest.m_bundles = { { 11, "mesh", 0, 3, 2, 70, 900, 80, { 12 } }, { 12, "smoothing", 3, 2, 2, 71, 0, 81, { 11 } } };
	return manifest;
}

static std::string file_digest(std::string_view bytes) {
	return sha256({ reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size() });
}

static s_manifest invented_sp(const std::string& name, std::string_view bytes = "12345") {
	s_manifest manifest;
	manifest.m_app = "0.2.0";
	manifest.m_name = name;
	manifest.m_game_id = game_id::silver_palace;
	manifest.m_version = "0.8.1";
	manifest.m_build_fingerprint = std::string(40, 'c');
	manifest.m_character_id = "hero";
	manifest.m_character = "Hero";
	manifest.m_outfit_id = "default";
	manifest.m_outfit = "Default";
	manifest.m_variants = { { "Accessory", "On" } };
	manifest.m_files = { { "model.blk", bytes.size(), file_digest(bytes) } };
	manifest.m_parts = { { "body", "model.blk", "Characters/hero/Body.uasset", "hero_skel" } };
	return manifest;
}

static void write_model(const fs::path& folder, const std::string& name) {
	fs::create_directories(folder);
	std::ofstream(folder / "model.blk") << "12345";
	std::ofstream(folder / "card.png") << "123";
	std::ofstream(folder / manifest_name, std::ios::binary) << manifest_text(invented(name));
}

static void write_model_sp(const fs::path& folder, const std::string& name, std::string_view bytes = "12345") {
	fs::create_directories(folder);
	std::ofstream(folder / "model.blk", std::ios::binary) << bytes;
	std::ofstream(folder / manifest_name, std::ios::binary) << manifest_text(invented_sp(name, bytes));
}

TEST(json) {
	const auto value = parse_json(R"( { "a": [1, -2.5e1, true, null, {}], "b": "x\n\u00e9\ud83d\ude00\"", "c": 1.5 } )");
	CHECK(value && (*value)["a"].m_list.size() == 5);
	CHECK(value && (*value)["a"].m_list[1].m_number == -25.);
	CHECK(value && (*value)["b"].m_text == "x\n\xc3\xa9\xf0\x9f\x98\x80\"");
	CHECK(value && !(*value)["c"].whole() && !(*value)["a"].m_list[1].whole() && (*value)["a"].m_list[0].whole() == 1u);
	CHECK(value && (*value)["nothing"]["at all"].m_kind == s_json::kind::nothing);
	for (const auto* const wrong : { "", "{", "[1,]", "{\"a\" 1}", "[1] 2", "\"a", "\"\\x\"", "\"\\ud800\"", "\"\n\"", "inf", "-", "nul", "{1:2}" })
		CHECK(!parse_json(wrong));
	CHECK(parse_json(std::string(32, '[') + std::string(32, ']')));
	CHECK(!parse_json(std::string(100000, '[')));
	CHECK(parse_json(json_text("a\\\"\n\x01")) && parse_json(json_text("a\\\"\n\x01"))->m_text == "a\\\"\n\x01");
}

static void test_manifest() {
	const auto name = "\xe7\x94\xb3 \"quoted\"";
	const auto text = manifest_text(invented(name));
	const auto read = parse_manifest(text);
	CHECK(read && read->m_name == name && read->m_character_id == "somebody" && read->m_version == "1.2.3");
	CHECK(read && read->m_files.size() == 2 && read->m_files[0].m_bytes == 5 && read->m_variants.size() == 1);
	CHECK(read && read->m_index_sha256 == std::string(64, 'b') && read->m_prefab_hashes == std::vector<uint64_t>({ 0xfedcba9876543210, 1 }));
	CHECK(read && read->m_bundles.size() == 2 && read->m_bundles[1].m_offset == 3 && read->m_bundles[0].m_game_offset == 900 && read->m_bundles[0].m_needs == std::vector<uint32_t>{ 12 });
	CHECK(read && manifest_text(*read) == text);

	const auto refused = [&](const std::string& from, const std::string& to) {
		auto changed = text;
		const auto at = changed.find(from);
		return at != std::string::npos && !parse_manifest(changed.replace(at, from.size(), to));
	};
	// a manifest must never be able to name something outside of its folder
	for (const auto* const file : { "..", "../other", "..\\\\other", "sub/model.blk", "C:model.blk", "model.blk:stream", "\\\\\\\\server\\\\x", "nul", "COM1.blk", "manifest.json",
			"Manifest.JSON", "card.png", "CARD.png", "", ".hidden", "model.", "model blk", "\xe7\x94\xb3" })
		CHECK(refused("model.blk", file));
	CHECK(refused("model.blk", "model2.blk")); // the bundles lie in model.blk
	CHECK(!refused("card.png", "card2.png"));
	CHECK(refused("\"format\": 3", "\"format\": 2"));
	CHECK(refused("\"offset\": 3", "\"offset\": 2"));   // over the one before it
	CHECK(refused("\"offset\": 3", "\"offset\": 4"));   // behind the end of the file
	CHECK(refused("\"needs\": [12]", "\"needs\": [13]"));
	CHECK(refused("\"id\": 12", "\"id\": 11"));
	CHECK(refused("\"id\": 12", "\"id\": 4294" "967296"));
	CHECK(refused("\"first_read\": 2", "\"first_read\": 4"));
	CHECK(refused("\"smoothing\"", "\"prefab\""));
	CHECK(refused("fedcba98", "fedcba9g"));
	CHECK(refused("bbbb", "BBBB"));
	CHECK(refused("\"somebody\"", "\"../somebody\""));
	CHECK(refused("global", "other"));
	CHECK(refused("\"bytes\": 5", "\"bytes\": -5"));
	CHECK(refused("1.2.3", ""));
	CHECK(!parse_manifest("[]"));
	// what the python reference writes today has another form, that is not a model for this list
	CHECK(!parse_manifest(R"({ "format": 1, "game": { "version": "7.3.0" }, "character": { "name": "x", "outfit": 1 } })"));
}

static void test_list(const fs::path& models) {
	CHECK(list_models(models).empty());
	write_model(models / "somebody" / "second", "Second");
	write_model(models / "somebody" / "first", "First");
	write_model(models / "_live" / "x", "Not in the list");
	write_model(models / "somebody" / "_x", "Not in the list");
	fs::create_directories(models / "somebody" / "unpacked mod" / "source");
	std::ofstream(models / "somebody" / "unpacked mod" / "mod.ini") << "a mod";
	std::ofstream(models / "somebody" / "note.txt") << "a file";

	auto found = list_models(models);
	CHECK(found.size() == 2 && found[0].m_manifest.m_name == "First" && found[1].m_manifest.m_name == "Second");
	CHECK(found.size() == 2 && found[0].m_bytes == 8 && !found[0].m_damaged);
	std::ofstream(models / "somebody" / "first" / "model.blk") << "1234";
	CHECK(list_models(models)[0].m_damaged);
	fs::remove(models / "somebody" / "first" / "model.blk");
	CHECK(list_models(models)[0].m_damaged);
}

static void test_remove(const fs::path& models) {
	const auto somebody = models / "somebody", folder = somebody / "extra";
	write_model(folder, "Extra");
	fs::create_directories(folder / "mine");
	std::ofstream(folder / "mine" / "deep.txt") << "stays";
	std::ofstream(folder / "note.txt") << "stays";

	// somebody reads one of the files and does not share: nothing at all may go
	const HANDLE reader = CreateFileW((folder / "card.png").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
	CHECK(reader != INVALID_HANDLE_VALUE);
	CHECK(remove_model(models, folder, at_once) == store_result::in_use);
	CHECK(fs::exists(folder / "model.blk") && fs::exists(folder / manifest_name));
	CloseHandle(reader);

	SetFileAttributesW((folder / "model.blk").c_str(), FILE_ATTRIBUTE_READONLY);
	CHECK(remove_model(models, folder, at_once) == store_result::done);
	CHECK(!fs::exists(folder / "model.blk") && !fs::exists(folder / "card.png") && !fs::exists(folder / manifest_name));
	CHECK(fs::exists(folder / "mine" / "deep.txt") && fs::exists(folder / "note.txt")); // not in the manifest

	CHECK(remove_model(models, folder, at_once) == store_result::refused); // no model any more
	CHECK(remove_model(models, somebody / "unpacked mod", at_once) == store_result::refused);
	CHECK(remove_model(models, models / "_live" / "x", at_once) == store_result::refused);
	CHECK(remove_model(models, models, at_once) == store_result::refused);
	CHECK(fs::exists(somebody / "unpacked mod" / "mod.ini") && fs::exists(models / "_live" / "x" / "model.blk"));

	// a folder with the name of a file
	write_model(folder, "Extra");
	fs::remove(folder / "model.blk");
	fs::create_directories(folder / "model.blk" / "inner");
	CHECK(remove_model(models, folder, at_once) != store_result::done);
	CHECK(fs::exists(folder / "model.blk" / "inner") && fs::exists(folder / "card.png"));

	write_model(models / "alone" / "only", "Only");
	CHECK(remove_model(models, models / "alone" / "only", at_once) == store_result::done);
	CHECK(!fs::exists(models / "alone"));
}

// a folder link that leads out of the models: nothing behind it may be listed or deleted
static void test_links(const fs::path& work, const fs::path& models) {
	const auto outside = work / "outside";
	write_model(outside / "model", "Outside");
	const auto command = "mklink /J \"" + (models / "linked").string() + "\" \"" + outside.string() + "\" >nul";
	if (std::system(command.c_str()) != 0) {
		CHECK(!"the link could not be made");
		return;
	}
	for (const auto& model : list_models(models))
		CHECK(model.m_manifest.m_name != "Outside");
	CHECK(remove_model(models, models / "linked" / "model", at_once) == store_result::refused);
	CHECK(fs::exists(outside / "model" / "model.blk"));
	RemoveDirectoryW((models / "linked").c_str());
	CHECK(fs::exists(outside / "model" / "model.blk"));
}

static void test_place(const fs::path& models) {
	const auto place = find_place(models, "newcomer", "My Model! (v2)");
	CHECK(!place.m_taken && place.m_folder == models / "newcomer" / "my_model_v2");
	CHECK(find_place(models, "newcomer", "\xe7\x94\xb3\xe9\xb9\xa4").m_folder.filename() == "model");
	CHECK(find_place(models, "newcomer", "CON").m_folder.filename() == "model_con");
	CHECK(find_place(models, "newcomer", "../../x").m_folder == models / "newcomer" / "x");

	const auto work = make_work_folder(models);
	CHECK(fs::is_empty(work));
	CHECK(place_model(models, work, place.m_folder, at_once) == store_result::refused); // not complete
	write_model(work, "My Model! (v2)");
	CHECK(place_model(models, work, place.m_folder, at_once) == store_result::done);
	CHECK(!fs::exists(work) && fs::exists(place.m_folder / "model.blk"));

	const auto again = find_place(models, "newcomer", "My Model! (v2)");
	CHECK(again.m_taken && again.m_folder == place.m_folder);
	CHECK(find_place(models, "newcomer", "my model v2").m_folder.filename() == "my_model_v2_2"); // another name, the same folder

	// replacing: while the old one is in use both stay
	const auto next = make_work_folder(models);
	write_model(next, "My Model! (v2)");
	std::ofstream(next / "model.blk") << "54321";
	const HANDLE reader = CreateFileW((place.m_folder / "model.blk").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
	CHECK(place_model(models, next, place.m_folder, at_once) == store_result::in_use);
	CHECK(read_file(place.m_folder / "model.blk", 10) == "12345" && fs::exists(next / "model.blk"));
	CloseHandle(reader);
	CHECK(place_model(models, next, place.m_folder, at_once) == store_result::done);
	CHECK(read_file(place.m_folder / "model.blk", 10) == "54321");
	for (const auto& entry : fs::directory_iterator(models))
		CHECK(!entry.path().filename().native().starts_with(L"_old-") && !entry.path().filename().native().starts_with(L"_new-"));

	// somebody else's folder is never replaced
	const auto other = make_work_folder(models);
	write_model(other, "Other");
	CHECK(place_model(models, other, models / "somebody" / "unpacked mod", at_once) == store_result::refused);
	fs::create_directories(other / "deep");
	drop_work_folder(other);
	CHECK(fs::exists(other / "deep") && !fs::exists(other / "model.blk")); // it never goes into folders
	drop_work_folder(models / "newcomer");
	CHECK(fs::exists(place.m_folder / "model.blk"));
}

static void write_set(const fs::path& folder, std::string_view bytes = "made") {
	fs::create_directories(folder);
	auto manifest = invented_sp("Dress");
	manifest.m_files.clear();
	manifest.m_parts.front().m_file = "Dress.utoc";
	for (const auto* name : { "Dress.utoc", "Dress.ucas", "Dress.pak" }) {
		std::ofstream(folder / name, std::ios::binary) << bytes;
		manifest.m_files.push_back({ name, bytes.size(), file_digest(bytes) });
	}
	std::ofstream(folder / manifest_name, std::ios::binary) << manifest_text(manifest);
}

TEST(store_sp_cleanup) {
	constexpr auto sp = game_id::silver_palace;
	const auto collision = make_work_folder(work), extra = make_work_folder(work), changed = make_work_folder(work), missing = make_work_folder(work);
	if (collision.empty() || extra.empty() || changed.empty() || missing.empty()) {
		CHECK(false);
		return;
	}
	std::ofstream(collision / "Dress.pak") << "keep";
	write_set(extra);
	std::ofstream(extra / "Other.pak") << "mine";
	write_set(changed);
	std::ofstream(changed / "Dress.pak") << "keep";
	write_set(missing);
	fs::remove(missing / "Dress.ucas");
	const auto preserved = [&] {
		CHECK(read_file(collision / "Dress.pak", 16) == "keep");
		CHECK(read_file(extra / "Other.pak", 16) == "mine");
		CHECK(read_file(changed / "Dress.pak", 16) == "keep" && fs::exists(changed / manifest_name) && fs::exists(changed / "Dress.ucas"));
		CHECK(read_file(missing / "Dress.pak", 16) == "made" && fs::exists(missing / manifest_name));
	};
	for (const auto& folder : { collision, extra, changed, missing }) {
		drop_sp_work_folder(folder);
		const auto then = fs::file_time_type::clock::now() - std::chrono::hours(30);
		for (const auto& entry : fs::directory_iterator(folder))
			fs::last_write_time(entry.path(), then);
		fs::last_write_time(folder, then);
	}
	preserved();
	CHECK(!fs::exists(extra / manifest_name) && !fs::exists(extra / "Dress.pak"));
	tidy_models(work, sp);
	tidy_models(work);
	preserved();
}

TEST(store_sp_replacement) {
	constexpr auto sp = game_id::silver_palace;
	const auto place = work / "hero" / "dress", staged = make_work_folder(work);
	CHECK(!staged.empty());
	if (staged.empty())
		return;
	write_set(place);
	write_set(staged, "next");
	const auto replace = [&] { return place_model(work, staged, place, at_once, sp); };
	std::ofstream(place / "Dress.pak") << "keep";
	CHECK(replace() == store_result::refused);
	CHECK(remove_model(work, place, at_once, sp) == store_result::refused);
	CHECK(read_file(place / "Dress.pak", 16) == "keep" && read_file(place / "Dress.ucas", 16) == "made" && fs::exists(place / manifest_name));
	CHECK(read_file(staged / "Dress.pak", 16) == "next");
	write_set(place);
	for (const auto& name : { fs::path("Dress.pak"), fs::path(manifest_name) }) {
		fs::create_hard_link(place / name, work / "alias");
		CHECK(replace() == store_result::refused && remove_model(work, place, at_once, sp) == store_result::refused);
		CHECK(fs::equivalent(place / name, work / "alias"));
		fs::remove(work / "alias");
	}
	write_model_sp(place, "Other");
	for (const auto* name : { "Dress.pak", "Dress.utoc", "Dress.ucas" })
		fs::remove(place / name);
	CHECK(replace() == store_result::refused && fs::exists(place / "model.blk"));
	fs::remove(place / "model.blk");
	write_set(place);
	std::ofstream(staged / "Dress.pak") << "keep";
	CHECK(replace() == store_result::refused && read_file(place / "Dress.pak", 16) == "made");
	write_set(staged, "next");
	CHECK(replace() == store_result::done && read_file(place / "Dress.pak", 16) == "next");
	const auto backup = work / "_old-abcdefgh-dress";
	write_set(backup);
	std::ofstream(backup / "Dress.ucas") << "keep";
	tidy_models(work, sp);
	CHECK(read_file(backup / "Dress.ucas", 16) == "keep" && fs::exists(backup / manifest_name));
}

TEST(store_no_replace) {
	constexpr auto sp = game_id::silver_palace;
	const auto place = find_place(work, "hero", "Costume", sp);
	CHECK(!place.m_taken && place.m_folder == work / "hero" / "costume");
	const auto staged = make_work_folder(work);
	CHECK(!staged.empty());
	if (staged.empty())
		return;
	write_model_sp(staged, "Costume");
	write_model_sp(place.m_folder, "Other"); // taken after the lookup
	std::ofstream(place.m_folder / "model.blk") << "54321";
	CHECK(place_model(work, staged, place.m_folder, at_once, sp, false) != store_result::done);
	CHECK(read_file(place.m_folder / "model.blk", 10) == "54321" && fs::exists(place.m_folder / manifest_name));
	CHECK(read_file(staged / "model.blk", 10) == "12345" && fs::exists(staged / manifest_name));
	CHECK(place_model(work, staged, work / "hero" / "costume_2", at_once, sp, false) == store_result::done);
}

static void test_tidy(const fs::path& models) {
	// ended after the old one was moved away, and after the new one was in its place
	write_model(models / "_old-abcdefgh-lost", "Lost");
	write_model(models / "_old-abcdefgh-kept", "Kept");
	write_model(models / "somebody" / "kept", "Kept");
	write_model(models / "_new-abcdefgh", "Young");
	write_model(models / "_new-hgfedcba", "Old");
	fs::last_write_time(models / "_new-hgfedcba", fs::file_time_type::clock::now() - std::chrono::hours(30));
	tidy_models(models);
	CHECK(fs::exists(models / "somebody" / "lost" / "model.blk"));
	CHECK(!fs::exists(models / "_old-abcdefgh-lost") && !fs::exists(models / "_old-abcdefgh-kept"));
	CHECK(fs::exists(models / "somebody" / "kept" / "model.blk"));
	CHECK(fs::exists(models / "_new-abcdefgh") && !fs::exists(models / "_new-hgfedcba"));
}

// a conversion that was ended before it wrote its manifest, which is the last file
static void test_leftovers(const fs::path& root) {
	constexpr auto sp = game_id::silver_palace;
	const auto models = root / "leftovers";
	const auto leave = [&](const wchar_t* name, const char* file, std::chrono::minutes age) {
		fs::create_directories(models / name);
		std::ofstream(models / name / file) << "half";
		const auto then = fs::file_time_type::clock::now() - age;
		fs::last_write_time(models / name / file, then);
		fs::last_write_time(models / name, then);
		return models / name;
	};
	using std::chrono::minutes;
	const auto old = leave(L"_new-aaaaaaaa", "made.ucas", minutes(5)), young = leave(L"_new-bbbbbbbb", "made.ucas", minutes(0));
	const auto foreign = leave(L"_new-cccccccc", "holiday.txt", minutes(5)), other = leave(L"_new-mine", "made.ucas", minutes(5));
	const auto abandoned = models / "_new-eeeeeeee";
	write_set(abandoned);
	fs::last_write_time(abandoned, fs::file_time_type::clock::now() - std::chrono::hours(30));
	{
		std::optional<c_library_lock> writing(models); // of another thread, as another program would hold it
		std::thread([&] { tidy_models(models, sp); }).join();
		CHECK(fs::exists(old) && fs::exists(abandoned / manifest_name));
	}
	tidy_models(models);
	CHECK(fs::exists(old) && fs::exists(abandoned / manifest_name)); // not a Genshin model
	tidy_models(models, sp);
	CHECK(!fs::exists(abandoned) && read_file(old / "made.ucas", 16) == "half" && fs::exists(young) && fs::exists(foreign) && fs::exists(other));
	fs::last_write_time(young / "made.ucas", fs::file_time_type::clock::now() - std::chrono::hours(30));
	fs::last_write_time(young, fs::file_time_type::clock::now() - std::chrono::hours(30));
	tidy_models(models);
	CHECK(read_file(young / "made.ucas", 16) == "half" && fs::exists(foreign) && fs::exists(other));
	const auto block = leave(L"_new-dddddddd", "model.blk", minutes(1800));
	tidy_models(models, sp);
	CHECK(fs::exists(block) && read_file(young / "made.ucas", 16) == "half");
	tidy_models(models);
	CHECK(!fs::exists(block));
}

static void test_wait_for_lock(const fs::path& root) {
	const auto models = root / "waiting";
	fs::create_directories(models);
	std::optional<c_library_lock> writing(models);
	const auto wait = [&](std::chrono::milliseconds patience, std::stop_token cancel) { // in another thread, this one could enter again
		bool entered = false;
		std::thread([&] {
			std::optional<c_library_lock> lock;
			entered = wait_for_lock(lock, models, patience, cancel);
		}).join();
		return entered;
	};
	CHECK(!wait(std::chrono::milliseconds(100), {}));
	std::stop_source stop;
	stop.request_stop();
	CHECK(!wait(std::chrono::minutes(1), stop.get_token()));
	writing.reset();
	CHECK(wait(std::chrono::milliseconds(0), {}));
}

static void test_foreign_sp(const fs::path& models) {
	// GI conversion must never overwrite a foreign SP manifest with the same visible name
	const auto sp_folder = models / "hero" / "costume";
	write_model_sp(sp_folder, "Costume");
	CHECK(fs::exists(sp_folder / manifest_name));

	// find_place for a GI model named "Costume" must NOT return the SP folder as taken
	const auto place = find_place(models, "hero", "Costume");
	CHECK(!place.m_taken);
	CHECK(place.m_folder != sp_folder);
	CHECK(place.m_folder.filename().native().starts_with(L"costume_"));

	// SP folder must remain intact
	CHECK(fs::exists(sp_folder / manifest_name));
	CHECK(fs::exists(sp_folder / "model.blk"));
}

static void test_title_isolation(const fs::path& models) {
	constexpr auto sp = game_id::silver_palace;
	const auto gi_place = models / "hero" / "costume";
	write_model(gi_place, "Costume");
	const auto place = find_place(models, "hero", "Costume", sp);
	CHECK(!place.m_taken && place.m_folder == models / "hero" / "costume_2");
	const auto staged = make_work_folder(models);
	write_model_sp(staged, "Costume");
	CHECK(place_model(models, staged, place.m_folder, at_once) == store_result::refused);
	CHECK(place_model(models, staged, gi_place, at_once, sp) == store_result::refused);
	CHECK(remove_model(models, gi_place, at_once, sp) == store_result::refused);
	CHECK(fs::exists(gi_place / "card.png") && fs::exists(staged / manifest_name));
	CHECK(place_model(models, staged, place.m_folder, at_once, sp) == store_result::done);
	const auto again = find_place(models, "hero", "Costume", sp);
	CHECK(again.m_taken && again.m_folder == place.m_folder);
	CHECK(find_place(models, "hero", "Costume").m_folder == gi_place);

	const auto other = make_work_folder(models);
	write_model(other, "Costume");
	CHECK(place_model(models, other, place.m_folder, at_once) == store_result::refused);
	CHECK(place_model(models, other, place.m_folder, at_once, sp) == store_result::refused);
	CHECK(remove_model(models, place.m_folder, at_once) == store_result::refused);
	CHECK(fs::exists(other / "card.png") && fs::exists(place.m_folder / manifest_name));
	const auto next = make_work_folder(models);
	write_model_sp(next, "Costume", "54321");
	CHECK(place_model(models, next, place.m_folder, at_once, sp) == store_result::done);
	CHECK(read_file(place.m_folder / "model.blk", 10) == "54321");
	CHECK(remove_model(models, place.m_folder, at_once, sp) == store_result::done);
	CHECK(!fs::exists(place.m_folder) && fs::exists(gi_place / "card.png"));

	const auto lost = models / "_old-abcdefgh-lost", conflict = models / "_old-abcdefgh-costume";
	const auto pending = models / "_new-abcdefgh", unknown = models / "_new-unknownx";
	write_model_sp(lost, "Lost");
	write_model_sp(conflict, "Costume");
	write_model_sp(pending, "Pending");
	fs::create_directory(unknown);
	std::ofstream(unknown / manifest_name) << "unreadable";
	for (const auto& folder : { other, pending, unknown })
		fs::last_write_time(folder, fs::file_time_type::clock::now() - std::chrono::hours(30));
	tidy_models(models);
	CHECK(!fs::exists(other) && fs::exists(pending / manifest_name) && fs::exists(lost / manifest_name));
	write_model(other, "Other");
	fs::last_write_time(other, fs::file_time_type::clock::now() - std::chrono::hours(30));
	tidy_models(models, sp);
	CHECK(!fs::exists(pending) && !fs::exists(lost) && fs::exists(models / "hero" / "lost" / manifest_name));
	CHECK(fs::exists(conflict / manifest_name) && fs::exists(gi_place / "card.png"));
	CHECK(fs::exists(other / manifest_name) && fs::exists(unknown / manifest_name));
}

// from the folder of an earlier version: only what is complete and nothing but ours
TEST(store_moves_models) {
	constexpr auto sp = game_id::silver_palace;
	const auto old = work / "old", models = work / "new";
	const auto add = [&](const char* name) {
		const auto folder = old / "hero" / name;
		write_model_sp(folder, name);
		auto manifest = invented_sp(name);
		for (const auto& file : manifest.m_files)
			std::ofstream(folder / file.m_name, std::ios::binary) << std::string(file.m_bytes, 'x');
		return folder;
	};
	CHECK(move_models(old, models, sp) == 0 && !fs::exists(models));
	fs::create_directory(models);
	const auto good = add("good"), crowded = add("crowded"), damaged = add("damaged"), taken = add("taken"), open = add("open");
	std::ofstream(crowded / "notes.txt") << "mine";
	fs::resize_file(damaged / "model.blk", 1);
	write_model_sp(models / "hero" / "taken", "Somebody");
	write_model(old / "other" / "genshin", "Genshin");
	std::ofstream(old / "readme.txt") << "mine";
	{
		std::optional<c_library_lock> writing(old); // another program converts into it
		size_t left = 0;
		std::thread([&] { left = move_models(old, models, sp); }).join();
		CHECK(left == 5 && fs::exists(good / manifest_name));
	}
	const HANDLE reader = CreateFileW((open / "model.blk").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
	CHECK(move_models(old, models, sp) == 4);
	CloseHandle(reader);
	CHECK(!fs::exists(good) && list_models(models).size() == 2 && fs::exists(models / "hero" / "good" / "model.blk"));
	CHECK(fs::exists(crowded / "notes.txt") && fs::exists(damaged / manifest_name) && fs::exists(taken / manifest_name));
	CHECK(fs::exists(old / "other" / "genshin" / manifest_name) && fs::exists(old / "readme.txt"));
	CHECK(move_models(old, models, sp) == 3 && !fs::exists(open));
	// at last the empty folders go too
	fs::remove(crowded / "notes.txt");
	fs::remove_all(damaged);
	fs::remove_all(taken);
	fs::remove_all(old / "other");
	fs::remove(old / "readme.txt");
	CHECK(move_models(old, models, sp) == 0 && !fs::exists(old) && list_models(models).size() == 4);
}

TEST(store) {
	test_manifest();
	const auto models = work / "models";
	fs::create_directories(models);
	test_list(models);
	test_remove(models);
	test_links(work, models);
	test_place(models);
	test_foreign_sp(models);
	test_tidy(models);
	test_title_isolation(work / "mixed");
	test_leftovers(work);
	test_wait_for_lock(work);
}
