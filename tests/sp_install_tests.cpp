// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <Windows.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <map>

#include "core/game/hash.h"
#include "core/sp/pack_container.h"
#include "core/sp/sp.h"
#include "sp_fixtures.h"
#include "system/files.h"
#include "system/scripts_folder.h"
#include "system/sp_install.h"

using namespace rt_meshtool;
using sp::fit;
using sp::install_action;
using sp::presence;
namespace fs = std::filesystem;

namespace {
	constexpr auto body = "/Game/Hero/Unit/Default/SK_UnitDefault_C_Body01";
	constexpr auto hat = "/Game/Hero/Unit/Default/SK_UnitDefault_C_Hat01";

	void save(const fs::path& path, byte_view bytes) {
		std::ofstream file(path, std::ios::binary);
		file.exceptions(std::ios::failbit | std::ios::badbit);
		file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
		file.close();
	}

	std::string stem(const fs::path& folder) {
		return "pakchunk2-" + folder.filename().string() + "_abcd1234-WindowsClient_99_P";
	}

	std::map<fs::path, std::string> contents(const fs::path& folder) {
		std::map<fs::path, std::string> files;
		for (const auto& file : fs::directory_iterator(folder))
			files.emplace(file.path().filename(), read_file(file.path(), 4096).value());
		return files;
	}

	struct s_fixture {
		const fs::path m_work, m_root;
		fs::path m_scripts, m_paks, m_receipts;
		s_game m_game;

		explicit s_fixture(const fs::path& work, const fs::path& other = {}) :
			m_work(fs::absolute(work).make_preferred()), m_root((other.empty() ? m_work : other) / "SilverPalace") {
			m_scripts = m_work / "scripts";
			m_paks = m_root / "Saved" / "Paks";
			m_receipts = m_scripts / "rt_sp" / "installed";
			require_data((m_work.filename().native().starts_with(L"sp_install_") || m_work.parent_path().filename().native().starts_with(L"sp_install_")) &&
				(other.empty() || (other.parent_path().filename() == "rt_meshtool_sp_test_temp" && other.filename().native().starts_with(L"case_"))) &&
				check_directory(m_scripts) == folder_state::gone && check_directory(m_root) == folder_state::gone &&
				fs::create_directories(m_root), "expected a fresh synthetic installation");
			sp_fixture::game(m_root);
			m_game = read_game(m_root).value();
			require_data(m_game.m_folder == m_root && m_game.m_id == game_id::silver_palace, "wrong test installation");
		}

		s_fixture second_library() const {
			auto second = *this;
			second.m_scripts = m_work / "second";
			second.m_receipts = second.m_scripts / "rt_sp" / "installed";
			require_data(check_directory(second.m_scripts) == folder_state::gone, "expected a new test library");
			return second;
		}

		fs::path add(const std::string& name, const std::string& package = body, fit kind = fit::finished) const {
			const auto folder = models_folder(m_scripts, game_id::silver_palace) / "unit" / name;
			fs::create_directories(folder);
			const auto base = stem(folder);
			const s_cooked_package packages[]{ { package, sp_fixture::zen(package), {} } };
			const auto files = sp::make_container(base, packages);
			s_manifest manifest;
			manifest.m_game_id = game_id::silver_palace;
			manifest.m_app = "0.1.0";
			manifest.m_name = name;
			manifest.m_character_id = "unit";
			manifest.m_character = "Unit";
			manifest.m_outfit_id = "default";
			manifest.m_outfit = "Default";
			manifest.m_version = m_game.m_version;
			manifest.m_build_fingerprint = sp::build_fingerprint(m_game.m_version);
			manifest.m_parts = { { "piece", base + ".utoc", sp::file_of_package(package) + ".uasset", {} } };
			manifest.m_finished = kind == fit::finished;
			if (kind != fit::unchecked)
				manifest.m_packages.push_back({ package, manifest.m_finished ? "" : sha256(packages[0].m_bytes), true });
			const auto put = [&](const char* extension, byte_view bytes) {
				save(folder / (base + extension), bytes);
				manifest.m_files.push_back({ base + extension, bytes.size(), sha256(bytes) });
			};
			put(".pak", files.m_pak);
			put(".ucas", files.m_data);
			put(".utoc", files.m_toc);
			std::ofstream(folder / manifest_name) << manifest_text(manifest);
			return folder;
		}

