// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <set>

#include "core/game/hash.h"
#include "core/manifest.h"
#include "core/sp/catalog.h"
#include "core/sp/pack_container.h"
#include "core/sp/pack_model.h"
#include "sp_fixtures.h"
#include "system/files.h"
#include "system/game_folder.h"
#include "system/model_store.h"
#include "system/scripts_folder.h"
#include "system/sp_fit.h"
#include "system/sp_import.h"
#include "system/sp_package.h"
#include "system/sp_preview.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

namespace rt_meshtool::sp_fixture {
	byte_buffer cooked_mesh(std::string_view path);
}

namespace {
	void check_rotation(const fs::path& folder) {
		const auto preview = open_saved_preview(folder, {});
		const auto front = preview->draw({}, 320, -20.f, 0.f, {});
		const auto side = preview->draw({}, 320, 40.f, 0.f, {});
		CHECK(front.m_width == 320 && side.m_width == 320 && front.m_problems.empty() && side.m_problems.empty());
		CHECK(std::ranges::any_of(front.m_rgba, [](uint8_t value) { return value != 0; }) && front.m_rgba != side.m_rgba);
	}

	std::set<fs::path> entries(const fs::path& root) {
		std::set<fs::path> paths;
		for (const auto& entry : fs::recursive_directory_iterator(root))
			paths.insert(entry.path());
		return paths;
	}

	void write(const fs::path& path, std::string_view text) {
		fs::create_directories(path.parent_path());
		std::ofstream(path, std::ios::binary) << text;
	}

	void add_model(const fs::path& folder, const std::string& name) {
		const std::string content = "the bytes of " + name;
		s_manifest manifest;
		manifest.m_app = "0.0.1";
		manifest.m_name = name;
		manifest.m_game_id = game_id::silver_palace;
		manifest.m_version = "12345678_ABCDEF01";
		manifest.m_build_fingerprint = std::string(40, 'a');
		manifest.m_character_id = "susan";
		manifest.m_character = "Susan";
		manifest.m_outfit_id = "default";
		manifest.m_outfit = "Default";
		manifest.m_files = { { "made.utoc", content.size(), sha256({ reinterpret_cast<const uint8_t*>(content.data()), content.size() }) } };
		manifest.m_parts = { { "c_body01", "made.utoc", "SilverPalace/Content/Made.uasset", {} } };
		write(folder / "made.utoc", content);
		write(folder / manifest_name, manifest_text(manifest));
	}
}

// whatever is wrong with the request, nothing is written and there is one sentence to show
TEST(sp_package_refused_requests) {
	const auto root = fs::absolute(work);
	const auto game = root / "game", models = models_folder(root / "scripts", game_id::silver_palace), output = models / "_new-sample";
	sp_fixture::game(game);
	fs::create_directories(output);
	write(root / "figure.glb", "no model");
	write(root / "SK_OtherDefault_C_Body01.glb", "no model");
	write(root / "figure.fbx", "no model");
	s_convert_request good;
	good.m_game = game;
	good.m_mod = root / "figure.glb";
	good.m_output = output;
	good.m_name = "Figure";
	good.m_game_version = "12345678_ABCDEF01";
	const auto before = entries(root);
	const auto refused = [&](const s_convert_request& request, std::string_view part) {
		const auto result = sp::convert(request, {}, {});
		CHECK(result.m_status == convert_status::failed && result.m_problems.size() == 1);
		CHECK(!result.m_problems.empty() && result.m_problems[0].m_blocks && result.m_problems[0].m_text.find(part) != std::string::npos);
		CHECK(entries(root) == before);
	};
	refused(good, "cannot be converted"); // not even a glb
	auto request = good;
	request.m_mod = root / "figure.fbx";
	refused(request, "Only a single rigged .glb");
	request.m_mod = root / "SK_OtherDefault_C_Body01.glb";
	refused(request, "Only Susan's default body");
	request.m_mod = root / "missing.glb";
	refused(request, "Cannot read");
	request = good;
	request.m_options = { 0 };
	refused(request, "no options");
	request = good;
	request.m_game_version = "12345679_ABCDEF01";
	refused(request, "was updated");
	request = good;
	request.m_game = root / "scripts";
	refused(request, "not a Silver Palace installation");
	for (const auto& place : { game / "Saved" / "Paks", game, root / "elsewhere" }) {
		request = good;
		request.m_output = place;
		refused(request, "only be written below");
	}
	std::stop_source stop;
	stop.request_stop();
	const auto cancelled = sp::convert(good, [](const s_progress&) { CHECK(false); }, stop.get_token());
	CHECK(cancelled.m_status == convert_status::cancelled && cancelled.m_problems.empty() && entries(root) == before);
}

