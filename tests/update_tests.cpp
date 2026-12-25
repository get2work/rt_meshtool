// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <fstream>
#include <string>

#include "core/game/hash.h"
#include "session/session.h"
#include "system/files.h"
#include "system/update.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

static void write_bytes(const fs::path& file, std::string_view bytes) {
	std::ofstream(file, std::ios::binary) << bytes;
}

static std::string read_bytes(const fs::path& file) {
	return *read_file(file, size_t{ 1 } << 20);
}

TEST(update_version) {
	CHECK(newer_version("v0.2.0", "0.1.0"));
	CHECK(newer_version("v1.0.0", "0.9.9"));
	CHECK(newer_version("v0.10.0", "0.9.0")); // numbers, not letters
	CHECK(newer_version("0.2.0", "0.1.0"));   // the v is optional
	CHECK(newer_version("V0.2.0", "0.1.0"));
	CHECK(!newer_version("v0.1.0", "0.1.0")); // equal is not newer
	CHECK(!newer_version("v0.0.9", "0.1.0"));
	CHECK(!newer_version("v0.1.0", "0.2.0"));
	CHECK(!newer_version("", "0.1.0"));
	CHECK(!newer_version("latest", "0.1.0"));
	CHECK(!newer_version("v1", "0.1.0"));
	CHECK(!newer_version("v1.2", "0.1.0"));
	CHECK(!newer_version("v1.2.x", "0.1.0"));
	CHECK(!newer_version("v1.2.3-beta", "0.1.0"));
	CHECK(!newer_version("v1.2.3.4", "0.1.0"));
	CHECK(!newer_version("v-1.0.0", "0.1.0"));
	CHECK(!newer_version("v" + std::string(12, '9') + ".0.0", "0.1.0")); // too large for a number
	CHECK(!newer_version("v1.0.0", ""));
	CHECK(!newer_version("v1.0.0", "garbage"));
}

