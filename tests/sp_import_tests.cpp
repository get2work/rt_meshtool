// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <Windows.h>
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <set>

#include "core/game/hash.h"
#include "core/manifest.h"
#include "core/sp/catalog.h"
#include "core/sp/pack_container.h"
#include "core/sp/sp.h"
#include "sp_fixtures.h"
#include "system/files.h"
#include "system/model_store.h"
#include "system/scripts_folder.h"
#include "system/sp_fit.h"
#include "system/sp_import.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

namespace {
	constexpr auto body = "/Game/ArtRes/CharRes/Hero/Unit/Default/Role/Meshes/Combat/SK_UnitDefault_C_Body01";
	constexpr auto tint = "/Game/Made/Textures/T_Coat";

	void save(const fs::path& path, byte_view data) {
		fs::create_directories(path.parent_path());
		std::ofstream stream(path, std::ios::binary);
		stream.exceptions(std::ios::badbit | std::ios::failbit);
		stream.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
		stream.close();
	}

	fs::path make_set(const fs::path& folder, const std::string& stem, bool mesh = true) {
		std::vector<s_cooked_package> packages{ { tint, sp_fixture::zen(tint), byte_buffer((1 << 20) + 17, 42) } };
		if (mesh)
			packages.push_back({ body, sp_fixture::zen(body), {} });
		const auto files = sp::make_container(stem, packages);
		save(folder / (stem + ".utoc"), files.m_toc);
		save(folder / (stem + ".ucas"), files.m_data);
		save(folder / (stem + ".pak"), files.m_pak);
		return folder / (stem + ".utoc");
	}

	s_convert_request import_request(const fs::path& work) {
		const auto root = fs::absolute(work);
		s_convert_request request;
		request.m_mod = root / "mod";
		request.m_name = "My outfit";
		request.m_game = root / "game";
		request.m_game_version = "12345678_ABCDEF01";
		sp_fixture::game(request.m_game);
		const auto models = models_folder(root / "scripts", game_id::silver_palace);
		fs::create_directories(models);
		request.m_output = make_work_folder(models);
		CHECK(!request.m_output.empty());
		return request;
	}

	void refused(const s_convert_request& request) {
		const auto result = sp::import_finished(request, {}, {});
		CHECK(result.m_status == convert_status::failed && !result.m_problems.empty());
		CHECK(std::ranges::any_of(result.m_problems, [](const auto& problem) { return problem.m_blocks && !problem.m_text.empty(); }));
		CHECK(!fs::exists(request.m_output) || fs::is_empty(request.m_output));
	}

	s_manifest imported(const s_convert_request& request, const fs::path& toc) {
		float last = 0.f;
		const auto result = sp::import_finished(request, [&](const s_progress& at) {
			CHECK(at.m_fraction >= last && at.m_fraction <= 1.f);
			last = at.m_fraction;
		}, {});
		CHECK(result.m_status == convert_status::done && last == 1.f);
		CHECK(std::ranges::none_of(result.m_problems, &s_problem::m_blocks));
		CHECK(std::ranges::any_of(result.m_problems, [](const auto& warning) { return warning.m_text.find("version") != std::string::npos; }));
		const auto text = read_file(request.m_output / manifest_name, 65536);
		const auto manifest = parse_manifest(text.value_or(""));
		CHECK(manifest && manifest->m_finished && manifest->m_game_id == game_id::silver_palace);
		if (!manifest)
			return {};
		CHECK(manifest->m_name == request.m_name && manifest->m_character_id == "finished");
		CHECK(manifest->m_version == request.m_game_version && manifest->m_build_fingerprint == sp::build_fingerprint(request.m_game_version));
		CHECK(manifest->m_parts.size() == 1 && manifest->m_parts.front().m_file == to_text(toc.filename()));
		CHECK(manifest->m_files.size() == 3 && std::distance(fs::directory_iterator(request.m_output), fs::directory_iterator{}) == 4);
		for (const auto* extension : { ".utoc", ".ucas", ".pak" }) {
			const auto source = fs::path(toc).replace_extension(extension);
			const auto copy = request.m_output / source.filename();
			const auto original = read_file(source, 2 << 20);
			CHECK(original && original == read_file(copy, 2 << 20));
			CHECK(!fs::equivalent(source, copy));
			const auto file = std::ranges::find(manifest->m_files, to_text(source.filename()), &s_manifest_file::m_name);
			CHECK(file != manifest->m_files.end() && original && file->m_bytes == original->size() && file->m_sha256 == sha256({ reinterpret_cast<const uint8_t*>(original->data()), original->size() }));
		}
		CHECK(!fs::exists(request.m_game / "Saved" / "Paks"));
		return *manifest;
	}
}

