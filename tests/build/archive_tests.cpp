// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <Windows.h>
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include <archive.h>
#include <archive_entry.h>
#include <miniz.h>

#include "core/game/hash.h"
#include "system/archive.h"
#include "system/files.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

namespace {
	struct s_packed {
		std::string m_name, m_content;
		const char* m_link = nullptr; // what it leads to
	};

	// made for this test from three small texts
	constexpr char rar_packed[] =
		"\x52\x61\x72\x21\x1a\x07\x01\x00\xc1\xdf\x5f\x56\x03\x01\x04\x00\xf9\x37\x9d\xd5\x19\x02\x02\x85\x00\x04\x85\x00\x20\x13\xba\xbd"
		"\xa5\x80\x00\x00\x09\x6d\x6f\x64\x2f\x61\x2e\x69\x6e\x69\x5b\x6f\x6e\x65\x5d\x4e\x56\x28\x61\x1e\x02\x02\xa0\x00\x04\xa8\x05\x20"
		"\x92\x67\x40\x02\x80\x05\x00\x0e\x6d\x6f\x64\x2f\x64\x65\x65\x70\x2f\x62\x2e\x74\x78\x74\xc5\x82\x1d\x33\x03\x2f\xb3\x24\xae\x40"
		"\x0a\x9d\x21\x8e\xc8\x48\x19\xfe\x9d\x3f\xbe\x57\x45\x99\x42\xb3\x41\x0d\x73\x81\xe5\x60\xae\x06\x8f\x4f\x1b\x02\x02\x81\x00\x04"
		"\x81\x00\x20\x83\x16\xdc\x8c\x80\x00\x00\x0b\x6d\x6f\x64\x2f\xe6\xa8\xa1\x2e\x74\x78\x74\x78\xa4\x44\xc6\xee\x12\x02\x02\x00\x01"
		"\x00\x10\x80\x00\x00\x08\x6d\x6f\x64\x2f\x64\x65\x65\x70\x1b\xb7\x49\x0b\x0d\x02\x02\x00\x01\x00\x10\x80\x00\x00\x03\x6d\x6f\x64"
		"\x1d\x77\x56\x51\x03\x05\x04\x00";

	// made for this test from three small texts
	constexpr char rar_secret[] =
		"\x52\x61\x72\x21\x1a\x07\x01\x00\xc1\xdf\x5f\x56\x03\x01\x04\x00\xa1\x0e\xa8\x7c\x4b\x02\x03\x31\xa0\x00\x04\x85\x00\x20\x0d\x85"
		"\xd1\x8d\x80\x05\x00\x09\x6d\x6f\x64\x2f\x61\x2e\x69\x6e\x69\x30\x01\x00\x03\x0f\xc4\x9d\x52\x37\x87\x27\x48\x61\xfe\x69\x10\x90"
		"\x84\x71\x1c\xfa\xf5\x38\xf9\xfd\x93\x9d\xf7\x79\x3a\xfe\xac\x98\x73\x01\xd1\xd4\xdd\x0c\xab\xb9\x20\xfa\x54\x0c\x07\x54\x1c\xb4"
		"\x07\xb8\x06\x6d\x96\xa1\x36\x7c\x0b\xd2\x57\x14\xff\x09\x65\x29\x68\x92\x40\x5e\xd7\xf4\xee\x6b\x0a\x99\x23\xc9\x96\x62\x9b\xfe"
		"\x59\x88\x74\x12\x50\x02\x03\x31\xa0\x00\x04\xa8\x05\x20\x42\x3a\x6b\x31\x80\x05\x00\x0e\x6d\x6f\x64\x2f\x64\x65\x65\x70\x2f\x62"
		"\x2e\x74\x78\x74\x30\x01\x00\x03\x0f\xc4\x9d\x52\x37\x87\x27\x48\x61\xfe\x69\x10\x90\x84\x71\x1c\xfa\xd9\x51\x8c\x49\xe9\x01\xd3"
		"\x48\xb8\xce\x5e\x36\x49\xbb\x11\xca\xdd\x0c\xab\xb9\x20\xfa\x54\x0c\x07\x54\x1c\xb4\x18\x91\xd1\xea\xd7\x73\xdb\x90\x0d\x75\xa3"
		"\x80\x36\xe8\x7b\x47\xae\x88\x82\xc4\xea\xa5\x11\x9a\x5d\xba\x8b\x38\x26\xcb\xe5\x8c\xc2\xf7\x71\x40\x4d\x02\x03\x31\x90\x00\x04"
		"\x81\x00\x20\xd3\xc8\xbd\x4d\x80\x05\x00\x0b\x6d\x6f\x64\x2f\xe6\xa8\xa1\x2e\x74\x78\x74\x30\x01\x00\x03\x0f\xc4\x9d\x52\x37\x87"
		"\x27\x48\x61\xfe\x69\x10\x90\x84\x71\x1c\xfa\x01\xa6\xb2\x1d\x43\xdd\x5a\xc0\xfc\x34\xc8\x23\x2c\xd9\x2d\x7d\xdd\x0c\xab\xb9\x20"
		"\xfa\x54\x0c\x07\x54\x1c\xb4\xcc\x3b\xd4\x53\x03\xe1\x8c\x09\xc3\x1f\x85\x51\x2b\xfd\x20\xbf\xa4\x44\xc6\xee\x12\x02\x02\x00\x01"
		"\x00\x10\x80\x00\x00\x08\x6d\x6f\x64\x2f\x64\x65\x65\x70\x1b\xb7\x49\x0b\x0d\x02\x02\x00\x01\x00\x10\x80\x00\x00\x03\x6d\x6f\x64"
		"\x1d\x77\x56\x51\x03\x05\x04\x00";

