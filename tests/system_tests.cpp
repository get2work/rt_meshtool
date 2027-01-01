// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <Windows.h>
#include <cstdlib>
#include <fstream>

#include "sp_fixtures.h"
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

static void write_fake_pe(const fs::path& exe, size_t size = 0x200) {
	auto bytes = sp_fixture::fake_pe(0x04030201, 0x08070605);
	bytes.resize(size);
	std::ofstream(exe, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

static void test_silver_palace(const fs::path& work) {
	const auto root = work / "Silver Palace";
	const auto binaries = root / "Binaries" / "Win64";
	const auto saved = root / "Saved" / "PersistentDownloadDir" / "Paks";
	fs::create_directories(binaries);
	fs::create_directories(saved);
	CHECK(!read_game(root)); // without exe it is not installed

	write_fake_pe(binaries / "SilverPalaceClient-Win64-Shipping.exe");
	const auto game = read_game(root);
	CHECK(game && game->m_id == game_id::silver_palace && game->m_folder == root);
	CHECK(game && game->m_version == "04030201_08070605");
	CHECK(game && game_name(*game) == "Silver Palace 04030201_08070605");

	const auto from_binaries = read_game(binaries);
	CHECK(from_binaries && from_binaries->m_folder == root && from_binaries->m_id == game_id::silver_palace);

	const auto wrapper = root / "SilverPalaceClient.exe";
	std::ofstream(wrapper) << "wrapper";
	const auto from_wrapper = read_game(root);
	CHECK(from_wrapper && from_wrapper->m_folder == root);

	// wrapper path: folder is outer install dir holding SilverPalaceClient.exe, real game is folder/SilverPalace
	const auto outer_wrapper = work / "SP Install";
	const auto sp_root = outer_wrapper / "SilverPalace";
	const auto sp_binaries = sp_root / "Binaries" / "Win64";
	const auto sp_saved = sp_root / "Saved" / "PersistentDownloadDir" / "Paks";
	fs::create_directories(sp_binaries);
	fs::create_directories(sp_saved);
	write_fake_pe(sp_binaries / "SilverPalaceClient-Win64-Shipping.exe");
	std::ofstream(outer_wrapper / "SilverPalaceClient.exe") << "wrapper";
	const auto from_outer_wrapper = read_game(outer_wrapper);
	CHECK(from_outer_wrapper && from_outer_wrapper->m_folder == sp_root && from_outer_wrapper->m_id == game_id::silver_palace);

	// no-wrapper fallback: outer install dir without wrapper, read_game falls through to folder/"SilverPalace"
	const auto outer_plain = work / "SP Plain";
	const auto sp2_root = outer_plain / "SilverPalace";
	const auto sp2_binaries = sp2_root / "Binaries" / "Win64";
	const auto sp2_saved = sp2_root / "Saved" / "PersistentDownloadDir" / "Paks";
	fs::create_directories(sp2_binaries);
	fs::create_directories(sp2_saved);
	write_fake_pe(sp2_binaries / "SilverPalaceClient-Win64-Shipping.exe");
	const auto from_plain = read_game(outer_plain);
	CHECK(from_plain && from_plain->m_folder == sp2_root && from_plain->m_id == game_id::silver_palace);

	const auto genshin = work / "Genshin Impact" / "Genshin Impact game";
	fs::create_directories(genshin / "GenshinImpact_Data");
	std::ofstream(genshin / "GenshinImpact.exe") << "invented";
	const auto genshin_game = read_game(genshin);
	CHECK(genshin_game && genshin_game->m_id == game_id::genshin && genshin_game->m_folder == genshin);

	const auto scripts = work / "scripts";
	fs::create_directories(scripts / "rt_sp");
	CHECK(find_scripts_folder(scripts / "rt_sp") == scripts);
	CHECK(models_folder(scripts, game_id::genshin) == scripts / "rt_genshin" / "models");
	CHECK(models_folder(scripts, game_id::silver_palace) == scripts / "rt_sp" / "assets" / "models");
	CHECK(earlier_models_folder(scripts) == scripts / "rt_sp" / "models");
	CHECK(models_folder(scripts) == scripts / "rt_genshin" / "models");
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

static void test_large_pe(const fs::path& work) {
	const auto root = work / "Large PE";
	const auto binaries = root / "Binaries" / "Win64";
	const auto saved = root / "Saved" / "PersistentDownloadDir" / "Paks";
	fs::create_directories(binaries);
	fs::create_directories(saved);
	write_fake_pe(binaries / "SilverPalaceClient-Win64-Shipping.exe", 8192);
	const auto game = read_game(root);
	CHECK(game && game->m_id == game_id::silver_palace && game->m_folder == root);
	CHECK(game && game->m_version == "04030201_08070605");
}

TEST(title_nested_scripts) {
	constexpr auto gi = game_id::genshin, sp = game_id::silver_palace;
	for (const auto id : { gi, sp }) {
		const auto other = id == gi ? sp : gi;
		const auto outer = fs::absolute(work) / (id == gi ? "gi" : "sp");
		const auto inner = outer / "tools", start = inner / "converter";
		const auto models = models_folder(outer, id), unrelated = models_folder(inner, other);
		fs::create_directories(models.parent_path());
		fs::create_directories(unrelated.parent_path());
		fs::create_directories(start);
		CHECK(find_scripts_folder(start) == inner);
		CHECK(find_scripts_folder(start, other) == inner);
		CHECK(find_scripts_folder(start, id) == outer);
		CHECK(!find_scripts_folder(start, static_cast<game_id>(255)));
		CHECK(!fs::exists(models) && !fs::exists(unrelated));
		if (id == sp)
			CHECK(!is_sp_output(models, outer));

		const auto opened = open_scripts_folder(start, id);
		CHECK(opened.m_state == folder_state::good && opened.m_path == outer);
		CHECK(fs::is_directory(models) && fs::is_empty(models));
		CHECK(!fs::exists(unrelated) && !fs::exists(models_folder(inner, id).parent_path()));
		CHECK(!fs::exists(models_folder(outer, other).parent_path()));

		const auto nested = unrelated.parent_path() / "nested";
		fs::create_directories(models_folder(nested, id).parent_path());
		CHECK(find_scripts_folder(nested, id) == nested);
		CHECK(open_scripts_folder(nested, id).m_state == folder_state::no_access);
		CHECK(!fs::exists(models_folder(nested, id)) && !fs::exists(unrelated));
	}
}

TEST(title_paths) {
	constexpr auto sp = game_id::silver_palace;
	const auto scripts = fs::absolute(work) / "scripts", title = scripts / "rt_sp";
	const auto models = models_folder(scripts, sp), gi = models_folder(scripts);
	const auto game = fs::absolute(work) / "game";
	fs::create_directories(game);
	CHECK(!is_sp_output(models, game));
	fs::create_directories(title);
	const auto ancestor = find_scripts_folder(title, game_id::genshin);
	CHECK(!ancestor);
	if (ancestor)
		return; // never probe a scripts folder outside the fixture
	const auto bootstrap = open_scripts_folder(title);
	CHECK(bootstrap.m_state == folder_state::wrong && bootstrap.m_path == scripts);
	CHECK(!fs::exists(gi.parent_path()) && !fs::exists(models));
	CHECK(is_sp_output(models, game) && is_sp_output(models / "hero" / "new", {}));
	CHECK(!fs::exists(models));
	CHECK(!is_sp_output(title, game) && !is_sp_output(gi, game));
	CHECK(!is_sp_output(title / "models-old", game));
	CHECK(!is_sp_output(title / "models", game) && !is_sp_output(title / "assets", game) && !is_sp_output(title / "assets" / "icons", game));
	CHECK(!is_sp_output("rt_sp/assets/models", game));
	CHECK(!is_sp_output(models / "missing" / ".." / "out", game));
	CHECK(!is_sp_output(models / ".. " / "out", game));
	CHECK(!is_sp_output(models / "hero:stream", game));
	CHECK(!is_sp_output(models / "missing" / "NUL.txt", game));
	CHECK(!is_sp_output(LR"(\\nobody.invalid\share\rt_sp\assets\models)", game));
	CHECK(!is_sp_output(LR"(\\?\)" + models.native(), game));
	CHECK(!is_sp_output(LR"(\\.\)" + models.native(), game));
	CHECK(!is_sp_output(models, scripts) && !is_sp_output(models, models));
	CHECK(!is_sp_output(models, models / "game"));
	CHECK(is_sp_output(models, title / "models-other"));

	fs::create_directory(gi.parent_path());
	const auto opened = open_scripts_folder(title, sp);
	CHECK(opened.m_state == folder_state::good && opened.m_path == scripts);
	CHECK(fs::is_directory(models) && fs::is_empty(models) && !fs::exists(gi));
	for (const auto& picked : { title / "assets", models }) { // also one that was chosen too deep
		const auto deep = open_scripts_folder(picked, sp);
		CHECK(deep.m_state == folder_state::good && deep.m_path == scripts);
	}
	CHECK(!fs::exists(models / "rt_sp") && !fs::exists(title / "models"));
	std::ofstream(models / "file") << "not a directory";
	CHECK(!is_sp_output(models / "file", game) && !is_sp_output(models / "file" / "below", game));
	CHECK(!is_sp_output(models / "new", scripts / "RT_SP" / "ASSETS" / "MODELS"));
	CHECK(open_scripts_folder(scripts).m_state == folder_state::good && fs::is_directory(gi));

	const auto linked = scripts / "link", second = scripts / "second", third = scripts / "third";
	fs::create_directories(models_folder(second, sp).parent_path());
	fs::create_directories(third / "rt_sp");
	fs::create_directory(linked);
	for (const auto& junction : { linked / "rt_sp", third / "rt_sp" / "assets", models_folder(second, sp), models / "redirect", fs::absolute(work) / "alias" }) {
		const auto destination = junction.filename() == "alias" ? scripts : gi;
		const auto command = L"mklink /J \"" + junction.native() + L"\" \"" + destination.native() + L"\" >nul";
		if (_wsystem(command.c_str()) != 0) {
			CHECK(!"the junction could not be made");
			return;
		}
		if (junction.filename() == "rt_sp") {
			CHECK(open_scripts_folder(linked, sp).m_state != folder_state::good);
			CHECK(!is_sp_output(junction / "assets" / "models", game) && !fs::exists(gi / "assets"));
		} else if (junction.filename() == "assets") {
			CHECK(open_scripts_folder(third, sp).m_state != folder_state::good);
			CHECK(!is_sp_output(junction / "models", game) && !fs::exists(gi / "models"));
		} else if (junction.filename() == "models") {
			CHECK(open_scripts_folder(second, sp).m_state != folder_state::good);
			CHECK(!is_sp_output(junction, game));
		} else if (junction.filename() == "alias") {
			CHECK(open_scripts_folder(junction, sp).m_state != folder_state::good);
			CHECK(!is_sp_output(models_folder(junction, sp) / "missing", game));
		} else {
			CHECK(!is_sp_output(junction / "missing", game));
		}
		CHECK(RemoveDirectoryW(junction.c_str()));
	}
	CHECK(fs::is_empty(gi));
}

TEST(title_pe) {
	const auto binaries = work / "Binaries" / "Win64";
	fs::create_directories(binaries);
	fs::create_directories(work / "Saved" / "PersistentDownloadDir" / "Paks");
	const auto exe = binaries / "SilverPalaceClient-Win64-Shipping.exe";
	write_fake_pe(exe);
	const auto exact = read_game(work);
	CHECK(exact && exact->m_version == "04030201_08070605");
	fs::resize_file(exe, 0xDB);
	const auto truncated = read_game(work);
	CHECK(truncated && truncated->m_version.empty());
	write_fake_pe(exe);
	std::fstream(exe, std::ios::in | std::ios::out | std::ios::binary).seekp(0x3C).write("\xff\xff\xff\xff", 4);
	const auto overflow = read_game(work);
	CHECK(overflow && overflow->m_version.empty());
}

TEST(system) {
	test_find(work);
	test_open(work);
	test_games(work);
	test_silver_palace(work);
	test_large_pe(work);
	test_paths(work);
}