		sp::s_install_result change(install_action action, const fs::path& folder, sp::testing::s_install_hooks hooks = {}) const {
			const auto binaries = m_root / "Binaries" / "Win64";
			const auto exe = binaries / "SilverPalaceClient-Win64-Shipping.exe";
			const auto fake = sp_fixture::fake_pe(0x12345678, 0xabcdef01);
			const auto models = models_folder(m_scripts, game_id::silver_palace);
			const auto plain_or_missing = [](const fs::path& path) {
				const auto state = check_directory(path);
				return state == folder_state::good || state == folder_state::gone;
			};
			// A failed CHECK would continue into the hook. Require a fixture we just made.
			require_data(m_game.m_id == game_id::silver_palace && m_game.m_folder == m_root &&
				check_directory(binaries) == folder_state::good && check_directory(m_root / "Saved") == folder_state::good &&
				(plain_or_missing(m_paks) || (m_work.filename() == "sp_install_reparse" && fs::is_symlink(m_paks) &&
					check_directory(m_work / "elsewhere") == folder_state::good && fs::equivalent(m_paks, m_work / "elsewhere"))) &&
				!(GetFileAttributesW(exe.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) && fs::hard_link_count(exe) == 1 &&
				read_file(exe, fake.size()) == std::string(reinterpret_cast<const char*>(fake.data()), fake.size()) &&
				(m_scripts == m_work / "scripts" || m_scripts == m_work / "second") &&
				check_directory(models) == folder_state::good && plain_or_missing(m_receipts) &&
				(folder.empty() ? action == install_action::remove_all :
					folder.parent_path() == models / "unit" && check_directory(folder) == folder_state::good), "not a synthetic install test");
			if (!hooks.m_running)
				hooks.m_running = [] { return false; };
			return sp::testing::manage_with_hooks(action, m_scripts, m_game, folder, hooks);
		}

		bool run(install_action action, const fs::path& folder = {}) const {
			const auto result = change(action, folder);
			CHECK(!result.m_message.empty());
			if (!result.m_ok)
				return false;
			const auto row = std::ranges::find(result.m_rows, folder, &sp::s_install_row::m_folder);
			if (action == install_action::remove_all)
				CHECK(!result.m_rows.empty() && std::ranges::all_of(result.m_rows, [](const auto& item) { return item.m_presence == presence::absent && !item.m_can_remove; }));
			else if (action == install_action::erase)
				CHECK(row == result.m_rows.end());
			else if (action == install_action::remove)
				CHECK(row != result.m_rows.end() && row->m_presence == presence::absent && !row->m_can_remove);
			else {
				const auto expected = m_paks.root_name() == m_scripts.root_name() ? presence::linked : presence::copied;
				CHECK(row != result.m_rows.end() && row->m_can_remove && row->m_presence == expected);
			}
			return true;
		}

		bool inject(install_action action, const fs::path& folder, const sp::testing::s_install_hooks& hooks) const {
			return change(action, folder, hooks).m_ok;
		}

		sp::s_install_row state(const fs::path& folder, presence expected) const {
			const auto result = change(install_action::status, folder);
			const auto row = std::ranges::find(result.m_rows, folder, &sp::s_install_row::m_folder);
			CHECK(result.m_ok && row != result.m_rows.end());
			if (row == result.m_rows.end())
				return {};
			CHECK(row->m_presence == expected && row->m_target == m_paks / (stem(folder) + ".pak"));
			CHECK(row->m_can_remove == (expected == presence::linked || expected == presence::copied || expected == presence::partial));
			for (const auto* ext : { ".pak", ".utoc", ".ucas" }) {
				const auto source = folder / (stem(folder) + ext), target = m_paks / source.filename();
				CHECK(fs::is_regular_file(source));
				if (expected == presence::absent)
					CHECK(!fs::exists(target) && fs::hard_link_count(source) == 1);
				if (expected == presence::linked || expected == presence::copied) {
					const bool link = expected == presence::linked;
					CHECK(fs::hard_link_count(source) == (link ? 2u : 1u));
					CHECK(fs::is_regular_file(target) && fs::equivalent(source, target) == link);
					const auto bytes = read_file(source, 4096);
					CHECK(bytes && read_file(target, 4096) == bytes);
				}
			}
			return *row;
		}
	};

