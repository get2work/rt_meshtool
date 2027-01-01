// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <Windows.h>
#include <cstdlib>
#include <fstream>
#include <memory>

#include "core/json.h"
#include "sp_fixtures.h"
#include "system/files.h"
#include "system/game_folder.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

TEST(sp_game_folder_content_only) {
	const auto root = work / "SilverPalace";
	const auto win64 = root / "Binaries" / "Win64";
	sp_fixture::game(root);
	fs::rename(root / "Saved", work / "unused");
	CHECK(!read_game(root));
	CHECK(!read_game(win64));
	fs::create_directories(root / "Content" / "Paks");
	const auto check_root = [&](const fs::path& selected) {
		const auto game = read_game(selected);
		CHECK(game && game->m_id == game_id::silver_palace && game->m_folder == root && game->m_version == "12345678_ABCDEF01");
	};
	check_root(root);
	check_root(win64);
	check_root(work);
	std::ofstream(work / "SilverPalaceClient.exe") << "wrapper";
	check_root(work);

	std::ofstream(root / "Saved") << "not a directory";
	CHECK(!read_game(root));
	CHECK(!read_game(win64));
	CHECK(!read_game(work));
}

TEST(sp_game_folder_launcher) {
	const auto root = fs::absolute(work);
	const auto game = root / "Some Games" / "SilverPalace", settings = root / "binding.dat";
	sp_fixture::game(game);
	const auto noted = [&](const std::string& text) {
		std::ofstream(settings, std::ios::binary) << text;
		const auto found = launcher_game(settings);
		return found && found->m_id == game_id::silver_palace && found->m_folder == game;
	};
	CHECK(!launcher_game(settings)); // no launcher
	const auto folder = json_text(to_text(game.parent_path()));
	CHECK(noted("[{\"SilverPalacerPath\":" + folder + ",\"version\":1}]\n0123abcd"));
	CHECK(noted("[{\"lang\":\"en_US\"},{\"SilverPalacerPath\":" + folder + "}]"));
	CHECK(!noted("[{\"SilverPalacerPath\":" + json_text(to_text(root)) + "}]")); // uninstalled meanwhile
	for (const auto* text : { "", "[]", "[1, null]", "{\"SilverPalacerPath\": 5}", "[{\"SilverPalacerPath\":\"\"}]", "no json" })
		CHECK(!noted(text));
}

TEST(sp_game_folder_remembered) {
	const auto root = fs::absolute(work);
	const auto game = root / L"\u6e38\u620f" / "SilverPalace", scripts = root / "scripts";
	sp_fixture::game(game);
	fs::create_directories(scripts / "rt_sp");
	CHECK(!remembered_game(scripts));
	remember_game(scripts, read_game(game).value());
	const auto found = remembered_game(scripts);
	CHECK(found && found->m_folder == game);
	fs::rename(game, root / "gone");
	CHECK(!remembered_game(scripts));
}

TEST(sp_game_folder_remembered_link) {
	const auto root = fs::absolute(work), scripts = root / "scripts";
	const auto first = root / "first", second = root / "second", foreign = root / "foreign.txt";
	sp_fixture::game(first);
	sp_fixture::game(second);
	const auto record = scripts / "rt_sp" / "game_folder.txt";
	fs::create_directories(record.parent_path());
	const auto bytes = to_text(first) + "\n";
	std::ofstream(foreign, std::ios::binary) << bytes;
	fs::create_hard_link(foreign, record);
	CHECK(!remembered_game(scripts));
	remember_game(scripts, read_game(second).value());
	CHECK(fs::equivalent(record, foreign) && fs::hard_link_count(foreign) == 2);
	CHECK(read_file(foreign, 65536) == bytes);
}