TEST(update_release) {
	const std::string json = R"({"tag_name":"v0.2.0","assets":[)"
		R"({"name":"rt_meshtool_cli.exe","browser_download_url":"https://github.com/get2work/rt_meshtool/releases/download/v0.2.0/rt_meshtool_cli.exe"},)"
		R"({"name":"rt_meshtool.exe","browser_download_url":"https://github.com/get2work/rt_meshtool/releases/download/v0.2.0/rt_meshtool.exe"},)"
		R"({"name":"SHA256SUMS.txt","browser_download_url":"https://github.com/get2work/rt_meshtool/releases/download/v0.2.0/SHA256SUMS.txt"}]})";
	const auto release = parse_release(json);
	CHECK(release && release->m_tag == "v0.2.0");
	CHECK(release && release->m_exe.ends_with("/rt_meshtool.exe"));
	CHECK(release && release->m_sums.ends_with("/SHA256SUMS.txt"));
	CHECK(!parse_release("{}"));
	CHECK(!parse_release("not json"));
	CHECK(!parse_release(R"({"tag_name":"v0.2.0","assets":[{"name":"rt_meshtool.exe","browser_download_url":"https://github.com/x"}]})")); // no sums
	CHECK(!parse_release(R"({"assets":[{"name":"rt_meshtool.exe","browser_download_url":"https://github.com/x"},{"name":"SHA256SUMS.txt","browser_download_url":"https://github.com/y"}]})")); // no tag
}

TEST(update_url) {
	CHECK(allowed_url("https://github.com/get2work/rt_meshtool/releases/download/v0.2.0/rt_meshtool.exe"));
	CHECK(allowed_url("https://objects.githubusercontent.com/github-production-release-asset/x"));
	CHECK(allowed_url("https://GITHUB.COM/x"));
	CHECK(allowed_url("https://github.com:443/x"));
	CHECK(!allowed_url("http://github.com/x"));
	CHECK(!allowed_url("https://evil.com/x"));
	CHECK(!allowed_url("https://github.com.evil.com/x"));
	CHECK(!allowed_url("https://objects.githubusercontent.com.evil.com/x"));
	CHECK(!allowed_url("https://github.com@evil.com/x")); // the host is evil.com, not github.com
	CHECK(!allowed_url("https://evil.com/@github.com"));
	CHECK(!allowed_url("https://github.com:8080/x"));
	CHECK(!allowed_url("https://api.github.com/x"));
	CHECK(!allowed_url(""));
	CHECK(!allowed_url("file:///x"));
	CHECK(api_url("https://api.github.com/repos/get2work/rt_meshtool/releases/latest"));
	CHECK(!api_url("https://api.github.com.evil.com/x"));
	CHECK(!api_url("https://github.com/x"));
}

TEST(update_sums) {
	// the well-known sha-256 of "abc"
	const std::string abc = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
	const std::string sums = abc + "  rt_meshtool.exe\n" + std::string(64, '0') + "  rt_meshtool_cli.exe\n";
	CHECK(sha256(byte_view(reinterpret_cast<const uint8_t*>("abc"), 3)) == abc);
	CHECK(sums_hash(sums, "rt_meshtool.exe") == abc);
	CHECK(sums_hash(sums, "rt_meshtool_cli.exe") == std::string(64, '0'));
	CHECK(sums_hash(sums, "other.exe").empty());
	CHECK(sums_hash(abc + " *rt_meshtool.exe\n", "rt_meshtool.exe") == abc); // the star of a binary file
	CHECK(sums_hash(abc + "\trt_meshtool.exe\r\n", "rt_meshtool.exe") == abc);
	CHECK(sums_hash(abc.substr(1) + "  rt_meshtool.exe\n", "rt_meshtool.exe").empty()); // 63 digits
	CHECK(sums_hash(std::string(64, 'g') + "  rt_meshtool.exe\n", "rt_meshtool.exe").empty());
	CHECK(sums_hash(abc + "rt_meshtool.exe\n", "rt_meshtool.exe").empty()); // no space after the hash
	CHECK(sums_hash(abc + "  \n", "rt_meshtool.exe").empty()); // no name after the spaces
	CHECK(update_matches("abc", sums));
	CHECK(!update_matches("abd", sums)); // one bit off
	CHECK(!update_matches("abc", ""));
	CHECK(!update_matches("abc", std::string(64, '0') + "  rt_meshtool.exe\n"));
	// a UTF-8 BOM before the first hash must not hide it (a sums file may carry one)
	const std::string bom = "\xEF\xBB\xBF" + sums;
	CHECK(sums_hash(bom, "rt_meshtool.exe") == abc);
	CHECK(sums_hash(bom, "rt_meshtool_cli.exe") == std::string(64, '0'));
	CHECK(update_matches("abc", bom));
}

TEST(update_swap) {
	const auto exe = work / "rt_meshtool.exe";
	write_bytes(exe, "old program");
	write_bytes(new_program(exe), "new program");
	CHECK(swap_program(exe));
	CHECK(read_bytes(exe) == "new program"); // same name and path
	CHECK(read_bytes(old_program(exe)) == "old program");
	CHECK(!fs::exists(new_program(exe)));
	tidy_program(exe); // the next start
	CHECK(!fs::exists(old_program(exe)));
	CHECK(fs::exists(exe));

	write_bytes(new_program(exe), "half a download"); // a stale temp goes too
	tidy_program(exe);
	CHECK(!fs::exists(new_program(exe)));

	CHECK(!swap_program(exe)); // nothing verified: nothing moves
	CHECK(read_bytes(exe) == "new program");
	CHECK(!fs::exists(old_program(exe)));

	write_bytes(old_program(exe), "even older"); // a leftover .old is replaced, not kept
	write_bytes(new_program(exe), "newest");
	CHECK(swap_program(exe));
	CHECK(read_bytes(exe) == "newest");
	CHECK(read_bytes(old_program(exe)) == "new program");
}

TEST(update_setting) {
	CHECK(update_enabled(work)); // no file: on
	set_update_enabled(work, false);
	CHECK(!update_enabled(work));
	CHECK(fs::exists(work / "rt_meshtool.cfg"));
	set_update_enabled(work, true);
	CHECK(update_enabled(work));
	write_bytes(work / "rt_meshtool.cfg", "nonsense");
	CHECK(update_enabled(work));
	CHECK(update_enabled(fs::path())); // nowhere: on
}

TEST(update_args) {
	CHECK(relaunch_arguments(L"rt_meshtool.exe").empty());
	CHECK(relaunch_arguments(L"\"some folder\\rt_meshtool.exe\" --no-update") == L"--no-update");
	CHECK(relaunch_arguments(L"rt_meshtool.exe --mod \"a b\"") == L"--mod \"a b\"");
	CHECK(relaunch_arguments(L"rt_meshtool.exe --updated v0.2.0 --mod x") == L"--mod x");
	CHECK(relaunch_arguments(L"rt_meshtool.exe --updated v0.2.0").empty());
	CHECK(relaunch_arguments(L"rt_meshtool.exe --mod \"a b\" --updated v0.2.0") == L"--mod \"a b\"");
}

TEST(update_opt_out) {
	fs::create_directory(work / "rt_genshin"); // so the session finds the scripts folder
	c_session quiet({}, work); // the default: no self update, as in the demo
	CHECK(!quiet.status().m_update_shown);
	CHECK(quiet.status().m_update_check);
	CHECK(quiet.status().m_update_message.m_text.empty());
	quiet.toggle_update();
	CHECK(!quiet.status().m_update_check && !update_enabled(work)); // the checkbox is kept in the file
	quiet.toggle_update();
	CHECK(quiet.status().m_update_check && update_enabled(work));

	// the persisted opt-out keeps the check from starting, so nothing here goes to the network
	set_update_enabled(work, false);
	c_session off({}, work, true);
	CHECK(off.status().m_update_shown && !off.status().m_update_check);
	CHECK(off.status().m_update_message.m_text.empty());
	c_session done({}, work, true, "v0.2.0");
	CHECK(done.status().m_update_message.m_text == "Updated to v0.2.0.");
}