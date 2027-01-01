// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <fstream>
#include <functional>
#include <thread>
#include <utility>

#include <miniz.h>

#include "core/game/hash.h"
#include "core/sp/pack_container.h"
#include "core/sp/sp.h"
#include "demo/pretend.h"
#include "sp_fixtures.h"
#include "session/session.h"
#include "session/texts.h"
#include "system/files.h"
#include "system/sp_import.h"
#include "system/sp_package.h"
#include "system/sp_target.h"
#include "system/wardrobe_plans.h"
#include "system/wardrobe_store.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

// like the window does it, but without one. false: it did not happen in ten seconds
static bool run_until(c_session& session, const std::function<bool()>& reached, int tries = 2000) {
	for (int i = 0; i < tries; ++i) {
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
	std::ofstream(world.m_mods / "Crimson Frost.tar") << "another kind";
	session.open_mod(world.m_mods / "Crimson Frost.tar");
	CHECK(session.status().m_mod_state == mod_state::refused && session.status().m_mod_message.m_text.find(".7z and .rar") != std::string::npos);
}

static void test_reasons(const fs::path& work, const s_pretended_world& world) {
	c_session session(pretended_converter(false), work.root_path());
	const auto& status = session.status();
	if (status.m_scripts.m_state == folder_state::empty) {
		CHECK(status.m_outside && status.m_convert_off == "Choose the scripts folder first");
		session.choose_game(work / "game");
		session.open_mod(world.m_mods / "Crimson Frost.zip");
		CHECK(status.m_mod_state == mod_state::refused); // there is no place to extract it
		CHECK(status.m_mod_message.m_text == "Choose the scripts folder first, then this archive again." && !session.busy());
	}
	session.drop({ world.m_scripts });
	CHECK(status.m_scripts.m_state == folder_state::good && status.m_models.size() == 4);
	session.choose_game(work);
	CHECK(status.m_game_state == game_state::wrong_folder);
	session.choose_game(work / "game");
	CHECK(status.m_game_state == game_state::found && status.m_games[status.m_game].m_folder == work / "game");
	CHECK(!session.busy());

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

static void sp_model(const fs::path& folder, const std::string& version, const std::string& fingerprint, const std::string& name = "Sample") {
	s_manifest model;
	model.m_game_id = game_id::silver_palace;
	model.m_app = "0.2.0";
	model.m_version = version;
	model.m_build_fingerprint = fingerprint;
	model.m_name = name;
	model.m_character_id = "unit";
	model.m_character = "Unit";
	model.m_outfit_id = "default";
	model.m_outfit = "Default";
	model.m_files.push_back({ "body.blk", 1, sha256(byte_buffer{ 'x' }) });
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
	sp_model(earlier_models_folder(scripts) / "unit" / "sample", version, fingerprint); // made by an earlier version, moved at the start
	sp_model(models / "_new-abcdefgh", version, fingerprint);
	fs::last_write_time(models / "_new-abcdefgh", fs::file_time_type::clock::now() - std::chrono::hours(48));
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

	// what the inspection does not call convertible can only be looked at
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
	CHECK(status.m_models.size() == 1 && !status.m_models.front().m_update && status.m_models.front().m_model.m_folder == sample && status.m_models_message.m_text.empty());
	CHECK(!fs::exists(earlier_models_folder(scripts)));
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
	CHECK(!session.busy() && status.m_mod_state == mod_state::refused && !fs::exists(models_folder(overlap, game_id::silver_palace)));
	session.drop({ scripts });
	CHECK(status.m_scripts.m_state == folder_state::good && !fs::exists(models / "_new-abcdefgh")); // a day old and ours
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

		static void block_save(c_session& session, bool blocked) {
			session.m_status.m_convert_state = blocked ? convert_state::blocked : convert_state::idle;
		}

		static int add_game(c_session& session, const s_game& game) {
			session.m_status.m_games.push_back(game);
			return static_cast<int>(session.m_status.m_games.size() - 1);
		}
	};
}

namespace {
	enum class sp_way { good, slow, refused };
	std::atomic<sp_way> sp_converts = sp_way::good;
	std::atomic<int> sp_checks = 0;

	s_inspection inspect_sp_model(const fs::path& mod, const fs::path&, std::stop_token) {
		s_inspection result;
		if (mod.stem() == "sets") {
			result.m_mods = { mod / "a.utoc", mod / "b.utoc" };
			result.m_finished = { { "a", 1, {} }, { "b", 1, {} } };
			return result;
		}
		result.m_name = "Figure";
		result.m_parts.push_back({ "source" });
		if (mod.stem() == "unrigged") {
			result.m_problems.push_back({ problem_kind::not_supported, {}, 0, {}, false, "This model can be previewed but not converted: the model has no skeleton" });
			result.m_preview_only = "the model has no skeleton";
			return result;
		}
		result.m_character_id = "susan";
		result.m_character = "Susan";
		result.m_outfit_id = "default";
		result.m_outfit = "Default";
		result.m_convertible = true;
		return result;
	}

	s_convert_result convert_sp_model(const s_convert_request& request, const progress_callback& progress, std::stop_token cancel) {
		progress({ convert_stage::textures, 0.5f });
		while (sp_converts == sp_way::slow)
			if (cancel.stop_requested())
				return { convert_status::cancelled };
		if (sp_converts == sp_way::refused)
			return { convert_status::failed, { { problem_kind::not_supported, {}, 0, "these bones were not recognised", true, "This model cannot be converted: these bones were not recognised" } } };
		sp_model(request.m_output, request.m_game_version, sp::build_fingerprint(request.m_game_version));
		auto manifest = parse_manifest(*read_file(request.m_output / manifest_name, 65536)).value();
		manifest.m_name = request.m_name;
		manifest.m_character_id = "susan";
		std::ofstream(request.m_output / manifest_name) << manifest_text(manifest);
		return { convert_status::done, { { problem_kind::not_supported, {}, 0, {}, false, "mesh Lamp is left out" },
			{ problem_kind::not_supported, {}, 0, {}, false, "Made offline.", problem_note::unproven } } };
	}

	s_library_result check_sp_models(const s_library_request&, const progress_callback&, std::stop_token) {
		s_library_result result;
		result.m_status = convert_status::done;
		if (++sp_checks > 1)
			result.m_problems.push_back({ problem_kind::file_damaged, "Figure", 0, {}, false, "The files of Figure are damaged. Convert it again." });
		return result;
	}

	// whoever runs the tests can have a key file of their own
	class c_no_key_variable {
	public:
		c_no_key_variable() : m_was(GetEnvironmentVariableW(name, nullptr, 0), L'\0') {
			m_was.resize(GetEnvironmentVariableW(name, m_was.data(), static_cast<DWORD>(m_was.size())));
			set(nullptr);
		}
		~c_no_key_variable() { set(m_was.empty() ? nullptr : m_was.c_str()); }
		c_no_key_variable(const c_no_key_variable&) = delete;
		c_no_key_variable& operator=(const c_no_key_variable&) = delete;

		void set(const wchar_t* value) const { SetEnvironmentVariableW(name, value); }

	private:
		static constexpr auto name = L"RT_MESHTOOL_SP_KEYS";
		std::wstring m_was;
	};
}

TEST(session_sp_conversion) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	const c_no_key_variable keys;
	const auto game = invented_sp_game(root);
	const auto scripts = root / "scripts", outside = root / "outside";
	const auto models = models_folder(scripts, game_id::silver_palace);
	fs::create_directories(scripts / "rt_sp");
	fs::create_directory(outside);
	for (const auto* name : { "figure.glb", "unrigged.glb", "thing.fbx" })
		std::ofstream(root / name) << "mesh";
	sp_checks = 0;
	sp_converts = sp_way::good;

	auto converter = pretended_converter(false);
	converter.m_sp = { inspect_sp_model, convert_sp_model, unpack_zip, nullptr, {}, check_sp_models };
	c_session session(converter, outside);
	const auto& status = session.status();
	const auto idle = [&] { return !session.busy(); };
	const auto reason = [&](std::string_view part) {
		session.update();
		const bool same = status.m_convert_off.find(part) != std::string::npos;
		if (!same)
			std::printf("  %s\n", status.m_convert_off.c_str());
		return same;
	};

	// one thing after the other is missing, and the button says which
	session.choose_game(game);
	CHECK(reason("scripts folder"));
	session.drop({ scripts });
	CHECK(status.m_scripts.m_state == folder_state::good && status.m_keys == key_state::missing);
	CHECK(reason(".glb model first"));
	session.drop({ root / "unrigged.glb" });
	CHECK(reason("still being read"));
	CHECK(run_until(session, idle) && status.m_mod_state == mod_state::ready);
	CHECK(status.m_convert_off == "This model can only be previewed: the model has no skeleton.");
	session.convert();
	CHECK(!session.busy() && status.m_convert_state == convert_state::idle);
	// several finished sets: the previews get the whole folder until one is chosen
	fs::create_directory(root / "sets");
	for (const auto* name : { "a.utoc", "b.utoc" })
		std::ofstream(root / "sets" / name) << "set";
	session.drop({ root / "sets" });
	CHECK(run_until(session, idle) && status.m_mod_state == mod_state::several && status.m_mod_folder == root / "sets");
	const auto whole = status.m_mod_serial;
	session.choose_mod(1);
	CHECK(status.m_mod_folder.empty() && run_until(session, idle) && status.m_mod_folder == root / "sets" / "b.utoc" && status.m_mod_serial != whole);
	session.drop({ root / "figure.glb" });
	CHECK(run_until(session, idle) && reason("archive keys"));
	session.convert();
	CHECK(!session.busy() && status.m_convert_state == convert_state::idle);
	keys.set((root / "nowhere.txt").c_str());
	session.refresh();
	CHECK(status.m_keys == key_state::wrong_setting && reason("archive keys"));
	keys.set(nullptr);
	std::ofstream(sp::key_file(scripts)) << "invented";
	session.refresh(); // the user comes back from the explorer
	CHECK(status.m_keys == key_state::found && reason("") && status.m_convert_off.empty() && status.m_mod_state == mod_state::ready);
	session.form().m_name = " ";
	CHECK(reason("name"));

	session.form().m_name = "Figure";
	sp_converts = sp_way::slow;
	session.convert();
	CHECK(status.locked() && run_until(session, [&] { return status.m_progress.m_fraction == 0.5f; }));
	session.drop({ root / "unrigged.glb" }); // locked
	session.cancel();
	CHECK(run_until(session, idle) && status.m_convert_state == convert_state::cancelled && fs::is_empty(models) && status.m_mod == root / "figure.glb");

	sp_converts = sp_way::refused;
	session.convert();
	CHECK(run_until(session, idle) && status.m_convert_state == convert_state::failed && fs::is_empty(models));
	CHECK(status.m_convert_message.m_text == "This model cannot be converted: these bones were not recognised.");
	CHECK(status.m_details.find("Genshin") == std::string::npos && status.m_details.find("Silver Palace") != std::string::npos);

	sp_converts = sp_way::good;
	session.convert();
	CHECK(run_until(session, idle) && status.m_convert_state == convert_state::done);
	const auto place = models / "susan" / "figure";
	CHECK(status.m_done_folder == place && fs::exists(place / manifest_name) && folders_below(models) == 0);
	CHECK(status.m_convert_message.m_text == "Figure is ready.");
	CHECK(status.m_notes == std::vector<std::string>({ "Mesh Lamp is left out." })); // the statement is not repeated below it
	CHECK(status.m_models.size() == 1 && !status.m_models[0].m_update && status.m_library_message.m_text.empty() && sp_checks == 1);

	// the same name again, with a file of the old one open
	session.convert();
	CHECK(status.m_ask_replace && !session.busy());
	session.answer_replace(false);
	CHECK(!session.busy() && status.m_done_folder == place);
	session.convert();
	const HANDLE reader = CreateFileW((place / "body.blk").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
	session.answer_replace(true);
	CHECK(run_until(session, [&] { return status.m_convert_state == convert_state::blocked; }) && status.m_done_folder.empty() && folders_below(models) == 1);
	CloseHandle(reader);
	session.save_again();
	CHECK(run_until(session, idle) && status.m_convert_state == convert_state::done && folders_below(models) == 0 && status.m_models.size() == 1);
	CHECK(status.m_library_message.m_level == message_level::warning && status.m_library_message.m_text == "The files of Figure are damaged. Convert it again.");

	// a program that was ended between the two moves of a replacement
	fs::rename(place, models / "_old-abcdefgh-figure");
	c_session next(converter, scripts);
	next.choose_game(game);
	CHECK(next.status().m_models.size() == 1 && fs::exists(place / manifest_name) && folders_below(models) == 0);

	session.drop({ root / "thing.fbx" });
	CHECK(run_until(session, idle) && status.m_done_folder.empty() && status.m_convert_message.m_text.empty());

	// another program writes models: this one waits, and never puts its model over one that came meanwhile
	session.drop({ root / "figure.glb" });
	CHECK(run_until(session, idle));
	{
		std::optional<c_library_lock> writing(models);
		CHECK(static_cast<bool>(*writing));
		session.form().m_name = "Late";
		session.convert();
		CHECK(!run_until(session, idle, 40) && status.m_convert_state == convert_state::running);
		session.cancel();
		CHECK(run_until(session, idle) && status.m_convert_state == convert_state::cancelled);
		session.convert();
		CHECK(!run_until(session, idle, 40));
		sp_model(models / "susan" / "late", "12345678_ABCDEF01", std::string(40, 'a'));
		writing.reset();
		CHECK(run_until(session, idle) && status.m_convert_state == convert_state::failed);
		CHECK(status.m_convert_message.m_text.find("just made a model with this name") != std::string::npos && folders_below(models) == 0);
		fs::remove_all(models / "susan" / "late");
	}

	// only the model's own folder goes. a copy in the game stays, and is worth a word
	session.drop({ root / "figure.glb" });
	CHECK(run_until(session, idle));
	session.form().m_name = "Other";
	session.convert();
	CHECK(run_until(session, idle) && status.m_models.size() == 2 && status.m_done_folder == models / "susan" / "other");
	const auto copy = game / "Saved" / "PersistentDownloadDir" / "Paks" / "made.ucas";
	std::ofstream(copy) << "copy";
	CHECK(status.m_models[0].m_model.m_manifest.m_name == "Figure");
	{
		std::ofstream(place / "made.ucas") << "x";
		auto manifest = parse_manifest(*read_file(place / manifest_name, 65536)).value();
		manifest.m_files.push_back({ "made.ucas", 1, sha256(byte_buffer{ 'x' }) });
		std::ofstream(place / manifest_name) << manifest_text(manifest);
	}
	session.refresh();
	const HANDLE opened = CreateFileW((place / "made.ucas").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
	session.remove(0);
	CHECK(run_until(session, idle) && status.m_remove_blocked && status.m_models.size() == 2 && fs::exists(place / "body.blk"));
	CloseHandle(opened);
	session.remove_again();
	CHECK(run_until(session, idle) && !status.m_remove_blocked && !fs::exists(place) && status.m_models.size() == 1);
	CHECK(status.m_models_message.m_text == sp_copy_text && fs::exists(copy) && status.m_convert_state == convert_state::done);
	session.remove(0);
	CHECK(run_until(session, idle) && status.m_models.empty() && fs::is_empty(models) && status.m_models_message.m_text.empty());
	CHECK(status.m_done_folder.empty() && status.m_convert_state == convert_state::idle && fs::exists(copy));

	// the next start knows the folder that was chosen by hand
	c_session again(converter, scripts);
	CHECK(std::ranges::any_of(again.status().m_games, [&](const s_game& each) { return each.m_id == game_id::silver_palace && each.m_folder == game; }));
	CHECK(!fs::exists(scripts / "rt_genshin") && !fs::exists(sp::target_folder(game)));
}

// a finished mod with several sets, from an archive that is not a .zip
TEST(session_sp_finished_mod) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	const auto scripts = root / "scripts";
	fs::create_directories(scripts / "rt_sp");
	auto converter = pretended_converter(false);
	converter.m_sp = { [](const fs::path& mod, const fs::path&, std::stop_token) {
		s_inspection result;
		result.m_finished = { { mod.stem().string(), 3 << 20, "Unit, Default: body" } };
		if (fs::is_directory(mod)) {
			result.m_mods = { mod / "Dress.utoc", mod / "Hair.utoc" };
			result.m_finished = { { "Dress", 3 << 20, "Unit, Default: body" }, { "Hair", 1 << 10, {} } };
		} else {
			result.m_name = mod.stem().string();
			result.m_parts.push_back({ "c_body01" });
		}
		return result;
	}, convert_sp_model, [](const fs::path&, const fs::path& models, std::stop_token) -> s_unpacked {
		const auto folder = models / "_zip-made0000" / "mod";
		fs::create_directories(folder);
		for (const auto* name : { "Dress.utoc", "Hair.utoc" })
			std::ofstream(folder / name) << "set";
		return { unpack_status::done, folder, std::make_shared<int>() };
	}, nullptr, {}, check_sp_models };
	c_session session(converter, root / "outside");
	const auto& status = session.status();
	const auto idle = [&] { return !session.busy(); };
	session.choose_game(invented_sp_game(root));
	session.drop({ scripts });
	for (const auto* name : { "mod.7z", "mod.RAR", "mod.zip" }) {
		std::ofstream(root / name) << "archive";
		session.drop({ root / name });
		CHECK(run_until(session, idle) && status.m_mod_state == mod_state::several);
		CHECK((status.m_mods == std::vector<std::string>{ "Dress, 3 MB, replaces Unit, Default: body", "Hair, < 1 MB" }));
		session.update();
		CHECK(status.m_convert_off == sp::finished_text);
		session.choose_mod(1);
		CHECK(run_until(session, idle) && status.m_mod_state == mod_state::ready && status.m_mod_folder.filename() == "Hair.utoc" && status.m_mods.size() == 2);
		session.update();
		CHECK(status.m_convert_off == sp::finished_text);
	}
	session.convert();
	CHECK(!session.busy() && status.m_convert_state == convert_state::idle);
	std::ofstream(root / "Dress.utoc") << "set";
	session.drop({ root / "Dress.utoc" });
	CHECK(run_until(session, idle) && status.m_mod_state == mod_state::ready && status.m_mods.empty());
}

namespace {
	struct s_install_probe {
		fs::path m_game, m_installed, m_input, m_foreign;
		std::thread::id m_ui = std::this_thread::get_id();
		std::atomic<bool> m_hold = false, m_entered = false, m_wrong_thread = false;
		sp::presence m_presence = sp::presence::linked;
		sp::fit m_fit = sp::fit::matches;
		int m_checks = 0;
		bool m_erase = false, m_damaged = false, m_stopped = false;
		std::vector<sp::install_action> m_changes;
	};

	s_install_probe* probe;

	sp::s_install_result manage_sp(sp::install_action kind, const fs::path& scripts, const s_game& game, const fs::path& folder, std::stop_token cancel) {
		if (std::this_thread::get_id() == probe->m_ui)
			probe->m_wrong_thread = true;
		if (game.m_id != game_id::silver_palace || game.m_folder != probe->m_game)
			return { false, "Wrong game." };
		const auto models = models_folder(scripts, game_id::silver_palace);
		if (kind == sp::install_action::status) {
			++probe->m_checks;
			probe->m_entered = true;
			for (int i = 0; i < 1000 && probe->m_hold && !cancel.stop_requested(); ++i)
				std::this_thread::sleep_for(std::chrono::milliseconds(2));
			sp::s_install_result result{ true };
			for (const auto& model : list_models(models)) {
				sp::s_install_row row;
				row.m_folder = model.m_folder;
				row.m_target = sp::target_folder(game.m_folder) / (model.m_folder.filename().string() + ".pak");
				row.m_can_remove = row.m_folder == probe->m_installed;
				row.m_can_replace = !row.m_can_remove && !probe->m_damaged;
				row.m_switch = !row.m_can_remove && !probe->m_installed.empty();
				row.m_can_install = !row.m_can_remove && !row.m_switch;
				row.m_presence = row.m_can_remove ? probe->m_presence : sp::presence::absent;
				row.m_fit = probe->m_fit;
				result.m_rows.insert(result.m_rows.begin(), row); // deliberately not in library order
			}
			return result;
		}
		probe->m_changes.push_back(kind);
		if (kind == sp::install_action::erase) {
			if (!probe->m_erase || folder != probe->m_installed)
				return { false, "Still installed." };
			const c_library_lock writer(models);
			if (!writer || remove_model(models, folder, usual_patience, game_id::silver_palace) != store_result::done)
				return { false, "Could not delete." };
		}
		if (kind == sp::install_action::install || kind == sp::install_action::switch_model)
			probe->m_installed = folder;
		else
			probe->m_installed.clear();
		return { true, "Done." };
	}

	s_inspection inspect_set(const fs::path& mod, const fs::path&, std::stop_token) {
		s_inspection result;
		if (fs::is_directory(mod)) {
			result.m_mods = { mod / "Dress.utoc", mod / "Hair.utoc" };
			result.m_finished = { { "Dress", 1, {} }, { "Hair", 1, {} } };
		} else {
			result.m_name = mod.stem().string();
			result.m_finished = { { result.m_name, 1, {} } };
		}
		return result;
	}

	s_convert_result import_set(const s_convert_request& request, const progress_callback&, std::stop_token) {
		probe->m_input = request.m_mod;
		if (request.m_mod.stem() == "Broken") {
			probe->m_foreign = request.m_output / "unrelated.pak";
			std::ofstream(probe->m_foreign) << "keep";
			return { convert_status::failed };
		}
		sp_model(request.m_output, request.m_game_version, sp::build_fingerprint(request.m_game_version));
		auto manifest = parse_manifest(*read_file(request.m_output / manifest_name, 65536)).value();
		manifest.m_character_id = "finished";
		manifest.m_name = request.m_name;
		std::ofstream(request.m_output / manifest_name) << manifest_text(manifest);
		return { convert_status::done };
	}
}

TEST(session_sp_install_actions) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	s_install_probe state;
	probe = &state;
	state.m_game = invented_sp_game(root);
	const auto scripts = root / "scripts";
	const auto models = models_folder(scripts, game_id::silver_palace);
	const std::string version = "12345678_ABCDEF01";
	const auto first = models / "unit" / "alpha", second = models / "unit" / "beta";
	sp_model(first, version, sp::build_fingerprint(version), "Alpha");
	sp_model(second, version, sp::build_fingerprint(version), "Beta");
	auto converter = pretended_converter(false);
	converter.m_sp = { inspect_sp_model, convert_sp_model, nullptr, nullptr, {}, nullptr, manage_sp };
	c_session session(converter, root);
	const auto& status = session.status();
	const auto idle = [&] { return !session.busy(); };
	session.choose_game(state.m_game);
	state.m_hold = true;
	session.choose_scripts(scripts);
	CHECK(status.m_refreshing_models && run_until(session, [&] { return state.m_entered.load(); }));
	const int selected = status.m_game;
	const int other = s_session_test::add_game(session, read_game(invented_game(root)).value());
	session.select_game(other);
	state.m_hold = false;
	CHECK(run_until(session, idle) && status.m_game == other && status.m_models.empty() && !status.m_refreshing_models);
	session.uninstall_all();
	session.select_game(selected);
	CHECK(run_until(session, idle) && status.m_models.size() == 2 && state.m_checks == 2 && state.m_changes.empty());
	if (status.m_models.size() != 2)
		return;
	CHECK(status.m_models[0].m_install.m_folder == first && status.m_models[1].m_install.m_folder == second);
	session.install(-1);
	session.install(2);
	session.install(0, true);
	CHECK(!session.busy() && state.m_changes.empty());
	CHECK(status.m_models.at(0).m_install.m_can_install);
	CHECK(status.m_models.at(0).m_install.m_can_replace && presence_text(status.m_models.at(0).m_install).empty());
	CHECK(fit_text(status.m_models.at(0).m_install) == "Up to date");
	session.install(0);
	CHECK(!session.busy());
	CHECK(run_until(session, idle) && state.m_changes.empty());
	state.m_installed = first;
	session.refresh_models();
	CHECK(run_until(session, idle));
	CHECK(presence_text(status.m_models.at(0).m_install) == "Linked in the game folder");
	CHECK(status.m_models.at(0).m_install.m_target == sp::target_folder(state.m_game) / "alpha.pak");
	session.install(1);
	CHECK(!session.busy() && state.m_installed == first);
	CHECK(status.m_models.at(1).m_install.m_switch);
	session.install(1, true);
	CHECK(!session.busy());
	CHECK(run_until(session, idle) && state.m_changes.empty());

	// A different installation than the one confirmed, then a different model in the same folder.
	state.m_presence = sp::presence::copied;
	state.m_installed = second;
	session.uninstall_all();
	CHECK(status.m_managing);
	CHECK(run_until(session, idle) && !status.m_managing && state.m_changes.empty() && state.m_installed == second);
	CHECK(status.m_models_message.m_level == message_level::error && presence_text(status.m_models.at(1).m_install) == "Copied to the game folder");
	auto changed = parse_manifest(*read_file(second / manifest_name, 65536)).value();
	changed.m_outfit = "Different";
	std::ofstream(second / manifest_name) << manifest_text(changed);
	session.uninstall(1);
	CHECK(run_until(session, idle) && state.m_changes.empty() && state.m_installed == second);
	CHECK(status.m_models_message.m_level == message_level::error && status.m_models.at(1).m_model.m_manifest.m_outfit == "Different");
	state.m_fit = sp::fit::changed;
	session.refresh_models();
	CHECK(run_until(session, idle) && status.m_models.at(1).m_update && status.m_models_message.m_text.empty());
	CHECK(status.m_models.at(1).m_install.m_can_remove && fit_text(status.m_models.at(1).m_install) == "Convert again");
	session.install(0, true);
	CHECK(!session.busy());
	session.uninstall(1);
	CHECK(run_until(session, idle) && state.m_installed.empty() && fs::exists(second));
	state.m_fit = sp::fit::matches;
	state.m_installed = first;
	session.refresh_models();
	CHECK(run_until(session, idle));
	session.uninstall_all();
	CHECK(run_until(session, idle) && state.m_installed.empty() && fs::exists(first));
	state.m_installed = first;
	session.refresh_models();
	CHECK(run_until(session, idle));
	session.remove(0);
	CHECK(run_until(session, idle) && status.m_models_message.m_text == "Still installed." && fs::exists(first / manifest_name));
	state.m_erase = true;
	session.remove(0);
	CHECK(run_until(session, idle) && status.m_models.size() == 1 && !fs::exists(first) && fs::exists(second));
	using op = sp::install_action;
	CHECK((state.m_changes == std::vector{ op::remove, op::remove_all, op::erase, op::erase }));
	CHECK(!state.m_wrong_thread);
	session.cancel_for_close();
	session.install(0);
	CHECK(!session.busy());
}

