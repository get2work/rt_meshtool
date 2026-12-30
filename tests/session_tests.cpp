// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <fstream>
#include <functional>
#include <thread>

#include <miniz.h>

#include "core/sp/sp.h"
#include "demo/pretend.h"
#include "sp_fixtures.h"
#include "session/session.h"
#include "session/texts.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

// like the window does it, but without one. false: it did not happen in ten seconds
static bool run_until(c_session& session, const std::function<bool()>& reached) {
	for (int i = 0; i < 2000; ++i) {
		session.update();
		if (reached())
			return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	return false;
}

static fs::path invented_game(const fs::path& work) {
	const auto folder = work / "game";
	fs::create_directories(folder / "GenshinImpact_Data");
	std::ofstream(folder / "GenshinImpact.exe") << "invented";
	std::ofstream(folder / "config.ini") << "game_version=7.3.0\n";
	return folder;
}

static fs::path invented_sp_game(const fs::path& work) {
	const auto folder = work / "sp_game";
	sp_fixture::game(folder);
	return folder;
}

static size_t folders_below(const fs::path& models) {
	size_t count = 0;
	for (const auto& entry : fs::directory_iterator(models))
		count += entry.path().filename().native().starts_with(L"_");
	return count;
}

static void test_worker() {
	std::atomic<int> wakes = 0;
	int finished = 0, failed = 0;
	c_worker worker;
	worker.set_wake([&] { ++wakes; });
	const auto wait = [&] {
		while (!worker.poll())
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
	};
	const auto start = GetTickCount64();
	CHECK(worker.start([&](std::stop_token) -> c_worker::finish {
		for (int i = 0; i < 200; ++i) {
			worker.report({ convert_stage::textures, static_cast<float>(i) / 200.f });
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		}
		return [&] { ++finished; };
	}, [&] { ++failed; }));
	CHECK(worker.busy() && !worker.start([](std::stop_token) { return c_worker::finish(); }, {}));
	wait();
	CHECK(finished == 1 && failed == 0 && !worker.busy());
	CHECK(worker.progress().m_fraction > 0.99f);
	CHECK(wakes > 2 && static_cast<uint64_t>(wakes) <= (GetTickCount64() - start) / 100 + 2); // not for every report

	worker.start([](std::stop_token) -> c_worker::finish { throw std::bad_alloc(); }, [&] { ++failed; });
	wait();
	CHECK(failed == 1);

	// after this call the renderer behind the old one can go
	worker.set_wake({});
	const int before = wakes;
	worker.start([](std::stop_token) { return c_worker::finish(); }, {});
	wait();
	CHECK(wakes == before);
}

static void test_without_converter(const s_pretended_world& world) {
	c_session session({}, world.m_scripts);
	session.open_mod(world.m_mods / "Crimson Frost");
	session.update();
	CHECK(session.status().m_mod_state == mod_state::unread);
	CHECK(session.status().m_convert_off == "This version cannot convert yet.");
	session.convert();
	session.update();
	CHECK(session.status().m_convert_state == convert_state::idle && !session.busy());
	session.open_mod(world.m_mods / "Crimson Frost.7z");
	CHECK(session.status().m_mod_state == mod_state::refused);
}

static void test_reasons(const fs::path& work, const s_pretended_world& world) {
	c_session session(pretended_converter(false), work.root_path());
	const auto& status = session.status();
	if (status.m_scripts.m_state == folder_state::empty) {
		CHECK(status.m_outside && status.m_convert_off == "Choose the scripts folder first");
		session.open_mod(world.m_mods / "Crimson Frost.zip");
		CHECK(status.m_mod_state == mod_state::refused); // there is no place to extract it
	}
	session.drop({ world.m_scripts });
	CHECK(status.m_scripts.m_state == folder_state::good && status.m_models.size() == 4);
	session.choose_game(work);
	CHECK(status.m_game_state == game_state::wrong_folder);
	session.choose_game(work / "game");
	CHECK(status.m_game_state == game_state::found && status.m_games[status.m_game].m_folder == work / "game");

	session.open_mod(world.m_mods / "nothing");
	CHECK(status.m_mod_state == mod_state::refused);
	session.drop({ world.m_mods / "unknown", world.m_mods / "strange" });
	CHECK(status.m_mod_state == mod_state::refused && !session.busy());
	for (const auto* const name : { "unknown", "unsupported", "incomplete" }) {
		session.open_mod(world.m_mods / name);
		CHECK(status.m_mod_state == mod_state::reading);
		CHECK(run_until(session, [&] { return status.m_mod_state == mod_state::refused; }));
		CHECK(!status.m_mod_message.m_text.empty() && !status.m_convert_off.empty());
	}
	CHECK(status.m_details.find("ShenheBodyDiffuse.dds") != std::string::npos);

	// a second one while the first is read: the last one counts
	session.open_mod(world.m_mods / "unknown");
	session.open_mod(world.m_mods / "several");
	CHECK(run_until(session, [&] { return status.m_mod_state == mod_state::several; }));
	CHECK(status.m_mods == std::vector<std::string>({ "Outfit", "Face" }));
	session.choose_mod(1);
	CHECK(run_until(session, [&] { return status.m_mod_state == mod_state::ready; }));
	CHECK(session.form().m_name == "Face" && session.form().m_mod == 1 && status.m_mods.size() == 2);
	CHECK(status.m_convert_off.empty());
	session.form().m_name = "  ";
	session.update();
	CHECK(!status.m_convert_off.empty());
}

static void test_conversion(const fs::path& work, const s_pretended_world& world) {
	const auto models = models_folder(world.m_scripts);
	c_session session(pretended_converter(false), world.m_scripts);
	const auto& status = session.status();
	session.choose_game(work / "game");
	const auto ready = [&] { return status.m_mod_state == mod_state::ready; };

	session.open_mod(world.m_mods / "Crimson Frost");
	CHECK(run_until(session, ready));
	CHECK(status.m_mod_folder == world.m_mods / "Crimson Frost" && status.m_mod_serial != 0);
	const auto serial = status.m_mod_serial;
	session.open_mod(world.m_mods / "Crimson Frost"); // the same folder again is another mod for the previews
	CHECK(status.m_mod_folder.empty());
	CHECK(run_until(session, ready) && status.m_mod_serial != serial);

	const auto source = pretended_converter(false).m_open_preview(world.m_mods / "choices", {});
	const uint32_t options[] = { 1, 2, 0 };
	const auto picture = source->draw(options, 32, {});
	CHECK(picture.m_width == 32 && picture.m_rgba.size() == 32 * 32 * 4);
	const uint32_t failing[] = { 0, 0, 1 };
	CHECK(source->draw(failing, 32, {}).m_width == 0); // the demo's "Hair: Short" has no picture

	session.open_mod(world.m_mods / "Crimson Frost.zip");
	session.refresh();
	CHECK(run_until(session, ready));
	session.convert(); // the invented list has one of that name
	CHECK(status.m_ask_replace && !session.busy());
	session.answer_replace(false);
	CHECK(!status.m_ask_replace && !session.busy());

	session.form().m_name = " New one ";
	session.convert();
	CHECK(status.locked() && !status.m_ask_replace);
	session.open_mod(world.m_mods / "unknown"); // locked
	session.remove(0);
	CHECK(run_until(session, [&] { return status.m_progress.m_fraction > 0.1f; }));
	session.cancel();
	CHECK(status.m_convert_state == convert_state::stopping);
	CHECK(run_until(session, [&] { return status.m_convert_state == convert_state::cancelled; }));
	CHECK(folders_below(models) == 0 && status.m_models.size() == 4);

	session.convert();
	CHECK(run_until(session, [&] { return status.m_convert_state == convert_state::done; }));
	CHECK(status.m_convert_message.m_text == "New one is ready. Open the Models tab in the script.");
	CHECK(status.m_models.size() == 5 && fs::exists(models / "shenhe" / "new_one" / "model.blk") && folders_below(models) == 0);

	// replacing one that the script has open: it waits, the finished work is not lost
	session.convert();
	CHECK(status.m_ask_replace);
	const HANDLE reader = CreateFileW((models / "shenhe" / "new_one" / "model.blk").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
	session.answer_replace(true);
	CHECK(run_until(session, [&] { return status.m_convert_state == convert_state::blocked; }));
	CHECK(folders_below(models) == 1);
	session.refresh();
	session.update();
	CHECK(status.m_convert_state == convert_state::blocked && folders_below(models) == 1);
	CloseHandle(reader);
	session.save_again();
	CHECK(run_until(session, [&] { return status.m_convert_state == convert_state::done; }));
	CHECK(folders_below(models) == 0 && status.m_models.size() == 5);

	// of several mods in one folder, and one that loses something
	session.open_mod(world.m_mods / "several");
	CHECK(run_until(session, [&] { return status.m_mod_state == mod_state::several; }));
	session.choose_mod(1);
	CHECK(run_until(session, ready));
	session.convert();
	CHECK(run_until(session, [&] { return status.m_convert_state == convert_state::done; }));
	CHECK(status.m_notes == std::vector<std::string>({ "Invented by the demo." }) && status.m_details.find("mod.ini, line 7") != std::string::npos);
	const auto face = std::find_if(status.m_models.begin(), status.m_models.end(), [](const s_model_row& row) { return row.m_model.m_manifest.m_name == "Face"; });
	CHECK(face != status.m_models.end() && face->m_has_source);
	const int again = static_cast<int>(face - status.m_models.begin());
	session.convert_again(again); // finds the right one of the two by itself
	CHECK(run_until(session, ready) && session.form().m_name == "Face" && session.form().m_mod == 1);
	session.remove(again);
	CHECK(run_until(session, [&] { return !session.busy(); }) && status.m_models.size() == 5);

	for (const auto* const name : { "full disk", "update", "strange" }) {
		session.open_mod(world.m_mods / name);
		CHECK(run_until(session, ready));
		session.convert();
		CHECK(run_until(session, [&] { return status.m_convert_state == convert_state::failed; }));
		CHECK(folders_below(models) == 0 && !status.m_details.empty());
	}

	// the game was updated meanwhile: the mod is known, so it can be made again
	std::ofstream(work / "game" / "config.ini") << "game_version=7.4.0\n";
	session.refresh();
	session.update();
	CHECK(status.m_game_state == game_state::unknown_version && !status.m_convert_off.empty());
	int index = -1;
	for (int i = 0; i < static_cast<int>(status.m_models.size()); ++i)
		if (status.m_models[i].m_model.m_manifest.m_name == "New one")
			index = i;
	CHECK(index >= 0 && status.m_models[index].m_update && status.m_models[index].m_has_source);
	session.convert_again(index);
	CHECK(run_until(session, ready) && session.form().m_name == "New one");

	session.remove(index);
	CHECK(run_until(session, [&] { return !session.busy(); }));
	CHECK(status.m_models.size() == 4 && !fs::exists(models / "shenhe" / "new_one"));

	fs::rename(world.m_scripts, work / "moved");
	session.refresh();
	CHECK(status.m_scripts.m_state == folder_state::gone && status.m_models.empty());
	fs::rename(work / "moved", world.m_scripts);
	session.refresh();
	CHECK(status.m_scripts.m_state == folder_state::good && status.m_models.size() == 4);
}

static void test_ending_early(const fs::path& work, const s_pretended_world& world) {
	{
		c_session session(pretended_converter(false), world.m_scripts);
		session.choose_game(work / "game");
		session.open_mod(world.m_mods / "Crimson Frost");
		CHECK(run_until(session, [&] { return session.status().m_convert_off.empty(); }));
		session.form().m_name = "Never finished";
		session.convert();
		CHECK(session.busy());
	}
	CHECK(folders_below(models_folder(world.m_scripts)) == 0);
}

static bool isolated_scripts(const fs::path& root) {
	const auto ancestor = find_scripts_folder(root);
	CHECK(!ancestor); // never let title discovery write above the fixture
	return !ancestor;
}

static void test_sp_game_switch(const fs::path& work, const s_pretended_world& world) {
	if (!isolated_scripts(fs::absolute(work)))
		return;
	const auto gi_folder = invented_game(work);
	const auto sp_folder = invented_sp_game(fs::absolute(work));
	const auto gi_models = models_folder(world.m_scripts, game_id::genshin);
	const auto sp_models = models_folder(fs::absolute(world.m_scripts), game_id::silver_palace);

	c_session session(pretended_converter(false), fs::absolute(world.m_scripts));
	session.choose_game(gi_folder);
	CHECK(session.status().m_game_state == game_state::found);
	CHECK(session.status().m_games[session.status().m_game].m_id == game_id::genshin);

	session.open_mod(world.m_mods / "Crimson Frost");
	CHECK(run_until(session, [&] { return session.status().m_mod_state == mod_state::ready; }));
	session.convert();
	CHECK(session.status().m_ask_replace);

	// switch to SP: models root changes, GI mods are not touched
	session.choose_game(sp_folder);
	CHECK(session.status().m_game_state == game_state::found);
	CHECK(session.status().m_games[session.status().m_game].m_id == game_id::silver_palace);
	CHECK(!fs::exists(sp_models) || fs::is_empty(sp_models));

	CHECK(!session.status().m_ask_replace && session.status().m_mod_state == mod_state::none);
	session.answer_replace(true);
	CHECK(!session.busy() && session.status().m_models.empty() && list_models(gi_models).size() == 4);

	// a Genshin manifest copied into the SP tree stays hidden
	const auto misplaced = sp_models / "shenhe" / "misplaced";
	fs::create_directories(misplaced);
	fs::copy_file(gi_models / "shenhe" / "crimson_frost" / manifest_name, misplaced / manifest_name);
	session.refresh();
	CHECK(session.status().m_scripts.m_state == folder_state::good && list_models(sp_models).size() == 1);
	CHECK(session.status().m_models.empty() && fs::exists(misplaced / manifest_name));

	// the demo has no SP inspector
	session.open_mod(world.m_mods / "Crimson Frost");
	CHECK(session.status().m_mod_state == mod_state::refused);
	CHECK(session.status().m_mod_message.m_text.find("Silver Palace") != std::string::npos);

	// convert button shows SP reason
	session.update();
	CHECK(!session.status().m_convert_off.empty());
	CHECK(session.status().m_convert_off.find("Silver Palace") != std::string::npos);

	// switch back to GI: behavior preserved
	session.choose_game(gi_folder);
	CHECK(session.status().m_games[session.status().m_game].m_id == game_id::genshin);
	session.open_mod(world.m_mods / "Crimson Frost");
	const auto ready = [&] { return session.status().m_mod_state == mod_state::ready; };
	CHECK(run_until(session, ready));
}

static void sp_model(const fs::path& folder, const std::string& version, const std::string& fingerprint) {
	s_manifest model;
	model.m_game_id = game_id::silver_palace;
	model.m_app = "0.2.0";
	model.m_version = version;
	model.m_build_fingerprint = fingerprint;
	model.m_name = "Sample";
	model.m_character_id = "unit";
	model.m_character = "Unit";
	model.m_outfit_id = "default";
	model.m_outfit = "Default";
	model.m_files.push_back({ "body.blk", 1, std::string(64, 'a') });
	model.m_parts.push_back({ "body", "body.blk", "Characters/Unit/Body.uasset", "unit" });
	fs::create_directories(folder);
	std::ofstream(folder / "body.blk") << 'x';
	std::ofstream(folder / manifest_name) << manifest_text(model);
}

static void sp_zip(const fs::path& zip) {
	mz_zip_archive archive{};
	void* data = nullptr;
	size_t size = 0;
	const bool good = mz_zip_writer_init_heap(&archive, 0, 0) && mz_zip_writer_add_mem(&archive, "body.glb", "mesh", 4, MZ_BEST_COMPRESSION) &&
		mz_zip_writer_finalize_heap_archive(&archive, &data, &size);
	CHECK(good);
	if (good)
		std::ofstream(zip, std::ios::binary).write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
	mz_free(data);
	mz_zip_writer_end(&archive);
}

static s_inspection inspect_sp_sample(const fs::path& mod, const fs::path& installed, std::stop_token) {
	s_inspection result;
	if (installed.filename() == "sp_game" && (fs::is_regular_file(mod) || fs::exists(mod / "body.glb"))) {
		result.m_parts.push_back({ "body" });
		result.m_problems.push_back({ problem_kind::unknown_character, {}, 0, {}, false, "No match." });
		result.m_name = "Sample";
	}
	return result;
}

TEST(session_sp) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	const auto game = invented_sp_game(root);
	const auto scripts = root / "scripts";
	const auto models = models_folder(scripts, game_id::silver_palace);
	const auto sample = models / "unit" / "sample";
	const std::string version = "12345678_ABCDEF01";
	const auto fingerprint = sp::build_fingerprint(version);
	sp_model(sample, version, fingerprint);
	sp_model(models / "_new-12345678", version, fingerprint);
	fs::last_write_time(models / "_new-12345678", fs::file_time_type::clock::now() - std::chrono::hours(48));
	const auto zip = root / "sample.zip";
	sp_zip(zip);

	auto converter = pretended_converter(false);
	converter.m_sp.m_inspect = inspect_sp_sample;
	CHECK(converter.ready() && converter.for_game(game_id::genshin).m_inspect == converter.m_inspect);
	CHECK(!converter.for_game(game_id::silver_palace).ready());
	{
		c_session partial(converter, scripts);
		partial.choose_game(game);
		partial.open_mod(zip);
		CHECK(!partial.busy() && partial.status().m_mod_state == mod_state::refused); // no fallback to the GI unpacker
	}

	// Even an accidentally wired writer must not enable SP changes.
	static std::atomic<int> writes = 0;
	converter.m_sp.m_convert = [](const s_convert_request&, const progress_callback&, std::stop_token) { ++writes; return s_convert_result{}; };
	converter.m_sp.m_library = [](const s_library_request&, const progress_callback&, std::stop_token) { ++writes; return s_library_result{}; };
	converter.m_sp.m_unpack = unpack_zip;
	c_session session(converter, scripts);
	const auto& status = session.status();
	const auto idle = [&] { return !session.busy(); };
	CHECK(status.m_scripts.m_state == folder_state::wrong);
	session.choose_game(game);
	CHECK(status.m_scripts.m_state == folder_state::good && status.m_game_state == game_state::found);
	CHECK(status.m_models.size() == 1 && !status.m_models.front().m_update);
	std::ofstream(root / "wrong.ini") << "not a mesh";
	session.open_mod(root / "wrong.ini");
	CHECK(status.m_mod_state == mod_state::refused && status.m_mod_message.m_text.find(".glb") != std::string::npos);
	for (const auto* name : { "first.GLB", "second.fbx", "third.uasset" }) {
		const auto mesh = root / name;
		std::ofstream(mesh) << "mesh";
		session.drop({ mesh });
		CHECK(run_until(session, idle) && status.m_mod_state == mod_state::ready);
		CHECK(status.m_mod_folder == mesh && status.m_inspection.m_character_id.empty() && status.m_inspection.m_parts.size() == 1);
	}
	CHECK(status.m_convert_off.find("Silver Palace") != std::string::npos);
	session.convert();
	session.answer_replace(true);
	session.remove(0);
	session.remove_again();
	session.save_again();
	CHECK(!session.busy() && !status.m_ask_replace && status.m_convert_state == convert_state::idle);
	CHECK(writes == 0 && fs::exists(sample / manifest_name));

	sp_model(sample, "0.8.1", fingerprint);
	session.refresh();
	CHECK(status.m_models.size() == 1 && !status.m_models.front().m_update);
	sp_model(sample, "0.8.1", sp::build_fingerprint("12345678_ABCDEF02"));
	session.refresh();
	CHECK(status.m_models.size() == 1 && status.m_models.front().m_update);

	sp_model(sample, version, std::string(40, '0'));
	session.refresh();
	CHECK(status.m_models.size() == 1 && status.m_models.front().m_update);
	sp_model(sample, version, fingerprint);
	const auto overlap = game / "scripts";
	fs::create_directories(overlap / "rt_sp");
	session.choose_scripts(overlap);
	session.open_mod(zip);
	CHECK(!session.busy() && status.m_mod_state == mod_state::refused && !fs::exists(overlap / "rt_sp" / "models"));
	session.drop({ scripts });
	CHECK(status.m_scripts.m_state == folder_state::good && fs::exists(models / "_new-12345678" / manifest_name));
	session.open_mod(zip);
	session.refresh();
	CHECK(run_until(session, idle) && status.m_mod_state == mod_state::ready && status.m_mod_keep);
	const auto extracted = status.m_mod_folder;
	CHECK(extracted.parent_path().parent_path() == models && fs::exists(extracted / "body.glb"));
	CHECK(!fs::exists(scripts / "rt_genshin"));

	session.choose_game(root / "not a game");
	CHECK(status.m_game_state == game_state::wrong_folder);
	fs::rename(game, root / "gone");
	session.refresh();
	CHECK(status.m_mod_state == mod_state::none && status.m_mod_folder.empty() && !status.m_mod_keep);
	CHECK(!fs::exists(extracted) && status.m_models.empty() && session.form().m_name.empty());
	CHECK(writes == 0 && !fs::exists(scripts / "rt_genshin"));
}

namespace rt_meshtool {
	struct s_session_test {
		// first selection must not depend on whether a launcher is installed
		static void without_game(c_session& session) {
			session.m_status.m_games.clear();
			session.m_status.m_game = -1;
			session.check_game();
		}
	};
}

TEST(session_sp_waiting) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	const auto game = invented_sp_game(root);
	const auto scripts = root / "scripts";
	const auto models = models_folder(scripts, game_id::silver_palace);
	fs::create_directories(scripts / "rt_sp");
	const auto folder = root / "sample";
	fs::create_directory(folder);
	const auto mesh = folder / "body.glb";
	std::ofstream(mesh) << "mesh";
	const auto zip = root / "sample.zip";
	sp_zip(zip);

	static std::atomic<int> gi_unpacks = 0;
	auto converter = pretended_converter(false);
	converter.m_unpack = [](const fs::path&, const fs::path&, std::stop_token) { ++gi_unpacks; return s_unpacked{}; };
	converter.m_sp.m_unpack = unpack_zip;
	converter.m_sp.m_inspect = inspect_sp_sample;
	for (const auto& input : { folder, mesh, zip }) {
		c_session session(converter, scripts);
		s_session_test::without_game(session);
		const auto& status = session.status();
		session.open_mod(input);
		CHECK(!session.busy() && status.m_mod == input && status.m_mod_state == mod_state::refused);
		CHECK(status.m_mod_folder.empty() && !status.m_mod_keep && !fs::exists(scripts / "rt_genshin"));
		session.choose_game(game);
		CHECK(run_until(session, [&] { return !session.busy(); }));
		CHECK(status.m_mod == input && status.m_mod_state == mod_state::ready && status.m_inspection.m_parts.size() == 1);
		if (input == zip)
			CHECK(status.m_mod_keep && status.m_mod_folder.parent_path().parent_path() == models);
		else
			CHECK(!status.m_mod_keep && status.m_mod_folder == input);
	}
	CHECK(gi_unpacks == 0 && fs::is_empty(models));
}

