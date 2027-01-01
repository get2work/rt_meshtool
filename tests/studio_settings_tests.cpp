// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/studio_settings.h"

#include <Windows.h>
#include <fstream>
#include <limits>
#include <system_error>

#include "session/session.h"
#include "sp_fixtures.h"
#include "system/files.h"
#include "system/game_folder.h"
#include "system/scripts_folder.h"
#include "test.h"

namespace fs = std::filesystem;
using namespace rt_meshtool;

namespace {
	constexpr auto filename = L"rt_meshtool_studio.json";

	s_studio_settings chosen() {
		return { 125, 1456, 923, game_id::silver_palace, "角色/礼服 été", -179.125f, 35.f, -.1234567f, .75f, 200, true, true };
	}

	void check_settings(const s_studio_settings& got, const s_studio_settings& expected) {
		CHECK(got.m_ui_size == expected.m_ui_size && got.m_width == expected.m_width && got.m_height == expected.m_height);
		CHECK(got.m_game == expected.m_game && got.m_model == expected.m_model);
		CHECK(got.m_yaw == expected.m_yaw && got.m_pitch == expected.m_pitch);
		CHECK(got.m_pan_x == expected.m_pan_x && got.m_pan_y == expected.m_pan_y);
		CHECK(got.m_zoom == expected.m_zoom && got.m_playing == expected.m_playing && got.m_has_camera == expected.m_has_camera);
	}
}

TEST(studio_settings_round_trip) {
	const auto scripts = fs::absolute(work) / L"脚本";
	fs::create_directories(scripts / "rt_sp");
	check_settings(read_studio_settings(scripts), {});
	CHECK(!fs::exists(scripts / filename));
	auto settings = chosen();
	for (int size : { 80, 90, 100, 110, 125 }) {
		settings.m_ui_size = size;
		CHECK(write_studio_settings(scripts, settings));
		check_settings(read_studio_settings(scripts), settings);
	}
	const auto text = read_file(scripts / filename, 4096);
	CHECK(text && text->find(settings.m_model) != text->npos && text->find("脚本") == text->npos);
	CHECK(write_studio_settings(scripts, {}));
	check_settings(read_studio_settings(scripts), {});
	CHECK(fs::is_empty(scripts / "rt_sp"));
}

TEST(studio_settings_sp_start) {
	const auto root = fs::absolute(work);
	const auto ancestor = find_scripts_folder(root);
	CHECK(!ancestor);
	if (ancestor)
		return; // no library probes outside the fixture
	const auto scripts = root / "scripts", start = scripts / "tools";
	fs::create_directories(start);
	fs::create_directory(scripts / "rt_sp");
	CHECK(!find_studio_settings(start));
	CHECK(write_studio_settings(scripts, chosen()));
	CHECK(open_scripts_folder(start, game_id::genshin).m_state == folder_state::wrong);
	const auto saved = find_studio_settings(start);
	CHECK(saved && saved->m_scripts == scripts);
	if (!saved)
		return;
	check_settings(saved->m_settings, chosen());
	CHECK(fs::is_empty(scripts / "rt_sp"));

	const auto game = root / "SilverPalace";
	sp_fixture::game(game);
	remember_game(scripts, read_game(game).value());
	c_session session({}, start, false, {}, saved->m_settings.m_game);
	const auto& status = session.status();
	CHECK(status.m_game >= 0 && status.m_games.at(status.m_game).m_id == game_id::silver_palace);
	CHECK(status.m_scripts.m_state == folder_state::good && status.m_scripts.m_path == saved->m_scripts);
	CHECK(fs::is_directory(models_folder(scripts, game_id::silver_palace)));
	CHECK(!fs::exists(scripts / "rt_genshin"));
}

TEST(studio_settings_nearest_root) {
	const auto scripts = fs::absolute(work), nested = scripts / "nested";
	fs::create_directory(scripts / "rt_sp");
	CHECK(write_studio_settings(scripts, chosen()));
	CHECK(!find_studio_settings({}));
	CHECK(!find_studio_settings("relative"));
	CHECK(!find_studio_settings(nested));
	fs::create_directories(nested / "rt_genshin");
	CHECK(!find_studio_settings(nested));
	CHECK(write_studio_settings(nested, chosen()));
	CHECK(!find_studio_settings(nested)); // not the parent library's game
	CHECK(write_studio_settings(nested, {}));
	const auto saved = find_studio_settings(nested);
	CHECK(saved && saved->m_scripts == nested && saved->m_settings.m_game == game_id::genshin);
	CHECK(!find_studio_settings(nested / ".."));
}