	fs::path write(const fs::path& path, const std::string& content) {
		std::ofstream(path, std::ios::binary) << content;
		return path;
	}

	std::string make_7z(const std::vector<s_packed>& files, const char* packing = "lzma2") {
		std::string result(4 << 20, '\0');
		size_t size = 0;
		auto* const all = archive_write_new();
		bool good = archive_write_set_format_7zip(all) == ARCHIVE_OK && archive_write_set_options(all, (std::string("compression=") + packing).c_str()) == ARCHIVE_OK &&
			archive_write_open_memory(all, result.data(), result.size(), &size) == ARCHIVE_OK;
		for (const auto& file : files) {
			auto* const entry = archive_entry_new();
			archive_entry_copy_pathname_w(entry, from_utf8(file.m_name).c_str());
			archive_entry_set_filetype(entry, file.m_link ? AE_IFLNK : file.m_name.ends_with('/') ? AE_IFDIR : AE_IFREG);
			archive_entry_set_perm(entry, 0644);
			archive_entry_set_size(entry, static_cast<la_int64_t>(file.m_content.size()));
			if (file.m_link)
				archive_entry_set_symlink(entry, file.m_link);
			good = good && archive_write_header(all, entry) == ARCHIVE_OK &&
				(file.m_content.empty() || archive_write_data(all, file.m_content.data(), file.m_content.size()) == static_cast<la_ssize_t>(file.m_content.size()));
			archive_entry_free(entry);
		}
		good = archive_write_close(all) == ARCHIVE_OK && good;
		archive_write_free(all);
		CHECK(good);
		result.resize(size);
		return result;
	}

	std::string little(uint64_t value, int bytes) {
		std::string text;
		for (int i = 0; i < bytes; ++i)
			text += static_cast<char>(value >> (8 * i));
		return text;
	}

	std::string packed_number(uint64_t value) {
		std::string text;
		for (; value >= 0x80; value >>= 7)
			text += static_cast<char>(value | 0x80);
		return text + static_cast<char>(value);
	}

	uint32_t checksum(const std::string& text) { return static_cast<uint32_t>(mz_crc32(MZ_CRC32_INIT, reinterpret_cast<const uint8_t*>(text.data()), text.size())); }