TEST(session_sp_refresh) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	const auto game = invented_sp_game(root);
	const auto scripts = root / "scripts";
	const auto models = models_folder(scripts, game_id::silver_palace);
	const std::string original = "12345678_ABCDEF01";
	sp_model(models / "unit" / "sample", original, sp::build_fingerprint(original));
	const auto mesh = root / "sample.glb";
	std::ofstream(mesh) << "mesh";
	const auto zip = root / "sample.zip";
	sp_zip(zip);
	const auto edit_build = [&](char low_byte) {
		std::fstream pe(game / "Binaries" / "Win64" / "SilverPalaceClient-Win64-Shipping.exe", std::ios::binary | std::ios::in | std::ios::out);
		pe.seekp(0xd8).put(low_byte); // checksum in sp_fixture::game
		CHECK(pe.good());
	};

	static std::atomic<int> inspections = 0;
	auto converter = pretended_converter(false);
	converter.m_sp.m_unpack = unpack_zip;
	converter.m_sp.m_inspect = [](const fs::path&, const fs::path&, std::stop_token) {
		++inspections;
		s_inspection result;
		result.m_parts.push_back({ "body" });
		return result;
	};
	c_session session(converter, scripts);
	const auto& status = session.status();
	const auto idle = [&] { return !session.busy(); };
	const auto version = [&] { return status.m_games.at(status.m_game).m_version; };
	session.choose_game(game);
	session.open_mod(mesh);
	CHECK(run_until(session, idle) && status.m_mod_state == mod_state::ready && status.m_mod_serial != 0);
	session.choose_game(root / "invalid");
	session.refresh();
	CHECK(status.m_game_state == game_state::wrong_folder && version() == original && status.m_mod_state == mod_state::ready);
	edit_build(2);
	session.refresh();
	CHECK(status.m_game_state == game_state::found && version() == "12345678_ABCDEF02");
	CHECK(status.m_models.size() == 1 && status.m_models.front().m_update);
	CHECK(status.m_mod_serial == 0 && status.m_mod_folder.empty() && status.m_inspection.m_parts.empty());

	// busy until poll joins, even if the inspection has already returned
	session.open_mod(mesh);
	edit_build(1);
	session.refresh();
	CHECK(session.busy() && version() == "12345678_ABCDEF02");
	CHECK(run_until(session, idle) && version() == original && status.m_mod_state == mod_state::none);
	CHECK(status.m_models.size() == 1 && !status.m_models.front().m_update && inspections == 2);

	session.open_mod(zip);
	edit_build(3);
	session.refresh();
	CHECK(session.busy() && version() == original);
	CHECK(run_until(session, idle) && version() == "12345678_ABCDEF03");
	CHECK(inspections == 2 && status.m_mod_state == mod_state::none && !status.m_mod_keep && folders_below(models) == 0);

	session.open_mod(mesh);
	session.open_mod(zip);
	fs::rename(game, root / "gone");
	session.refresh();
	CHECK(run_until(session, idle) && status.m_mod.empty() && status.m_mod_state == mod_state::none);
	CHECK(!status.m_mod_keep && folders_below(models) == 0);
}

