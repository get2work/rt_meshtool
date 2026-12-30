// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <Windows.h>
#include <fstream>
#include <memory>

#include "sp_fixtures.h"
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