	// without packing, so that everything in it can be written here
	std::string make_rar5(const std::vector<s_packed>& files, uint64_t flags = 0, int64_t more_bytes = 0) {
		std::string result("Rar!\x1a\x07\x01\0", 8);
		const auto block = [&](const std::string& content) {
			const auto sized = packed_number(content.size()) + content;
			result += little(checksum(sized), 4) + sized;
		};
		block(packed_number(1) + packed_number(0) + packed_number(flags));
		for (const auto& file : files) {
			const bool folder = file.m_name.ends_with('/');
			std::string extra;
			if (file.m_link) {
				const auto record = packed_number(5) + packed_number(1) + packed_number(0) + packed_number(std::string(file.m_link).size()) + file.m_link;
				extra = packed_number(record.size()) + record;
			}
			const auto name = folder ? file.m_name.substr(0, file.m_name.size() - 1) : file.m_name;
			block(packed_number(2) + packed_number((extra.empty() ? 0 : 1) | (folder ? 0 : 2)) + (extra.empty() ? "" : packed_number(extra.size())) +
				(folder ? "" : packed_number(file.m_content.size())) + packed_number(folder ? 1 : 4) + packed_number(file.m_content.size() + more_bytes) + packed_number(folder ? 0x10 : 0x20) +
				(folder ? "" : little(checksum(file.m_content), 4)) + packed_number(0) + packed_number(0) + packed_number(name.size()) + name + extra);
			result += file.m_content;
		}
		block(packed_number(5) + packed_number(0) + packed_number(0));
		return result;
	}

	std::string make_rar4(const std::vector<s_packed>& files, uint32_t flags = 0) {
		std::string result("Rar!\x1a\x07\0", 7);
		const auto block = [&](const std::string& content) { result += little(checksum(content) & 0xffff, 2) + content; };
		block("\x73" + little(flags, 2) + little(13, 2) + std::string(6, '\0'));
		for (const auto& file : files) {
			const bool folder = file.m_name.ends_with('/');
			const auto name = folder ? file.m_name.substr(0, file.m_name.size() - 1) : file.m_name;
			block("\x74" + little(0x8000 | (folder ? 0xe0 : 0), 2) + little(32 + name.size(), 2) + little(file.m_content.size(), 4) + little(file.m_content.size(), 4) + "\x02" +
				little(checksum(file.m_content), 4) + little(0x21, 4) + "\x14\x30" + little(name.size(), 2) + little(folder ? 0x10 : 0x20, 4) + name);
			result += file.m_content;
		}
		block("\x7b" + little(0x4000, 2) + little(7, 2));
		return result;
	}

	size_t entries_in(const fs::path& folder) {
		return static_cast<size_t>(std::distance(fs::recursive_directory_iterator(folder), fs::recursive_directory_iterator()));
	}
}

