// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>
#include <miniz.h>

#include "core/sp/pack_container.h"
#include "core/sp/pack_model.h"
#include "core/sp/sp.h"
#include "sp_fixtures.h"
#include "sp_model_fixtures.h"
#include "sp_pack_fixtures.h"
#include "system/game_folder.h"
#include "system/scripts_folder.h"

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

	void settle(const fs::path& folder) { // else it looks like an update
		const auto then = fs::file_time_type::clock::now() - std::chrono::minutes(5);
		for (const auto& entry : fs::recursive_directory_iterator(folder))
			fs::last_write_time(entry.path(), then);
		fs::last_write_time(folder, then);
	}

	enum class game_fault { none, bad_mask, missing_skin };

	void convertible_game(const fs::path& game, game_fault fault = game_fault::none) {
		sp_fixture::game(game);
		const auto name = std::string(sp::body_package);
		std::vector<s_cooked_package> packages{ { name, sp_fixture::body({ 2, 2 }, name), {} } };
		for (const auto& sample : sp::sample_packages()) {
			auto made = sample.find("/T_") != sample.npos ? sp_fixture::texture_sample(sample.ends_with("_N") ? "PF_BC5" : "PF_BC7") : sp_fixture::material_sample();
			made.m_names[1] = sample;
			if (const auto mask = std::ranges::find(made.m_names, "Mask"); fault != game_fault::bad_mask && mask != made.m_names.end())
				*mask = sample.find("_Skin") != sample.npos ? "Skin Mask" : "MRA Map";
			if (const auto glow = std::ranges::find(made.m_names, "Emissive Color"); glow != made.m_names.end() && sample.find("/MI_Tinsley") != sample.npos)
				*glow = "Drips"; // as in the game: it glows in the colour of its parent
			packages.push_back({ sample, sp_fixture::package_file(made), {} });
		}
		// the two materials imported by sp_fixture::body are replaced, not samples
		const auto material = [&](const std::string& path) {
			auto made = sp_fixture::material_sample();
			made.m_names[1] = path;
			packages.push_back({ path, sp_fixture::package_file(made), {} });
		};
		material("/Game/Hero/Unit/MI_Cloth");
		if (fault != game_fault::missing_skin)
			material("/Game/Hero/Unit/MI_Skin");
		const auto files = sp::make_container("pakchunk1-WindowsClient", packages);
		save(game / "Content" / "Paks" / "pakchunk1-WindowsClient.utoc", files.m_toc);
		save(game / "Content" / "Paks" / "pakchunk1-WindowsClient.ucas", files.m_data);
		settle(game);
	}

	byte_buffer wide_png(int width) { // wider than write_png makes them
		const byte_buffer pixels(size_t{ 4 } * width);
		size_t size = 0;
		const std::unique_ptr<void, decltype(&mz_free)> data(tdefl_write_image_to_png_file_in_memory(pixels.data(), width, 1, 4, &size), &mz_free);
		const auto* const bytes = static_cast<const uint8_t*>(data.get());
		return { bytes, bytes + size };
	}

	// the reason alone. empty: it can be converted
	std::string reason_in(const s_inspection& info) {
		std::string reason;
		for (const auto& problem : info.m_problems) {
			const std::string_view before = problem.m_blocks ? "Cannot inspect this Silver Palace model: " : "not converted: "; // not even a preview
			if (const auto at = problem.m_text.find(before); at != std::string::npos) {
				CHECK(reason.empty());
				reason = problem.m_text.substr(at + before.size());
			}
		}
		CHECK(reason.empty() == info.m_convertible);
		return reason;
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

// what convert refuses, the inspection has to say at once and in the same words
TEST(sp_conversion_early_reasons) {
	const auto root = fs::absolute(work);
	const auto game = root / "game", output = models_folder(root / "scripts", game_id::silver_palace) / "_new-sample";
	convertible_game(game);
	fs::create_directories(output);
	const auto converted = [&](const fs::path& mod) -> std::string {
		s_convert_request request;
		request.m_mod = mod;
		request.m_game = game;
		request.m_game_version = "12345678_ABCDEF01";
		request.m_output = output;
		request.m_name = "Figure";
		const auto result = sp::convert(request, {}, {});
		CHECK(result.m_status == convert_status::failed && result.m_problems.size() == 1 && fs::is_empty(output));
		auto text = result.m_problems.empty() ? std::string() : result.m_problems[0].m_text;
		constexpr std::string_view before = "This model cannot be converted: ";
		return text.starts_with(before) ? text.substr(before.size()) : text;
	};

	const auto good = sp_fixture::figure();
	const auto rename = [](sp_fixture::s_glb& figure, std::string_view from, const char* to) { figure.m_joints[sp_fixture::find(figure.m_joints, from)].m_name = to; };
	const auto with_picture = [](sp_fixture::s_glb& figure, const byte_buffer& picture) {
		figure.m_images = { picture };
		figure.m_materials[0] = R"({"name":"Coat","pbrMetallicRoughness":{"baseColorTexture":{"index":0}}})";
		figure.m_more = R"("textures":[{"source":0}])";
	};
	struct s_case {
		const char* m_part;  // of the reason
		bool m_file_alone;   // seen without the game
		std::function<void(sp_fixture::s_glb&)> m_change;
		const char* m_options = nullptr;
	};
	const auto same = [](sp_fixture::s_glb&) {};
	const s_case cases[] = {
		{ "3 materials, the body has 2 slots", false, [](auto& figure) { figure.m_parts.push_back(figure.m_parts[0]); figure.m_materials.push_back(R"({"name":"Third"})"); } },
		{ "not recognised: upperarm_l", true, [&](auto& figure) { rename(figure, "mixamorig:LeftArm", "Glied_7"); } },
		{ "Glied_8", true, same, R"({"bones":{"upperarm_l":"Glied_8"}})" },
		{ "Goat", false, same, R"({"materials":{"Goat":1}})" },
		{ "slots 0 to 1", false, same, R"({"materials":{"Coat":7}})" },
		{ "not valid json", true, same, "{" },
		{ "left and right are swapped", false, [](auto& figure) {
			for (auto& joint : figure.m_joints)
				if (const auto left = joint.m_name.find("Left"), right = joint.m_name.find("Right"); left != std::string::npos)
					joint.m_name.replace(left, 4, "Right");
				else if (right != std::string::npos)
					joint.m_name.replace(right, 5, "Left");
		} },
		{ "", false, [](auto& figure) { for (auto& joint : figure.m_joints) joint.m_at = {}; } },
		{ "more than 250000; simplify it first", true, [](auto& figure) {
			auto& part = figure.m_parts[0];
			part.m_positions.resize(250'000, part.m_positions[0]);
			part.m_normals.resize(250'000, part.m_normals[0]);
			part.m_uvs.resize(250'000);
			part.m_bones.resize(250'000);
		} },
		{ "without mesh compression", true, [](auto& figure) { figure.m_more = R"("extensionsRequired":["KHR_draco_mesh_compression"])"; } },
		{ "export a single .glb", true, [](auto& figure) {
			figure.m_materials[0] = R"({"normalTexture":{"index":0}})";
			figure.m_more = R"("textures":[{"source":0}],"images":[{"uri":"a.png"}])";
		} },
		{ "KTX2", true, [](auto& figure) {
			figure.m_materials[0] = R"({"normalTexture":{"index":0}})";
			figure.m_more = R"("textures":[{"extensions":{"KHR_texture_basisu":{"source":0}}}])";
		} },
		{ "neither PNG", true, [&](auto& figure) { with_picture(figure, { 'G', 'I', 'F', '8', '9', 'a' }); } },
		{ "a texture is too large", true, [&](auto& figure) { with_picture(figure, wide_png(16385)); } },
		{ "a bone that is not there", true, [](auto& figure) { figure.m_parts[0].m_bones[7] = 500; } },
	};
	const auto mod = root / "figure.glb", options = root / "figure.json";
	for (const auto& each : cases) {
		auto figure = good;
		each.m_change(figure);
		save(mod, figure.bytes());
		fs::remove(options);
		if (each.m_options)
			std::ofstream(options) << each.m_options;
		const auto info = sp::inspect(mod, game, {});
		const auto reason = reason_in(info), refused = converted(mod);
		const bool right = !reason.empty() && reason == refused && reason.find(each.m_part) != std::string::npos;
		CHECK(right);
		if (!right)
			std::printf("  \"%s\" and \"%s\"\n", reason.c_str(), refused.c_str());
		CHECK(reason_in(sp::inspect(mod, {}, {})) == (each.m_file_alone ? reason : ""));
	}
	fs::remove(options);

	// one that fits
	save(mod, good.bytes());
	const auto info = sp::inspect(mod, game, {});
	CHECK(info.m_convertible && reason_in(info).empty() && !blocked(info.m_problems) && info.m_character_id == "susan");
	// with the game's own bones nothing has to be recognised, but only the game's body shows which those are
	auto own = good;
	own.m_joints = sp_fixture::joints(true);
	rename(own, "upperarm_l", "Glied_7");
	save(mod, own.bytes());
	CHECK(sp::inspect(mod, {}, {}).m_convertible && reason_in(sp::inspect(mod, game, {})).find("upperarm_l") != std::string::npos);

	// the archives cannot be used now: as without the game, and it says so
	save(mod, good.bytes());
	save(game / "Content" / "Paks" / "new.txt", {});
	const auto updating = sp::inspect(mod, game, {});
	CHECK(updating.m_convertible && std::ranges::any_of(updating.m_problems, [](const auto& p) { return p.m_text.find("Not compared with the game's body yet: the game is being updated") == 0 && !p.m_blocks; }));
	settle(game);

	// files that are not for converting, whatever is in them
	const auto other = root / "SK_OtherDefault_C_Body01.glb", several = root / "several";
	save(other, good.bytes());
	save(several / "SK_SusanDefault_C_Body01.glb", good.bytes());
	save(several / "SK_SusanDefault_C_Hat01.glb", good.bytes());
	for (const auto& [path, part] : { std::pair{ other, "Only Susan's default body" }, std::pair{ several, "Only a single rigged .glb" } }) {
		const auto reason = reason_in(sp::inspect(path, game, {}));
		CHECK(reason.find(part) != std::string::npos && reason == converted(path));
	}
}

// whatever a material has, the inspection and the conversion say the same of it
TEST(sp_conversion_all_looks) {
	const auto root = fs::absolute(work);
	const auto game = root / "game", models = models_folder(root / "scripts", game_id::silver_palace), mod = root / "figure.glb", output = models / "_new-sample";
	convertible_game(game);
	const auto converted = [&](const fs::path& from) {
		fs::create_directories(output);
		s_convert_request request;
		request.m_mod = mod;
		request.m_game = from;
		request.m_game_version = "12345678_ABCDEF01";
		request.m_output = output;
		request.m_name = "Figure";
		auto result = sp::convert(request, {}, {});
		if (result.m_status == convert_status::failed)
			CHECK(fs::is_empty(output));
		fs::remove_all(output);
		return result;
	};
	const auto numbers = [](bool used, const char* text) { return used ? std::string(text) : std::string(); };
	for (const auto* alpha : { "OPAQUE", "MASK", "BLEND" })
		for (uint32_t bits = 0; bits < 32; ++bits) {
			const bool glows = (bits & 2) != 0;
			const auto look = [&](const char* name) { // one of them is taken for skin
				return std::string(R"({"name":")") + name + R"(","alphaMode":")" + alpha + "\"" + numbers(bits & 1, R"(,"doubleSided":true)") + numbers(glows, R"(,"emissiveFactor":[1,0.5,0.2])") +
					numbers(bits & 4, R"(,"normalTexture":{"index":0,"scale":2})") + numbers(bits & 8, R"(,"occlusionTexture":{"index":0,"strength":0.5})") +
					numbers(bits & 16, R"(,"pbrMetallicRoughness":{"metallicRoughnessTexture":{"index":0}})") + "}";
			};
			auto figure = sp_fixture::figure();
			figure.m_images = { wide_png(4) };
			figure.m_more = R"("textures":[{"source":0}])";
			figure.m_materials = { look("Coat"), look("Body Skin") };
			save(mod, figure.bytes());
			const auto info = sp::inspect(mod, game, {});
			const auto result = converted(game);
			const bool right = info.m_convertible && result.m_status == convert_status::done;
			CHECK(right);
			if (!right)
				std::printf("  %s: inspect \"%s\", convert \"%s\"\n", look("Coat").c_str(), reason_in(info).c_str(), result.m_problems.empty() ? "" : result.m_problems[0].m_text.c_str());
		}

	// a game whose samples cannot be used: seen at once, not after a minute
	const auto other = root / "other";
	convertible_game(other, game_fault::bad_mask);
	const auto reason = reason_in(sp::inspect(mod, other, {}));
	const auto result = converted(other);
	CHECK(reason.find("lacks a texture") != std::string::npos && result.m_problems.size() == 1 && result.m_problems[0].m_text == "This model cannot be converted: " + reason);

	// even with all samples available, conversion needs the original material for its hash
	const auto incomplete = root / "incomplete";
	convertible_game(incomplete, game_fault::missing_skin);
	const auto missing = converted(incomplete);
	CHECK(missing.m_status == convert_status::failed && missing.m_problems.size() == 1 && blocked(missing.m_problems));
	CHECK(!missing.m_problems.empty() && missing.m_problems[0].m_kind == problem_kind::game_unreadable &&
		missing.m_problems[0].m_detail.find("lacks a package") != std::string::npos);
}

// needs the game, the user's own key file and figure.glb
TEST(sp_conversion_installed_inspection) {
	const auto folder = path_from_environment("RT_MESHTOOL_SP_GAME"), vectors = path_from_environment("RT_MESHTOOL_SP_PACKS");
	if (!folder || !vectors)
		return;
	const auto timed = [&](const fs::path& mod, const fs::path& game) {
		const auto start = std::chrono::steady_clock::now();
		auto info = sp::inspect(mod, game, {});
		std::printf("  %s: %.2f s\n", game.empty() ? "the file alone" : "with the game", std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
		return info;
	};
	const auto figure = *vectors / "figure.glb", copy = fs::absolute(work) / "figure.glb";
	CHECK(timed(figure, {}).m_convertible);
	const auto info = timed(figure, *folder);
	CHECK(info.m_convertible && reason_in(info).empty());
	CHECK(std::ranges::none_of(info.m_problems, [](const auto& p) { return p.m_text.find("Not compared") != std::string::npos; }));
	fs::copy_file(figure, copy);
	std::ofstream(fs::absolute(work) / "figure.json") << R"({"materials":{"Shirt":5}})";
	CHECK(reason_in(timed(copy, *folder)).find("slots 0 to 4") != std::string::npos);
}