TEST(sp_import_nested_finished_set) {
	const auto request = import_request(work);
	const auto toc = make_set(request.m_mod / "nested", "pakchunk2-Blue_Coat-WindowsClient_99_P");
	const auto manifest = imported(request, toc);
	CHECK(manifest.m_character == "Unit" && manifest.m_outfit == "Default");
	CHECK(sp::check_fit(request.m_game, manifest, {}) == sp::fit::finished);
	CHECK((sp::replaced_packages(manifest) == std::vector<std::string>{ "/game/artres/charres/hero/unit/default/role/meshes/combat/sk_unitdefault_c_body01", "/game/made/textures/t_coat" }));
	std::set<std::string> names;
	for (const auto& file : manifest.m_packages) {
		CHECK(file.m_replaced && file.m_sha256.empty());
		CHECK(names.insert(file.m_package).second);
	}
	CHECK((names == std::set<std::string>{ body, tint })); // .ubulk belongs to the texture
	CHECK(manifest.m_parts.size() == 1 && (manifest.m_parts[0].m_asset_path == sp::file_of_package(body) + ".uasset" ||
		manifest.m_parts[0].m_asset_path == sp::file_of_package(tint) + ".uasset"));
	const auto models = request.m_output.parent_path();
	const auto place = find_place(models, "finished", request.m_name, game_id::silver_palace);
	CHECK(place_model(models, request.m_output, place.m_folder, usual_patience, game_id::silver_palace) == store_result::done);
	const auto listed = list_models(models);
	CHECK(listed.size() == 1 && !listed[0].m_damaged && listed[0].m_manifest.m_finished);
}

TEST(sp_import_chosen_set_and_stale_selection) {
	auto request = import_request(work);
	make_set(request.m_mod, "Another_99_P");
	const auto toc = make_set(request.m_mod, "Tint_99_P", false);
	refused(request);
	request.m_mod = toc.parent_path() / "Missing_99_P.utoc";
	refused(request);
	request.m_mod = toc;
	const auto manifest = imported(request, toc);
	CHECK(!manifest.m_character.empty() && manifest.m_packages.size() == 1 && manifest.m_packages.front().m_package == tint);
	const auto before = read_file(request.m_output / manifest_name, 65536);
	CHECK(sp::import_finished(request, {}, {}).m_status == convert_status::failed);
	CHECK(before && before == read_file(request.m_output / manifest_name, 65536));
}

TEST(sp_import_incomplete_and_split_sets) {
	auto request = import_request(work);
	const auto folder = request.m_mod;
	const auto toc = make_set(folder, "Dress");
	save(folder / "model.glb", byte_buffer{ 1 });
	refused(request);
	fs::remove(folder / "model.glb");
	request.m_mod = folder / "Dress.pak";
	refused(request);
	request.m_mod = toc;
	fs::rename(folder / "Dress.pak", folder / "Wrong.pak");
	refused(request);
	fs::rename(folder / "Wrong.pak", folder / "Dress.pak");
	fs::create_hard_link(folder / "Dress.pak", folder / "alias");
	refused(request);
	fs::remove(folder / "alias");
	save(folder / "Dress_s2.ucas", byte_buffer{ 1 });
	refused(request);
	fs::remove(folder / "Dress_s2.ucas");
	std::fstream(toc, std::ios::binary | std::ios::in | std::ios::out).seekp(52).put(2);
	refused(request); // even if the second partition is missing
	save(toc, byte_buffer{ 1 });
	refused(request);
}