TEST(archive_good) {
	const auto models = work / "models";
	fs::create_directories(models);
	const std::string large(1000000, 'x');
	const std::vector<s_packed> files{ { "Outfit/", "" }, { "Outfit/a.ini", "[one]" }, { "Outfit/deep/b.buf", large }, { "\xe6\xa8\xa1.txt", "y" }, { "empty.txt", "" } };
	auto plain = files;
	plain[3].m_name = "c.txt"; // the old format without more fields has only the letters of a pc
	for (const auto& [name, content, text] : { std::tuple(L"a.7z", make_7z(files), L"\u6a21.txt"), std::tuple(L"b.7z", make_7z(files, "bzip2"), L"\u6a21.txt"), std::tuple(L"c.7z", make_7z(files, "deflate"), L"\u6a21.txt"),
			std::tuple(L"d.7z", make_7z(files, "ppmd"), L"\u6a21.txt"), std::tuple(L"e.7z", make_7z(files, "store"), L"\u6a21.txt"), std::tuple(L"a.rar", make_rar5(files), L"\u6a21.txt"), std::tuple(L"b.rar", make_rar4(plain), L"c.txt"),
			std::tuple(L"wrong ending.zip", make_rar5(files), L"\u6a21.txt") }) {
		const auto path = write(work / name, content);
		{
			const auto unpacked = unpack_archive(path, models, {});
			CHECK(unpacked.m_status == unpack_status::done);
			if (unpacked.m_status != unpack_status::done)
				std::printf("  %ls: %d\n", name, static_cast<int>(unpacked.m_status));
			const auto& folder = unpacked.m_folder;
			CHECK(folder.filename() == path.stem() && folder.parent_path().parent_path() == models);
			CHECK(read_file(folder / "Outfit" / "a.ini", 100) == "[one]" && read_file(folder / "Outfit" / "deep" / "b.buf", large.size()) == large);
			CHECK(read_file(folder / text, 100) == "y" && fs::exists(folder / "empty.txt"));
		}
		std::stop_source stop;
		stop.request_stop();
		CHECK(unpack_archive(path, models, stop.get_token()).m_status == unpack_status::cancelled);
		CHECK(entries_in(models) == 0);
	}
	{
		const auto unpacked = unpack_archive(write(work / "packed.rar", { rar_packed, sizeof(rar_packed) - 1 }), models, {});
		std::string text;
		for (int i = 0; i < 40; ++i)
			text += "made for a test, ";
		CHECK(unpacked.m_status == unpack_status::done && read_file(unpacked.m_folder / "mod" / "deep" / "b.txt", 1000) == text);
		CHECK(read_file(unpacked.m_folder / "mod" / L"\u6a21.txt", 10) == "x");
	}
	CHECK(entries_in(models) == 0);
	CHECK(is_archive(L"a.RAR") && is_archive(L"a.7z") && is_archive(L"a.zip") && !is_archive(L"a.glb") && !is_archive(L"rar"));
}

TEST(archive_names_and_links) {
	const auto models = work / "models";
	fs::create_directories(models);
	const auto status = [&](const std::string& content) { return unpack_archive(write(work / "bad.bin", content), models, {}).m_status; };
	for (const auto* const name : { "../out.txt", "a/../../out.txt", "..\\out.txt", "C:" "/out.txt", "C:out.txt", "\\\\server\\out.txt", "/out.txt", "a.txt:stream", "a?", "nul", "a/COM1.txt", "NUL .txt", "a.", "a " }) {
		const std::vector<s_packed> files{ { "good.txt", "1" }, { name, "2" } };
		for (const auto& content : { make_7z(files), make_rar5(files), make_rar4(files) }) {
			const auto found = status(content);
			CHECK(found == unpack_status::not_supported);
			if (found != unpack_status::not_supported)
				std::printf("  the name was %s: %d\n", name, static_cast<int>(found));
			CHECK(entries_in(models) == 0);
		}
	}
	const std::vector<s_packed> link{ { "a", "", "../../out.txt" } };
	CHECK(status(make_7z(link)) == unpack_status::not_supported && status(make_rar5(link)) == unpack_status::not_supported);
	for (const auto& files : { std::vector<s_packed>{ { "a.txt", "1" }, { "A.TXT", "2" } }, std::vector<s_packed>{ { "a", "1" }, { "a/b", "2" } } })
		CHECK(status(make_7z(files)) == unpack_status::damaged && status(make_rar5(files)) == unpack_status::damaged && status(make_rar4(files)) == unpack_status::damaged);
	CHECK(entries_in(models) == 0 && entries_in(work) == 2);
}

TEST(archive_limits) {
	const auto models = work / "models";
	fs::create_directories(models);
	const std::vector<s_packed> files{ { "a", std::string(1000000, 'a') }, { "b", std::string(1000000, 'b') } };
	for (const auto& content : { make_7z(files), make_rar5(files), make_rar4(files) }) {
		const auto path = write(work / "large.bin", content);
		const auto status = [&](const s_unpack_limits& limits) { return unpack_archive(path, models, {}, limits).m_status; };
		CHECK(status({}) == unpack_status::done);
		CHECK(status({ .m_files = 1 }) == unpack_status::too_large);
		CHECK(status({ .m_files = 2, .m_bytes = 2000000 }) == unpack_status::done);
		CHECK(status({ .m_bytes = 1999999 }) == unpack_status::too_large);
	}
	CHECK(unpack_archive(write(work / "bomb.7z", make_7z(files)), models, {}, { .m_free_bytes = 1000, .m_ratio = 100 }).m_status == unpack_status::too_large);
	for (const int64_t more : { -5, 5 }) // it says another size than it has
		CHECK(unpack_archive(write(work / "liar.rar", make_rar5({ { "a", "01234" "56789" } }, 0, more)), models, {}).m_status == unpack_status::damaged);
	CHECK(entries_in(models) == 0);
}