TEST(session_sp_make_preview) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	s_install_probe state;
	probe = &state;
	state.m_game = invented_sp_game(root);
	const auto scripts = root / "scripts";
	const auto folder = models_folder(scripts, game_id::silver_palace) / "unit" / "sample";
	const std::string version = "12345678_ABCDEF01";
	sp_model(folder, version, sp::build_fingerprint(version));
	auto converter = pretended_converter(false);
	CHECK(!converter.m_sp.m_make_preview);
	converter.m_sp.m_manage = manage_sp;
	converter.m_sp.m_make_preview = [](const fs::path& source, const s_game& game, const fs::path& model, std::stop_token cancel) -> s_convert_result {
		if (std::this_thread::get_id() == probe->m_ui)
			probe->m_wrong_thread = true;
		if (game.m_folder != probe->m_game || game.m_id != game_id::silver_palace || model != models_folder(source, game_id::silver_palace) / "unit" / "sample")
			return { convert_status::failed };
		probe->m_input = model;
		if (probe->m_hold) {
			probe->m_entered = true;
			for (int i = 0; i < 1000 && !cancel.stop_requested(); ++i)
				std::this_thread::sleep_for(std::chrono::milliseconds(2));
			probe->m_stopped = cancel.stop_requested();
			return { convert_status::cancelled };
		}
		if (probe->m_damaged)
			return { convert_status::failed, { { problem_kind::file_damaged, {}, 0, {}, true, "Cannot read this model." } } };
		auto manifest = parse_manifest(read_file(model / manifest_name, 65536).value()).value();
		manifest.m_files.push_back({ std::string(saved_preview_name), 1, sha256(byte_buffer{ 'p' }) });
		std::ofstream(model / saved_preview_name) << 'p';
		std::ofstream(model / manifest_name) << manifest_text(manifest);
		return { convert_status::done };
	};
	c_session session(converter, root);
	const auto& status = session.status();
	const auto idle = [&] { return !session.busy(); };
	session.choose_game(state.m_game);
	session.choose_scripts(scripts);
	CHECK(run_until(session, idle) && status.m_models.size() == 1);
	if (status.m_models.size() != 1)
		return;
	const auto initial = status.m_models.front().m_model;
	CHECK(initial.m_bytes == 1 && status.m_models.front().m_install.m_can_replace);
	session.make_preview(-1);
	session.make_preview(1);
	s_session_test::block_save(session, true);
	session.make_preview(0);
	s_session_test::block_save(session, false);
	CHECK(!session.busy() && state.m_input.empty());

	sp_model(folder, version, sp::build_fingerprint(version), "Replacement");
	session.make_preview(0);
	CHECK(run_until(session, idle) && state.m_input.empty() && status.m_models_message.m_level == message_level::error);
	CHECK(status.m_models.at(0).m_model.m_manifest.m_name == initial.m_manifest.m_name);
	sp_model(folder, version, sp::build_fingerprint(version));
	const int other = s_session_test::add_game(session, read_game(invented_game(root)).value());
	session.make_preview(0);
	CHECK(status.m_managing && session.busy());
	session.select_game(other);
	session.make_preview(0);
	CHECK(run_until(session, idle) && !status.m_managing && status.m_game != other && !state.m_wrong_thread);
	CHECK(state.m_input == folder && state.m_checks == 2 && state.m_changes.empty());
	const auto& saved = status.m_models.at(0).m_model;
	CHECK(saved.m_bytes == 2 && saved.m_manifest.m_files.back().m_name == saved_preview_name);
	const auto revision = manifest_text(saved.m_manifest);
	CHECK(revision != manifest_text(initial.m_manifest) && status.m_models.at(0).m_install.m_can_replace);

	state.m_damaged = true;
	session.make_preview(0);
	CHECK(run_until(session, idle) && !status.m_managing && status.m_models_message.m_level == message_level::error);
	CHECK(status.m_models_message.m_text == "Cannot read this model." && state.m_checks == 2);
	CHECK(manifest_text(status.m_models.at(0).m_model.m_manifest) == revision && read_file(folder / saved_preview_name, 1) == "p");
	state.m_entered = false;
	state.m_hold = true;
	session.make_preview(0);
	CHECK(run_until(session, [&] { return state.m_entered.load() || !session.busy(); }) && status.m_managing);
	session.cancel_for_close();
	CHECK(run_until(session, idle) && state.m_stopped && !status.m_managing && !status.m_refreshing_models);
	session.make_preview(0);
	CHECK(!session.busy() && state.m_checks == 2 && state.m_changes.empty());
}