TEST(sp_game_folder_remembered_update) {
	const auto root = fs::absolute(work), scripts = root / "scripts";
	const auto first = root / "first", second = root / L"\u6e38\u620f";
	sp_fixture::game(first);
	sp_fixture::game(second);
	const auto record = scripts / "rt_sp" / "game_folder.txt";
	fs::create_directories(record.parent_path());
	remember_game(scripts, read_game(first).value());
	const auto next = read_game(second).value();
	const auto bytes = to_text(first) + "\n";
	CHECK(read_file(record, 65536) == bytes);
	// Permit in-place writes, but deny the rename needed for a safe update.
	const auto locked = CreateFileW(record.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
	CHECK(locked != INVALID_HANDLE_VALUE);
	if (locked != INVALID_HANDLE_VALUE) {
		const std::unique_ptr<void, decltype(&CloseHandle)> held(locked, &CloseHandle);
		remember_game(scripts, next);
		CHECK(read_file(record, 65536) == bytes);
	}
	fs::rename(first, root / "moved");
	remember_game(scripts, next);
	CHECK(read_file(record, 65536) == to_text(second) + "\n");
	const auto found = remembered_game(scripts);
	CHECK(found && found->m_folder == second);
	const auto extra = bytes + "other data\n";
	std::ofstream(record, std::ios::binary) << extra;
	remember_game(scripts, next);
	CHECK(read_file(record, 65536) == extra);
	for (const auto& item : fs::directory_iterator(record.parent_path()))
		CHECK(item.path() == record);
}

TEST(sp_game_folder_remembered_redirect) {
	const auto root = fs::absolute(work), scripts = root / "scripts", other = root / "other";
	const auto first = root / "first", second = root / "second";
	sp_fixture::game(first);
	sp_fixture::game(second);
	const auto foreign = other / "rt_sp" / "game_folder.txt";
	fs::create_directories(foreign.parent_path());
	const auto bytes = to_text(first) + "\n";
	std::ofstream(foreign, std::ios::binary) << bytes;
	for (const auto& junction : { scripts, scripts / "rt_sp" }) {
		fs::create_directories(junction.parent_path());
		const auto target = junction == scripts ? other : foreign.parent_path();
		const auto command = L"mklink /J \"" + junction.native() + L"\" \"" + target.native() + L"\" >nul";
		if (root.native().find_first_of(L"%!") != std::wstring::npos || _wsystem(command.c_str()) != 0) {
			CHECK(!"the junction could not be made");
			return;
		}
		CHECK(!remembered_game(scripts));
		remember_game(scripts, read_game(second).value());
		CHECK(read_file(foreign, 65536) == bytes);
		CHECK(RemoveDirectoryW(junction.c_str()));
	}
}

TEST(sp_game_folder_copies) {
	sp_fixture::game(work);
	const auto game = read_game(work).value();
	CHECK(!in_packages(game, { "made.ucas" })); // also without Saved\Paks
	fs::create_directories(work / "Saved" / "Paks" / "more");
	std::ofstream(work / "Saved" / "Paks" / "more" / "Made.ucas") << "copy";
	CHECK(in_packages(game, { "made.pak", "made.ucas" }) && !in_packages(game, { "made.pak" }) && !in_packages(game, {}));
}

TEST(sp_game_folder_invalid_pe) {
	const auto exe = work / "Binaries" / "Win64" / "SilverPalaceClient-Win64-Shipping.exe";
	const auto rejected = [&](std::streamoff offset, uint16_t value) {
		sp_fixture::game(work);
		std::fstream file(exe, std::ios::in | std::ios::out | std::ios::binary);
		file.exceptions(std::ios::failbit | std::ios::badbit);
		file.seekp(offset).write(reinterpret_cast<const char*>(&value), sizeof(value));
		file.close();
		const auto game = read_game(work);
		return game && game->m_version.empty();
	};
	CHECK(rejected(0x84, IMAGE_FILE_MACHINE_I386));
	CHECK(rejected(0x94, 0));
	CHECK(rejected(0x94, 0xef));
	CHECK(rejected(0x94, 0xf1));
	CHECK(rejected(0x98, IMAGE_NT_OPTIONAL_HDR32_MAGIC));
	CHECK(rejected(0x104, 17)); // more directories than fit in the optional header
	CHECK(rejected(0x86, 0));
	CHECK(rejected(0x86, 4)); // section table exceeds SizeOfHeaders
	CHECK(rejected(0x86, 97));

	sp_fixture::game(work);
	fs::resize_file(exe, 0x1af); // one byte short of the section table
	const auto truncated = read_game(work);
	CHECK(truncated && truncated->m_version.empty());
	fs::resize_file(exe, 0xdc); // timestamp and checksum alone are not enough
	const auto partial = read_game(work);
	CHECK(partial && partial->m_version.empty());
}

TEST(sp_game_folder_invalid_entries) {
	const auto root = work / "SilverPalace";
	const auto win64 = root / "Binaries" / "Win64";
	const auto exe = win64 / "SilverPalaceClient-Win64-Shipping.exe";
	sp_fixture::game(root);
	CHECK(read_game(root));
	CHECK(!read_game(root.native() + L'\0' + L"hidden"));
	CHECK(!read_game(root.native() + L":stream"));
	fs::create_directory(work / "SilverPalaceClient.exe");
	CHECK(!read_game(work));
	fs::create_directory(root / "Content");
	std::ofstream(root / "Content" / "Paks") << "not a directory";
	CHECK(!read_game(root));
	fs::rename(root / "Content", work / "unused");

	// A file that cannot be opened is not a checked PE with an unreadable header.
	const auto locked = CreateFileW(exe.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	CHECK(locked != INVALID_HANDLE_VALUE);
	if (locked != INVALID_HANDLE_VALUE) {
		const std::unique_ptr<void, decltype(&CloseHandle)> file(locked, &CloseHandle);
		CHECK(!read_game(root));
		CHECK(!read_game(win64));
	}
	CHECK(read_game(root));
	fs::rename(root / "Binaries", root / "Elsewhere");
	CHECK(!read_game(root / "Elsewhere" / "Win64"));
	CHECK(!read_game(root));
}