TEST(session_sp_input_guards) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	const auto game = invented_sp_game(root);
	const auto scripts = root / "scripts";
	fs::create_directories(scripts / "rt_sp");
	const auto zip = root / "sample.zip";
	sp_zip(zip);
	const auto mesh = root / "sample.glb";
	std::ofstream(mesh) << "mesh";
	auto converter = pretended_converter(false);
	converter.m_sp.m_unpack = unpack_zip;
	converter.m_sp.m_inspect = inspect_sp_sample;
	c_session session(converter, scripts);
	const auto& status = session.status();
	session.choose_game(game);
	CHECK(status.m_game_state == game_state::found && status.m_scripts.m_state == folder_state::good);
	session.drop({ scripts / ".." / "sample.zip" });
	CHECK(!session.busy() && status.m_mod_state == mod_state::refused && !status.m_mod_keep);
	session.open_mod(scripts / ".." / "sample.glb");
	CHECK(!session.busy() && status.m_mod_state == mod_state::refused);
	session.open_mod(mesh);
	CHECK(run_until(session, [&] { return !session.busy(); }) && status.m_mod_state == mod_state::ready);

	std::ofstream(game / "Binaries" / "Win64" / "SilverPalaceClient-Win64-Shipping.exe", std::ios::binary) << "unreadable";
	session.refresh();
	CHECK(status.m_game_state == game_state::unreadable && status.m_mod_folder.empty() && status.m_mod_serial == 0);
	session.open_mod(mesh);
	CHECK(!session.busy() && status.m_mod_state == mod_state::refused);
	session.choose_game(root / "invalid");
	session.open_mod(zip);
	CHECK(!session.busy() && status.m_mod_state == mod_state::refused && !status.m_mod_keep);
}

