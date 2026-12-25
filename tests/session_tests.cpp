// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <fstream>
#include <functional>
#include <thread>

#include "demo/pretend.h"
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
}