	std::wstring volume(const fs::path& path) {
		wchar_t guid[64]{};
		const auto drive = path.root_path().make_preferred();
		if (check_directory(path) != folder_state::good || GetDriveTypeW(drive.c_str()) != DRIVE_FIXED ||
			!GetVolumeNameForVolumeMountPointW(drive.c_str(), guid, 64))
			return {};
		return guid;
	}
}

TEST(sp_install_link) {
	const s_fixture test(work);
	const auto model = test.add("blue");
	const auto ready = test.state(model, presence::absent);
	CHECK(ready.m_fit == fit::finished && ready.m_can_install && !ready.m_switch && !ready.m_reason.empty());
	CHECK(!fs::exists(test.m_paks) && !fs::exists(test.m_receipts));
	CHECK(test.run(install_action::install, model));
	CHECK(!test.state(model, presence::linked).m_can_install);
	CHECK(test.run(install_action::install, model));
	fs::rename(test.m_receipts, test.m_scripts / "lost");
	test.state(model, presence::linked);
	CHECK(test.run(install_action::remove, model));
	CHECK(test.run(install_action::remove, model));
	CHECK(test.state(model, presence::absent).m_can_install);
	CHECK(test.run(install_action::install, model));
	CHECK(fs::remove(test.m_paks / (stem(model) + ".pak")));
	CHECK(!test.state(model, presence::partial).m_can_install);
	CHECK(test.run(install_action::remove, model));
	test.state(model, presence::absent);
}

TEST(sp_install_copy_other_volume) {
	const auto temp = path_from_environment("RT_MESHTOOL_SP_TEST_TEMP");
	if (!temp)
		return;
	const auto local = volume(fs::absolute(work)), second = temp->root_name() == L"D:" ? volume(*temp) : std::wstring{};
	const bool safe = temp->filename() == "rt_meshtool_sp_test_temp" && !local.empty() &&
		!second.empty() && second != local && fs::is_empty(*temp);
	CHECK(safe);
	if (!safe)
		return;
	const auto other = *temp / ("case_" + random_name());
	if (!fs::create_directory(other)) {
		CHECK(false);
		return;
	}
	const s_fixture test(work, fs::path(other).make_preferred());
	const auto model = test.add("green");
	CHECK(test.run(install_action::install, model));
	test.state(model, presence::copied);
	CHECK(test.run(install_action::remove, model));
	test.state(model, presence::absent);
	fs::remove_all(other);
}

TEST(sp_install_rollback) {
	for (const bool copy : { false, true }) {
		const s_fixture test(work / (copy ? "copy" : "link"));
		const auto model = test.add("blue");
		fs::create_directory(test.m_paks);
		sp::testing::s_install_hooks hooks;
		hooks.m_force_copy = copy;
		for (const auto action : { install_action::install, install_action::remove }) {
			const bool adding = action == install_action::install;
			for (size_t at = 1; at <= 3; ++at) {
				size_t seen = 0;
				hooks.m_fail_after = at;
				hooks.m_after_file = [&](const fs::path& path) {
					++seen;
					CHECK(path.parent_path() == test.m_paks && fs::exists(path) == adding);
					CHECK((path.extension() == ".pak") == (seen == (adding ? 3u : 1u)));
					CHECK(fs::exists(test.m_paks / (stem(model) + ".pak")) == (adding && seen == 3));
				};
				CHECK(!test.inject(action, model, hooks) && seen == at);
				test.state(model, adding ? presence::absent : copy ? presence::copied : presence::linked);
				if (adding)
					CHECK(fs::is_empty(test.m_paks) && (!fs::exists(test.m_receipts) || fs::is_empty(test.m_receipts)));
			}
			hooks.m_after_file = {};
			hooks.m_fail_after = 0;
			CHECK(test.inject(action, model, hooks));
		}
		CHECK(fs::is_empty(test.m_paks));
	}
}

TEST(sp_install_production_running) {
	const s_fixture test(work);
	const auto blue = test.add("blue"), red = test.add("red");
	const auto library = contents(red);
	const auto refused = [&] {
		const auto status = sp::manage(install_action::status, test.m_scripts, test.m_game);
		CHECK(status.m_ok && status.m_rows.size() == 2);
		for (const auto& row : status.m_rows)
			CHECK(!row.m_can_install && !row.m_switch);
		for (const auto action : { install_action::install, install_action::switch_model }) {
			const auto result = sp::manage(action, test.m_scripts, test.m_game, red);
			CHECK(!result.m_ok && result.m_message == "The game does not load added models yet.");
			CHECK(contents(red) == library);
		}
	};
	CHECK(test.state(red, presence::absent).m_can_install);
	refused();
	CHECK(!fs::exists(test.m_paks) && !fs::exists(test.m_receipts));
	CHECK(test.run(install_action::install, blue));
	const auto files = contents(test.m_paks), ledger = contents(test.m_receipts);
	CHECK(test.state(red, presence::absent).m_switch);
	refused();
	CHECK(contents(test.m_paks) == files && contents(test.m_receipts) == ledger);
	test.state(blue, presence::linked);
}

TEST(sp_install_receipt_only) {
	const s_fixture test(work);
	const auto model = test.add("red");
	CHECK(test.run(install_action::install, model));
	for (const auto* ext : { ".pak", ".utoc", ".ucas" }) {
		const auto status = sp::manage(install_action::status, test.m_scripts, test.m_game);
		CHECK(status.m_ok && status.m_rows.size() == 1 && status.m_rows.front().m_can_remove);
		CHECK(fs::remove(test.m_paks / (stem(model) + ext)));
	}
	const auto status = sp::manage(install_action::status, test.m_scripts, test.m_game);
	CHECK(status.m_ok && status.m_rows.size() == 1 && !status.m_rows.front().m_can_remove);
	CHECK(!fs::is_empty(test.m_receipts));
}

TEST(sp_install_wrong_fixture) {
	const s_fixture test(work);
	const auto model = test.add("red");
	const auto exe = test.m_root / "Binaries" / "Win64" / "SilverPalaceClient-Win64-Shipping.exe";
	auto bytes = sp_fixture::fake_pe(0x12345678, 0xabcdef01);
	bytes.back() ^= 1;
	save(exe, bytes);
	const auto status = sp::testing::manage_with_hooks(install_action::status, test.m_scripts, test.m_game, model, {});
	CHECK(!status.m_ok && status.m_message == "Expected a synthetic test folder.");
}

TEST(sp_install_running) {
	const s_fixture test(work);
	const auto model = test.add("red");
	sp::testing::s_install_hooks hooks;
	hooks.m_after_file = [](const fs::path&) { CHECK(false); };
	int calls = 0;
	hooks.m_running = [&] { ++calls; return true; };
	CHECK(!test.inject(install_action::install, model, hooks) && calls == 1);
	calls = 0;
	// unknown title gives the same fail-closed result as an unreadable process list
	hooks.m_running = [&] { return ++calls > 1 && game_running(static_cast<game_id>(255)); };
	CHECK(!test.inject(install_action::install, model, hooks) && calls >= 2);
	CHECK(!fs::exists(test.m_paks) && !fs::exists(test.m_receipts));
	CHECK(test.run(install_action::install, model));
	for (const auto action : { install_action::remove, install_action::remove_all, install_action::erase }) {
		calls = 0;
		CHECK(!test.inject(action, action == install_action::remove_all ? fs::path{} : model, hooks) && calls >= 2);
		test.state(model, presence::linked);
	}
}

TEST(sp_install_foreign) {
	const s_fixture test(work);
	const auto model = test.add("red");
	fs::create_directory(test.m_paks);
	const auto target = test.m_paks / (stem(model) + ".pak");
	std::ofstream(target) << "somebody else's";
	CHECK(!test.state(model, presence::foreign).m_can_install);
	CHECK(!test.run(install_action::install, model));
	CHECK(!test.run(install_action::remove, model));
	CHECK(read_file(target, 64) == "somebody else's");
	CHECK(!fs::exists(test.m_paks / (stem(model) + ".utoc")) && !fs::exists(test.m_paks / (stem(model) + ".ucas")));
}

TEST(sp_install_copy_receipt) {
	const s_fixture test(work);
	const auto model = test.add("red");
	sp::testing::s_install_hooks hooks;
	hooks.m_force_copy = true;
	CHECK(test.inject(install_action::install, model, hooks));
	test.state(model, presence::copied);
	const auto pak = test.m_paks / (stem(model) + ".pak");
	if (!fs::is_regular_file(pak) || fs::is_symlink(pak) || fs::hard_link_count(pak) != 1) {
		CHECK(false);
		return;
	}
	const auto original = read_file(pak, 4096).value();
	auto changed = original;
	changed.at(0) ^= 1; // same size and file id
	std::fstream(pak, std::ios::binary | std::ios::in | std::ios::out).put(changed.front());
	CHECK(!test.state(model, presence::foreign).m_can_install);
	CHECK(!test.run(install_action::remove, model));
	CHECK(read_file(pak, 4096) == changed);
	std::fstream(pak, std::ios::binary | std::ios::in | std::ios::out).put(original.front());
	test.state(model, presence::copied);
	fs::rename(test.m_receipts, test.m_scripts / "lost");
	CHECK(!test.state(model, presence::foreign).m_can_install);
	CHECK(!test.run(install_action::remove, model) && !test.run(install_action::erase, model));
	CHECK(!test.run(install_action::remove_all));
	for (const auto* ext : { ".pak", ".utoc", ".ucas" }) {
		const auto name = stem(model) + ext;
		const auto source = read_file(model / name, 4096);
		CHECK(source && read_file(test.m_paks / name, 4096) == source);
	}
}

TEST(sp_install_two_libraries) {
	for (const bool copy : { false, true }) {
		const s_fixture first(work / (copy ? "copy" : "link"));
		const auto second = first.second_library();
		const auto blue = first.add("blue"), red = second.add("red");
		CHECK(second.state(red, presence::absent).m_can_install);
		sp::testing::s_install_hooks hooks;
		hooks.m_force_copy = copy;
		CHECK(first.inject(install_action::install, blue, hooks));
		const auto files = contents(first.m_paks), ledger = contents(first.m_receipts);
		const auto blocked = second.state(red, presence::absent);
		CHECK(!blocked.m_can_install && !blocked.m_switch && !blocked.m_reason.empty());
		CHECK(!second.run(install_action::install, red));
		CHECK(!second.run(install_action::switch_model, red));
		const auto all = second.change(install_action::remove_all, {});
		CHECK(all.m_message.find("pack") != std::string::npos);
		CHECK(contents(first.m_paks) == files && contents(first.m_receipts) == ledger);
		CHECK(!fs::exists(second.m_receipts) || fs::is_empty(second.m_receipts));
		first.state(blue, copy ? presence::copied : presence::linked);
		CHECK(first.run(install_action::remove, blue));
		CHECK(second.state(red, presence::absent).m_can_install);
		CHECK(second.run(install_action::install, red));
	}
}

TEST(sp_install_foreign_ledger) {
	const s_fixture test(work);
	const auto model = test.add("red");
	sp::testing::s_install_hooks hooks;
	hooks.m_force_copy = true;
	CHECK(test.inject(install_action::install, model, hooks));
	const auto files = contents(test.m_paks), library = contents(model);
	const auto original = contents(test.m_receipts);
	require_data(original.size() == 1, "expected one test receipt");
	const auto receipt = test.m_receipts / original.begin()->first;
	fs::rename(receipt, test.m_scripts / "original");
	fs::copy_file(test.m_scripts / "original", receipt);
	CHECK(!test.state(model, presence::foreign).m_can_remove);
	CHECK(!test.run(install_action::remove, model));
	CHECK(!test.run(install_action::erase, model));
	CHECK(!test.run(install_action::remove_all));
	CHECK(contents(test.m_paks) == files && contents(model) == library && contents(test.m_receipts) == original);
}

TEST(sp_install_orphan_receipt) {
	const s_fixture test(work);
	const auto model = test.add("red");
	test.add("cap", hat);
	CHECK(test.run(install_action::install, model));
	fs::rename(model, test.m_scripts / "lost");
	for (const auto* ext : { ".pak", ".utoc", ".ucas" })
		CHECK(fs::remove(test.m_paks / (stem(model) + ext)));
	const auto ledger = contents(test.m_receipts);
	const auto all = test.change(install_action::remove_all, {});
	CHECK(all.m_message.find("record") != std::string::npos);
	CHECK(!ledger.empty() && contents(test.m_receipts) == ledger && fs::is_empty(test.m_paks));
}

TEST(sp_install_switch) {
	const s_fixture test(work);
	const auto blue = test.add("blue"), red = test.add("red");
	CHECK(test.run(install_action::install, blue));
	CHECK(test.state(red, presence::absent).m_switch);
	CHECK(!test.run(install_action::install, red));
	sp::testing::s_install_hooks hooks;
	hooks.m_fail_after = 5;
	size_t steps = 0;
	hooks.m_after_file = [&](const fs::path&) { ++steps; };
	CHECK(!test.inject(install_action::switch_model, red, hooks) && steps == 5);
	test.state(blue, presence::linked);
	CHECK(test.state(red, presence::absent).m_switch);
	CHECK(test.run(install_action::switch_model, red));
	CHECK(test.state(blue, presence::absent).m_switch);
	test.state(red, presence::linked);
}

TEST(sp_install_same_build) {
	const s_fixture test(work);
	const auto root = test.m_game.m_folder;
	const auto then = fs::file_time_type::clock::now() - std::chrono::minutes(5);
	const auto update = [&](uint8_t payload) {
		s_cooked_package packages[]{ { body, sp_fixture::zen(body), {} } };
		packages[0].m_bytes.back() = payload;
		const auto files = sp::make_container("pakchunk1-WindowsClient", packages);
		const auto content = root / "Content" / "Paks";
		fs::create_directories(content);
		save(content / "pakchunk1-WindowsClient.utoc", files.m_toc);
		save(content / "pakchunk1-WindowsClient.ucas", files.m_data);
		for (const auto& entry : fs::directory_iterator(content))
			fs::last_write_time(entry.path(), then);
		fs::last_write_time(content, then);
		fs::last_write_time(root / "Saved" / "PersistentDownloadDir" / "Paks", then);
	};
	update(0);
	const auto old = test.add("old", hat, fit::unchecked), model = test.add("blue", body, fit::matches);
	const auto legacy = test.state(old, presence::absent);
	CHECK(legacy.m_fit == fit::unchecked && !legacy.m_can_install && !test.run(install_action::install, old));
	CHECK(test.state(model, presence::absent).m_fit == fit::matches);
	CHECK(test.run(install_action::install, model));
	update(1);
	CHECK(read_game(root).value().m_version == test.m_game.m_version);
	const auto warning = test.state(model, presence::linked);
	CHECK(warning.m_fit == fit::changed && warning.m_reason == "Convert again");
	CHECK(test.run(install_action::remove, model));
	const auto refused = test.change(install_action::install, model);
	CHECK(!refused.m_ok && refused.m_message.find("Convert again") != std::string::npos);
	const auto stale = test.state(model, presence::absent);
	CHECK(stale.m_fit == fit::changed && !stale.m_can_install && !stale.m_reason.empty());
}

TEST(sp_install_remove_all) {
	const s_fixture test(work);
	const auto blue = test.add("blue"), cap = test.add("cap", hat);
	CHECK(test.run(install_action::install, blue));
	sp::testing::s_install_hooks hooks;
	hooks.m_force_copy = true;
	CHECK(test.inject(install_action::install, cap, hooks));
	std::ofstream(test.m_paks / "other.pak") << "keep";
	hooks.m_fail_after = 4;
	size_t steps = 0;
	hooks.m_after_file = [&](const fs::path&) { ++steps; };
	CHECK(!test.inject(install_action::remove_all, {}, hooks) && steps == 4);
	test.state(blue, presence::linked);
	test.state(cap, presence::copied);
	CHECK(test.run(install_action::remove_all));
	test.state(blue, presence::absent);
	test.state(cap, presence::absent);
	CHECK(test.run(install_action::remove_all));
	CHECK(read_file(test.m_paks / "other.pak", 16) == "keep");
}

TEST(sp_install_erase) {
	const s_fixture test(work);
	const auto model = test.add("red");
	CHECK(test.run(install_action::install, model));
	sp::testing::s_install_hooks hooks;
	hooks.m_fail_after = 3;
	size_t steps = 0;
	hooks.m_after_file = [&](const fs::path& path) {
		++steps;
		CHECK(!fs::exists(path) && fs::exists(model / path.filename()) && fs::exists(model / manifest_name));
	};
	CHECK(!test.inject(install_action::erase, model, hooks) && steps == 3);
	test.state(model, presence::linked);
	CHECK(test.run(install_action::erase, model));
	CHECK(!fs::exists(model) && (!fs::exists(test.m_paks) || fs::is_empty(test.m_paks)));
	const auto result = sp::manage(install_action::status, test.m_scripts, test.m_game);
	CHECK(result.m_ok && result.m_rows.empty());
}

TEST(sp_install_erase_unrecognized) {
	const s_fixture test(work);
	const auto model = test.add("red");
	CHECK(test.run(install_action::install, model));
	const auto files = contents(test.m_paks), ledger = contents(test.m_receipts), library = contents(model);
	const auto packages = test.m_root / "Saved" / "PersistentDownloadDir";
	fs::rename(packages, test.m_root / "missing");
	CHECK(!read_game(test.m_root));
	CHECK(!test.run(install_action::erase, model));
	CHECK(contents(model) == library && contents(test.m_paks) == files && contents(test.m_receipts) == ledger);
	fs::rename(test.m_root / "missing", packages);
	test.state(model, presence::linked);
	fs::rename(model / manifest_name, test.m_scripts / "missing");
	CHECK(!test.run(install_action::erase, model));
	fs::rename(test.m_scripts / "missing", model / manifest_name);
	CHECK(contents(model) == library && contents(test.m_paks) == files && contents(test.m_receipts) == ledger);
	test.state(model, presence::linked);
}

TEST(sp_install_erase_missing_file) {
	const s_fixture test(work);
	const auto model = test.add("red");
	sp::testing::s_install_hooks hooks;
	hooks.m_force_copy = true;
	CHECK(test.inject(install_action::install, model, hooks));
	fs::rename(model / (stem(model) + ".ucas"), test.m_scripts / "missing");
	const auto files = contents(test.m_paks), ledger = contents(test.m_receipts), library = contents(model);
	CHECK(!test.run(install_action::erase, model));
	CHECK(contents(model) == library && contents(test.m_paks) == files && contents(test.m_receipts) == ledger);
}

TEST(sp_install_erase_duplicate_stem) {
	const s_fixture test(work);
	const auto model = test.add("red"), duplicate = model.parent_path() / "duplicate";
	fs::copy(model, duplicate, fs::copy_options::recursive);
	const auto files = contents(duplicate);
	CHECK(!test.state(model, presence::absent).m_can_install);
	CHECK(test.run(install_action::erase, duplicate));
	CHECK(!fs::exists(duplicate) && contents(model) == files);
	CHECK(!fs::exists(test.m_paks) && !fs::exists(test.m_receipts));
	CHECK(test.state(model, presence::absent).m_can_install);
}

TEST(sp_install_erase_active_duplicate) {
	const s_fixture test(work);
	const auto model = test.add("red"), duplicate = model.parent_path() / "duplicate";
	CHECK(test.run(install_action::install, model));
	const auto files = contents(model);
	fs::copy(model, duplicate, fs::copy_options::recursive);
	const auto installed = contents(test.m_paks), ledger = contents(test.m_receipts);
	CHECK(!test.run(install_action::erase, duplicate));
	CHECK(!test.run(install_action::erase, model));
	CHECK(contents(model) == files && contents(duplicate) == files);
	CHECK(contents(test.m_paks) == installed && contents(test.m_receipts) == ledger);
	test.state(model, presence::linked);
}

TEST(sp_install_erase_rollback) {
	for (const bool copy : { false, true }) {
		const s_fixture test(work / (copy ? "copy" : "link"));
		const auto model = test.add("red");
		sp::testing::s_install_hooks hooks;
		hooks.m_force_copy = copy;
		CHECK(test.inject(install_action::install, model, hooks));
		const auto files = contents(test.m_paks), ledger = contents(test.m_receipts), library = contents(model);
		CHECK(files.size() == 3 && ledger.size() == 1 && library.size() == 4);
		for (size_t at = 4; at <= 7; ++at) {
			size_t steps = 0;
			auto remaining = library;
			hooks.m_fail_after = at;
			hooks.m_after_file = [&](const fs::path& path) {
				++steps;
				CHECK(!fs::exists(path));
				if (steps <= 3)
					CHECK(path.parent_path() == test.m_paks && files.contains(path.filename()));
				else
					CHECK(path.parent_path() == model && remaining.erase(path.filename()) == 1);
			};
			const bool erased = test.inject(install_action::erase, model, hooks);
			CHECK(!erased && steps == at);
			if (erased)
				return;
			CHECK(contents(model) == library && contents(test.m_paks) == files && contents(test.m_receipts) == ledger);
			test.state(model, copy ? presence::copied : presence::linked);
		}
		CHECK(test.run(install_action::erase, model));
		CHECK(!fs::exists(model) && fs::is_empty(test.m_paks) && fs::is_empty(test.m_receipts));
	}
}

TEST(sp_install_erase_foreign_file) {
	const s_fixture test(work);
	const auto model = test.add("red");
	CHECK(test.run(install_action::install, model));
	std::ofstream(model / "other.txt") << "keep";
	CHECK(test.run(install_action::erase, model));
	CHECK(read_file(model / "other.txt", 16) == "keep" && contents(model).size() == 1);
	CHECK(fs::is_empty(test.m_paks) && fs::is_empty(test.m_receipts));
}

TEST(sp_install_reparse) {
	const s_fixture test(work);
	const auto model = test.add("red"), elsewhere = fs::absolute(work) / "elsewhere";
	fs::create_directory(elsewhere);
	std::error_code error;
	fs::create_directory_symlink(elsewhere, test.m_paks, error);
	if (error.value() == ERROR_PRIVILEGE_NOT_HELD) {
		std::puts("sp_install_reparse: skipped, no symlink privilege");
		return;
	}
	CHECK(!error);
	if (error)
		return;
	CHECK(!test.run(install_action::install, model));
	CHECK(fs::is_empty(elsewhere) && fs::is_symlink(test.m_paks));
	CHECK(fs::remove(test.m_paks));
	CHECK(test.run(install_action::install, model));
	test.state(model, presence::linked);
}