// needs the game, the user's own key file in RT_MESHTOOL_SP_KEYS and figure.glb
TEST(sp_package_installed) {
	const auto folder = path_from_environment("RT_MESHTOOL_SP_GAME"), vectors = path_from_environment("RT_MESHTOOL_SP_PACKS");
	if (!folder || !vectors)
		return;
	const auto game = read_game(*folder);
	CHECK(game.has_value());
	if (!game)
		return;
	const auto models = models_folder(fs::absolute(work) / "scripts", game_id::silver_palace);
	fs::create_directories(models);
	s_convert_request request;
	request.m_mod = *vectors / "figure.glb";
	request.m_game = game->m_folder;
	request.m_game_version = game->m_version;
	request.m_name = "Made Figure";
	const auto info = sp::inspect(request.m_mod, request.m_game, {});
	CHECK(info.m_convertible && info.m_character_id == "susan" && info.m_outfit_id == "default");

	// cancelled at every step it reports. nothing may be left
	for (size_t stop_at = 0, steps = 1; stop_at < steps; stop_at += 4) {
		request.m_output = make_work_folder(models);
		std::stop_source stop;
		size_t step = 0;
		float last = 0.f;
		const auto result = sp::convert(request, [&](const s_progress& progress) {
			CHECK(progress.m_fraction >= last && progress.m_fraction <= 1.f);
			last = progress.m_fraction;
			if (step++ == stop_at)
				stop.request_stop();
		}, stop.get_token());
		CHECK(result.m_status == convert_status::cancelled || (result.m_status == convert_status::done && last == 1.f));
		CHECK(fs::is_empty(request.m_output) || result.m_status == convert_status::done);
		if (result.m_status == convert_status::cancelled)
			steps = (std::max)(steps, step + 5);
		drop_work_folder(request.m_output);
	}

	std::vector<byte_buffer> made;
	for (int i = 0; i < 2; ++i) { // the same bytes each time
		request.m_output = make_work_folder(models);
		const auto result = sp::convert(request, {}, {});
		CHECK(result.m_status == convert_status::done);
		for (const auto& problem : result.m_problems)
			if (problem.m_blocks || problem.m_text.empty()) {
				CHECK(false);
				std::printf("  %s (%s)\n", problem.m_text.c_str(), problem.m_detail.c_str());
			}
		if (result.m_status != convert_status::done)
			return;
		const auto text = read_file(request.m_output / manifest_name, 65536);
		CHECK(text && text->find(":\\") == std::string::npos);
		made.push_back(text ? byte_buffer(text->begin(), text->end()) : byte_buffer{});
	}
	CHECK(made[0] == made[1]);
	const auto place = find_place(models, "susan", request.m_name, game_id::silver_palace);
	CHECK(place_model(models, request.m_output, place.m_folder, usual_patience, game_id::silver_palace) == store_result::done);
	const auto listed = list_models(models);
	CHECK(listed.size() == 1 && !listed[0].m_damaged && listed[0].m_manifest.m_files.size() == 5);
	const auto picture = open_saved_preview(place.m_folder, {})->draw({}, 64, 40.f, 0.f, {});
	CHECK(picture.m_width == 64);
	const auto& manifest = listed.at(0).m_manifest;
	CHECK(!manifest.m_finished && sp::check_fit(game->m_folder, manifest, {}) == sp::fit::matches);
	const auto toc = place.m_folder / manifest.m_parts.at(0).m_file;
	std::set<std::string> replaced;
	for (const auto& path : sp::list_mod_files(toc, {})) {
		constexpr std::string_view prefix = "SilverPalace/Content/";
		if (path.ends_with(".uasset") && path.starts_with(prefix) && !path.starts_with("SilverPalace/Content/ModelChanger/"))
			replaced.insert("/Game/" + path.substr(prefix.size(), path.size() - prefix.size() - 7));
	}
	CHECK(replaced.size() > 1 && replaced.contains(std::string(sp::body_package)));
	const auto samples = sp::sample_packages();
	for (const auto& dependency : manifest.m_packages) {
		if (dependency.m_replaced)
			CHECK(replaced.erase(dependency.m_package) == 1);
		else
			CHECK(std::ranges::find(samples, dependency.m_package) != samples.end());
	}
	CHECK(replaced.empty());
	CHECK(std::ranges::find(manifest.m_packages, samples.front(), &s_package_dependency::m_package) != manifest.m_packages.end());
	const auto meshes = sp::read_mod_meshes(toc, {});
	CHECK(meshes.size() == 1 && meshes[0].m_path == listed[0].m_manifest.m_parts[0].m_asset_path);
	s_library_request library;
	library.m_scripts = fs::absolute(work) / "scripts";
	CHECK(sp::package_library(library, {}, {}).m_problems.empty());
	check_rotation(place.m_folder);
	auto older = manifest;
	CHECK(std::erase_if(older.m_files, [](const auto& file) { return file.m_name == saved_preview_name; }) == 1);
	CHECK(fs::remove(place.m_folder / saved_preview_name));
	write(place.m_folder / manifest_name, manifest_text(older));
	CHECK(sp::make_preview(library.m_scripts, *game, place.m_folder, {}).m_status == convert_status::done);
	check_rotation(place.m_folder);
	auto restored = list_models(models).at(0).m_manifest;
	CHECK(std::erase_if(restored.m_files, [](const auto& file) { return file.m_name == saved_preview_name; }) == 1);
	CHECK(manifest_text(restored) == manifest_text(older));
	CHECK(sp::package_library(library, {}, {}).m_problems.empty());
}

