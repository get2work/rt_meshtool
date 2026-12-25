// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <Windows.h>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include <miniz.h>

#include "system/files.h"
#include "system/zip.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

namespace {
	struct s_packed {
		std::string m_name;
		std::string m_content;
	};
}

static std::string make_zip(const std::vector<s_packed>& files) {
	mz_zip_archive archive{};
	void* data = nullptr;
	size_t size = 0;
	bool good = mz_zip_writer_init_heap(&archive, 0, 0);
	for (const auto& file : files)
		good = good && mz_zip_writer_add_mem(&archive, file.m_name.c_str(), file.m_content.data(), file.m_content.size(), MZ_BEST_COMPRESSION);
	good = good && mz_zip_writer_finalize_heap_archive(&archive, &data, &size);
	CHECK(good);
	std::string result(static_cast<const char*>(data), size);
	mz_free(data);
	mz_zip_writer_end(&archive);
	return result;
}

static fs::path write(const fs::path& path, const std::string& content) {
	std::ofstream(path, std::ios::binary) << content;
	return path;
}

static size_t entries_in(const fs::path& folder) {
	size_t count = 0;
	for ([[maybe_unused]] const auto& entry : fs::recursive_directory_iterator(folder))
		++count;
	return count;
}

// in the central directory and in front of the file, or miniz sees that the two differ
static std::string patched(std::string zip, size_t local, size_t central, uint16_t value) {
	for (const auto& [mark, offset] : { std::pair(std::string("PK\x03\x04"), local), std::pair(std::string("PK\x01\x02"), central) })
		for (size_t at = zip.find(mark); at != zip.npos; at = zip.find(mark, at + 1)) {
			zip[at + offset] = static_cast<char>(value);
			zip[at + offset + 1] = static_cast<char>(value >> 8);
		}
	return zip;
}

TEST(zip_good) {
	const auto models = work / "models";
	fs::create_directories(models);
	const std::string large(3000000, 'x');
	const auto zip = write(work / L"mod \u6a21\u578b.zip", make_zip({ { "Outfit/", "" }, { "Outfit/a.ini", "[one]" }, { "Outfit\\deep\\b.buf", large }, { "\xe6\xa8\xa1.txt", "" } }));
	{
		const auto unpacked = unpack_zip(zip, models, {});
		CHECK(unpacked.m_status == unpack_status::done);
		CHECK(unpacked.m_folder.filename() == L"mod \u6a21\u578b" && unpacked.m_folder.parent_path().parent_path() == models);
		CHECK(read_file(unpacked.m_folder / "Outfit" / "a.ini", 100) == "[one]");
		CHECK(read_file(unpacked.m_folder / "Outfit" / "deep" / "b.buf", large.size()) == large);
		CHECK(fs::exists(unpacked.m_folder / L"\u6a21.txt"));

		// a second window that starts now leaves it alone
		tidy_unpacked(models);
		CHECK(fs::exists(unpacked.m_folder / "Outfit" / "a.ini"));
		const auto copy = unpacked;
	}
	CHECK(entries_in(models) == 0);
	CHECK(fs::exists(zip));

	std::stop_source stop;
	stop.request_stop();
	CHECK(unpack_zip(zip, models, stop.get_token()).m_status == unpack_status::cancelled);
	CHECK(entries_in(models) == 0);
}

TEST(zip_names) {
	const auto models = work / "models";
	fs::create_directories(models);
	for (const auto* const name : { "../out.txt", "a/../../out.txt", "a/..", "..\\out.txt", "C:" "/out.txt", "C:out.txt", "\\\\server\\out.txt", "a//b", "./a", "a.txt:stream", "a?", "nul", "a/COM1.txt",
			"NUL .txt", "lpt\xc2\xb9.txt", "a.", "a ", "a\nb", "CONIN$/../x" }) {
		const auto status = unpack_zip(write(work / "bad.zip", make_zip({ { "good.txt", "1" }, { name, "2" } })), models, {}).m_status;
		CHECK(status == unpack_status::not_supported);
		if (status != unpack_status::not_supported)
			std::printf("  the name was %s\n", name);
		CHECK(entries_in(models) == 0);
	}
	// miniz's writer refuses a leading slash
	auto absolute = make_zip({ { "xout.txt", "1" } });
	for (size_t at = absolute.find("xout.txt"); at != absolute.npos; at = absolute.find("xout.txt"))
		absolute[at] = '/';
	CHECK(unpack_zip(write(work / "bad.zip", absolute), models, {}).m_status == unpack_status::not_supported);
	CHECK(entries_in(work) == 2); // the folder and the zip

	// the same file twice, also in other letters, and a file that is a folder too
	for (const auto& files : { std::vector<s_packed>{ { "a.txt", "1" }, { "A.TXT", "2" } }, std::vector<s_packed>{ { "a", "1" }, { "a/b", "2" } } })
		CHECK(unpack_zip(write(work / "bad.zip", make_zip(files)), models, {}).m_status == unpack_status::damaged);
	CHECK(entries_in(models) == 0);
}