TEST(studio_settings_unsupported) {
	const auto scripts = fs::absolute(work);
	fs::create_directory(scripts / "rt_genshin");
	CHECK(write_studio_settings(scripts, chosen()));
	const auto rejected = [&](auto field, auto value) {
		auto s = chosen();
		s.*field = value;
		CHECK(!write_studio_settings(scripts, s));
	};
	rejected(&s_studio_settings::m_ui_size, 120);
	rejected(&s_studio_settings::m_width, 0);
	rejected(&s_studio_settings::m_height, 65535);
	rejected(&s_studio_settings::m_game, static_cast<game_id>(7));
	rejected(&s_studio_settings::m_yaw, std::numeric_limits<float>::infinity());
	rejected(&s_studio_settings::m_pitch, -36.f);
	rejected(&s_studio_settings::m_pan_x, std::numeric_limits<float>::quiet_NaN());
	rejected(&s_studio_settings::m_pan_y, 1.f);
	rejected(&s_studio_settings::m_zoom, 401);
	for (auto bad : { "/model", "char/", "../model", "char/..", "char/model/other", "drive:/model", "char/a\\b", "char/\xff", "char/a\nb" })
		rejected(&s_studio_settings::m_model, bad);
	rejected(&s_studio_settings::m_model, "char/" + std::string(2000, 'x'));
	check_settings(read_studio_settings(scripts), chosen());
}

TEST(studio_settings_corrupt) {
	const auto scripts = fs::absolute(work);
	fs::create_directory(scripts / "rt_sp");
	CHECK(write_studio_settings(scripts, chosen()));
	const auto path = scripts / filename;
	const auto text = read_file(path, 4096);
	CHECK(text);
	if (!text)
		return;
	const auto rejected = [&](const std::string& bytes) {
		std::ofstream(path, std::ios::binary) << bytes;
		check_settings(read_studio_settings(scripts), {});
		CHECK(!find_studio_settings(scripts));
	};
	const auto altered = [&](std::string_view before, std::string_view after) {
		const auto at = text->find(before);
		CHECK(at != text->npos);
		if (at != text->npos)
			rejected(std::string(*text).replace(at, before.size(), after));
	};
	altered("125,", "120,");
	altered("1456", "1e100");
	altered("silver_palace", "other");
	altered("角色", "..");
	altered("礼服", "\xff");
	altered("true", "1");
	altered("\"zoom\":200", "\"zoom\":200,\"zoom\":100");
	rejected(text->substr(0, text->size() / 2));
	CHECK(write_studio_settings(scripts, chosen()));
	check_settings(read_studio_settings(scripts), chosen());
	rejected(*text + std::string(4096, ' '));
	CHECK(!write_studio_settings(scripts, {}));
	altered("\"studio\":1", "\"studio\":2");
	CHECK(!write_studio_settings(scripts, {}));
	rejected("unrelated");
	CHECK(!write_studio_settings(scripts, {}) && read_file(path, 64) == "unrelated");
}

TEST(studio_settings_locations) {
	const auto scripts = fs::absolute(work) / "scripts";
	fs::create_directory(scripts);
	CHECK(!write_studio_settings({}, chosen()));
	CHECK(!write_studio_settings(scripts, chosen()) && fs::is_empty(scripts));
	fs::create_directory(scripts / "rt_genshin");
	CHECK(!write_studio_settings(scripts / "rt_genshin" / "..", chosen()));
	CHECK(!write_studio_settings(scripts / "rt_genshin", chosen()));
	CHECK(write_studio_settings(scripts, chosen()));
	const auto path = scripts / filename;
	const auto file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	CHECK(file != INVALID_HANDLE_VALUE);
	if (file != INVALID_HANDLE_VALUE) {
		CHECK(!write_studio_settings(scripts, {}));
		CloseHandle(file);
		check_settings(read_studio_settings(scripts), chosen());
	}
	for (const auto& entry : fs::directory_iterator(scripts))
		CHECK(entry.path() == path || entry.path() == scripts / "rt_genshin");
	const auto refused = [](const fs::path& root) {
		check_settings(read_studio_settings(root), {});
		CHECK(!find_studio_settings(root));
		CHECK(!write_studio_settings(root, {}));
	};
	std::error_code error;
	const auto alias = scripts.parent_path() / "alias";
	fs::create_directory_symlink(scripts, alias, error);
	CHECK(!error || error.value() == ERROR_PRIVILEGE_NOT_HELD);
	if (!error) {
		refused(alias);
		fs::remove(alias);
	}
	const auto original = scripts.parent_path() / "original";
	fs::rename(path, original);
	fs::create_symlink(original, path, error);
	CHECK(!error || error.value() == ERROR_PRIVILEGE_NOT_HELD);
	if (!error) {
		refused(scripts);
		CHECK(fs::is_symlink(path));
		fs::remove(path);
	}
	fs::create_hard_link(original, path);
	refused(scripts);
	CHECK(fs::equivalent(original, path));
}
