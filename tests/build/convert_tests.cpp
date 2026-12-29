// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <map>
#include <string>

#include "core/convert.h"
#include "core/game/container.h"
#include "core/game/hash.h"
#include "core/json.h"
#include "core/manifest.h"
#include "core/unity/serialized_file.h"
#include "system/files.h"
#include "system/game_folder.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

static byte_view view_of(const std::string& text) { return { reinterpret_cast<const uint8_t*>(text.data()), text.size() }; }

static std::string all_of_file(const fs::path& path) { return read_file(path, size_t{ 1 } << 30).value_or(std::string()); }

static std::optional<problem_kind> first_kind(const std::vector<s_problem>& problems) {
	return problems.empty() || !problems[0].m_blocks ? std::nullopt : std::optional(problems[0].m_kind);
}

TEST(convert_without_a_game) {
	const auto output = work / "out", mod = work / "mod", nothing = work / "nothing";
	fs::create_directories(output);
	fs::create_directories(mod);
	std::ofstream(mod / "readme.txt") << "no mod";
	CHECK(first_kind(inspect(nothing, nothing, {}).m_problems).has_value());
	CHECK(first_kind(inspect(mod, nothing, {}).m_problems) == problem_kind::no_mod);

	s_convert_request request;
	request.m_mod = mod;
	request.m_game = nothing;
	request.m_output = output;
	request.m_name = "Name";
	const auto result = convert(request, {}, {});
	CHECK(result.m_status == convert_status::failed && first_kind(result.m_problems) == problem_kind::game_unknown);
	CHECK(fs::is_empty(output));

	std::stop_source stop;
	stop.request_stop();
	CHECK(convert(request, {}, stop.get_token()).m_status == convert_status::cancelled);
}

namespace {
	struct s_real {
		std::string m_name;
		s_convert_request m_request;
	};
}

// <mods>\<name>\source, or <mods>\<name>
static std::vector<s_real> real_mods(const fs::path& mods, const s_game& game, const fs::path& work) {
	std::vector<s_real> result;
	for (const auto& entry : fs::directory_iterator(mods)) {
		if (!entry.is_directory())
			continue;
		// a converted model (our own manifest, no source mod beside it) is not a mod to convert
		if (fs::exists(entry.path() / manifest_name) && !fs::is_directory(entry.path() / "source"))
			continue;
		s_real real{ to_utf8(entry.path().filename().native()), {} };
		auto& request = real.m_request;
		request.m_mod = fs::is_directory(entry.path() / "source") ? entry.path() / "source" : entry.path();
		request.m_game = game.m_folder;
		request.m_edition = game.m_edition;
		request.m_game_version = game.m_version;
		request.m_name = real.m_name;
		request.m_output = work / entry.path().filename();
		fs::create_directories(request.m_output);
		result.push_back(std::move(real));
	}
	return result;
}

static void check_model(const fs::path& folder) {
	const auto text = all_of_file(folder / manifest_name), block = all_of_file(folder / model_name);
	const auto manifest = parse_manifest(text);
	CHECK(manifest.has_value());
	if (!manifest)
		return;
	for (const auto& file : manifest->m_files) {
		const auto content = all_of_file(folder / file.m_name);
		CHECK(content.size() == file.m_bytes && sha256(view_of(content)) == file.m_sha256);
	}
	uint64_t end = 0;
	for (const auto& bundle : manifest->m_bundles) {
		CHECK(bundle.m_offset == end);
		end = bundle.m_offset + bundle.m_bytes;
		const auto content = read_bundle(view_of(block).subspan(bundle.m_offset, bundle.m_bytes));
		CHECK(!parse_serialized_file(content.m_files[0].m_data).m_objects.empty());

		// a new mesh with the game's old smoothing data is drawn as splinters
		if (bundle.m_role == "smoothing")
			CHECK(bundle.m_needs.size() == 1 && std::any_of(manifest->m_bundles.begin(), manifest->m_bundles.end(), [&](const s_manifest_bundle& other) {
				return other.m_id == bundle.m_needs[0] && other.m_role == "mesh" && std::count(other.m_needs.begin(), other.m_needs.end(), bundle.m_id) == 1;
			}));
	}
	CHECK(end == block.size());
	CHECK(std::any_of(manifest->m_bundles.begin(), manifest->m_bundles.end(), [](const s_manifest_bundle& bundle) { return bundle.m_role == "mesh"; }));
}

// the hashes that the python reference wrote for the same mod with the same options
static void check_vectors(const fs::path& file, const fs::path& folder) {
	const auto vectors = parse_json(all_of_file(file));
	const auto manifest = parse_manifest(all_of_file(folder / manifest_name));
	const auto block = all_of_file(folder / model_name);
	if (!vectors || !manifest || !(*vectors)["options"].m_members.empty() || (*vectors)["game"]["index_sha256"].m_text != manifest->m_index_sha256) {
		std::puts("  no vectors for this mod, these options and this version of the game");
		return;
	}
	const auto& bundles = (*vectors)["bundles"].m_list;
	CHECK(bundles.size() == manifest->m_bundles.size());
	for (size_t i = 0; i < bundles.size() && i < manifest->m_bundles.size(); ++i) {
		const auto& mine = manifest->m_bundles[i];
		CHECK(bundles[i]["bundle"].whole() == mine.m_id && bundles[i]["size"].whole() == mine.m_bytes && bundles[i]["first_read"].whole() == mine.m_first_read);
		auto data = block.substr(mine.m_offset, mine.m_bytes);
		const bool same = sha256(view_of(data)) == bundles[i]["sha256"].m_text;
		if (mine.m_role == "texture") {
			std::printf("  %u texture: %s\n", mine.m_id, same ? "equal" : "other blocks in the levels made here");
			continue;
		}
		CHECK(same);
		data[data.size() / 2] ^= 1;
		CHECK(sha256(view_of(data)) != bundles[i]["sha256"].m_text);
	}
}

