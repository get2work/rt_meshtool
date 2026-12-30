// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>

#include "core/build/guard.h"
#include "core/sp/geometry.h"
#include "core/sp/sp.h"
#include "sp_fixtures.h"

namespace fs = std::filesystem;
using namespace rt_meshtool;

namespace {
	const std::string triangle = R"({
		"asset":{"version":"2.0"},"buffers":[{"byteLength":192}],
		"bufferViews":[
			{"buffer":0,"byteLength":96,"byteStride":32,"target":34962},
			{"buffer":0,"byteOffset":96,"byteLength":6,"target":34963},
			{"buffer":0,"byteOffset":104,"byteLength":12},
			{"buffer":0,"byteOffset":116,"byteLength":12},
			{"buffer":0,"byteOffset":128,"byteLength":64}
		],
		"accessors":[
			{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},
			{"bufferView":0,"byteOffset":12,"componentType":5126,"count":3,"type":"VEC3"},
			{"bufferView":0,"byteOffset":24,"componentType":5126,"count":3,"type":"VEC2"},
			{"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"},
			{"bufferView":2,"componentType":5121,"count":3,"type":"VEC4"},
			{"bufferView":3,"componentType":5121,"normalized":true,"count":3,"type":"VEC4"},
			{"bufferView":4,"componentType":5126,"count":1,"type":"MAT4"}
		],
		"meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1,"TEXCOORD_0":2},"indices":3}]}],
		"nodes":[{"translation":[3,4,5],"rotation":[0,0,0.70710678,0.70710678],"children":[1]},
			{"mesh":0,"matrix":[-2,0,0,0,0,1,0,0,0,0,1,0,1,0,0,1]}, {"mesh":0}],
		"scenes":[{"nodes":[2]},{"nodes":[0]}],"scene":1
	})";

	std::string changed(std::string json, std::string_view from, std::string_view to) {
		return json.replace(json.find(from), from.size(), to);
	}

	std::string skinned() {
		auto json = changed(triangle, R"("NORMAL":1)", R"("NORMAL":1,"JOINTS_0":4,"WEIGHTS_0":5)");
		json.erase(json.find(R"("nodes":)"));
		return json + R"("nodes":[{"mesh":0,"skin":0,"translation":[999,0,0]},{"translation":[3,0,0]}],
			"skins":[{"joints":[1],"skeleton":1,"inverseBindMatrices":6}],"scenes":[{"nodes":[0,1]}]})";
	}

	std::string named_skin() {
		return triangle.substr(0, triangle.find(R"("meshes":)")) + R"(
			"materials":[{"name":"Trim"},{"name":"Body"}],
			"meshes":[{"primitives":[
				{"attributes":{"POSITION":0,"JOINTS_0":4,"WEIGHTS_0":5},"indices":3,"material":1},
				{"attributes":{"POSITION":0,"JOINTS_0":4,"WEIGHTS_0":5},"indices":3,"material":0}]}],
			"nodes":[{"mesh":0,"skin":1},{"name":"Root","children":[2]},
				{"translation":[3,0,0],"children":[3]},{"name":"Arm","children":[4]},
				{"name":"Hand"},{"mesh":0,"skin":0}],
			"skins":[{"joints":[1]},{"joints":[4,1,3],"skeleton":1}],
			"scenes":[{"nodes":[1,5]},{"nodes":[0,1]}],"scene":1})";
	}

	byte_buffer vertices() {
		c_writer data;
		for (int i = 0; i < 3; ++i) {
			const float x = i == 1 ? 1.f : 0.f, y = i == 2 ? 1.f : 0.f;
			data.write(std::array{ x, y, 0.f, .6f, 0.f, .8f, x, y });
		}
		data.write(std::array<uint16_t, 3>{ 0, 1, 2 });
		data.align(4);
		data.zeros(12);
		for (int i = 0; i < 3; ++i)
			data.write<uint32_t>(255);
		data.write(std::array<float, 16>{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -2, 0, 0, 1 });
		CHECK(data.size() == 192);
		return data.take();
	}

	byte_buffer glb(std::string json, const byte_buffer& data = vertices()) {
		while (json.size() % 4)
			json += ' ';
		c_writer file;
		file.add("glTF");
		file.write<uint32_t>(2);
		file.write(static_cast<uint32_t>(28 + json.size() + data.size()));
		file.write(static_cast<uint32_t>(json.size()));
		file.add("JSON");
		file.add(json);
		file.write(static_cast<uint32_t>(data.size()));
		file.write<uint32_t>(0x004e4942);
		file.add(data);
		return file.take();
	}

	void save(const fs::path& path, byte_view bytes) {
		std::ofstream file(path, std::ios::binary);
		file.exceptions(std::ios::failbit | std::ios::badbit);
		file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
		file.close();
	}

	bool refused(const fs::path& path, byte_view bytes, problem_kind expected = problem_kind::file_damaged) {
		save(path, bytes);
		const auto failure = guarded([&] { sp::read_geometry(path, {}); });
		return failure && failure->m_kind == expected && !failure->m_detail.empty();
	}
}