namespace rt_meshtool::sp_fixture {
	byte_buffer cooked_mesh(std::string_view path);
}

TEST(session_sp_import_outfits) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	const auto game = invented_sp_game(root), scripts = root / "scripts", mod = root / "mod";
	fs::create_directories(scripts / "rt_sp");
	fs::create_directory(mod);
	std::vector<s_cooked_package> packages;
	for (const std::string outfit : { "Default", "Another" }) {
		const auto mesh = "/Game/ArtRes/CharRes/Hero/Unit/" + outfit + "/Role/Meshes/Combat/SK_Unit" + outfit + "_C_Body01";
		packages.push_back({ mesh, sp_fixture::cooked_mesh(mesh), {} });
	}
	const auto pack = sp::make_container("Unit_P", packages);
	const std::pair<const char*, byte_view> files[] = {
		{ "Unit_P.utoc", pack.m_toc }, { "Unit_P.ucas", pack.m_data }, { "Unit_P.pak", pack.m_pak }
	};
	for (const auto& [name, bytes] : files)
		std::ofstream(mod / name, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));

	s_converter converter;
	converter.m_sp = { sp::inspect, sp::convert, nullptr, sp::open_preview, {}, nullptr, nullptr, sp::import_finished };
	c_session session(converter, root);
	const auto& status = session.status();
	const auto idle = [&] { return !session.busy(); };
	session.choose_game(game);
	session.choose_scripts(scripts);
	session.drop({ mod / "Unit_P.utoc" });
	CHECK(run_until(session, idle) && status.m_mod_state == mod_state::ready && status.m_convert_off.empty());
	const auto& found = status.m_inspection;
	CHECK(found.m_finished.size() == 1 && found.m_variants.size() == 1);
	auto& options = session.form().m_options;
	CHECK(options == std::vector<int>{ 0 });
	if (found.m_variants.size() != 1 || options.size() != 1)
		return;
	CHECK((found.m_variants.front().m_options == std::vector<std::string>{ "Default", "Another" }));
	options.front() = 1;
	const auto preview = converter.m_sp.m_open_preview(status.m_mod_folder, game);
	s_preview report;
	CHECK(preview->figure(std::vector<uint32_t>(options.begin(), options.end()), {}, report));

	session.convert();
	CHECK(run_until(session, idle) && status.m_convert_state == convert_state::done);
	CHECK(options == std::vector<int>{ 1 });
	CHECK(status.m_models.size() == 1 && status.m_models.front().m_model.m_manifest.m_finished);
	CHECK(!status.m_done_folder.empty());
	if (status.m_done_folder.empty())
		return;
	for (const auto& [name, bytes] : files) {
		const std::string original(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		CHECK(read_file(mod / name, bytes.size()) == original);
		CHECK(read_file(status.m_done_folder / name, bytes.size()) == original);
	}
}

TEST(session_sp_close_during_import_verification) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	s_install_probe state;
	probe = &state;
	state.m_game = invented_sp_game(root);
	state.m_fit = sp::fit::finished;
	const auto scripts = root / "scripts", sets = root / "sets";
	fs::create_directories(scripts / "rt_sp");
	fs::create_directory(sets);
	for (const auto* name : { "Dress.utoc", "Hair.utoc" })
		std::ofstream(sets / name) << "set";

	static std::atomic<bool> verifying, release;
	verifying = false;
	release = false;
	s_converter converter;
	converter.m_sp = { inspect_set, convert_sp_model, nullptr, nullptr, {}, nullptr, manage_sp, import_set };
	converter.m_sp.m_library = [](const s_library_request&, const progress_callback&, std::stop_token cancel) {
		verifying = true;
		for (int i = 0; i < 2000 && !release && !cancel.stop_requested(); ++i)
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		probe->m_stopped = cancel.stop_requested();
		return s_library_result{ probe->m_stopped ? convert_status::cancelled : convert_status::done };
	};
	c_session session(converter, root);
	const auto& status = session.status();
	const auto idle = [&] { return !session.busy(); };
	session.choose_game(state.m_game);
	session.choose_scripts(scripts);
	session.drop({ sets });
	CHECK(run_until(session, idle) && status.m_mod_state == mod_state::several);
	session.choose_mod(1);
	CHECK(run_until(session, idle) && status.m_convert_off.empty());
	CHECK(session.form().m_mod == 1 && session.form().m_name == "Hair");
	const auto serial = status.m_mod_serial;
	session.convert();
	CHECK(run_until(session, [&] { return verifying.load() || idle(); }) && verifying && session.busy());
	CHECK(status.m_convert_state == convert_state::done && !status.locked() && !status.m_managing);
	session.choose_mod(0);
	CHECK(session.form().m_mod == 1 && session.form().m_name == "Hair");
	CHECK(status.m_mod_serial == serial && status.m_mod_folder == sets / "Hair.utoc");
	session.cancel_for_close();
	release = true;
	CHECK(run_until(session, idle) && state.m_stopped);
	CHECK(status.m_convert_state == convert_state::done && fs::exists(status.m_done_folder / manifest_name));
}

TEST(session_sp_import_and_replace) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	const c_no_key_variable keys;
	s_install_probe state;
	probe = &state;
	state.m_game = invented_sp_game(root);
	state.m_fit = sp::fit::finished;
	const auto scripts = root / "scripts", sets = root / "sets";
	const auto models = models_folder(scripts, game_id::silver_palace);
	fs::create_directories(scripts / "rt_sp");
	fs::create_directory(sets);
	for (const auto* name : { "Dress.utoc", "Hair.utoc" })
		std::ofstream(sets / name) << "set";
	s_converter converter;
	converter.m_sp = { inspect_set, convert_sp_model, nullptr, nullptr, {}, nullptr, manage_sp, import_set };
	c_session session(converter, root);
	const auto& status = session.status();
	const auto idle = [&] { return !session.busy(); };
	session.choose_game(state.m_game);
	session.choose_scripts(scripts);
	session.drop({ sets });
	CHECK(run_until(session, idle) && status.m_mod_state == mod_state::several && !status.m_convert_off.empty());
	session.convert();
	CHECK(!session.busy() && state.m_input.empty());
	session.choose_mod(1);
	CHECK(run_until(session, idle) && status.m_convert_off.empty() && status.m_keys == key_state::missing);
	session.convert();
	const auto place = models / "finished" / "hair";
	CHECK(run_until(session, idle) && state.m_input == sets / "Hair.utoc" && status.m_done_folder == place);
	CHECK(status.m_models.size() == 1 && status.m_models.front().m_has_source && state.m_changes.empty());
	const auto serial = status.m_mod_serial;
	session.convert_again(0);
	CHECK(session.busy() && run_until(session, idle) && status.m_mod_serial != serial);
	CHECK(status.m_mod_state == mod_state::ready && status.m_mod_folder == sets / "Hair.utoc" && session.form().m_name == "Hair");
	if (!fs::exists(place / manifest_name))
		return;
	std::ofstream(place / "body.blk") << 'y';
	auto original = parse_manifest(*read_file(place / manifest_name, 65536)).value();
	original.m_files.front().m_sha256 = sha256(byte_buffer{ 'y' });
	std::ofstream(place / manifest_name) << manifest_text(original);
	const auto unchanged = [&] { return read_file(place / "body.blk", 1) == "y" && folders_below(models) == 0; };
	// Only the installer detects this damage: the file is still present, unlinked and the expected size.
	CHECK(status.m_models.at(0).m_install.m_can_replace);
	session.convert();
	CHECK(status.m_ask_replace);
	state.m_damaged = true;
	session.answer_replace(true);
	CHECK(run_until(session, idle) && status.m_convert_state == convert_state::failed && unchanged());
	CHECK(status.m_models.at(0).m_install.m_presence == sp::presence::absent && !status.m_models.at(0).m_install.m_can_replace);
	state.m_damaged = false;
	// Another process installs between confirmation and saving. Cached status is not enough.
	session.convert();
	CHECK(status.m_ask_replace);
	state.m_installed = place;
	state.m_presence = sp::presence::copied;
	session.answer_replace(true);
	CHECK(run_until(session, idle) && status.m_convert_state == convert_state::failed && unchanged());
	CHECK(status.m_convert_message.m_text.find("Remove") != std::string::npos);
	state.m_installed.clear();
	session.convert();
	const HANDLE reader = CreateFileW((place / "body.blk").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
	session.answer_replace(true);
	CHECK(run_until(session, idle) && status.m_convert_state == convert_state::blocked);
	CloseHandle(reader);
	state.m_installed = place;
	session.save_again();
	CHECK(run_until(session, idle) && status.m_convert_state == convert_state::failed && unchanged());
	state.m_installed.clear();
	fs::create_hard_link(place / "body.blk", root / "other-link");
	session.convert();
	session.answer_replace(true);
	CHECK(run_until(session, idle) && status.m_convert_state == convert_state::failed && unchanged());
	session.drop({ sets / "Dress.utoc" });
	CHECK(run_until(session, idle) && status.m_convert_off.empty());
	session.convert();
	CHECK(run_until(session, idle) && state.m_input == sets / "Dress.utoc" && status.m_done_folder == models / "finished" / "dress");
	CHECK(status.m_models.size() == 2 && state.m_changes.empty());

	std::ofstream(sets / "Broken.utoc") << "set";
	session.drop({ sets / "Broken.utoc" });
	CHECK(run_until(session, idle) && status.m_convert_off.empty());
	session.convert();
	CHECK(run_until(session, idle) && status.m_convert_state == convert_state::failed);
	CHECK(state.m_foreign.parent_path().parent_path() == models && read_file(state.m_foreign, 4) == "keep");
}

// as sp_package_installed, but the way the window goes
TEST(session_sp_installed) {
	const auto installed = path_from_environment("RT_MESHTOOL_SP_GAME"), vectors = path_from_environment("RT_MESHTOOL_SP_PACKS");
	const auto root = fs::absolute(work);
	if (!installed || !vectors || !isolated_scripts(root))
		return;
	fs::create_directories(root / "rt_sp");
	auto converter = pretended_converter(false);
	converter.m_sp = { sp::inspect, sp::convert, unpack_zip, sp::open_preview, {}, sp::package_library };
	c_session session(converter, root);
	const auto& status = session.status();
	const auto idle = [&] { return !session.busy(); };
	session.choose_game(*installed);
	session.drop({ *vectors / "figure.glb" });
	CHECK(run_until(session, idle) && status.m_mod_state == mod_state::ready);
	session.update();
	CHECK(status.m_inspection.m_convertible && status.m_convert_off.empty());
	session.convert();
	for (int i = 0; i < 12 && !run_until(session, idle); ++i) {}
	CHECK(status.m_convert_state == convert_state::done && status.m_library_message.m_text.empty());
	if (status.m_convert_state != convert_state::done) {
		std::printf("  %s %s\n", status.m_convert_off.c_str(), status.m_convert_message.m_text.c_str());
		return;
	}
	CHECK(status.m_models.size() == 1 && !status.m_models[0].m_model.m_damaged && !status.m_models[0].m_update && status.m_done_folder == status.m_models[0].m_model.m_folder);
	for (const auto& note : status.m_notes)
		CHECK(note.find("not proven") == std::string::npos);
}

TEST(session_sp_texts) {
	CHECK(sp_unproven_text == "The game does not load added models yet.");
	CHECK(presence_text({}).empty());
	using enum folder_state;
	for (const auto state : { empty, good, wrong, gone, no_access, network })
		CHECK(!scripts_message(state, game_id::silver_palace).m_text.empty() && scripts_message(state, game_id::silver_palace).m_text.find("rt_genshin") == std::string::npos);
	CHECK(scripts_message(good, game_id::genshin).m_text == scripts_message(good).m_text);
	CHECK(keys_message(key_state::found).m_text.empty() && keys_message(key_state::missing).m_text.find("archive_keys.txt") != std::string::npos);
	CHECK(preview_only_text({}).find("single rigged .glb") != std::string::npos);
	CHECK(convert_message({ problem_kind::disk_full, "70 MB", 0, {}, true, "Full." }, "D:", game_id::silver_palace).m_text == "Not enough space on D: 70 MB are needed.");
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
	CHECK(!fs::exists(models_folder(overlap, game_id::silver_palace)));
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
	converter.m_sp = { sp::inspect, sp::convert, unpack_zip, sp::open_preview, {}, sp::package_library };
	c_session session(converter, root);
	session.choose_game(game);
	session.open_mod(mesh);
	CHECK(run_until(session, [&] { return !session.busy(); }));
	const auto& status = session.status();
	CHECK(status.m_scripts.m_state == folder_state::good);
	CHECK(status.m_mod_state == mod_state::ready && status.m_mod_folder == mesh && !status.m_inspection.m_parts.empty());
	CHECK(converter.for_game(game_id::silver_palace).m_open_preview == sp::open_preview);
	session.convert();
	CHECK(!session.busy() && status.m_convert_state == convert_state::idle);
	CHECK(status.m_convert_off.find("must be rigged") != std::string::npos); // the real reason, found in the words of the inspection
}

