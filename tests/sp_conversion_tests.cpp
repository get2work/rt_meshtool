// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <algorithm>
#include <cstring>
#include <fstream>

#include "core/sp/sp.h"
#include "sp_fixtures.h"
#include "system/game_folder.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

namespace rt_meshtool::sp_fixture {
	byte_buffer cooked_mesh(std::string_view path);
}

namespace {
	constexpr auto body = "SK_SusanDefault_C_Body01";
	constexpr auto package = "/Game/ArtRes/CharRes/Hero/Susan/Default/Role/Meshes/Combat/SK_SusanDefault_C_Body01";

	void save(const fs::path& path, byte_view bytes) {
		fs::create_directories(path.parent_path());
		std::ofstream file(path, std::ios::binary);
		file.exceptions(std::ios::failbit | std::ios::badbit);
		file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
		file.close();
	}

	byte_buffer triangle(bool skinned = false) {
		std::string json = R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":36}],"bufferViews":[{"buffer":0,"byteLength":36}],
			"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]}],
			"meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],"nodes":[{"mesh":0}],"scenes":[{"nodes":[0]}],"scene":0})";
		if (skinned)
			json = R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":60}],"bufferViews":[{"buffer":0,"byteLength":36},
				{"buffer":0,"byteOffset":36,"byteLength":12},{"buffer":0,"byteOffset":48,"byteLength":12}],
				"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},
				{"bufferView":1,"componentType":5121,"count":3,"type":"VEC4"},{"bufferView":2,"componentType":5121,"normalized":true,"count":3,"type":"VEC4"}],
				"materials":[{"name":"Trim"}],"meshes":[{"primitives":[{"attributes":{"POSITION":0,"JOINTS_0":1,"WEIGHTS_0":2},"material":0}]}],
				"nodes":[{"mesh":0,"skin":0},{"name":"Root","children":[2]},{"name":"Hand"}],"skins":[{"joints":[1,2],"skeleton":1}],
				"scenes":[{"nodes":[0,1]}],"scene":0})";
		const uint32_t size = skinned ? 60 : 36;
		while (json.size() % 4)
			json += ' ';
		c_writer out;
		out.add("glTF");
		out.write<uint32_t>(2);
		out.write(static_cast<uint32_t>(28 + json.size() + size));
		out.write(static_cast<uint32_t>(json.size()));
		out.add("JSON");
		out.add(json);
		out.write(size);
		out.write<uint32_t>(0x004e4942);
		const float positions[] = { 0, 0, 0, 1, 0, 0, 0, 1, 0 };
		out.list<float>(positions);
		if (skinned) {
			out.zeros(12);
			for (int i = 0; i < 3; ++i)
				out.write<uint32_t>(255);
		}
		return out.take();
	}

	bool blocked(const std::vector<s_problem>& problems) {
		return std::ranges::any_of(problems, &s_problem::m_blocks);
	}
}

TEST(sp_conversion_fingerprint) {
	sp_fixture::game(work);
	const auto game = read_game(work);
	CHECK(game && game->m_id == game_id::silver_palace && game->m_version == "12345678_ABCDEF01");
	const auto fingerprint = sp::build_fingerprint("12345678_abcdef01");
	CHECK(fingerprint == "e1dd2dc4106c65fdd0947ed578f76388a47cf305");
	CHECK(game && sp::build_fingerprint(game->m_version) == fingerprint);
	CHECK(sp::build_fingerprint("12345679_ABCDEF01") != fingerprint);
	for (const auto* invalid : { "", "12345678-abcdef01", "12345678_abcdeG01", "12345678_abcdef0", "12345678_abcdef012", "1234567__abcdef01" })
		CHECK(sp::build_fingerprint(invalid).empty());
}

TEST(sp_conversion_metadata_only_and_disabled) {
	const auto game = work / "game", mod = work / "model", selected = mod / (std::string(body) + ".uasset");
	sp_fixture::game(game);
	save(selected, sp_fixture::zen(package));
	const auto info = sp::inspect(mod, game, {});
	CHECK(!blocked(info.m_problems) && !info.m_problems.empty());
	CHECK(info.m_character_id == "susan" && info.m_outfit_id == "default");
	CHECK(info.m_parts.size() == 1);
	if (info.m_parts.size() == 1) {
		const auto& part = info.m_parts.front();
		CHECK(part.m_asset_path == package && !part.m_matched && part.m_name == "c_body01");
		CHECK(part.m_skeleton == "/Game/Test/Unit_Skeleton");
		CHECK(part.m_materials == std::vector<std::string>{ "/Game/Test/MI_Cloth" });
	}
	const auto picture = sp::open_preview(selected, game)->draw({}, 64, {});
	CHECK(!picture.m_width && picture.m_rgba.empty() && blocked(picture.m_problems));
	s_convert_request request;
	request.m_game = game;
	request.m_mod = mod;
	request.m_game_version = "12345678_ABCDEF01";
	request.m_output = work / "out";
	fs::create_directories(request.m_output);
	const auto result = sp::convert(request, [](const s_progress&) { CHECK(false); }, {});
	CHECK(result.m_status == convert_status::failed && blocked(result.m_problems));
	CHECK(fs::is_empty(request.m_output));
	request.m_game_version = "12345679_ABCDEF01";
	request.m_output = work / "absent";
	CHECK(sp::convert(request, {}, {}).m_status == convert_status::failed && !fs::exists(request.m_output));
}