TEST(zip_limits) {
	const auto models = work / "models";
	fs::create_directories(models);
	const auto zip = write(work / "large.zip", make_zip({ { "a", std::string(1000000, 'a') }, { "b", std::string(1000000, 'b') } }));
	const auto status = [&](const s_unpack_limits& limits) { return unpack_zip(zip, models, {}, limits).m_status; };
	CHECK(status({}) == unpack_status::done);
	CHECK(status({ .m_files = 1 }) == unpack_status::too_large);
	CHECK(status({ .m_files = 2, .m_bytes = 2000000 }) == unpack_status::done);
	CHECK(status({ .m_bytes = 1999999 }) == unpack_status::too_large);
	CHECK(status({ .m_free_bytes = 1000, .m_ratio = 100 }) == unpack_status::too_large);
	CHECK(entries_in(models) == 0);

	// it says 10 bytes and holds more
	auto liar = make_zip({ { "a", std::string(100000, 'a') } });
	liar = patched(liar, 22, 24, 10);
	liar = patched(liar, 24, 26, 0);
	CHECK(unpack_zip(write(zip, liar), models, {}).m_status == unpack_status::damaged);
	CHECK(entries_in(models) == 0);
}

TEST(zip_damaged) {
	const auto models = work / "models";
	fs::create_directories(models);
	const auto good = make_zip({ { "a.txt", "some text that is packed, some text that is packed" }, { "b/c.txt", "more" } });
	const auto status = [&](const std::string& content) { return unpack_zip(write(work / "bad.zip", content), models, {}).m_status; };
	CHECK(status(good) == unpack_status::done);
	CHECK(status(patched(good, 6, 8, 1)) == unpack_status::password);
	CHECK(status(patched(good, 8, 10, 14)) == unpack_status::not_supported); // lzma
	CHECK(status("") == unpack_status::damaged);
	CHECK(status("Rar!\x1a\x07") == unpack_status::damaged);
	CHECK(unpack_zip(work / "nothing.zip", models, {}).m_status == unpack_status::no_access);

	for (size_t size = 0; size < good.size(); ++size)
		CHECK(status(good.substr(0, size)) != unpack_status::done);
	for (size_t i = 0; i < good.size(); ++i) {
		auto changed = good;
		changed[i] = static_cast<char>(changed[i] ^ 0xff);
		status(changed); // times and the like may change, it only has to end and to leave nothing
	}
	CHECK(entries_in(models) == 0);
	CHECK(entries_in(work) == 2);
}

TEST(zip_after_a_crash) {
	const auto models = work / "models";
	fs::create_directories(models / "_zip-abcdefgh" / "mod" / "deep");
	write(models / "_zip-abcdefgh" / "mod" / "deep" / "a.ini", "left behind");
	fs::create_directories(models / "_zip-hgfedcba" / "mod");
	write(models / "_zip-hgfedcba" / "in_use", "");
	fs::create_directories(models / "somebody" / "model");
	write(models / "somebody" / "model" / "a.ini", "stays");

	// nothing behind a link may go
	fs::create_directories(work / "outside");
	write(work / "outside" / "a.txt", "stays");
	const auto command = "mklink /J \"" + (models / "_zip-abcdefgh" / "mod" / "link").string() + "\" \"" + (work / "outside").string() + "\" >nul";
	CHECK(std::system(command.c_str()) == 0);

	tidy_unpacked(models);
	CHECK(!fs::exists(models / "_zip-abcdefgh"));
	CHECK(!fs::exists(models / "_zip-hgfedcba"));
	CHECK(fs::exists(work / "outside" / "a.txt") && fs::exists(models / "somebody" / "model" / "a.ini"));
}