namespace {
	s_inspection wardrobe_inspection(const fs::path& mod, const fs::path&, std::stop_token) {
		s_inspection result;
		result.m_name = "Collection";
		const bool shenhe = mod.filename() == "shenhe";
		result.m_character_id = shenhe ? "shenhe" : "anastasya";
		result.m_character = shenhe ? "Shenhe" : "Anastasya";
		result.m_outfit_id = "default";
		result.m_outfit = "Default";
		if (mod.filename() == "single") {
			result.m_variants = { { "Jacket", { "On", "Off" } }, { "Hair", { "Long", "Short" } } };
			return result;
		}
		result.m_variants = {
			{ "Wardrobe", { "Everyday: Custom", "Everyday: Frostveil", "Everyday: Sapphire", "Everyday: Aurora",
				"Swim: Frostveil", "Swim: Sapphire", "Honor: Custom", "Honor: Frostveil", "Honor: Sapphire", "Honor: Aurora" } },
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
		return result;
	}

	// only read these after update has joined the worker
	std::vector<s_convert_request> conversions;
	std::vector<s_library_request> rebuilds;

	s_convert_result wardrobe_convert(const s_convert_request& request, const progress_callback&, std::stop_token cancel) {
		conversions.push_back(request);
		const auto info = wardrobe_inspection(request.m_mod, request.m_game, cancel);
		s_manifest model;
		model.m_app = "0.2.0";
		model.m_name = request.m_name;
		model.m_version = request.m_game_version;
		model.m_edition = request.m_edition;
		model.m_index_sha256 = std::string(64, 'b');
		model.m_character_id = info.m_character_id;
		model.m_character = info.m_character;
		model.m_outfit_id = info.m_outfit_id;
		model.m_outfit = info.m_outfit;
		model.m_prefab_hashes = { 0xaaaa };
		for (size_t i = 0; i < info.m_variants.size(); ++i) {
			const auto& row = info.m_variants[i];
			if (row.applies_to(request.m_options.at(0)))
				model.m_variants.emplace_back(row.m_name, row.m_options.at(request.m_options.at(i)));
		}
		byte_buffer block;
		for (const auto option : request.m_options)
			block.push_back(static_cast<uint8_t>(option));
		model.m_files = { { "model.blk", block.size(), sha256(block) } };
		model.m_bundles = { { 11, "mesh", 0, block.size(), 1, 70, 900, 80, {} } };
		std::ofstream(request.m_output / model_name, std::ios::binary).write(reinterpret_cast<const char*>(block.data()), static_cast<std::streamsize>(block.size()));
		std::ofstream(request.m_output / manifest_name, std::ios::binary) << manifest_text(model);
		return { convert_status::done, { { problem_kind::not_supported, {}, 0, {}, false, "Synthetic warning." } } };
	}

	s_library_result wardrobe_library(const s_library_request& request, const progress_callback&, std::stop_token) {
		rebuilds.push_back(request);
		s_library_result result;
		result.m_status = convert_status::done;
		result.m_changed = true;
		result.m_bytes = request.m_reviewed_bytes.value_or(library_host_bytes + 11);
		result.m_file = "aaaaaaaa.blk";
		result.m_sha256 = std::string(64, 'a');
		return result;
	}

	s_converter wardrobe_converter(const fs::path& root) {
		conversions.clear();
		rebuilds.clear();
		fs::create_directories(root / "scripts" / "rt_genshin");
		fs::create_directories(root / "mod");
		invented_game(root);
		return { wardrobe_inspection, wardrobe_convert, nullptr, nullptr, { "7.3.0" }, wardrobe_library };
	}

	bool wardrobe_idle(c_session& session) {
		const bool idle = run_until(session, [&] { return !session.busy(); });
		CHECK(idle);
		return idle;
	}

	bool open_wardrobe(c_session& session, const fs::path& root, const char* mod = "mod") {
		session.choose_game(root / "game");
		session.open_mod(root / mod);
		if (!wardrobe_idle(session))
			return false;
		const auto& status = session.status();
		CHECK(status.m_scripts.m_path == root / "scripts" && status.m_scripts.m_state == folder_state::good);
		CHECK(status.m_mod_state == mod_state::ready && status.m_wardrobe_available && status.m_convert_off.empty());
		return status.m_wardrobe_available;
	}

	const std::vector<int> day{ 0, 2, 1, 3, 0, 0, 1, 0, 1, 7, 1 };
	const std::vector<int> swim{ 5, 0, 0, 0, 1, 0, 2, 1, 0, 4, 0 };

	bool same_options(const std::vector<uint32_t>& chosen, const std::vector<int>& expected) {
		return std::ranges::equal(chosen, expected, std::cmp_equal<uint32_t, int>);
	}

	void save_preset(c_session& session, const char* name, const std::vector<int>& options) {
		session.form().m_options = options;
		session.form().m_preset_name = name;
		session.wardrobe_action(action::preset_save);
	}
}

TEST(session_wardrobe_presets) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	c_session session(wardrobe_converter(root), root / "scripts");
	if (!open_wardrobe(session, root))
		return;
	auto& form = session.form();
	auto& plan = form.m_wardrobe;
	auto& presets = plan.m_presets;
	const auto& status = session.status();
	CHECK(plan.m_character_id == "anastasya" && plan.m_outfit_id == "default" && presets.empty());
	save_preset(session, "  City  ", day);
	save_preset(session, "city", swim);
	auto other = day;
	other[1] = 4;
	save_preset(session, "Evening", other);
	CHECK(presets.size() == 3);
	if (presets.size() != 3)
		return;
	CHECK(presets[0].m_name == "City" && presets[0].m_contexts == std::vector<std::string>{ "everyday" } && presets[0].m_selected);
	CHECK(presets[1].m_contexts == std::vector<std::string>{ "swimming" } && presets[2].m_contexts == std::vector<std::string>{ "everyday" });
	CHECK(presets[0].m_id == "city" && presets[1].m_id == "city_2" && presets[1].m_name == "city");
	CHECK(same_options(presets[0].m_options, day) && same_options(presets[1].m_options, swim));

	const auto before = plan;
	save_preset(session, "CITY", other);
	CHECK(status.m_convert_state == convert_state::failed && plan == before);
	session.wardrobe_action(action::preset_preview, 2);
	form.m_preset_name = "cItY";
	session.wardrobe_action(action::preset_update, 2);
	CHECK(status.m_convert_state == convert_state::failed && plan == before);
	session.wardrobe_action(action::preset_preview, 1);
	form.m_options.at(0) = -1;
	session.wardrobe_action(action::preset_update, 1);
	CHECK(status.m_convert_state == convert_state::failed && plan == before);
	session.wardrobe_action(action::preset_remove, -1);
	session.wardrobe_action(action::preset_preview, 3);
	CHECK(plan == before && form.m_options.at(0) == -1);
	if (plan != before)
		return;

	auto ceremony = day;
	ceremony[0] = 6;
	save_preset(session, "Formal", ceremony);
	CHECK(presets.size() == 4 && presets[3].m_contexts == std::vector<std::string>{ "honor" });
	session.wardrobe_action(action::preset_remove, 3);
	CHECK(plan == before);
	if (plan != before)
		return;

	CHECK(set_preset_context(plan, 0, "combat", true));
	CHECK(set_preset_context(plan, 0, "honor", true));
	plan.m_defaults = { { "everyday", "city" }, { "combat", "city" }, { "honor", "city" }, { "swimming", "city_2" } };
	auto expected_defaults = plan.m_defaults;
	expected_defaults.erase("everyday");
	CHECK(set_preset_context(plan, 0, "everyday", false));
	CHECK(plan.m_defaults == expected_defaults);
	CHECK(presets[0].m_contexts.size() == 2 && presets[0].has_context("combat") && presets[0].has_context("honor"));
	CHECK(same_options(presets[0].m_options, day));
	const auto assigned = plan;
	session.wardrobe_action(action::preset_preview, 0);
	CHECK(plan == assigned && form.m_options == day && form.m_preset_name == "City");
	form.m_preset_name = "Ceremony";
	session.wardrobe_action(action::preset_update, 0);
	auto renamed = assigned;
	renamed.m_presets[0].m_name = "Ceremony";
	CHECK(plan == renamed);
	form.m_options = ceremony;
	session.wardrobe_action(action::preset_update, 0);
	renamed.m_presets[0].m_options[0] = 6;
	CHECK(plan == renamed);
	if (plan != renamed)
		return;
	presets[2].m_selected = false;
	const auto saved = plan;
	session.wardrobe_action(action::wardrobe_save);
	CHECK(status.m_convert_message.m_level == message_level::good && !session.busy());
	session.wardrobe_action(action::preset_remove, 0);
	CHECK(presets.size() == 2 && presets[0].m_name == "city" && !plan.m_defaults.contains("honor") && !plan.m_defaults.contains("combat"));
	expected_defaults.erase("combat");
	expected_defaults.erase("honor");
	CHECK(plan.m_defaults == expected_defaults);
	const auto dirty = plan;
	const auto serial = status.m_mod_serial;
	session.open_mod(root / "mod");
	CHECK(!session.busy() && status.m_mod_serial == serial && status.m_draft_dirty && plan == dirty);
	CHECK(status.m_convert_message.m_level == message_level::warning);
	session.wardrobe_action(action::wardrobe_discard_draft);
	CHECK(!status.m_draft_dirty && plan == saved);
	session.open_mod(root / "mod");
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_mod_serial != serial);
	CHECK(plan == saved && conversions.empty() && rebuilds.empty() && status.m_models.empty());
	session.wardrobe_action(action::preset_preview, 0);
	CHECK(form.m_options == ceremony && form.m_preset_name == "Ceremony" && plan == saved);
	session.wardrobe_action(action::preset_preview, 1);
	CHECK(form.m_options == swim && form.m_preset_name == "city");
}

TEST(session_wardrobe_combat_tab) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	c_session session(wardrobe_converter(root), root / "scripts");
	if (!open_wardrobe(session, root))
		return;
	auto& form = session.form();
	auto& plan = form.m_wardrobe;
	const auto& presets = plan.m_presets;
	CHECK(form.m_wardrobe_state == 0);
	save_preset(session, "City", day);
	form.m_wardrobe_state = 1;
	auto outfit = day;
	outfit[0] = 3;
	save_preset(session, "City", outfit);
	outfit[0] = 4;
	save_preset(session, "Beach", outfit);
	outfit[0] = 6;
	save_preset(session, "Formal", outfit);
	CHECK(presets.size() == 4);
	if (presets.size() != 4)
		return;
	CHECK(presets[0].m_id == "city" && presets[0].m_contexts == std::vector<std::string>{ "everyday" });
	CHECK(presets[1].m_id == "city_2" && presets[1].m_contexts == std::vector<std::string>{ "combat" });
	CHECK(presets[2].m_contexts == std::vector<std::string>{ "swimming" });
	CHECK(presets[3].m_contexts == std::vector<std::string>{ "honor" });
	plan.m_defaults = { { "everyday", "city" }, { "combat", "city_2" } };
	auto expected = plan;
	form.m_options = day;
	form.m_preset_name = "Street";
	session.wardrobe_action(action::preset_update, 0);
	expected.m_presets[0].m_name = "Street";
	CHECK(plan == expected);
}

TEST(session_wardrobe_draft_ids) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	fs::create_directories(root / "shenhe");
	fs::create_directories(root / "festival");
	auto converter = wardrobe_converter(root);
	converter.m_inspect = [](const fs::path& mod, const fs::path& game, std::stop_token cancel) {
		auto found = wardrobe_inspection(mod, game, cancel);
		if (mod.filename() == "festival") {
			found.m_outfit_id = "festival";
			found.m_outfit = "Festival";
		}
		return found;
	};
	c_session session(converter, root / "scripts");
	auto& plan = session.form().m_wardrobe;
	if (!open_wardrobe(session, root))
		return;
	CHECK(plan.m_character_id == "anastasya" && plan.m_outfit_id == "default" && plan.m_id == "anastasya_layers");
	if (!open_wardrobe(session, root, "shenhe"))
		return;
	const auto shenhe = plan.m_id;
	CHECK(plan.m_character_id == "shenhe" && plan.m_outfit_id == "default");
	CHECK(is_id(shenhe) && shenhe.size() <= 64 && shenhe != "anastasya_layers");
	if (!open_wardrobe(session, root, "festival"))
		return;
	const auto festival = plan.m_id;
	CHECK(plan.m_character_id == "anastasya" && plan.m_outfit_id == "festival");
	CHECK(is_id(festival) && festival.size() <= 64 && festival != "anastasya_layers" && festival != shenhe);
	if (!open_wardrobe(session, root, "shenhe"))
		return;
	CHECK(plan.m_id == shenhe);

	// older drafts used the same id even for other characters
	save_preset(session, "City", day);
	plan.m_id = "anastasya_layers";
	const auto saved = plan;
	session.wardrobe_action(action::wardrobe_save);
	CHECK(session.status().m_convert_message.m_level == message_level::good);
	if (!open_wardrobe(session, root, "festival"))
		return;
	CHECK(plan.m_id == festival && plan.m_presets.empty());
	if (open_wardrobe(session, root, "shenhe"))
		CHECK(plan == saved && plan.m_presets.size() == 1 && conversions.empty() && rebuilds.empty());
}

TEST(session_wardrobe_duplicate_ids) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	c_session session(wardrobe_converter(root), root / "scripts");
	if (!open_wardrobe(session, root))
		return;
	const auto& status = session.status();
	auto& plan = session.form().m_wardrobe;
	save_preset(session, "City", day);
	save_preset(session, "Lake", swim);
	CHECK(plan.m_presets.size() == 2);
	if (plan.m_presets.size() != 2)
		return;
	const auto saved = plan;
	session.wardrobe_action(action::wardrobe_save);
	CHECK(status.m_convert_message.m_level == message_level::good);

	// different contexts still share the same model folder namespace
	plan.m_presets[1].m_id = plan.m_presets[0].m_id;
	session.wardrobe_action(action::wardrobe_save);
	CHECK(status.m_convert_state == convert_state::failed);
	session.wardrobe_action(action::wardrobe_prepare);
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_convert_state == convert_state::failed && !status.m_wardrobe_review && conversions.empty() && rebuilds.empty());
	CHECK(status.m_wardrobe_step == wardrobe_step::none);
	const auto invalid = plan;
	session.open_mod(root / "mod");
	CHECK(!session.busy() && status.m_draft_dirty && plan == invalid);
	session.wardrobe_action(action::wardrobe_discard_draft);
	CHECK(!status.m_draft_dirty && plan == saved);
	session.open_mod(root / "mod");
	if (wardrobe_idle(session))
		CHECK(plan == saved);
}

TEST(session_wardrobe_without_honor) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	fs::create_directories(root / "shenhe");
	c_session session(wardrobe_converter(root), root / "scripts");
	if (!open_wardrobe(session, root, "shenhe"))
		return;
	const auto& status = session.status();
	auto& form = session.form();
	auto& plan = form.m_wardrobe;
	save_preset(session, "City", day);
	CHECK(plan.m_character_id == "shenhe" && plan.m_presets.size() == 1 && !plan.m_defaults.contains("honor"));
	if (plan.m_presets.size() != 1)
		return;
	CHECK(plan.m_presets[0].m_contexts == std::vector<std::string>{ "everyday" });
	const auto original = plan;
	CHECK(!set_preset_context(plan, 0, "honor", true) && plan == original);
	for (int slot = 6; slot <= 9; ++slot) {
		auto options = day;
		options[0] = slot;
		save_preset(session, "Formal", options);
		CHECK(status.m_convert_state == convert_state::failed && plan == original);
		session.wardrobe_action(action::preset_update, 0);
		CHECK(status.m_convert_state == convert_state::failed && plan == original);
	}
	if (plan != original)
		return;

	// neither an unsupported assignment nor a baked transformation can be exported on its own
	const auto refused = [&] {
		session.wardrobe_action(action::wardrobe_prepare);
		if (!wardrobe_idle(session))
			return false;
		CHECK(status.m_convert_state == convert_state::failed && !status.m_wardrobe_review && conversions.empty() && rebuilds.empty());
		return !status.m_wardrobe_review;
	};
	session.wardrobe_action(action::preset_preview, 0);
	CHECK(status.m_convert_state == convert_state::idle && form.m_options == day && form.m_preset_name == "City");
	plan.m_presets[0].m_contexts.push_back("honor");
	if (!refused())
		return;
	plan = original;
	auto legacy = plan.m_presets[0];
	legacy.m_id = "legacy";
	legacy.m_name = "Legacy";
	legacy.m_options[0] = 9;
	plan.m_presets.push_back(legacy);
	session.wardrobe_action(action::preset_preview, 0);
	session.wardrobe_action(action::preset_preview, 1);
	CHECK(status.m_convert_state == convert_state::failed && form.m_options == day && form.m_preset_name == "City");
	if (!refused())
		return;

	plan.m_presets[1].m_contexts = { "honor" };
	plan.m_presets[1].m_selected = false;
	session.wardrobe_action(action::wardrobe_prepare);
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_wardrobe_review && conversions.size() == 1 && conversions[0].m_name == "City" && same_options(conversions[0].m_options, day));
	session.wardrobe_action(action::wardrobe_discard);
	CHECK(!status.locked() && rebuilds.empty() && status.m_models.empty());
}

