// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <algorithm>
#include <chrono>
#include <fstream>

#include "core/game/hash.h"
#include "core/manifest.h"
#include "core/mod/ini.h"
#include "core/sp/catalog.h"
#include "core/sp/pack_container.h"
#include "core/sp/pack_model.h"
#include "core/sp/sp.h"
#include "sp_fixtures.h"
#include "sp_pack_fixtures.h"
#include "system/game_folder.h"
#include "system/sp_fit.h"

using namespace rt_meshtool;
using namespace rt_meshtool::sp;
namespace fs = std::filesystem;

namespace {
	s_manifest model() {
		s_manifest manifest;
		manifest.m_app = "0.1.0";
		manifest.m_name = "Sample";
		manifest.m_game_id = game_id::silver_palace;
		manifest.m_version = "12345678_ABCDEF01";
		manifest.m_build_fingerprint = build_fingerprint(manifest.m_version);
		manifest.m_character_id = "sample";
		manifest.m_character = "Sample";
		manifest.m_outfit_id = "default";
		manifest.m_outfit = "Default";
		manifest.m_files = { { "sample.utoc", 1, std::string(64, 'a') } };
		manifest.m_parts = { { "body", "sample.utoc", file_of_package(body_package) + ".uasset", {} } };
		return manifest;
	}

	void save(const fs::path& path, byte_view data) {
		std::ofstream out(path, std::ios::binary);
		out.exceptions(std::ios::failbit | std::ios::badbit);
		out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
	}

	void settle(const fs::path& paks) {
		const auto then = fs::file_time_type::clock::now() - std::chrono::minutes(5);
		for (const auto& entry : fs::directory_iterator(paks))
			fs::last_write_time(entry.path(), then);
		fs::last_write_time(paks, then);
	}
}

TEST(sp_fit_manifest) {
	auto manifest = model();
	const auto old = manifest_text(manifest);
	CHECK(old.find("packages") == old.npos && old.find("finished") == old.npos);
	const auto legacy = parse_manifest(old);
	CHECK(legacy && check_fit({}, *legacy, {}) == fit::unchecked);
	CHECK(legacy && replaced_packages(*legacy) == std::vector<std::string>{ lower_case(body_package) });
	manifest.m_parts.front().m_asset_path = "Made/Unit.UASSET";
	CHECK(replaced_packages(manifest) == std::vector<std::string>{ "/game/made/unit" });
	manifest.m_packages = { { "/Game/Made/Unit", std::string(64, 'b'), true }, { "/Game/Test 1.2/Sample", std::string(64, 'c'), false } };
	const auto text = manifest_text(manifest);
	const auto parsed = parse_manifest(text);
	CHECK(parsed && !parsed->m_finished && parsed->m_packages.size() == 2 && manifest_text(*parsed) == text);
	CHECK(parsed && replaced_packages(*parsed) == std::vector<std::string>{ "/game/made/unit" });
	const auto malformed = [&](std::string_view from, std::string_view to) {
		auto bad = text;
		bad.replace(bad.find(from), from.size(), to);
		CHECK(!parse_manifest(bad));
	};
	malformed("\"finished\": false", "\"finished\": null");
	malformed("\"finished\": false", "\"finished\": true, \"finished\": false");
	malformed("\"packages\":", "\"packages\": [], \"packages\":");
	malformed("\"packages\":", "\"packages\": null, \"other\":");
	malformed("\"packages\":", "\"other\":");
	malformed("\"replaced\": true", "\"replaced\": true, \"replaced\": false");
	malformed("\"replaced\": true", "\"replaced\": 1");
	malformed("\"replaced\": true", "\"replaced\": false");
	malformed(std::string(64, 'b'), "");
	malformed(std::string(64, 'c'), std::string(64, 'A'));
	malformed("/Game/Test 1.2/Sample", "/Game/made/unit");
	for (const auto* path : { "", "Game/Unit", "/Engine/Unit", "/Game/", "/Game//Unit", "/Game/../Unit", "/Game/./Unit", "/Game/Unit/", "/Game/Unit.uasset",
		"/Game/Unit:bad", "/Game/Unit ", "/Game/Unit./Other", "/Game/Unit\\\\Other" })
		malformed("/Game/Made/Unit", path);
	malformed("/Game/Made/Unit", "/Game/" + std::string(251, 'a'));
	manifest.m_finished = true;
	CHECK(!parse_manifest(manifest_text(manifest)));
	manifest.m_packages = { { "/Game/Made/Unit", {}, true } };
	const auto imported = parse_manifest(manifest_text(manifest));
	CHECK(imported && imported->m_finished && manifest_text(*imported) == manifest_text(manifest));
	CHECK(imported && check_fit({}, *imported, {}) == fit::finished);
	CHECK(imported && replaced_packages(*imported) == std::vector<std::string>{ "/game/made/unit" });
	manifest.m_packages.push_back({ "/Game/Other", {}, false });
	CHECK(!parse_manifest(manifest_text(manifest)));
	manifest.m_packages.clear();
	CHECK(!parse_manifest(manifest_text(manifest)));
}