TEST(sp_conversion_external_bulk_metadata) {
	const auto path = work / (std::string(body) + ".uasset");
	auto bytes = sp_fixture::zen(package);
	const size_t bulk = c_reader(bytes, 24).read<uint32_t>() - 32;
	const uint64_t length = 1000;
	const uint32_t flags = 0x100;
	std::memcpy(bytes.data() + bulk + 16, &length, sizeof(length));
	std::memcpy(bytes.data() + bulk + 24, &flags, sizeof(flags));
	save(path, bytes);
	const auto info = sp::inspect(path, {}, {});
	CHECK(!blocked(info.m_problems) && info.m_parts.size() == 1);
	CHECK(std::ranges::any_of(info.m_problems, [](const auto& p) { return p.m_text.find("external bulk") != std::string::npos; }));
	const auto picture = sp::open_preview(path, {})->draw({}, 64, {});
	CHECK(picture.m_rgba.empty() && blocked(picture.m_problems));
}

TEST(sp_conversion_source_preview) {
	const auto source = work / "untitled.glb";
	save(source, triangle());
	save(work / "unrelated.uasset", triangle());
	const auto info = sp::inspect(source, work / "missing", {});
	CHECK(!blocked(info.m_problems) && !info.m_problems.empty());
	CHECK(info.m_character_id.empty() && info.m_parts.size() == 1 && !info.m_parts.front().m_matched);
	const auto preview = sp::open_preview(source, {});
	std::stop_source stop;
	stop.request_stop();
	CHECK(preview->draw({}, 64, stop.get_token()).m_rgba.empty());
	const auto picture = preview->draw({}, 64, {});
	CHECK(picture.m_width == 64 && picture.m_height == 64 && !blocked(picture.m_problems));
	CHECK(picture.m_rgba.size() == 64 * 64 * 4 && std::ranges::any_of(picture.m_rgba, [](uint8_t b) { return b != 0; }));
	const auto turned = preview->draw({}, 64, 45.f, 10.f, {});
	CHECK(turned.m_width == 64 && turned.m_rgba != picture.m_rgba);
	CHECK(sp::inspect(source, {}, stop.get_token()).m_parts.empty());
	CHECK(sp::convert({}, {}, stop.get_token()).m_status == convert_status::cancelled);
}

TEST(sp_conversion_companion_and_collision) {
	const auto source = work / (std::string(body) + ".GLB"), zen = work / (std::string(body) + ".uasset");
	save(source, triangle());
	const auto raw = sp::inspect(source, work / "missing", {});
	CHECK(!blocked(raw.m_problems) && raw.m_character_id == "susan" && raw.m_parts.size() == 1 && !raw.m_parts.front().m_matched);
	save(zen, sp_fixture::zen(package));
	const auto together = sp::inspect(work, {}, {});
	CHECK(!blocked(together.m_problems) && together.m_parts.size() == 1);
	CHECK(sp::open_preview(work, {})->draw({}, 64, {}).m_width == 64);
	save(work / "other" / source.filename(), triangle());
	CHECK(blocked(sp::inspect(work, {}, {}).m_problems));
	CHECK(!blocked(sp::inspect(source, {}, {}).m_problems));
	save(zen, triangle());
	CHECK(blocked(sp::inspect(zen, {}, {}).m_problems));
	save(zen, sp_fixture::zen("/Game/Test/SK_SusanDefault_C_Body02"));
	CHECK(blocked(sp::inspect(zen, {}, {}).m_problems));
}

TEST(sp_conversion_companion_rig) {
	const auto zen = work / "SK_UnitDefault_C_Body01.uasset", source = work / "SK_UnitDefault_C_Body01.glb";
	save(zen, sp_fixture::cooked_mesh("/Game/Hero/Unit/Default/SK_UnitDefault_C_Body01"));
	const auto inspect_source = [&](const fs::path& selected, uint32_t bones, const std::vector<std::string>& slots) {
		const auto info = sp::inspect(selected, {}, {});
		CHECK(!blocked(info.m_problems) && info.m_parts.size() == 1);
		if (info.m_parts.size() != 1)
			return;
		const auto& part = info.m_parts.front();
		CHECK(!part.m_matched && part.m_rig == rig_match::unknown && part.m_target_bones == 0);
		CHECK(part.m_bones == bones && part.m_material_slots == slots);
	};
	inspect_source(zen, 1, { "Cloth" });
	save(source, triangle());
	inspect_source(work, 0, {});
	save(source, triangle(true));
	inspect_source(source, 2, { "Trim" });
	inspect_source(work, 2, { "Trim" });
	CHECK(sp::open_preview(work, {})->draw({}, 64, {}).m_width == 64);
}

TEST(sp_conversion_explicit_variant) {
	const auto folder = work / "Hero" / "Susan" / "Summer";
	save(folder / "SK_SusanSummer_U_Weapon.glb", triangle());
	save(folder / "SK_SusanSummer_C_Weapon02.glb", triangle());
	const auto info = sp::inspect(work, {}, {});
	CHECK(!blocked(info.m_problems) && info.m_character_id == "susan" && info.m_outfit_id == "summer" && info.m_parts.size() == 2);
	save(folder / "SK_OtherSummer_C_Body01.glb", triangle());
	CHECK(blocked(sp::inspect(work, {}, {}).m_problems));
}