TEST(session_scripts_serial) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	const auto scripts = root / "scripts";
	c_session session(wardrobe_converter(root), scripts);
	const auto& status = session.status();
	session.choose_game(root / "game");
	session.refresh();
	CHECK(status.m_scripts.m_state == folder_state::good && status.m_scripts_serial == 0);
	session.choose_scripts(scripts);
	CHECK(status.m_scripts_serial == 1);
	session.open_mod(root / "mod");
	session.choose_scripts(scripts);
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_scripts_serial == 1);
	session.choose_scripts(root / "missing");
	CHECK(status.m_scripts.m_state != folder_state::good && status.m_scripts_serial == 1);
	session.drop({ scripts });
	CHECK(status.m_scripts.m_state == folder_state::good && status.m_scripts_serial == 2);
}

TEST(session_wardrobe_scripts) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	c_session session(wardrobe_converter(root), root);
	session.choose_game(root / "game");
	session.open_mod(root / "mod");
	if (!wardrobe_idle(session))
		return;
	const auto& status = session.status();
	auto& form = session.form();
	CHECK(status.m_scripts.m_state == folder_state::empty && status.m_wardrobe_available);
	save_preset(session, "City", day);
	form.m_wardrobe.m_name = "My outfits";
	form.m_preset_name = "Next look";
	const auto first = form.m_wardrobe;
	CHECK(first.m_presets.size() == 1);
	session.wardrobe_action(action::wardrobe_save);
	CHECK(status.m_convert_state == convert_state::failed);
	session.choose_scripts(root / "scripts");
	session.update();
	CHECK(status.m_scripts.m_state == folder_state::good && status.m_scripts.m_path == root / "scripts");
	CHECK(form.m_wardrobe == first && form.m_preset_name == "Next look" && form.m_options == day);

	save_preset(session, "Lake", swim);
	form.m_wardrobe.m_name = "Travel outfits";
	form.m_preset_name = "Evening";
	const auto draft = form.m_wardrobe;
	CHECK(draft.m_presets.size() == 2);
	const auto fresh = root / "fresh";
	fs::create_directories(fresh / "rt_genshin");
	session.choose_scripts(fresh);
	session.update();
	CHECK(status.m_scripts.m_state == folder_state::good && status.m_scripts.m_path == fresh);
	CHECK(form.m_wardrobe == draft && form.m_preset_name == "Evening" && form.m_options == swim);
	session.wardrobe_action(action::wardrobe_save);
	CHECK(status.m_convert_message.m_level == message_level::good);
	session.open_mod(root / "mod");
	if (wardrobe_idle(session))
		CHECK(form.m_wardrobe == draft && conversions.empty() && rebuilds.empty());
}

TEST(session_wardrobe_published_bytes) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	auto converter = wardrobe_converter(root);
	converter.m_library = [](const s_library_request& request, const progress_callback& progress, std::stop_token cancel) {
		auto result = wardrobe_library(request, progress, cancel);
		// review counts the old model too, but the builder leaves it out
		if (request.m_wardrobe)
			result.m_bytes = library_host_bytes + swim.size();
		return result;
	};
	c_session session(converter, root / "scripts");
	if (!open_wardrobe(session, root))
		return;
	const auto& status = session.status();
	session.form().m_name = "Old model";
	session.form().m_options = day;
	session.convert();
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_convert_state == convert_state::done && status.m_models.size() == 1);
	save_preset(session, "Lake", swim);
	session.wardrobe_action(action::wardrobe_prepare);
	if (!wardrobe_idle(session))
		return;
	const auto bound = status.m_wardrobe_bytes;
	CHECK(status.m_wardrobe_review && bound == library_host_bytes + day.size() + swim.size());
	session.wardrobe_action(action::wardrobe_publish);
	if (!wardrobe_idle(session))
		return;
	CHECK(rebuilds.size() == 2 && rebuilds.back().m_wardrobe && rebuilds.back().m_reviewed_bytes == bound);
	CHECK(status.m_convert_state == convert_state::done && !status.m_wardrobe_review);
	CHECK(status.m_wardrobe_bytes == library_host_bytes + swim.size() && status.m_wardrobe_bytes < bound);
	CHECK(status.m_wardrobe_step == wardrobe_step::complete);
	session.convert();
	CHECK(status.m_ask_replace && status.m_wardrobe_step == wardrobe_step::none && status.m_convert_message.m_text.empty());
	session.answer_replace(false);
}

TEST(session_wardrobe_publish) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	c_session session(wardrobe_converter(root), root / "scripts");
	if (!open_wardrobe(session, root))
		return;
	const auto& status = session.status();
	CHECK(status.m_wardrobe_step == wardrobe_step::none);
	save_preset(session, "City", day);
	auto other = day;
	other[9] = 1;
	save_preset(session, "Evening", other);
	save_preset(session, "Lake", swim);
	auto& plan = session.form().m_wardrobe;
	CHECK(plan.m_presets.size() == 3);
	if (plan.m_presets.size() != 3)
		return;
	plan.m_presets[1].m_selected = false;
	CHECK(set_preset_context(plan, 0, "combat", true));
	CHECK(set_preset_context(plan, 0, "honor", true));
	CHECK(set_preset_context(plan, 2, "combat", true));
	plan.m_defaults["everyday"] = plan.m_presets[0].m_id;
	plan.m_defaults["combat"] = plan.m_presets[2].m_id;
	plan.m_defaults["swimming"] = plan.m_presets[2].m_id;
	session.form().m_options = other; // the live preview is not checked for export
	session.wardrobe_action(action::wardrobe_prepare);
	CHECK(session.busy() && status.locked());
	CHECK(status.m_wardrobe_step == wardrobe_step::preparing && !status.m_wardrobe_review);
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_wardrobe_review && status.locked() && !status.m_wardrobe_notes.empty());
	CHECK(status.m_wardrobe_step == wardrobe_step::none);
	const auto warnings = status.m_wardrobe_notes;
	CHECK(status.m_wardrobe_removal_count == 0);
	const auto bytes = status.m_wardrobe_bytes;
	CHECK(bytes == library_host_bytes + day.size() + swim.size());
	CHECK(conversions.size() == 2 && rebuilds.empty() && status.m_models.empty());
	for (const auto& request : conversions)
		CHECK(request.m_mod == root / "mod" && request.m_game == root / "game" && request.m_game_version == "7.3.0");
	CHECK(std::ranges::any_of(conversions, [](const auto& r) { return r.m_name == "City" && same_options(r.m_options, day); }));
	CHECK(std::ranges::any_of(conversions, [](const auto& r) { return r.m_name == "Lake" && same_options(r.m_options, swim); }));
	session.convert();
	session.open_mod(root / "different");
	session.wardrobe_action(action::preset_remove, 0);
	CHECK(!session.busy() && status.m_mod_folder == root / "mod" && plan.m_presets.size() == 3);
	session.wardrobe_action(action::wardrobe_publish);
	CHECK(status.m_wardrobe_step == wardrobe_step::publishing && !status.m_wardrobe_review && status.locked());
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_convert_state == convert_state::done && !status.m_wardrobe_review && !status.locked());
	CHECK(status.m_wardrobe_step == wardrobe_step::complete && status.m_wardrobe_notes == warnings);
	CHECK(status.m_convert_message.m_text == "Wardrobe exported. The library is updated. Reload the character to use it.");
	CHECK(status.m_models.size() == 2 && conversions.size() == 2 && rebuilds.size() == 1);
	CHECK(std::ranges::any_of(status.m_models, [](const auto& row) { return row.m_model.m_manifest.m_name == "City"; }));
	CHECK(std::ranges::any_of(status.m_models, [](const auto& row) { return row.m_model.m_manifest.m_name == "Lake"; }));
	CHECK(!rebuilds.empty() && rebuilds[0].m_wardrobe && rebuilds[0].m_reviewed_bytes == bytes);
	if (!rebuilds.empty() && rebuilds[0].m_wardrobe) {
		const auto& entry = *rebuilds[0].m_wardrobe;
		CHECK(rebuilds[0].m_scripts == root / "scripts" && rebuilds[0].m_game == root / "game");
		CHECK(entry.m_id == plan.m_id && entry.m_presets.size() == 2 && entry.m_contexts.size() == 4);
		const auto context_is = [&](const char* context, const char* id, const std::vector<std::string>& choices) {
			const auto group = std::ranges::find(entry.m_contexts, context, &s_wardrobe_context::m_id);
			return group != entry.m_contexts.end() && group->m_default == id && group->m_presets == choices;
		};
		CHECK(context_is("everyday", "city", { "city" }));
		CHECK(context_is("combat", "lake", { "city", "lake" }));
		CHECK(context_is("swimming", "lake", { "lake" }));
		CHECK(context_is("honor", "@original", { "@original", "city" }));
	}
	session.wardrobe_action(action::wardrobe_publish);
	CHECK(!session.busy());
	CHECK(status.m_wardrobe_step == wardrobe_step::complete);
	session.open_mod(root / "mod");
	CHECK(status.m_wardrobe_step == wardrobe_step::none);
	wardrobe_idle(session);
}

TEST(session_wardrobe_publish_failure) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	auto converter = wardrobe_converter(root);
	converter.m_library = [](const s_library_request& request, const progress_callback& progress, std::stop_token cancel) {
		if (rebuilds.empty()) {
			rebuilds.push_back(request);
			s_library_result failed;
			failed.m_problems.push_back({ problem_kind::no_access, {}, 0, {}, true, "Could not update the library." });
			return failed;
		}
		auto result = wardrobe_library(request, progress, cancel);
		result.m_restart = true;
		return result;
	};
	c_session session(converter, root / "scripts");
	if (!open_wardrobe(session, root))
		return;
	const auto& status = session.status();
	save_preset(session, "City", day);
	const auto original = session.form().m_wardrobe;
	for (int attempt = 0; attempt < 2; ++attempt) {
		session.wardrobe_action(action::wardrobe_prepare);
		if (!wardrobe_idle(session))
			return;
		CHECK(status.m_wardrobe_review && status.m_wardrobe_step == wardrobe_step::none);
		session.wardrobe_action(action::wardrobe_publish);
		if (!wardrobe_idle(session))
			return;
		CHECK(!status.locked() && !status.m_wardrobe_review && session.form().m_wardrobe == original);
		if (!attempt) {
			CHECK(status.m_convert_state == convert_state::failed && status.m_wardrobe_step == wardrobe_step::none);
			CHECK(status.m_models.empty() && !status.m_wardrobe_bytes && rebuilds.size() == 1);
			session.wardrobe_action(action::wardrobe_publish);
			CHECK(!session.busy());
		}
	}
	CHECK(status.m_wardrobe_step == wardrobe_step::complete && status.m_models.size() == 1 && rebuilds.size() == 2);
	CHECK(status.m_convert_message.m_text.find("Restart the game") != std::string::npos);
	CHECK(set_preset_context(session.form().m_wardrobe, 0, "combat", true));
	session.update();
	CHECK(status.m_draft_dirty && status.m_wardrobe_step == wardrobe_step::none && !status.m_wardrobe_bytes);
	CHECK(status.m_convert_message.m_text.empty() && status.m_wardrobe_notes.empty());
}

TEST(session_wardrobe_review) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	c_session session(wardrobe_converter(root), root / "scripts");
	if (!open_wardrobe(session, root))
		return;
	const auto& status = session.status();
	save_preset(session, "City", day);
	auto& plan = session.form().m_wardrobe;
	const auto prepare = [&] {
		session.wardrobe_action(action::wardrobe_prepare);
		if (!wardrobe_idle(session))
			return false;
		CHECK(status.m_wardrobe_review && status.m_wardrobe_bytes && !conversions.empty());
		return status.m_wardrobe_review && !conversions.empty();
	};
	const auto discarded = [&] {
		CHECK(!status.m_wardrobe_review && !status.locked() && !status.m_wardrobe_bytes && status.m_wardrobe_notes.empty());
		CHECK(status.m_wardrobe_step == wardrobe_step::none);
		CHECK(!fs::exists(conversions.back().m_output) && status.m_models.empty() && rebuilds.empty());
	};
	if (!prepare())
		return;
	const auto original = plan;
	session.wardrobe_action(action::wardrobe_discard_draft);
	CHECK(status.m_wardrobe_review && plan == original);
	session.wardrobe_action(action::wardrobe_discard);
	session.wardrobe_action(action::wardrobe_publish);
	if (!wardrobe_idle(session))
		return;
	discarded();
	CHECK(plan == original);
	CHECK(status.m_convert_state == convert_state::cancelled && status.m_convert_message.m_text.find("Nothing was published") != std::string::npos);

	// the page can change a checkbox and send Publish in the same frame, before update
	if (!prepare())
		return;
	plan.m_presets.at(0).m_selected = false;
	session.wardrobe_action(action::wardrobe_publish);
	CHECK(!session.busy());
	if (!wardrobe_idle(session))
		return;
	discarded();
	CHECK(status.m_convert_state == convert_state::failed);
	session.wardrobe_action(action::wardrobe_prepare);
	CHECK(!session.busy() && status.m_convert_state == convert_state::failed);
	plan = original;
	if (!prepare())
		return;
	CHECK(set_preset_context(plan, 0, "combat", true));
	session.wardrobe_action(action::wardrobe_publish);
	CHECK(!session.busy());
	if (!wardrobe_idle(session))
		return;
	discarded();
	CHECK(status.m_convert_state == convert_state::failed && plan.m_presets.at(0).has_context("combat"));

	plan = original;
	if (!prepare())
		return;
	plan.m_presets.at(0).m_options.at(9) = 2;
	session.update();
	discarded();
	CHECK(status.m_convert_state == convert_state::failed);

	if (!prepare())
		return;
	std::ofstream(root / "mod" / "added.ini") << "changed after review";
	session.wardrobe_action(action::wardrobe_publish);
	if (!wardrobe_idle(session))
		return;
	discarded();
	CHECK(status.m_convert_state == convert_state::failed);
	if (!prepare())
		return;
	session.cancel_for_close();
	session.wardrobe_action(action::wardrobe_prepare);
	CHECK(!session.busy());
	if (wardrobe_idle(session))
		discarded();
}

TEST(session_wardrobe_cancel) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	auto converter = wardrobe_converter(root);
	static std::atomic<bool> entered, stopped;
	converter.m_convert = [](const s_convert_request& request, const progress_callback&, std::stop_token cancel) {
		conversions.push_back(request);
		std::ofstream(request.m_output / model_name) << "partial";
		entered = true;
		for (int i = 0; i < 2000 && !cancel.stop_requested(); ++i)
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		stopped = cancel.stop_requested();
		return s_convert_result{ convert_status::cancelled, {} };
	};
	c_session session(converter, root / "scripts");
	if (!open_wardrobe(session, root))
		return;
	save_preset(session, "City", day);
	save_preset(session, "Lake", swim);
	const auto& status = session.status();
	for (const bool closing : { false, true }) {
		entered = false;
		stopped = false;
		conversions.clear();
		session.wardrobe_action(action::wardrobe_prepare);
		CHECK(run_until(session, [&] { return entered.load() || !session.busy(); }));
		CHECK(entered && status.locked());
		if (closing)
			session.cancel_for_close();
		else
			session.cancel();
		if (!wardrobe_idle(session))
			return;
		CHECK(stopped && !status.m_wardrobe_review && !status.locked());
		CHECK(status.m_wardrobe_step == wardrobe_step::none);
		CHECK(conversions.size() == 1 && !fs::exists(conversions[0].m_output));
		CHECK(status.m_models.empty() && rebuilds.empty());
		if (!closing)
			CHECK(status.m_convert_state == convert_state::cancelled && session.form().m_wardrobe.m_presets.size() == 2);
	}
}