TEST(sp_fit_same_build) {
	const auto game = fs::absolute(work) / "SilverPalace";
	sp_fixture::game(game);
	const auto paks = game / "Saved" / "PersistentDownloadDir" / "Paks";
	auto manifest = model();
	const auto samples = sample_packages();
	std::vector<std::string> names{ std::string(body_package) };
	names.insert(names.end(), samples.begin(), samples.end());
	const std::string extra = "/Game/Made/MI_Extra";
	std::vector<s_cooked_package> packages;
	const auto add = [&](const std::string& name) {
		auto made = name == samples[3] || name == extra ? sp_fixture::material_sample() : sp_fixture::texture_sample("PF_BC7");
		made.m_names[1] = name;
		packages.push_back({ name, sp_fixture::package_file(made), {} });
	};
	for (const auto& name : names)
		add(name);
	add(extra);
	const auto write = [&] {
		const auto files = make_container("base", packages);
		save(paks / "base.utoc", files.m_toc);
		save(paks / "base.ucas", files.m_data);
	};
	write();
	settle(paks);
	const auto shipped = read_packages(game, names, {});
	s_model_source source;
	source.m_materials.resize(2);
	s_body_report made;
	// two skin slots share their samples, one replaces the material sample itself
	made.m_slots = { { "Skin", samples[3], 0, true }, { "Extra", extra, 1, true }, { "Unused", samples[5], {}, false } };
	const auto dressed = dress_body(packages.front(), source, made, "Sample", std::span(shipped).subspan(1), {});
	CHECK((dressed.m_samples == std::vector<size_t>{ 0, 3 }));
	manifest.m_packages = conversion_dependencies(game, shipped, made, dressed, {});
	const auto parsed = parse_manifest(manifest_text(manifest));
	CHECK(parsed && parsed->m_packages.size() == 4);
	if (!parsed)
		return;
	for (const auto& dependency : parsed->m_packages) {
		const auto item = std::ranges::find(packages, dependency.m_package, &s_cooked_package::m_package);
		CHECK(item != packages.end() && dependency.m_sha256 == sha256(item->m_bytes));
		CHECK(dependency.m_replaced == (dependency.m_package != samples[0]));
	}
	auto expected = std::vector<std::string>{ lower_case(body_package), lower_case(samples[3]), lower_case(extra) };
	std::ranges::sort(expected);
	CHECK(replaced_packages(*parsed) == expected);
	const auto fits = [&] { return check_fit(game, *parsed, {}); };
	CHECK(fits() == fit::matches);
	std::stop_source stop;
	stop.request_stop();
	CHECK(check_fit(game, *parsed, stop.get_token()) == fit::unavailable);
	CHECK(check_fit({}, *parsed, {}) == fit::unavailable);
	// change one byte of a valid package without touching the executable
	const auto change = [&](size_t index) {
		auto& bytes = packages.at(index).m_bytes;
		bytes.at(bytes.size() - 5) ^= 1;
		write();
		settle(paks);
	};
	change(2); // normal map sample, not used
	CHECK(fits() == fit::matches);
	change(1); // colour sample, not replaced
	const auto installed = read_game(game);
	CHECK(installed && installed->m_version == parsed->m_version && build_fingerprint(installed->m_version) == parsed->m_build_fingerprint);
	CHECK(fits() == fit::changed);
	bool refused = false;
	try {
		conversion_dependencies(game, shipped, made, dressed, {});
	} catch (const c_data_error&) {
		refused = true;
	}
	CHECK(refused);
	change(1);
	CHECK(fits() == fit::matches);
	change(packages.size() - 1); // replaced, not a sample
	CHECK(fits() == fit::changed);
	packages.pop_back();
	write();
	CHECK(fits() == fit::unavailable); // update in progress
	settle(paks);
	CHECK(fits() == fit::changed); // proven absent
	fs::remove(paks / "base.ucas");
	settle(paks);
	CHECK(fits() == fit::unavailable); // cannot read the archive
}