TEST(archive_refused) {
	const auto models = work / "models";
	fs::create_directories(models);
	const auto status = [&](const std::string& content) { return unpack_archive(write(work / "bad.bin", content), models, {}).m_status; };
	const std::vector<s_packed> files{ { "a.txt", "some text that is packed, some text that is packed" }, { "b/c.txt", "more" } };
	CHECK(status({ rar_secret, sizeof(rar_secret) - 1 }) == unpack_status::password);
	CHECK(status(std::string("Rar!\x1a\x07\x01\0", 8) + std::string(4, '\0') + "\x21\x04" + std::string(40, '\0')) == unpack_status::password); // also the names
	CHECK(status(make_rar4(files, 0x80)) == unpack_status::password);
	CHECK(status(make_rar5(files, 1)) == unpack_status::parts && status(make_rar4(files, 1)) == unpack_status::parts);
	CHECK(status({}) == unpack_status::damaged && status("7z\xbc\xaf\x27\x1c") == unpack_status::damaged && status("Rar!\x1a\x07") == unpack_status::damaged);
	CHECK(unpack_archive(work / "nothing.rar", models, {}).m_status == unpack_status::no_access);

	const std::string packed(rar_packed, sizeof(rar_packed) - 1);
	for (const auto& good : { make_7z(files), make_rar5(files), make_rar4(files), packed }) {
		// the oldest .rar have no mark for the end, so one cut exactly behind a file cannot be told from a whole one
		const size_t unknown = good.starts_with("Rar!\x1a\x07\x01") || good.starts_with("7z") ? 0 : files.size();
		size_t passed = 0;
		for (size_t size = 0; size < good.size(); ++size)
			passed += status(good.substr(0, size)) == unpack_status::done;
		CHECK(passed == unknown);
		if (passed != unknown)
			std::printf("  %zu of %zu cut archives passed\n", passed, good.size());
		for (size_t i = 0; i < good.size(); ++i) {
			auto changed = good;
			changed[i] = static_cast<char>(changed[i] ^ 0xff);
			status(changed); // it only has to end and to leave nothing
		}
	}
	CHECK(entries_in(models) == 0 && entries_in(work) == 2);
}

// needs a folder with archives of others. prints one line for each, to compare with another program
TEST(archive_of_others) {
	const auto folder = path_from_environment("RT_MESHTOOL_ARCHIVES");
	if (!folder)
		return;
	const auto models = work / "models";
	fs::create_directories(models);
	for (const auto& entry : fs::directory_iterator(*folder)) {
		if (!is_archive(entry.path()) || entry.path().extension() == ".zip")
			continue;
		const auto unpacked = unpack_archive(entry.path(), models, {});
		std::map<std::string, std::string> files;
		if (unpacked.m_status == unpack_status::done)
			for (const auto& file : fs::recursive_directory_iterator(unpacked.m_folder))
				if (file.is_regular_file()) {
					const auto bytes = read_file(file.path(), 2ull << 30);
					CHECK(bytes.has_value());
					if (bytes)
						files[to_text(file.path().lexically_relative(unpacked.m_folder))] = sha256({ reinterpret_cast<const uint8_t*>(bytes->data()), bytes->size() });
				}
		std::string all;
		for (const auto& [name, hash] : files)
			all += name + "|" + hash + "\n";
		std::printf("archive|%s|%d|%zu|%s\n", to_text(entry.path().filename()).c_str(), static_cast<int>(unpacked.m_status), files.size(), sha256({ reinterpret_cast<const uint8_t*>(all.data()), all.size() }).c_str());
	}
	CHECK(entries_in(models) == 0);
}