TEST(session_wardrobe_refresh_dirty) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	c_session session(wardrobe_converter(root), root / "scripts");
	if (!open_wardrobe(session, root))
		return;
	const auto& status = session.status();
	const auto serial = status.m_mod_serial;
	save_preset(session, "City", day);
	const auto draft = session.form().m_wardrobe;
	fs::rename(root / "game", root / "away");
	session.refresh();
	session.update();
	CHECK(status.m_game_state == game_state::unreadable && !status.m_convert_off.empty());
	CHECK(status.m_mod_serial == serial && status.m_draft_dirty && session.form().m_wardrobe == draft);
	CHECK(status.m_convert_message.m_level == message_level::warning && !fs::exists(models_folder(root / "scripts") / "_wardrobes"));
	session.convert();
	CHECK(!session.busy());
	fs::rename(root / "away", root / "game");
	session.refresh();
	CHECK(status.m_game_state == game_state::found && status.m_mod_serial == serial && session.form().m_wardrobe == draft);
	session.wardrobe_action(action::wardrobe_save);
	CHECK(!status.m_draft_dirty && status.m_convert_message.m_level == message_level::good);
	session.open_mod(root / "mod");
	if (wardrobe_idle(session))
		CHECK(status.m_mod_serial != serial && session.form().m_wardrobe == draft && conversions.empty() && rebuilds.empty());
}

TEST(session_wardrobe_titles) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	auto converter = wardrobe_converter(root);
	fs::create_directories(root / "scripts" / "rt_sp");
	converter.m_sp = { wardrobe_inspection, wardrobe_convert, nullptr, nullptr, {}, wardrobe_library };
	c_session session(converter, root / "scripts");
	if (!open_wardrobe(session, root))
		return;
	const auto& status = session.status();
	auto& form = session.form();
	save_preset(session, "City", day);
	const auto draft = form.m_wardrobe;
	form.m_options = swim;
	form.m_name = "Single model";
	session.convert();
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_convert_state == convert_state::done && !status.m_wardrobe_review && form.m_wardrobe == draft);
	CHECK(conversions.size() == 1 && conversions[0].m_name == "Single model" && same_options(conversions[0].m_options, swim));
	CHECK(rebuilds.size() == 1 && !rebuilds[0].m_wardrobe && !rebuilds[0].m_reviewed_bytes);
	CHECK(status.m_models.size() == 1 && status.m_models[0].m_has_source);

	// an inspector returning the same rows must not enable a wardrobe for another title
	session.choose_game(invented_sp_game(root));
	CHECK(status.m_games.at(status.m_game).m_id == game_id::genshin && status.m_draft_dirty && form.m_wardrobe == draft);
	CHECK(status.m_convert_message.m_level == message_level::warning);
	const auto other = read_game(root / "sp_game");
	CHECK(other.has_value());
	if (!other)
		return;
	session.select_game(s_session_test::add_game(session, *other));
	CHECK(status.m_games.at(status.m_game).m_id == game_id::genshin && status.m_draft_dirty && form.m_wardrobe == draft);
	session.wardrobe_action(action::wardrobe_discard_draft);
	CHECK(!status.m_draft_dirty && form.m_wardrobe.m_presets.empty());
	session.choose_game(root / "sp_game");
	CHECK(status.m_game_state == game_state::found && status.m_games.at(status.m_game).m_id == game_id::silver_palace);
	CHECK(!status.m_wardrobe_available && form.m_wardrobe.m_presets.empty());
	session.open_mod(root / "mod");
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_mod_state == mod_state::ready && !status.m_wardrobe_available);
	form.m_wardrobe = draft;
	save_preset(session, "Lake", swim);
	session.wardrobe_action(action::preset_remove, 0);
	session.wardrobe_action(action::wardrobe_save);
	session.wardrobe_action(action::wardrobe_prepare);
	session.wardrobe_action(action::wardrobe_publish);
	CHECK(!session.busy() && form.m_wardrobe == draft && !status.m_wardrobe_review);
	if (wardrobe_idle(session))
		CHECK(conversions.size() == 1 && rebuilds.size() == 1 && status.m_models.empty());
}

TEST(session_edit_preset) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	c_session session(wardrobe_converter(root), root / "scripts");
	if (!open_wardrobe(session, root))
		return;
	const auto& status = session.status();
	auto& form = session.form();
	auto& plan = form.m_wardrobe;
	auto saved = swim;
	saved[1] = 4; // hidden until the user switches back to Custom
	save_preset(session, "City", day);
	save_preset(session, "Lake", saved);
	CHECK(plan.m_presets.size() == 2);
	if (plan.m_presets.size() != 2)
		return;
	CHECK(set_preset_context(plan, 1, "combat", true));
	plan.m_presets[1].m_selected = false;
	plan.m_defaults = { { "everyday", "city" }, { "combat", "lake" }, { "swimming", "lake" } };
	const auto original = plan;
	form.m_name = "Single model";
	form.m_preset_name = "Unfinished";
	form.m_wardrobe_state = 1;
	form.m_options = day;
	session.wardrobe_action(action::preset_edit, 1);
	CHECK(status.m_editing_preset == "lake" && status.m_editing_model.empty());
	CHECK(form.m_options == saved && form.m_preset_name == "Lake" && plan == original);
	form.m_preset_name = "Discard";
	form.m_wardrobe_state = 2;
	form.m_options = swim;
	session.convert();
	session.wardrobe_action(action::wardrobe_prepare);
	if (!wardrobe_idle(session))
		return;
	CHECK(!status.m_ask_replace && !status.m_wardrobe_review && conversions.empty() && status.m_editing_preset == "lake");
	session.wardrobe_action(action::edit_cancel);
	CHECK(status.m_editing_preset.empty() && plan == original);
	CHECK(form.m_wardrobe_state == 1);
	CHECK(form.m_options == day && form.m_name == "Single model" && form.m_preset_name == "Unfinished");

	session.wardrobe_action(action::preset_edit, 1);
	CHECK(form.m_options == saved && form.m_preset_name == "Lake");
	form.m_options.at(0) = -1;
	session.wardrobe_action(action::edit_apply);
	CHECK(plan == original && status.m_editing_preset == "lake" && status.m_convert_state == convert_state::failed);
	if (plan != original)
		return;
	std::swap(plan.m_presets[0], plan.m_presets[1]); // the target is an ID, not the old index
	form.m_options.at(0) = 0;
	form.m_preset_name = "Shore";
	auto expected = plan;
	expected.m_presets[0].m_name = "Shore";
	expected.m_presets[0].m_options[0] = 0;
	session.wardrobe_action(action::edit_apply);
	CHECK(status.m_editing_preset.empty() && plan == expected);
	if (wardrobe_idle(session))
		CHECK(conversions.empty() && rebuilds.empty() && status.m_models.empty());
}

TEST(session_edit_model) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	fs::create_directories(root / "single");
	c_session session(wardrobe_converter(root), root / "scripts");
	const auto& status = session.status();
	auto& form = session.form();
	session.choose_game(root / "game");
	session.open_mod(root / "single");
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_mod_state == mod_state::ready && !status.m_wardrobe_available);
	const std::vector<int> initial{ 1, 0 }, edited{ 1, 1 }, unrelated{ 0, 1 };
	form.m_options = initial;
	form.m_name = "Street";
	session.convert();
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_models.size() == 1 && status.m_models[0].m_has_source);
	if (status.m_models.size() != 1)
		return;
	const auto folder = status.m_models[0].m_model.m_folder;
	form.m_options = unrelated;
	form.m_name = "Other";
	session.edit_model(0);
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_editing_model == folder && status.m_editing_preset.empty());
	CHECK(form.m_options == initial && form.m_name == "Street");
	form.m_options = edited;
	session.convert();
	CHECK(!session.busy() && !status.m_ask_replace);
	session.wardrobe_action(action::edit_cancel);
	CHECK(status.m_editing_model.empty() && form.m_name == "Other" && form.m_options == unrelated);
	session.edit_model(0);
	if (!wardrobe_idle(session))
		return;
	CHECK(form.m_options == initial && form.m_name == "Street");
	form.m_options = edited;
	session.wardrobe_action(action::edit_apply);
	CHECK(status.m_ask_replace && !session.busy());
	session.answer_replace(false);
	if (!wardrobe_idle(session))
		return;
	CHECK(!status.m_ask_replace && conversions.size() == 1 && rebuilds.size() == 1);
	CHECK(status.m_editing_model == folder && form.m_options == edited);
	session.wardrobe_action(action::edit_apply);
	CHECK(status.m_ask_replace && !session.busy());
	form.m_options = unrelated; // not what the confirmation was for
	session.answer_replace(true);
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_convert_state == convert_state::failed && !status.m_ask_replace && conversions.size() == 1);
	form.m_options = edited;
	session.wardrobe_action(action::edit_apply);
	CHECK(status.m_ask_replace && !session.busy());
	session.answer_replace(true);
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_convert_state == convert_state::done && !status.m_ask_replace && status.m_editing_model.empty());
	CHECK(conversions.size() == 2 && conversions.back().m_name == "Street" && same_options(conversions.back().m_options, edited));
	CHECK(rebuilds.size() == 2 && !rebuilds.back().m_wardrobe);
	const auto models = list_models(models_folder(root / "scripts"));
	CHECK(models.size() == 1 && models[0].m_folder == folder && models[0].m_manifest.m_name == "Street");
	CHECK(models.size() == 1 && models[0].m_manifest.m_variants.size() == 2 && models[0].m_manifest.m_variants[1].second == "Short");
}

static bool convert_street(c_session& session, const fs::path& root) {
	if (!open_wardrobe(session, root))
		return false;
	session.form().m_name = "Street";
	session.form().m_options = day;
	session.convert();
	if (!wardrobe_idle(session))
		return false;
	const auto& models = session.status().m_models;
	CHECK(models.size() == 1 && models[0].m_model.m_manifest.m_variants.size() == 9);
	return models.size() == 1;
}

TEST(session_edit_source) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	auto converter = wardrobe_converter(root);
	fs::path folder;
	{
		c_session session(converter, root / "scripts");
		if (!convert_street(session, root))
			return;
		folder = session.status().m_models[0].m_model.m_folder;
	}
	converter.m_inspect = [](const fs::path& mod, const fs::path& game, std::stop_token cancel) {
		auto found = wardrobe_inspection(mod, game, cancel);
		auto& choices = found.m_variants.at(1).m_options;
		if (mod.filename() == "changed")
			choices[2] = "No longer the same";
		else
			std::swap(choices[2], choices[3]);
		return found;
	};
	for (const auto* name : { "shenhe", "changed" }) {
		fs::create_directories(root / name);
		c_session session(converter, root / "scripts");
		session.choose_game(root / "game");
		const auto& status = session.status();
		session.edit_model(0, root / name);
		if (!wardrobe_idle(session))
			return;
		CHECK(status.m_mod_folder == root / name && status.m_mod_state == mod_state::ready);
		CHECK(status.m_editing_model.empty() && status.m_editing_preset.empty() && status.m_convert_state == convert_state::failed);
		session.wardrobe_action(action::edit_apply);
		CHECK(!session.busy() && !status.m_ask_replace);
	}
	c_session session(converter, root / "scripts");
	session.choose_game(root / "game");
	const auto& status = session.status();
	CHECK(status.m_models.size() == 1 && !status.m_models[0].m_has_source);
	session.edit_model(0);
	CHECK(!session.busy() && status.m_editing_model.empty() && !status.m_models_message.m_text.empty());
	session.edit_model(0, root / "mod");
	session.form().m_wardrobe_state = 2; // stale tab while the new source is being inspected
	if (!wardrobe_idle(session))
		return;
	auto restored = day;
	restored[1] = 3; // Cape off moved in the original mod
	CHECK(status.m_editing_model == folder && status.m_editing_preset.empty() && status.m_mod_folder == root / "mod");
	CHECK(session.form().m_name == "Street" && session.form().m_options == restored);
	CHECK(session.form().m_wardrobe_state == 0);
	session.form().m_wardrobe_state = 1;
	session.form().m_options.at(1) = 1;
	session.wardrobe_action(action::edit_cancel);
	CHECK(status.m_editing_model.empty() && conversions.size() == 1 && rebuilds.size() == 1);
	CHECK(session.form().m_wardrobe_state == 0 && session.form().m_options.at(1) == 0);
}

TEST(session_edit_reinspect) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	auto converter = wardrobe_converter(root);
	static std::atomic<int> inspections = 0;
	inspections = 0;
	converter.m_inspect = [](const fs::path& mod, const fs::path& game, std::stop_token cancel) {
		auto found = wardrobe_inspection(mod, game, cancel);
		if (++inspections > 1)
			found.m_variants.at(1).m_options.at(2) = "Changed since conversion";
		return found;
	};
	c_session session(converter, root / "scripts");
	if (!convert_street(session, root))
		return;
	const auto& status = session.status();
	const auto serial = status.m_mod_serial;
	CHECK(inspections == 1 && status.m_mod == root / "mod");
	save_preset(session, "City", day);
	const auto draft = session.form().m_wardrobe;
	session.edit_model(0, root / "mod");
	CHECK(!session.busy() && inspections == 1 && status.m_mod_serial == serial && session.form().m_wardrobe == draft);
	session.wardrobe_action(action::wardrobe_discard_draft);
	CHECK(!status.m_draft_dirty);
	session.edit_model(0, root / "mod");
	if (!wardrobe_idle(session))
		return;
	CHECK(inspections == 2 && status.m_mod_serial != serial && status.m_mod_state == mod_state::ready);
	CHECK(status.m_convert_state == convert_state::failed && status.m_editing_model.empty() && status.m_editing_preset.empty());
	CHECK(!status.m_ask_replace && conversions.size() == 1 && rebuilds.size() == 1);
}

TEST(session_edit_duplicate) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	c_session session(wardrobe_converter(root), root / "scripts");
	if (!convert_street(session, root))
		return;
	const auto& status = session.status();
	const auto models = models_folder(root / "scripts");
	const auto first = status.m_models[0].m_model.m_folder;
	const auto copy = first.parent_path() / "other";
	fs::copy(first, copy, fs::copy_options::recursive);
	session.refresh();
	const auto place = find_place(models, "anastasya", "Street");
	CHECK(place.m_taken && status.m_models.size() == 2);
	if (!place.m_taken || status.m_models.size() != 2)
		return;
	// pick the one a lookup by display name would NOT return
	const int index = status.m_models[0].m_model.m_folder == place.m_folder ? 1 : 0;
	const auto target = status.m_models[index].m_model.m_folder;
	const auto before = read_file(place.m_folder / manifest_name, 1 << 20);
	CHECK(before && target != place.m_folder);
	session.edit_model(index);
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_editing_model.empty() || status.m_editing_model == target);
	session.form().m_options = swim;
	session.wardrobe_action(action::edit_apply);
	const bool confirmed = status.m_ask_replace;
	CHECK(!session.busy() && (confirmed || status.m_convert_state == convert_state::failed));
	session.answer_replace(true);
	if (!wardrobe_idle(session))
		return;
	CHECK(read_file(place.m_folder / manifest_name, 1 << 20) == before);
	CHECK(std::ranges::equal(read_file(place.m_folder / model_name, 64).value_or(""), day));
	CHECK(std::ranges::equal(read_file(target / model_name, 64).value_or(""), confirmed ? swim : day));
	CHECK(list_models(models).size() == 2 && conversions.size() == (confirmed ? 2u : 1u));
}