TEST(sp_glb_scene_and_normals) {
	const auto path = work / "model.GLB";
	save(path, glb(triangle));
	const auto shapes = sp::read_geometry(path, {});
	CHECK(shapes.size() == 1);
	const auto& shape = shapes.at(0);
	CHECK(shape.m_positions.size() == 3);
	CHECK((shape.m_positions.at(0) == std::array{ 3.f, 5.f, 5.f }));
	CHECK((shape.m_positions.at(1) == std::array{ 3.f, 3.f, 5.f }));
	CHECK((shape.m_positions.at(2) == std::array{ 2.f, 5.f, 5.f }));
	CHECK((shape.m_pieces.at(0).m_indices == std::vector<uint32_t>{ 0, 2, 1 }));
	CHECK((shape.m_uvs.at(2) == std::array{ 0.f, 1.f }));
	const auto& n = shape.m_normals.at(1);
	CHECK(std::abs(n[0]) < 1e-5 && std::abs(n[1] + 3. / std::sqrt(73.)) < 1e-5 && std::abs(n[2] - 8. / std::sqrt(73.)) < 1e-5);

	const auto flat = changed(changed(triangle, R"("NORMAL":1,)", ""), R"(,"indices":3)", "");
	save(path, glb(flat));
	const auto faces = sp::read_geometry(path, {});
	CHECK((faces.at(0).m_normals.at(2) == std::array{ 0.f, 0.f, 1.f }));
	CHECK((faces.at(0).m_pieces.at(0).m_indices == std::vector<uint32_t>{ 0, 1, 2 }));
}

TEST(sp_glb_default_skin_pose) {
	const auto path = work / "model.glb";
	const auto skin = skinned();
	save(path, glb(skin));
	const auto shapes = sp::read_geometry(path, {});
	CHECK((shapes.at(0).m_positions.at(1) == std::array{ 2.f, 0.f, 0.f }));
	CHECK((shapes.at(0).m_normals.at(0) == std::array{ .6f, 0.f, .8f }));
	CHECK(refused(path, glb(changed(skin, R"("joints":[1])", R"("joints":[3])"))));
	CHECK(refused(path, glb(changed(skin, R"("inverseBindMatrices":6)", R"("inverseBindMatrices":1)"))));
	CHECK(refused(path, glb(changed(skin, R"("WEIGHTS_0":5,)", ""))));
	CHECK(refused(path, glb(changed(skin, R"("skin":0,)", ""))));
	auto data = vertices();
	data.at(104) = 1;
	CHECK(refused(path, glb(skin, data)));
	data = vertices();
	data.at(116) = 0;
	CHECK(refused(path, glb(skin, data)));
}