TEST(session_sp_scripts_root) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	const auto game = invented_sp_game(root);
	const auto nested = root / "tools";
	fs::create_directories(root / "rt_genshin");
	fs::create_directories(nested / "rt_sp");
	c_session session(pretended_converter(false), nested);
	const auto& scripts = session.status().m_scripts;
	CHECK(scripts.m_state == folder_state::good && scripts.m_path == root);
	session.choose_game(game);
	CHECK(scripts.m_state == folder_state::good && scripts.m_path == nested);

	const auto overlap = game / "scripts";
	fs::create_directories(overlap / "rt_sp");
	fs::create_directories(overlap / "tools" / "rt_genshin");
	session.choose_scripts(overlap / "tools");
	CHECK(scripts.m_state == folder_state::no_access && scripts.m_path == overlap);
	CHECK(!fs::exists(overlap / "rt_sp" / "models"));
}

TEST(session_sp_raw_preview) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	const auto game = invented_sp_game(root);
	fs::create_directories(root / "rt_sp");
	const auto mesh = root / "triangle.glb";
	std::string json = R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":36}],"bufferViews":[{"buffer":0,"byteLength":36}],)"
		R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]}],)"
		R"("meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],"nodes":[{"mesh":0}],"scenes":[{"nodes":[0]}],"scene":0})";
	while (json.size() % 4)
		json += ' ';
	c_writer glb;
	glb.add("glTF");
	glb.write<uint32_t>(2);
	glb.write<uint32_t>(28 + static_cast<uint32_t>(json.size()) + 36);
	glb.write(static_cast<uint32_t>(json.size()));
	glb.add("JSON");
	glb.add(json);
	glb.write<uint32_t>(36);
	glb.write<uint32_t>(0x004e4942);
	const float triangle[] = { 0, 0, 0, 1, 0, 0, 0, 1, 0 };
	glb.list<float>(triangle);
	const auto bytes = glb.take();
	std::ofstream(mesh, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	std::ofstream(root / "other.glb") << "invalid";

	auto converter = pretended_converter(false);
	converter.m_sp = { sp::inspect, nullptr, unpack_zip, sp::open_preview, {}, nullptr };
	c_session session(converter, root);
	session.choose_game(game);
	session.open_mod(mesh);
	CHECK(run_until(session, [&] { return !session.busy(); }));
	const auto& status = session.status();
	CHECK(status.m_scripts.m_state == folder_state::good);
	CHECK(status.m_mod_state == mod_state::ready && status.m_mod_folder == mesh && !status.m_inspection.m_parts.empty());
	CHECK(converter.for_game(game_id::silver_palace).m_open_preview == sp::open_preview);
	session.convert();
	CHECK(!session.busy() && status.m_convert_state == convert_state::idle && !status.m_convert_off.empty());
}