TEST(convert_real_mods) {
	const auto game_folder = path_from_environment("RT_MESHTOOL_GAME"), mods = path_from_environment("RT_MESHTOOL_MODS");
	if (!game_folder || !mods)
		return;
	const auto game = read_game(*game_folder);
	CHECK(game.has_value());
	if (!game)
		return;
	const auto vectors = path_from_environment("RT_MESHTOOL_VECTORS");
	for (const auto& real : real_mods(*mods, *game, work)) {
		std::printf("  %s\n", real.m_name.c_str());
		const auto found = inspect(real.m_request.m_mod, game->m_folder, {});
		CHECK(!found.m_character_id.empty() && !first_kind(found.m_problems));

		float last = 0.f;
		int steps = 0;
		const auto result = convert(real.m_request, [&](const s_progress& progress) {
			CHECK(progress.m_fraction >= last && progress.m_fraction <= 1.f);
			last = progress.m_fraction;
			++steps;
		}, {});
		CHECK(result.m_status == convert_status::done && last == 1.f && steps > 10);
		if (result.m_status != convert_status::done)
			continue;
		check_model(real.m_request.m_output);
		if (vectors)
			check_vectors(*vectors / (real.m_name + ".json"), real.m_request.m_output);

		// what is there already is not touched
		const auto before = all_of_file(real.m_request.m_output / manifest_name);
		CHECK(convert(real.m_request, {}, {}).m_status == convert_status::failed);
		CHECK(all_of_file(real.m_request.m_output / manifest_name) == before);
	}
}

TEST(convert_cancelled) {
	const auto game_folder = path_from_environment("RT_MESHTOOL_GAME"), mods = path_from_environment("RT_MESHTOOL_MODS");
	const auto game = game_folder && mods ? read_game(*game_folder) : std::nullopt;
	if (!game)
		return;
	const auto real = real_mods(*mods, *game, work);
	CHECK(!real.empty());
	for (int at = 0; !real.empty(); at += 3) {
		std::stop_source stop;
		int step = 0;
		const auto result = convert(real[0].m_request, [&](const s_progress&) {
			if (step++ == at)
				stop.request_stop();
		}, stop.get_token());
		if (step <= at) {
			CHECK(result.m_status == convert_status::done && at > 10); // it had fewer steps than that, all were tried
			break;
		}
		CHECK(result.m_status == convert_status::cancelled || (result.m_status == convert_status::done && step == at + 1)); // after the last step there is nothing to stop
		if (result.m_status == convert_status::done)
			break;
		CHECK(fs::is_empty(real[0].m_request.m_output));
	}
}

TEST(convert_damaged_mods) {
	const auto game_folder = path_from_environment("RT_MESHTOOL_GAME"), mods = path_from_environment("RT_MESHTOOL_MODS");
	const auto game = game_folder && mods ? read_game(*game_folder) : std::nullopt;
	if (!game)
		return;
	const auto real = real_mods(*mods, *game, work / "out");
	CHECK(!real.empty());
	if (real.empty())
		return;
	auto request = real[0].m_request;
	const auto copy = work / "mod";
	fs::copy(request.m_mod, copy, fs::copy_options::recursive);
	request.m_mod = copy;
	std::vector<fs::path> files;
	for (const auto& entry : fs::recursive_directory_iterator(copy)) {
		const auto extension = entry.path().extension();
		if (extension == ".buf" || extension == ".ib" || extension == ".dds" || extension == ".ini")
			files.push_back(entry.path());
	}
	CHECK(files.size() > 3);

	int failed = 0;
	// a sample: each file once, damaged in one of three ways
	for (size_t number = 0; number < files.size(); ++number) {
		const auto& file = files[number];
		const auto original = all_of_file(file);
		{
			const size_t change = number % 3;
			auto content = original;
			if (change == 0)
				content.resize(content.size() / 2);
			else
				for (size_t i = change == 1 ? 0 : 148; i < content.size(); i += change == 1 ? content.size() / 7 + 1 : 4097)
					content[i] = static_cast<char>(0xff);
			std::ofstream(file, std::ios::binary) << content;
			const auto result = convert(request, {}, {});
			CHECK(result.m_status == convert_status::done || (result.m_status == convert_status::failed && first_kind(result.m_problems)));
			failed += result.m_status == convert_status::failed;
			if (result.m_status == convert_status::done) {
				check_model(request.m_output);
				for (const auto* const name : { "manifest.json", "model.blk", "card.png", "preview.bin" })
					fs::remove(request.m_output / name);
			}
			CHECK(fs::is_empty(request.m_output));
			for (const auto& problem : result.m_problems) // nobody may read where the user keeps his files
				CHECK((problem.m_subject + problem.m_detail).find(":\\") == std::string::npos);
		}
		std::ofstream(file, std::ios::binary) << original;
	}
	std::printf("  %d of %zu damaged files were refused\n", failed, files.size());
	CHECK(failed > 3);
}