TEST(session_edit_rename) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	c_session session(wardrobe_converter(root), root / "scripts");
	if (!convert_street(session, root))
		return;
	const auto& status = session.status();
	auto& form = session.form();
	form.m_name = "Village";
	form.m_options = swim;
	session.convert();
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_models.size() == 2);
	if (status.m_models.size() != 2)
		return;
	const auto village = status.m_models[1].m_model.m_folder;
	const auto before = read_file(village / manifest_name, 1 << 20);
	form.m_wardrobe_state = 2;
	session.edit_model(0);
	CHECK(form.m_wardrobe_state == 0 && form.m_options == day);
	session.wardrobe_action(action::edit_cancel);
	CHECK(form.m_wardrobe_state == 2 && form.m_options == swim);
	form.m_wardrobe_state = 0;
	form.m_options = day;
	session.edit_model(1);
	CHECK(form.m_wardrobe_state == 2 && form.m_options == swim);
	session.wardrobe_action(action::edit_cancel);
	CHECK(form.m_wardrobe_state == 0 && form.m_options == day);
	session.edit_model(0);
	if (!wardrobe_idle(session))
		return;
	CHECK(before && form.m_name == "Street" && form.m_options == day && !status.m_editing_model.empty());
	form.m_name = "Village";
	session.wardrobe_action(action::edit_apply);
	CHECK(status.m_convert_state == convert_state::failed && !status.m_ask_replace && !session.busy());
	session.answer_replace(true);
	if (!wardrobe_idle(session))
		return;
	CHECK(read_file(village / manifest_name, 1 << 20) == before);
	CHECK(std::ranges::equal(read_file(village / model_name, 64).value_or(""), swim));
	CHECK(list_models(models_folder(root / "scripts")).size() == 2);
}

TEST(session_edit_sp) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	auto converter = wardrobe_converter(root);
	converter.m_sp = { wardrobe_inspection, wardrobe_convert, nullptr, nullptr, {}, wardrobe_library };
	const std::string version = "12345678_ABCDEF01";
	const auto folder = models_folder(root / "scripts", game_id::silver_palace) / "unit" / "sample";
	sp_model(folder, version, sp::build_fingerprint(version));
	c_session session(converter, root / "scripts");
	session.choose_game(invented_sp_game(root));
	const auto& status = session.status();
	CHECK(status.m_models.size() == 1 && status.m_models[0].m_model.m_folder == folder);
	session.edit_model(0, root / "mod");
	CHECK(!session.busy() && status.m_mod.empty());
	session.wardrobe_action(action::edit_apply);
	if (wardrobe_idle(session)) {
		CHECK(status.m_editing_model.empty() && status.m_editing_preset.empty() && !status.m_ask_replace);
		CHECK(conversions.empty() && rebuilds.empty() && fs::exists(folder / manifest_name));
	}
}

static s_converter publishing_converter(const fs::path& root) {
	auto converter = wardrobe_converter(root);
	converter.m_library = [](const s_library_request& request, const progress_callback& progress, std::stop_token cancel) {
		rebuilds.push_back(request);
		auto offline = request;
		offline.m_game.clear();
		offline.m_host.assign(library_host_bytes, 0xad);
		offline.m_bundle_of = [](uint64_t hash) -> std::optional<uint32_t> {
			if (hash == 0xaaaa)
				return 84681u;
			return std::nullopt;
		};
		return rebuild_library(offline, progress, cancel);
	};
	return converter;
}

static bool publish_edit_wardrobe(c_session& session) {
	const auto& status = session.status();
	session.wardrobe_action(action::wardrobe_prepare);
	if (!wardrobe_idle(session))
		return false;
	CHECK(status.m_wardrobe_review);
	session.wardrobe_action(action::wardrobe_publish);
	if (!wardrobe_idle(session))
		return false;
	CHECK(status.m_convert_state == convert_state::done && status.m_model_groups.size() == 1);
	return status.m_convert_state == convert_state::done && status.m_model_groups.size() == 1;
}

TEST(session_edit_same_name) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	c_session session(publishing_converter(root), root / "scripts");
	if (!convert_street(session, root))
		return;
	const auto& status = session.status();
	const auto ordinary = status.m_models[0].m_model.m_folder;
	save_preset(session, "Street", swim);
	save_preset(session, "Park", day);
	if (!publish_edit_wardrobe(session))
		return;
	const auto plan = session.form().m_wardrobe;
	const auto preset = ordinary.parent_path() / wardrobe_model_id(plan.m_id, "street");
	const auto before = read_file(preset / manifest_name, 1 << 20);
	const auto row = std::ranges::find_if(status.m_models, [&](const auto& item) { return item.m_model.m_folder == ordinary; });
	CHECK(before && status.m_models.size() == 3 && row != status.m_models.end());
	if (!before || row == status.m_models.end())
		return;
	session.edit_model(static_cast<int>(row - status.m_models.begin()));
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_editing_model == ordinary && status.m_editing_preset.empty() && !status.m_editing_group);
	CHECK(session.form().m_name == "Street" && session.form().m_options == day);
	auto edited = day;
	edited[1] = 4;
	session.form().m_options = edited;
	session.wardrobe_action(action::edit_apply);
	CHECK(status.m_ask_replace && !session.busy());
	session.answer_replace(true);
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_convert_state == convert_state::done && status.m_editing_model.empty());
	CHECK(status.m_models.size() == 3 && status.m_model_groups.size() == 1 && session.form().m_wardrobe == plan);
	CHECK(std::ranges::equal(read_file(ordinary / model_name, 64).value_or(""), edited));
	CHECK(read_file(preset / manifest_name, 1 << 20) == before);
	CHECK(std::ranges::equal(read_file(preset / model_name, 64).value_or(""), swim));
}

TEST(session_edit_remove) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	c_session session(publishing_converter(root), root / "scripts");
	if (!open_wardrobe(session, root))
		return;
	auto winter = day;
	winter[1] = 3;
	save_preset(session, "Winter", winter);
	save_preset(session, "Beach", swim);
	save_preset(session, "Autumn", day);
	if (!publish_edit_wardrobe(session))
		return;
	const auto& status = session.status();
	const auto id = session.form().m_wardrobe.m_id;
	CHECK(status.m_models.size() == 3 && status.m_models[1].m_model.m_manifest.m_name == "Beach");
	CHECK(status.m_model_groups[0].m_indices == std::vector<int>({ 2, 1, 0 }));
	session.remove(1);
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_wardrobe_step == wardrobe_step::none && status.m_wardrobe_bytes == 0);
	CHECK(rebuilds.size() == 2 && !rebuilds.back().m_wardrobe && status.m_library_message.m_level == message_level::good);
	// the pre-rebuild catalog still lists Beach; no focus refresh should be needed afterwards
	CHECK(status.m_models.size() == 2 && status.m_model_groups.size() == 1);
	if (status.m_models.size() != 2 || status.m_model_groups.size() != 1)
		return;
	CHECK(status.m_model_groups[0].m_id == id && status.m_model_groups[0].m_indices == std::vector<int>({ 1, 0 }));
	CHECK(status.m_models[1].m_model.m_folder.filename() == wardrobe_model_id(id, "winter"));
	CHECK(status.m_models[0].m_model.m_folder.filename() == wardrobe_model_id(id, "autumn"));

	// Beach is already gone. Only Winter will be removed by this export.
	for (auto& preset : session.form().m_wardrobe.m_presets)
		preset.m_selected = preset.m_id == "autumn";
	session.wardrobe_action(action::wardrobe_prepare);
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_wardrobe_review && status.m_wardrobe_removal_count == 1 && status.m_wardrobe_notes.size() > 1);
	session.wardrobe_action(action::wardrobe_publish);
	CHECK(!status.m_wardrobe_review && status.m_wardrobe_removal_count == 0);
	if (wardrobe_idle(session))
		CHECK(status.m_convert_state == convert_state::done && status.m_wardrobe_removal_count == 0);
}

TEST(session_edit_published) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	const auto converter = publishing_converter(root);
	const auto models = models_folder(root / "scripts");
	auto lake = swim;
	lake[1] = 3; // not in the converted manifest
	s_wardrobe_plan saved;
	{
		c_session session(converter, root / "scripts");
		if (!open_wardrobe(session, root))
			return;
		const auto& status = session.status();
		auto& plan = session.form().m_wardrobe;
		save_preset(session, "City", day);
		save_preset(session, "City", lake); // a different context, same label
		save_preset(session, "Unpublished", day);
		CHECK(plan.m_presets.size() == 3);
		if (plan.m_presets.size() != 3)
			return;
		plan.m_presets[2].m_selected = false;
		CHECK(set_preset_context(plan, 1, "combat", true));
		plan.m_defaults = { { "combat", "city_2" }, { "swimming", "city_2" } };
		saved = plan;
		session.wardrobe_action(action::wardrobe_prepare);
		if (!wardrobe_idle(session))
			return;
		s_problem problem;
		CHECK(status.m_wardrobe_review && !load_wardrobe_plan(models, status.m_inspection, problem) && problem.m_text.empty());
		session.wardrobe_action(action::wardrobe_publish);
		if (!wardrobe_idle(session))
			return;
		CHECK(status.m_convert_state == convert_state::done && status.m_convert_message.m_level == message_level::good);
		CHECK(status.m_models.size() == 2 && std::ranges::all_of(status.m_models, &s_model_row::m_has_source));
		CHECK(load_wardrobe_plan(models, status.m_inspection, problem) == saved);
	}
	c_session reopened(converter, root / "scripts");
	if (!open_wardrobe(reopened, root))
		return;
	const auto& status = reopened.status();
	auto& form = reopened.form();
	CHECK(form.m_wardrobe == saved);
	const auto target = models / saved.m_character_id / wardrobe_model_id(saved.m_id, "city_2");
	const auto row = std::ranges::find_if(status.m_models, [&](const auto& item) { return item.m_model.m_folder == target; });
	CHECK(row != status.m_models.end() && !row->m_has_source);
	if (row == status.m_models.end())
		return;
	reopened.edit_model(static_cast<int>(row - status.m_models.begin()));
	if (!wardrobe_idle(reopened))
		return;
	CHECK(status.m_editing_model.empty() && status.m_editing_preset == "city_2");
	CHECK(form.m_preset_name == "City" && form.m_options == lake);
	form.m_preset_name = "Lake";
	reopened.wardrobe_action(action::edit_apply);
	saved.m_presets[1].m_name = "Lake";
	CHECK(form.m_wardrobe == saved && !status.m_ask_replace && status.m_editing_preset.empty());
	if (!wardrobe_idle(reopened))
		return;
	CHECK(conversions.size() == 2 && rebuilds.size() == 1 && rebuilds[0].m_wardrobe);

	// older exports have only a catalog and the visible variant names
	if (!fs::is_directory(models / "_wardrobes"))
		return;
	fs::rename(models / "_wardrobes", root / "drafts");
	c_session legacy(converter, root / "scripts");
	legacy.choose_game(root / "game");
	const auto& rows = legacy.status().m_models;
	const auto old = std::ranges::find_if(rows, [&](const auto& item) { return item.m_model.m_folder == target; });
	CHECK(old != rows.end());
	if (old == rows.end())
		return;
	legacy.edit_model(static_cast<int>(old - rows.begin()), root / "mod");
	if (!wardrobe_idle(legacy))
		return;
	CHECK(legacy.status().m_editing_preset == "city_2" && legacy.status().m_editing_model.empty());
	CHECK(legacy.form().m_options == swim && legacy.form().m_wardrobe.m_presets.size() == 2);
}

TEST(session_edit_group) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	const auto converter = publishing_converter(root);
	const auto models = models_folder(root / "scripts");
	auto winter = day;
	winter[1] = 3;
	s_wardrobe_plan published;
	const auto check_group = [&](const s_status& status) {
		CHECK(status.m_models.size() == 3 && status.m_model_groups.size() == 1);
		if (status.m_models.size() != 3 || status.m_model_groups.size() != 1)
			return;
		const auto& group = status.m_model_groups[0];
		CHECK(group.m_id == published.m_id && group.m_name == published.m_name);
		CHECK(group.m_character_id == published.m_character_id && group.m_outfit_id == published.m_outfit_id);
		// catalog order is Winter, Beach; the ordinary Street model sorts between them
		CHECK(group.m_indices == std::vector<int>({ 2, 0 }));
		CHECK(status.m_models[2].m_model.m_folder.filename() == wardrobe_model_id(published.m_id, "winter"));
		CHECK(status.m_models[0].m_model.m_folder.filename() == wardrobe_model_id(published.m_id, "beach"));
		CHECK(status.m_models[1].m_model.m_manifest.m_name == "Street");
	};
	{
		c_session session(converter, root / "scripts");
		if (!convert_street(session, root))
			return;
		const auto& status = session.status();
		CHECK(status.m_model_groups.empty());
		save_preset(session, "Winter", winter);
		save_preset(session, "Beach", swim);
		auto& plan = session.form().m_wardrobe;
		CHECK(plan.m_presets.size() == 2);
		if (plan.m_presets.size() != 2)
			return;
		plan.m_name = "Seasons";
		plan.m_defaults = { { "everyday", "winter" }, { "swimming", "beach" } };
		published = plan;
		session.wardrobe_action(action::wardrobe_prepare);
		if (!wardrobe_idle(session))
			return;
		CHECK(status.m_wardrobe_review);
		session.wardrobe_action(action::wardrobe_publish);
		if (!wardrobe_idle(session))
			return;
		CHECK(status.m_convert_state == convert_state::done);
		check_group(status);
		session.edit_group(0, {}, 1); // ordinary Street row
		CHECK(!status.m_editing_group && !session.busy());
		session.edit_group(0);
		if (!wardrobe_idle(session))
			return;
		CHECK(status.m_editing_group && status.m_editing_preset.empty() && status.m_editing_model.empty());
		CHECK(status.m_wardrobe_step == wardrobe_step::none);
		session.edit_model(1);
		session.convert();
		CHECK(status.m_editing_group && status.m_editing_model.empty() && !status.m_ask_replace && !session.busy());
		session.wardrobe_action(action::edit_cancel);
		CHECK(!status.m_editing_group);
		session.edit_model(1);
		if (!wardrobe_idle(session))
			return;
		CHECK(!status.m_editing_group && status.m_models.size() == 3 && status.m_editing_model == status.m_models[1].m_model.m_folder);
		CHECK(session.form().m_name == "Street" && session.form().m_options == day);
		session.wardrobe_action(action::edit_cancel);
		session.choose_game(invented_sp_game(root));
		CHECK(status.m_games.at(status.m_game).m_id == game_id::silver_palace && status.m_model_groups.empty());
		session.edit_group(0, root / "mod");
		CHECK(!session.busy() && !status.m_editing_group && status.m_mod.empty());
	}

	CHECK(fs::is_directory(models / "_wardrobes"));
	if (!fs::is_directory(models / "_wardrobes"))
		return;
	fs::rename(models / "_wardrobes", root / "drafts");
	fs::create_directories(root / "shenhe");
	c_session session(converter, root / "scripts");
	session.choose_game(root / "game");
	const auto& status = session.status();
	check_group(status);
	session.edit_group(0, root / "shenhe");
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_mod_folder == root / "shenhe" && status.m_convert_state == convert_state::failed);
	CHECK(!status.m_editing_group && status.m_editing_preset.empty() && status.m_editing_model.empty());
	session.edit_group(0, root / "mod");
	if (!wardrobe_idle(session))
		return;
	auto& form = session.form();
	CHECK(status.m_editing_group && status.m_editing_preset.empty() && status.m_editing_model.empty());
	CHECK(status.m_mod_folder == root / "mod" && form.m_wardrobe == published);
	session.wardrobe_action(action::preset_edit, 1);
	CHECK(status.m_editing_group && status.m_editing_preset == "beach" && form.m_options == swim);
	form.m_options = day;
	session.wardrobe_action(action::edit_cancel);
	CHECK(status.m_editing_group && status.m_editing_preset.empty() && form.m_wardrobe == published);
	session.wardrobe_action(action::preset_edit, 0);
	CHECK(status.m_editing_group && status.m_editing_preset == "winter" && form.m_options == winter);
	form.m_options = day;
	session.wardrobe_action(action::edit_apply);
	published.m_presets.at(0).m_options.assign(day.begin(), day.end());
	CHECK(status.m_editing_group && status.m_editing_preset.empty() && form.m_wardrobe == published);
	session.wardrobe_action(action::edit_cancel);
	CHECK(!status.m_editing_group && status.m_editing_preset.empty() && status.m_editing_model.empty());
	if (!wardrobe_idle(session))
		return;
	CHECK(!status.m_ask_replace && !status.m_wardrobe_review && conversions.size() == 3 && rebuilds.size() == 2);

	session.edit_group(0);
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_editing_group && form.m_wardrobe == published);
	session.wardrobe_action(action::wardrobe_prepare);
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_wardrobe_review && status.m_editing_group);
	session.wardrobe_action(action::wardrobe_discard);
	CHECK(status.m_editing_group && !status.locked() && form.m_wardrobe == published && rebuilds.size() == 2);
	if (!publish_edit_wardrobe(session))
		return;
	CHECK(status.m_wardrobe_step == wardrobe_step::complete && !status.m_editing_group && !status.locked());
	CHECK(form.m_wardrobe == published && rebuilds.size() == 3);
	check_group(status);
	form.m_wardrobe.m_defaults.erase("everyday");
	session.update();
	CHECK(status.m_draft_dirty && status.m_wardrobe_step == wardrobe_step::none && !status.m_wardrobe_bytes);
	session.wardrobe_action(action::wardrobe_discard_draft);
	CHECK(!status.m_draft_dirty && form.m_wardrobe == published);

	const auto missing = models / published.m_character_id / wardrobe_model_id(published.m_id, "beach");
	CHECK(fs::is_directory(missing));
	if (!fs::is_directory(missing))
		return;
	fs::rename(missing, root / "moved");
	session.refresh();
	CHECK(status.m_models.size() == 2 && status.m_model_groups.empty());
	session.edit_group(0);
	CHECK(!session.busy() && !status.m_editing_group && status.m_editing_model.empty());
}