TEST(sp_glb_named_rig) {
	const auto path = work / "named.glb";
	const auto skin = named_skin();
	sp::s_rig rig;
	save(path, glb(skin));
	const auto shapes = sp::read_geometry(path, {}, &rig);
	CHECK(shapes.size() == 2);
	CHECK((shapes.at(0).m_positions.at(0) == std::array{ 3.f, 0.f, 0.f }));
	CHECK(rig.m_bones.size() == 3);
	CHECK(rig.m_bones.at(0).m_name == "Hand" && rig.m_bones.at(0).m_parent == 2);
	CHECK(rig.m_bones.at(1).m_name == "Root" && rig.m_bones.at(1).m_parent == -1);
	CHECK(rig.m_bones.at(2).m_name == "Arm" && rig.m_bones.at(2).m_parent == 1);
	CHECK((rig.m_slots == std::vector<std::string>{ "Body", "Trim" }));

	auto instanced = changed(skin, "[0,1]", "[0,1,5]");
	save(path, glb(changed(instanced, R"("skin":0)", R"("skin":1)")));
	CHECK(sp::read_geometry(path, {}, &rig).size() == 4);
	CHECK(rig.m_bones.size() == 3);
	CHECK((rig.m_slots == std::vector<std::string>{ "Body", "Trim", "Body", "Trim" }));

	save(path, glb(changed(skin, R"(,"material":1)", "")));
	CHECK(sp::read_geometry(path, {}, &rig).size() == 2);
	CHECK(rig.m_bones.size() == 3 && rig.m_slots.empty());
}

TEST(sp_glb_unknown_rig) {
	const auto path = work / "unknown.glb";
	const auto skin = named_skin();
	sp::s_rig rig;
	const auto unknown = [&](const std::string& json, size_t count) {
		rig.m_bones.push_back({ "Previous" });
		rig.m_slots.push_back("Previous");
		save(path, glb(json));
		CHECK(sp::read_geometry(path, {}, &rig).size() == count);
		CHECK(rig.m_bones.empty() && rig.m_slots.empty());
	};
	unknown(triangle, 1);
	unknown(skinned(), 1);
	unknown(changed(skin, R"("Arm")", R"("")"), 2);
	unknown(changed(skin, R"("Arm")", R"("None")"), 2);
	unknown(changed(skin, R"("Arm")", R"("Hand")"), 2);
	unknown(changed(skin, R"("Arm")", R"("hand")"), 2);
	unknown(changed(skin, R"("Arm")", R"("A\u0000rm")"), 2);
	unknown(changed(skin, "[0,1]", "[0,1,5]"), 4);

	auto forest = changed(skin, R"("children":[2])", R"("children":[2,4])");
	forest = changed(forest, R"(,"children":[4])", "");
	unknown(changed(forest, "[4,1,3]", "[4,3]"), 2);
}

TEST(sp_glb_rig_failure) {
	const auto path = work / "reuse.glb";
	const auto skin = named_skin();
	sp::s_rig rig;
	save(path, glb(skin));
	sp::read_geometry(path, {}, &rig);
	CHECK(!rig.m_bones.empty() && !rig.m_slots.empty());
	std::stop_source stop;
	stop.request_stop();
	try {
		sp::read_geometry(path, stop.get_token(), &rig);
		CHECK(false);
	} catch (const s_cancelled&) {}
	CHECK(rig.m_bones.empty() && rig.m_slots.empty());

	sp::read_geometry(path, {}, &rig);
	save(path, glb(changed(skin, R"("material":0)", R"("material":2)")));
	const auto failure = guarded([&] { sp::read_geometry(path, {}, &rig); });
	CHECK(failure && failure->m_kind == problem_kind::file_damaged);
	CHECK(rig.m_bones.empty() && rig.m_slots.empty());
}

TEST(sp_glb_refuses_bad_geometry) {
	const auto path = work / "bad.glb";
	auto bytes = glb(triangle);
	bytes.pop_back();
	CHECK(refused(path, bytes));
	bytes = glb(triangle);
	bytes.at(15) = 0xff;
	CHECK(refused(path, bytes));
	CHECK(refused(path, glb(changed(triangle, R"("byteLength":192)", R"("byteLength":188)"))));
	const auto max_offset = std::to_string(UINT32_MAX);
	CHECK(refused(path, glb(changed(triangle, R"("byteOffset":96)", R"("byteOffset":)" + max_offset))));
	CHECK(refused(path, glb(changed(triangle, R"("byteStride":32)", R"("byteStride":64)"))));
	CHECK(refused(path, glb(changed(triangle, R"("count":3)", R"("count":2)"))));
	CHECK(refused(path, glb(changed(triangle, R"("NORMAL":1)", R"("NORMAL":2)"))));
	CHECK(refused(path, glb(changed(triangle, R"("NORMAL":1)", R"("NORMAL":1,"NORMAL":1)"))));
	CHECK(refused(path, glb(changed(triangle, R"("indices":3)", R"("indices":1)"))));
	CHECK(refused(path, glb(changed(triangle, R"("children":[1])", R"("children":[1,1])"))));
	CHECK(refused(path, glb(changed(triangle, R"("mesh":0,"matrix")", R"("mesh":0,"children":[1],"matrix")"))));
	CHECK(refused(path, glb(changed(triangle, R"("matrix":[-2)", R"("matrix":[0)"))));
	auto data = vertices();
	data.at(96) = 3;
	CHECK(refused(path, glb(triangle, data)));
	data = vertices();
	data.at(3) = 0x7f;
	data.at(2) = 0xc0;
	CHECK(refused(path, glb(triangle, data)));
}