TEST(sp_package_finished_preview) {
	const auto root = fs::absolute(work), scripts = root / "scripts", models = models_folder(scripts, game_id::silver_palace);
	sp_fixture::game(root / "game");
	const auto game = read_game(root / "game").value();
	const std::string mesh = "/Game/ArtRes/CharRes/Hero/Unit/Default/Role/Meshes/Combat/SK_UnitDefault_C_Body01";
	const auto pack = sp::make_container("Coat", std::vector<s_cooked_package>{ { mesh, sp_fixture::cooked_mesh(mesh), {} } });
	const auto save = [&](const char* name, byte_view data) { write(root / "mod" / name, { reinterpret_cast<const char*>(data.data()), data.size() }); };
	save("Coat.utoc", pack.m_toc);
	save("Coat.pak", pack.m_pak);
	save("Coat.ucas", pack.m_data);
	fs::create_directories(models);
	s_convert_request request;
	request.m_mod = root / "mod";
	request.m_output = make_work_folder(models);
	request.m_game = game.m_folder;
	request.m_game_version = game.m_version;
	request.m_name = "Coat";
	CHECK(sp::import_finished(request, {}, {}).m_status == convert_status::done);
	const auto folder = models / "finished" / "coat";
	CHECK(place_model(models, request.m_output, folder, usual_patience, game_id::silver_palace) == store_result::done);
	const auto before = read_file(folder / manifest_name, 65536);
	CHECK(before);
	std::stop_source stop;
	stop.request_stop();
	CHECK(sp::make_preview(scripts, game, folder, stop.get_token()).m_status == convert_status::cancelled);
	const auto refused = [&] {
		const auto result = sp::make_preview(scripts, game, folder, {});
		CHECK(result.m_status == convert_status::failed && !result.m_problems.empty() && result.m_problems.front().m_blocks);
		CHECK(read_file(folder / manifest_name, 65536) == before);
	};
	write(folder / saved_preview_name, "keep");
	refused();
	CHECK(read_file(folder / saved_preview_name, 16) == "keep");
	fs::remove(folder / saved_preview_name);
	fs::create_hard_link(folder / "Coat.pak", root / "alias");
	refused();
	fs::remove(root / "alias");
	const auto record = scripts / "rt_sp" / "installed" / "other.receipt";
	write(record, "keep");
	refused();
	CHECK(read_file(record, 16) == "keep");
	fs::remove(record);
	CHECK(!fs::exists(folder / saved_preview_name));
	const auto unchanged = entries(root);
	CHECK(sp::make_preview(scripts, game, folder, {}).m_status == convert_status::done);
	check_rotation(folder);
	const auto saved = read_file(folder / manifest_name, 65536);
	CHECK(saved && sp::make_preview(scripts, game, folder, {}).m_status == convert_status::failed);
	CHECK(read_file(folder / manifest_name, 65536) == saved && entries(root).size() == unchanged.size() + 1);
	for (const auto* name : { "Coat.utoc", "Coat.pak", "Coat.ucas" })
		CHECK(read_file(folder / name, 1 << 20) == read_file(request.m_mod / name, 1 << 20));
	CHECK(list_models(models).at(0).m_manifest.m_finished);
}