TEST(session_edit_group_selection) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	auto converter = publishing_converter(root);
	converter.m_unpack = unpack_zip;
	const std::vector<int> kit{ 0, 2, 0, 0, 0, 0, 0, 0, 0, 7, 0 };
	const std::vector<int> pool{ 0, 4, 3, 2, 0, 0, 3, 2, 1, 3, 0 };
	const std::vector<int> casual{ 0, 2, 2, 1, 0, 0, 3, 0, 0, 7, 0 };
	c_session session(converter, root / "scripts");
	if (!open_wardrobe(session, root))
		return;
	const auto& status = session.status();
	auto& form = session.form();
	auto& plan = form.m_wardrobe;
	save_preset(session, "Full Kit", kit);
	save_preset(session, "Swimming", pool);
	save_preset(session, "Chilling", casual);
	CHECK(plan.m_presets.size() == 3);
	if (plan.m_presets.size() != 3)
		return;
	plan.m_presets[0].m_contexts = { "combat", "honor" };
	plan.m_presets[1].m_contexts = { "swimming" };
	plan.m_defaults = { { "combat", "full_kit" }, { "swimming", "swimming" }, { "honor", "@original" } };
	const auto saved = plan;
	if (!publish_edit_wardrobe(session))
		return;
	const auto rows = status.m_model_groups.front().m_indices;
	CHECK(rows == std::vector<int>({ 1, 2, 0 }));
	if (rows.size() != 3)
		return;
	CHECK(std::ranges::all_of(status.m_models, &s_model_row::m_has_source));
	form.m_options = swim;
	session.edit_group(0, {}, rows[0]); // the last member supplies the known source
	CHECK(status.m_editing_group && status.m_editing_preset.empty() && !status.m_draft_dirty);
	CHECK(form.m_options == kit && form.m_wardrobe_state == 1 && plan == saved);
	session.wardrobe_action(action::preset_edit, 1);
	CHECK(status.m_editing_preset == "swimming" && form.m_options == pool && form.m_wardrobe_state == 2);
	form.m_options = day;
	session.wardrobe_action(action::edit_cancel);
	CHECK(status.m_editing_group && form.m_options == kit && form.m_wardrobe_state == 1 && plan == saved);
	session.wardrobe_action(action::edit_cancel);
	session.edit_group(0); // no explicit everyday default in the draft
	CHECK(status.m_editing_group && form.m_options == casual && form.m_wardrobe_state == 0);
	session.wardrobe_action(action::edit_cancel);

	fs::create_directories(root / "shenhe");
	session.open_mod(root / "shenhe");
	if (!wardrobe_idle(session))
		return;
	session.edit_group(0, {}, rows[1]);
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_mod == root / "mod" && status.m_editing_group && form.m_options == pool && form.m_wardrobe_state == 2);
	save_preset(session, "Poolside", pool);
	CHECK(plan.m_presets.size() == 4 && plan.m_presets.back().m_contexts == std::vector<std::string>{ "swimming" });
	session.wardrobe_action(action::edit_cancel);
	session.wardrobe_action(action::wardrobe_discard_draft);
	CHECK(plan == saved);
	if (plan != saved)
		return;

	// The draft, not the published manifest or the catalog position, owns hidden choices.
	std::swap(plan.m_presets[0], plan.m_presets[1]);
	plan.m_presets[0].m_options[4] = 1;
	plan.m_presets[0].m_name = "Renamed";
	auto changed = pool;
	changed[4] = 1;
	const auto dirty = plan;
	session.edit_group(0, {}, rows[1]);
	session.update();
	CHECK(status.m_editing_group && status.m_draft_dirty && plan == dirty && form.m_options == changed && form.m_wardrobe_state == 2);
	session.wardrobe_action(action::edit_cancel);
	plan.m_presets[0].m_id = "different";
	session.edit_group(0, {}, rows[1]);
	CHECK(!status.m_editing_group && status.m_convert_state == convert_state::failed && plan.m_presets[0].m_id == "different");
	session.wardrobe_action(action::wardrobe_discard_draft);
	CHECK(set_preset_context(plan, 0, "everyday", true));
	plan.m_defaults["everyday"] = "chilling";
	session.edit_group(0);
	CHECK(status.m_editing_group && form.m_options == casual && form.m_wardrobe_state == 0);
	session.wardrobe_action(action::edit_cancel);
	plan.m_presets[2].m_selected = false;
	const auto unchecked = plan;
	session.edit_group(0);
	CHECK(status.m_editing_group && form.m_options == kit && form.m_wardrobe_state == 0 && plan == unchecked);
	session.wardrobe_action(action::edit_cancel);
	session.edit_group(0, {}, rows[2]);
	CHECK(status.m_editing_group && form.m_options == casual && form.m_wardrobe_state == 0 && plan == unchecked);
	session.wardrobe_action(action::edit_cancel);
	session.wardrobe_action(action::wardrobe_discard_draft);

	CHECK(set_preset_context(plan, 2, "swimming", true));
	CHECK(set_preset_context(plan, 2, "everyday", false));
	session.edit_group(0); // no Normal assignments, use the first valid preset
	CHECK(status.m_editing_group && form.m_options == kit && form.m_wardrobe_state == 1);
	session.wardrobe_action(action::edit_cancel);
	CHECK(set_preset_context(plan, 0, "combat", false));
	session.wardrobe_action(action::preset_preview, 0);
	CHECK(form.m_options == kit && form.m_wardrobe_state == 3);
	session.wardrobe_action(action::wardrobe_discard_draft);

	c_session reopened(converter, root / "scripts");
	reopened.choose_game(root / "game");
	const auto& other = reopened.status();
	auto& restored = reopened.form();
	reopened.edit_group(0, root / "mod", 3);
	CHECK(!reopened.busy() && other.m_mod.empty() && !other.m_editing_group);
	reopened.edit_group(0, root / "shenhe", rows[1]);
	if (!wardrobe_idle(reopened))
		return;
	CHECK(other.m_convert_state == convert_state::failed && !other.m_editing_group);
	reopened.edit_group(0, root / "mod", rows[0]);
	CHECK(other.m_mod_state == mod_state::reading);
	reopened.cancel(); // wardrobe_inspection always succeeds, even after stop is requested
	CHECK(other.m_mod_state == mod_state::none && other.m_mod.empty());
	if (!wardrobe_idle(reopened))
		return;
	CHECK(other.m_mod_state == mod_state::none && !other.m_wardrobe_available && restored.m_options.empty());
	CHECK(!other.m_editing_group && other.m_editing_preset.empty());
	reopened.edit_group(0, root / "mod", rows[1]);
	if (!wardrobe_idle(reopened))
		return;
	CHECK(other.m_editing_group && restored.m_wardrobe == saved && restored.m_options == pool && restored.m_wardrobe_state == 2);
	reopened.wardrobe_action(action::preset_preview, 0);
	CHECK(restored.m_options == kit && restored.m_wardrobe_state == 1 && restored.m_wardrobe == saved);
	reopened.wardrobe_action(action::edit_cancel);
	const auto zip = root / "sample.zip";
	sp_zip(zip);
	reopened.edit_group(0, zip, rows[1]);
	CHECK(other.m_mod_state == mod_state::reading);
	reopened.cancel();
	if (!wardrobe_idle(reopened))
		return;
	CHECK(other.m_mod_state == mod_state::none && !other.m_mod_keep && !other.m_editing_group);
	reopened.edit_group(0, zip, rows[2]);
	if (wardrobe_idle(reopened)) {
		CHECK(other.m_mod == zip && other.m_mod_keep && other.m_editing_group && restored.m_wardrobe == saved);
		CHECK(restored.m_options == casual && restored.m_wardrobe_state == 0 && !other.m_draft_dirty);
	}
}

TEST(session_edit_draft_conflict) {
	const auto root = fs::absolute(work);
	if (!isolated_scripts(root))
		return;
	const auto converter = wardrobe_converter(root);
	c_session session(converter, root / "scripts");
	if (!open_wardrobe(session, root))
		return;
	const auto& status = session.status();
	save_preset(session, "City", day);
	session.wardrobe_action(action::wardrobe_prepare);
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_wardrobe_review);
	auto newer = session.form().m_wardrobe;
	newer.m_name = "Saved by another session";
	s_problem problem;
	CHECK(save_wardrobe_plan(models_folder(root / "scripts"), newer, status.m_inspection, problem));
	session.wardrobe_action(action::wardrobe_publish);
	if (!wardrobe_idle(session))
		return;
	CHECK(status.m_convert_state == convert_state::done && status.m_models.size() == 1 && status.m_convert_message.m_level == message_level::warning);
	CHECK(status.m_wardrobe_step == wardrobe_step::complete && !status.locked());
	CHECK(status.m_convert_message.m_text.starts_with("Wardrobe exported.") && !status.m_wardrobe_notes.empty());
	session.update();
	CHECK(status.m_draft_dirty && status.m_wardrobe_step == wardrobe_step::complete && status.m_wardrobe_bytes);
	session.form().m_wardrobe.m_presets.at(0).m_selected = false;
	session.update();
	CHECK(status.m_draft_dirty && status.m_wardrobe_step == wardrobe_step::none && !status.m_wardrobe_bytes);
	CHECK(status.m_convert_message.m_text.empty() && status.m_wardrobe_notes.empty());
	c_session reopened(converter, root / "scripts");
	if (open_wardrobe(reopened, root))
		CHECK(reopened.form().m_wardrobe == newer);
}

TEST(session_game_problems) {
	s_problem empty{ problem_kind::no_access };
	CHECK(mod_message(empty).m_text == "Windows does not allow reading this mod.");
	CHECK(convert_message(empty, {}).m_text == "Windows does not allow writing into the scripts folder.");
	empty.m_text = "File access failed.";
	CHECK(mod_message(empty).m_text == "Windows does not allow reading this mod.");
	CHECK(convert_message(empty, {}).m_text == "Windows does not allow writing into the scripts folder.");
	empty.m_detail = "cannot open 'C:" "\\Us" "ers\\O'Brien\\file.dat', Windows error 5";
	CHECK(mod_message(empty).m_text == "File access failed: cannot open '(path)', Windows error 5.");
	CHECK(convert_message(empty, {}).m_text == mod_message(empty).m_text);
	CHECK(details_text({ empty }, {}).ends_with("cannot open '(path)', Windows error 5"));

	const s_problem missing{ problem_kind::game_unreadable };
	CHECK(mod_message(missing).m_text == "Genshin's files could not be read.");
	CHECK(convert_message(missing, "D:").m_text == mod_message(missing).m_text);
	CHECK(game_message(game_state::unreadable, {}).m_text.find("config.ini") != std::string::npos);
	const s_problem changed{ problem_kind::game_unreadable, {}, 0, "the game was updated meanwhile" };
	CHECK(convert_message(changed, {}).m_text == "Genshin was updated while this app was open. Choose the mod again.");

	const s_problem mesh{ problem_kind::game_unreadable, "Outfit", 0, "the game renderer Body has 2 material slots for 3 mesh parts" };
	const auto message = mod_message(mesh);
	CHECK(message.m_level == message_level::warning && message.m_text == "Genshin (Outfit): " + mesh.m_detail + ".");
	CHECK(convert_message(mesh, "D:").m_text == message.m_text);
	const std::string path = "C:" "\\Us" "ers\\somebody\\files\\probe.blk";
	const s_problem denied{ problem_kind::no_access, path, 14, "access denied to \"" + path + "\", error 5" };
	const auto failure = convert_message(denied, "D:");
	CHECK(failure.m_level == message_level::error && failure.m_text == "File access failed (probe.blk, line 14): access denied to \"(path)\", error 5.");
	CHECK(mod_message(denied).m_text == failure.m_text && place_text(denied).empty());
	const auto details = details_text({ denied }, {});
	CHECK(details.find("somebody") == std::string::npos && details.find("line 14") != std::string::npos && details.find("error 5") != std::string::npos);
	const s_problem written{ problem_kind::no_access, {}, 0, "cannot open a saved preview file", true, "The saved preview could not be opened." };
	CHECK(convert_message(written, {}).m_text == written.m_text);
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