TEST(sp_import_only_empty_work_folders) {
	auto request = import_request(work);
	make_set(request.m_mod, "Dress");
	const auto output = request.m_output;
	for (const auto& folder : { request.m_game / "Saved" / "Paks", models_folder(request.m_game, game_id::silver_palace) / "_new-abcdefgh",
		output.parent_path() / "finished" / "model", output.parent_path() / "_new-missing" }) {
		request.m_output = folder;
		if (folder.filename() != "_new-missing")
			fs::create_directories(folder);
		refused(request);
	}
	request.m_output = output;
	request.m_game_version = "12345679_ABCDEF01";
	refused(request);
}

TEST(sp_import_cancellation_and_late_collision) {
	auto request = import_request(work);
	request.m_mod = make_set(request.m_mod, "Dress");
	for (const float stop_at : { 0.f, 0.3f, 0.6f, 0.9f, 1.f }) {
		std::stop_source stop;
		const auto result = sp::import_finished(request, [&](const s_progress& at) {
			if (at.m_fraction >= stop_at)
				stop.request_stop();
		}, stop.get_token());
		CHECK(result.m_status == convert_status::cancelled && result.m_problems.empty() && fs::is_empty(request.m_output));
	}
	const auto other = request.m_output / "Dress.pak";
	const auto result = sp::import_finished(request, [&](const s_progress& at) {
		if (at.m_fraction == 0.f) {
			std::error_code error;
			fs::rename(request.m_mod, request.m_mod.parent_path() / "gone.utoc", error);
			CHECK(error);
			fs::rename(request.m_output, request.m_output.parent_path() / "gone", error);
			CHECK(error);
			std::ofstream(other) << "keep";
		}
	}, {});
	CHECK(result.m_status == convert_status::failed && read_file(other, 16) == "keep");
	CHECK(std::distance(fs::directory_iterator(request.m_output), fs::directory_iterator{}) == 1);
}

TEST(sp_import_dotted_package_directory) {
	const auto request = import_request(work);
	const std::string package = "/Game/Made/Textures_v2/T_Coat";
	const std::vector<s_cooked_package> packages{ { package, sp_fixture::zen(package), { 1, 2 } } };
	auto files = sp::make_container("Paint", packages);
	// Zen itself forbids dots. Only a directory index can claim such a path.
	const std::string folder = "Textures_v2";
	const auto found = std::search(files.m_toc.begin(), files.m_toc.end(), folder.begin(), folder.end());
	require_data(found != files.m_toc.end(), "missing fixture directory");
	found[folder.find('_')] = '.';
	const auto toc = request.m_mod / "Paint.utoc";
	save(toc, files.m_toc);
	save(request.m_mod / "Paint.ucas", files.m_data);
	save(request.m_mod / "Paint.pak", files.m_pak);
	const auto indexed = sp::list_mod_files(toc, {});
	CHECK(std::ranges::find(indexed, "SilverPalace/Content/Made/Textures.v2/T_Coat.uasset") != indexed.end());
	try {
		sp::list_install_files(toc, {});
		CHECK(false);
	} catch (const c_data_error& error) {
		CHECK(error.kind() == problem_kind::not_supported);
	}
	refused(request);
}