TEST(sp_package_library_checks_files) {
	s_library_request request;
	request.m_scripts = fs::absolute(work) / "scripts";
	const auto models = models_folder(request.m_scripts, game_id::silver_palace);
	CHECK(sp::package_library(request, {}, {}).m_status == convert_status::done);
	add_model(models / "susan" / "first", "First");
	add_model(models / "susan" / "second", "Second");
	write(models / "_live" / "library.json", "keep");
	const auto before = entries(work);
	auto result = sp::package_library(request, {}, {});
	CHECK(result.m_status == convert_status::done && result.m_problems.empty() && result.m_bytes && !result.m_changed && !result.m_restart && result.m_file.empty());
	write(models / "susan" / "second" / "made.utoc", "the bytes of secone"); // the same length
	result = sp::package_library(request, {}, {});
	CHECK(result.m_status == convert_status::done && result.m_problems.size() == 1 && result.m_problems[0].m_subject == "Second" && !result.m_problems[0].m_blocks);
	std::stop_source stop;
	stop.request_stop();
	CHECK(sp::package_library(request, {}, stop.get_token()).m_status == convert_status::cancelled);
	CHECK(entries(work) == before && read_file(models / "_live" / "library.json", 32) == "keep");
	CHECK(sp::key_file(request.m_scripts) == request.m_scripts / "rt_sp" / "archive_keys.txt");
}

TEST(sp_package_library_streams) {
	s_library_request request;
	request.m_scripts = fs::absolute(work) / "scripts";
	const auto models = models_folder(request.m_scripts, game_id::silver_palace);
	const auto folder = models / "susan" / "coat";
	add_model(folder, "Coat");
	auto manifest = list_models(models).at(0).m_manifest;
	constexpr size_t block = 1 << 20;
	std::string data(2 * block + 17, 'a');
	data[block] = 'b';
	data.back() = 'c';
	const auto companion = folder / "made.ucas";
	write(companion, data);
	const auto hash = sha256({ reinterpret_cast<const uint8_t*>(data.data()), data.size() });
	manifest.m_files.insert(manifest.m_files.begin(), s_manifest_file{ "made.ucas", data.size(), hash });
	write(folder / manifest_name, manifest_text(manifest));
	const auto total = data.size() + fs::file_size(folder / "made.utoc");
	const auto good = sp::package_library(request, {}, {});
	CHECK(good.m_status == convert_status::done && good.m_problems.empty() && good.m_bytes == total);

	std::stop_source stop;
	size_t reports = 0;
	const auto cancelled = sp::package_library(request, [&](const s_progress& progress) {
		++reports;
		CHECK(progress.m_fraction > 0.f && progress.m_fraction < 0.5f);
		stop.request_stop();
	}, stop.get_token());
	CHECK(reports == 1 && cancelled.m_status == convert_status::cancelled);
	CHECK(!cancelled.m_bytes && cancelled.m_problems.empty() && !cancelled.m_changed);

	// Grow the next file after listing: hashing only its original prefix would still match.
	const auto grown = sp::package_library(request, [&](const s_progress& progress) {
		if (progress.m_fraction < 1.f)
			std::ofstream(folder / "made.utoc", std::ios::binary | std::ios::app) << 'x';
	}, {});
	CHECK(grown.m_problems.size() == 1 && grown.m_problems.front().m_kind == problem_kind::file_damaged);
	add_model(folder, "Coat");
	write(folder / manifest_name, manifest_text(manifest));
	data.back() = 'd';
	write(companion, data);
	const auto damaged = sp::package_library(request, {}, {});
	CHECK(damaged.m_status == convert_status::done && damaged.m_problems.size() == 1 && damaged.m_bytes == total);
}