static void test_texts() {
	CHECK(convert_message({ problem_kind::disk_full, "70 MB" }, "D:").m_text == "Not enough space on D: 70 MB are needed.");
	CHECK(game_message(game_state::unknown_version, "7.4.0").m_text == "This app does not know Genshin 7.4 yet. Get the newest version of the app.");
	CHECK(mod_message(s_problem{ problem_kind::file_missing, "a.dds" }).m_text == "The mod is incomplete: a.dds is missing.");
	CHECK(place_text({ problem_kind::not_supported, "mod.ini", 42 }) == "mod.ini, line 42");
	CHECK(size_text(33 * 1024 * 1024) == "33 MB");

	// whoever writes a detail can forget what must not be in it
	const std::string secret = "somebody";
	const auto details = details_text({ { problem_kind::internal, "model.blk", 7, "cannot open \"C:" "\\Us" "ers\\" + secret + "\\a b\\x.dds\" for reading" },
		{ problem_kind::file_missing, "\\\\server\\" + secret } }, "Global 7.3.0");
	CHECK(details.find(secret) == std::string::npos);
	CHECK(details.find("for reading") != std::string::npos && details.find("model.blk, line 7") != std::string::npos);

	const auto credits = credits_text("# Title\n\n| Part | Licence |\n|---|---|\n| [Name](https://x.example) 1.0 | MIT |\n\n## Planned, later\n\n| No | GPL |\n\n## MIT License\n\n```\nPermission\n```\n");
	CHECK(credits.find("Name 1.0. MIT.") != std::string::npos && credits.find("Permission") != std::string::npos);
	CHECK(credits.find("GPL") == std::string::npos && credits.find('|') == std::string::npos && credits.find("x.example") == std::string::npos);
}

TEST(session) {
	test_texts();
	test_worker();
	const auto world = make_pretended_world(work / "world");
	invented_game(work);
	test_without_converter(world);
	test_reasons(work, world);
	test_conversion(work, world);
	invented_game(work);
	test_ending_early(work, world);
	test_sp_game_switch(work, world);
}