TEST(sp_import_chunk_coverage) {
	const auto request = import_request(work);
	const auto toc = request.m_mod / "Paint.utoc";
	const std::vector<s_cooked_package> packages{ { tint, sp_fixture::zen(tint), { 1, 2 } } };
	const auto files = sp::make_container("Paint", packages);
	save(toc, files.m_toc);
	save(request.m_mod / "Paint.ucas", files.m_data);
	save(request.m_mod / "Paint.pak", files.m_pak);
	const auto indexed = sp::list_mod_files(toc, {});
	CHECK(indexed.size() == 2 && sp::list_install_files(toc, {}) == indexed);
	std::stop_source stop;
	stop.request_stop();
	CHECK(sp::list_install_files(toc, stop.get_token()).empty());
	for (size_t at = 144; at < 144 + 3 * 12; at += 12) {
		auto changed = files.m_toc;
		if (changed[at + 11] == 6)
			changed[at + 11] = 1; // a package outside the directory
		else
			changed[at] ^= 1; // asset or bulk id no longer belongs to the indexed package
		save(toc, changed);
		CHECK(sp::list_mod_files(toc, {}) == indexed);
		refused(request);
	}
	auto incomplete = files.m_toc;
	for (size_t row = 0; row < 3; ++row) {
		if (incomplete[144 + 12 * row + 11] == 1)
			std::fill_n(incomplete.begin() + 144 + 3 * 12 + 10 * row + 5, 5, uint8_t{ 0 }); // empty package range
	}
	save(toc, incomplete);
	refused(request);
	save(toc, files.m_toc);
	auto data = files.m_data;
	const std::string magic = "nCoI";
	const auto header = std::search(data.begin(), data.end(), magic.begin(), magic.end());
	require_data(data.end() - header > 20, "missing fixture package store");
	header[20] ^= 1; // different package in the container header
	save(request.m_mod / "Paint.ucas", data);
	refused(request);
}

TEST(sp_import_companion_coverage) {
	const auto request = import_request(work);
	const auto toc = make_set(request.m_mod, "Paint", false);
	const auto path = request.m_mod / "Paint.pak";
	const auto original = read_file(path, 4096).value();
	byte_buffer changed(original.begin(), original.end());
	changed.front() ^= 1;
	save(path, changed);
	CHECK(sp::list_mod_files(toc, {}).size() == 2);
	refused(request);
	changed.front() ^= 1;
	changed.push_back(0);
	save(path, changed);
	refused(request);
}

TEST(sp_import_duplicate_index_entries) {
	auto request = import_request(work);
	const std::string other = "/Game/Made/Textures/T_Cape";
	const std::vector<s_cooked_package> packages{ { tint, sp_fixture::zen(tint), {} }, { other, sp_fixture::zen(other), {} } };
	auto files = sp::make_container("Double", packages);
	const std::string from = "T_Cape.uasset", to = "t_coat.uasset";
	const auto found = std::search(files.m_toc.begin(), files.m_toc.end(), from.begin(), from.end());
	CHECK(found != files.m_toc.end());
	if (found == files.m_toc.end())
		return;
	std::copy(to.begin(), to.end(), found);
	save(request.m_mod / "Double.utoc", files.m_toc);
	save(request.m_mod / "Double.ucas", files.m_data);
	save(request.m_mod / "Double.pak", files.m_pak);
	refused(request);
}

TEST(sp_import_redirects) {
	auto request = import_request(work);
	const auto folder = request.m_mod;
	const auto original = make_set(folder, "Dress");
	const auto link = folder.parent_path() / "redirect";
	std::error_code error;
	fs::create_directory_symlink(folder, link, error);
	if (error == std::error_code(ERROR_PRIVILEGE_NOT_HELD, std::system_category())) {
		std::puts("sp_import_redirects: skipped, no symlink privilege");
		return;
	}
	CHECK(!error);
	if (error)
		return;
	request.m_mod = link / original.filename();
	refused(request);
	fs::remove(link);
	request.m_mod = folder;
	const auto outside = folder.parent_path() / "outside";
	fs::create_directory(outside);
	request.m_output = request.m_output.parent_path() / "_new-redirect";
	fs::create_directory_symlink(outside, request.m_output);
	refused(request);
	CHECK(fs::is_empty(outside));
	fs::remove(request.m_output);
}