TEST(sp_glb_unsupported_inputs) {
	const auto path = work / "model.glb";
	constexpr auto unsupported = problem_kind::not_supported;
	CHECK(refused(path, glb(changed(triangle, R"("buffers")", R"("images":[{"uri":"outside.png"}],"buffers")")), unsupported));
	CHECK(refused(path, glb(changed(triangle, R"("byteLength":192)", R"("byteLength":192,"uri":"other.bin")")), unsupported));
	CHECK(refused(path, glb(changed(triangle, R"("indices":3)", R"("indices":3,"mode":5)")), unsupported));
	CHECK(refused(path, glb(changed(triangle, R"("indices":3)", R"("indices":3,"targets":[{}])")), unsupported));
	CHECK(refused(path, glb(changed(triangle, R"("bufferView":0)", R"("bufferView":0,"sparse":{})")), unsupported));
	CHECK(refused(path, glb(changed(triangle, R"("asset")", R"("extensionsRequired":["KHR_draco_mesh_compression"],"asset")")), unsupported));
	CHECK(refused(work / "model.gltf", glb(triangle), unsupported));
	std::string instances = triangle.substr(0, triangle.find(R"("nodes":)")) + R"("nodes":[{"mesh":0})";
	for (int i = 0; i < 256; ++i)
		instances += R"(,{"mesh":0})";
	CHECK(refused(path, glb(instances + "]}"), unsupported));
	std::stop_source stop;
	stop.request_stop();
	try {
		sp::read_geometry(path, stop.get_token());
		CHECK(false);
	} catch (const s_cancelled&) {}
}

TEST(sp_glb_preview) {
	const auto game = work / "game", mod = work / "mod", path = mod / "SK_SusanDefault_C_Body01.glb";
	sp_fixture::game(game);
	fs::create_directories(mod);
	save(path, glb(triangle));
	const auto info = sp::inspect(mod, game, {});
	CHECK(info.m_character_id == "susan" && info.m_outfit_id == "default" && info.m_parts.size() == 1);
	auto source = sp::open_preview(mod, game);
	std::stop_source stop;
	stop.request_stop();
	CHECK(source->draw({}, 64, stop.get_token()).m_rgba.empty());
	const auto front = source->draw({}, 64, {});
	CHECK(front.m_width == 64 && front.m_height == 64 && front.m_rgba.size() == 64 * 64 * 4);
	size_t covered = 0;
	for (size_t i = 3; i < front.m_rgba.size(); i += 4)
		if (front.m_rgba[i])
			++covered;
	CHECK(covered > 500 && covered < 2500);
	const auto shapes = sp::read_geometry(path, {});
	const s_figure_shape* drawn[] = { &shapes.at(0) };
	const auto reference = draw_shapes(drawn, 64);
	CHECK(front.m_rgba.size() == reference.m_pixels.size() * 4 && !front.m_rgba.empty() &&
		!std::memcmp(front.m_rgba.data(), reference.m_pixels.data(), front.m_rgba.size()));
	const auto turned = source->draw({}, 64, 50.f, 10.f, {});
	CHECK(turned.m_rgba.size() == front.m_rgba.size() && turned.m_rgba != front.m_rgba);
	save(path, glb(changed(triangle, R"("indices":3)", R"("indices":999)")));
	const auto broken = sp::open_preview(mod, game)->draw({}, 64, {});
	CHECK(broken.m_rgba.empty() && !broken.m_problems.empty());
}
