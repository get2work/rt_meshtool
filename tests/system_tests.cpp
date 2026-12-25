// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <Windows.h>
#include <fstream>

#include "system/files.h"
#include "system/game_folder.h"
#include "system/scripts_folder.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

static void test_find(const fs::path& work) {
	const auto scripts = work / L"scripts \u6a21\u578b"; // not every folder has a latin name
	const auto deep = scripts / "tools" / "converter";
	fs::create_directories(deep);
	CHECK(find_scripts_folder(deep) != scripts);

	std::ofstream(deep / "rt_genshin") << "a file, not the folder";
	CHECK(find_scripts_folder(deep) != deep);

	fs::create_directories(scripts / "rt_genshin");
	CHECK(find_scripts_folder(scripts) == scripts);
	CHECK(find_scripts_folder(deep) == scripts);
	CHECK(find_scripts_folder(scripts / "rt_genshin") == scripts);

	fs::create_directories(scripts / "tools" / "rt_genshin");
	CHECK(find_scripts_folder(deep) == scripts / "tools"); // the nearest one

	CHECK(!find_scripts_folder({}));
	CHECK(!find_scripts_folder(work.root_path()) || fs::is_directory(work.root_path() / "rt_genshin"));

	CHECK(fs::exists(program_folder() / "rt_meshtool_tests.exe"));
}

static void test_open(const fs::path& work) {
	const auto scripts = work / "open", models = models_folder(scripts);
	fs::create_directories(scripts / "rt_genshin");
	CHECK(open_scripts_folder({}).m_state == folder_state::empty);
	CHECK(open_scripts_folder(work / "nothing here").m_state == folder_state::gone);

	auto opened = open_scripts_folder(scripts);
	CHECK(opened.m_state == folder_state::good && opened.m_path == scripts);
	CHECK(fs::is_directory(models));
	CHECK(fs::is_empty(models)); // the file it tried is gone
	for (const auto& inside : { scripts / "rt_genshin", models })
		CHECK(open_scripts_folder(inside).m_path == scripts);

	// the test folder lies in the build folder, and that can lie in a scripts folder
	const auto wrong = open_scripts_folder(work / "..");
	CHECK(wrong.m_state == folder_state::wrong || find_scripts_folder(work / ".."));

	// a file where the folder should be: nothing can be written below it
	fs::remove(models);
	std::ofstream(models) << "a file";
	CHECK(open_scripts_folder(scripts).m_state == folder_state::no_access);

	// refused before anybody asks that server
	const auto start = GetTickCount64();
	CHECK(open_scripts_folder(LR"(\\nobody.invalid\share\scripts)").m_state == folder_state::network);
	CHECK(GetTickCount64() - start < 500);
	CHECK(is_remote(LR"(\\?\UNC\nobody\share)"));
	CHECK(is_remote("//nobody/share"));
	CHECK(!is_remote(work));
	CHECK(!is_remote(LR"(\\?\)" + fs::absolute(work).native()));
}

static void test_games(const fs::path& work) {
	const auto folder = work / "Genshin Impact" / "Genshin Impact game";
	fs::create_directories(folder);
	CHECK(!read_game(folder));
	CHECK(!read_game({}));
	std::ofstream(folder / "GenshinImpact.exe") << "invented";
	CHECK(!read_game(folder)); // without its data it is not installed
	fs::create_directories(folder / "GenshinImpact_Data");

	CHECK(read_game(folder) && read_game(folder)->m_version.empty());
	std::ofstream(folder / "config.ini", std::ios::binary) << "[General]\r\nwpf_game_version=9.9.9\r\ngame_version=1.2.3\r\nchannel=1\r\n";
	const auto game = read_game(folder.parent_path()); // the launcher's folder
	CHECK(game && game->m_folder == folder && game->m_edition == game_edition::global && game->m_version == "1.2.3");
	CHECK(game && game_name(*game) == "Global 1.2.3");
	std::ofstream(folder / "config.ini", std::ios::binary) << "game_version=<script>";
	CHECK(read_game(folder)->m_version.empty());

	const auto china = work / "china";
	fs::create_directories(china / "YuanShen_Data");
	std::ofstream(china / "YuanShen.exe") << "invented";
	CHECK(read_game(china) && read_game(china)->m_edition == game_edition::china);

	for (const auto& found : find_games()) // whatever this pc has
		CHECK(read_game(found.m_folder));
}

static void test_paths(const fs::path& work) {
	const std::string path = "D:" "\\Games\\Perception\\my scripts";
	const auto up_to = [&](size_t length) { return short_path(path, [length](std::string_view text) { return text.size() <= length; }); };
	CHECK(up_to(100) == path);
	CHECK(up_to(path.size() - 1) == "D:" "\\...\\Perception\\my scripts");
	CHECK(up_to(20) == "D:" "\\...\\my scripts");
	CHECK(up_to(3) == "D:" "\\...\\my scripts"); // the last one always stays
	CHECK(short_path("scripts", [](std::string_view) { return false; }) == "scripts");

	const std::string text = "\xe7\x94\xb3\xe9\xb9\xa4 \xf0\x9f\x90\x9f";
	CHECK(from_utf8(text) == L"\u7533\u9e64 \U0001f41f");
	CHECK(to_utf8(from_utf8(text)) == text);
	CHECK(to_utf8(L"").empty() && from_utf8("").empty());

	const auto file = work / "small.txt";
	std::ofstream(file) << "12345";
	CHECK(read_file(file, 5) == "12345");
	CHECK(!read_file(file, 4));
	CHECK(!read_file(work, 100));
	CHECK(!read_file(work / "nothing", 100));
	CHECK(random_name().size() == 8 && random_name() != random_name());
}

TEST(system) {
	test_find(work);
	test_open(work);
	test_games(work);
	test_paths(work);
}
