// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>

#include "core/build/new_mesh.h"
#include "core/build/output.h"
#include "core/build/prefab.h"

using namespace rt_meshtool;

// the kind of the refusal, or nothing if the call goes well
static std::optional<problem_kind> refused(const std::function<void()>& call) {
	try {
		call();
	} catch (const c_data_error& error) {
		return error.kind();
	}
	return std::nullopt;
}

static s_mesh made_original() {
	s_mesh mesh;
	mesh.m_name = "Made";
	mesh.m_sub_meshes.resize(2);
	mesh.m_sub_meshes[0].m_index_count = 3;
	mesh.m_sub_meshes[1].m_first_byte = 6;
	mesh.m_sub_meshes[1].m_index_count = 3;
	mesh.m_bone_hashes = { 1, 2, 3 };
	mesh.m_vertex_count = 4;
	c_writer indices;
	for (const int index : { 0, 1, 2, 2, 1, 3 })
		indices.write(static_cast<uint16_t>(index));
	mesh.m_indices = indices.take();
	mesh.m_channels = { { 0, 0, vertex_format::float32, 3 }, { 0, 12, vertex_format::float32, 3 }, { 1, 0, vertex_format::color, 4 }, { 1, 4, vertex_format::float32, 2 },
		{ 1, 12, vertex_format::float32, 2 }, {}, {}, { 0, 24, vertex_format::float32, 4 } };
	c_writer vertices;
	for (uint32_t i = 0; i < 4; ++i)
		for (uint32_t k = 0; k < 10; ++k)
			vertices.write(k < 2 && (i >> k & 1) ? 1.f : 0.f);
	for (uint32_t i = 0; i < 4; ++i) {
		vertices.write(uint32_t{ 0 });
		for (uint32_t k = 0; k < 4; ++k)
			vertices.write(i >> (k % 2) & 1 ? 1.f : 0.f);
	}
	mesh.m_vertices = vertices.take();
	mesh.m_uv_metrics = { 2.f, 7.f };
	return mesh;
}

static s_drawn_mesh made_drawn(uint32_t count) {
	s_drawn_mesh drawn;
	drawn.m_uv_sets = 2;
	drawn.m_sub_meshes.resize(2);
	for (uint32_t i = 0; i < count; ++i) {
		drawn.m_positions.push_back({ { static_cast<float>(i % 3), static_cast<float>(i / 3), -1.f }, { 0.f, 0.f, 1.f }, { 1.f, 0.f, 0.f, 1.f } });
		drawn.m_blends.push_back({ { .3f, .6f, 0.f, 0.f }, { 0, 2, 99, -4 } });
		drawn.m_colors.push_back({ 1, 2, 3, static_cast<uint8_t>(i) });
		drawn.m_uvs.push_back({ static_cast<float>(i % 3) / 2.f, static_cast<float>(i / 3) / 2.f });
		drawn.m_uvs.push_back({ .5f, .5f });
	}
	drawn.m_sub_meshes[0].m_indices = { count - 3, count - 2, 1, 1, count - 2, count - 1 };
	return drawn;
}

TEST(new_mesh) {
	const auto original = made_original();
	CHECK(first_indices(original) == std::vector<uint32_t>({ 0, 3 }));
	const auto drawn = made_drawn(9);
	const auto mesh = replace_geometry(original, drawn);
	CHECK(mesh.m_vertex_count == 9 && mesh.m_index_format == 0 && mesh.m_indices.size() == 18);
	CHECK(mesh.m_name == original.m_name && mesh.m_bone_hashes == original.m_bone_hashes);

	// a hidden part has one triangle without a surface, on the vertex that was drawn last
	const auto &first = mesh.m_sub_meshes[0], &second = mesh.m_sub_meshes[1];
	CHECK(first.m_index_count == 6 && first.m_first_vertex == 1 && first.m_vertex_count == 8);
	CHECK(second.m_first_byte == 12 && second.m_index_count == 3 && second.m_first_vertex == 8 && second.m_vertex_count == 1);
	CHECK(second.m_center == drawn.m_positions[8].m_position && second.m_extent == (std::array<float, 3>{}));
	CHECK(sub_mesh_indices(mesh, second) == std::vector<uint32_t>({ 8, 8, 8 }));
	auto swapped = drawn;
	std::swap(swapped.m_sub_meshes[0], swapped.m_sub_meshes[1]);
	const auto hidden_first = replace_geometry(original, swapped);
	CHECK(sub_mesh_indices(hidden_first, hidden_first.m_sub_meshes[0]) == std::vector<uint32_t>({ 6, 6, 6 }) && hidden_first.m_sub_meshes[1].m_first_byte == 6);
	CHECK(first.m_center == (std::array<float, 3>{ 1.f, 1.f, -1.f }) && first.m_extent == (std::array<float, 3>{ 1.f, 1.f, 0.f }));

	// 9 x 40 bytes are no multiple of 16
	const auto streams = mesh_streams(mesh);
	CHECK(streams.size() == 2 && streams[1].m_offset == 368 && mesh.m_vertices.size() == 368 + 9 * 20);
	CHECK(std::all_of(mesh.m_vertices.begin() + 360, mesh.m_vertices.begin() + 368, [](uint8_t each) { return each == 0; }));
	CHECK(read_channel<2>(mesh, vertex_channel::uv0)[4] == drawn.m_uvs[8] && read_channel<2>(mesh, vertex_channel::uv1)[4] == drawn.m_uvs[9]);
	CHECK(read_channel<3>(mesh, vertex_channel::position)[7] == drawn.m_positions[7].m_position);
	CHECK(read_channel<3>(mesh, vertex_channel::tangent).empty());

	// the sum of the weights is 1, and no bone is named for a weight of 0
	const auto& skin = mesh.m_skin[3];
	CHECK(std::fabs(skin.m_weights[0] - 1.f / 3.f) < 1e-6f && std::fabs(skin.m_weights[0] + skin.m_weights[1] - 1.f) < 1e-6f);
	CHECK(skin.m_bones == (std::array<int32_t, 4>{ 0, 2, 0, 0 }));

	// one unit of texture is one of surface in the game's mesh, and two by two in the mod's
	CHECK(std::fabs(mesh.m_uv_metrics[0] - 8.f) < 1e-5f && mesh.m_uv_metrics[1] == 7.f);
	CHECK(parse_mesh(build_mesh(mesh)).m_vertices == mesh.m_vertices);
}

TEST(new_mesh_wide) {
	CHECK(replace_geometry(made_original(), made_drawn(0xffff)).m_index_format == 0);
	const auto mesh = replace_geometry(made_original(), made_drawn(0x10000));
	CHECK(mesh.m_index_format == 1 && mesh.m_indices.size() == 36);
	CHECK(sub_mesh_indices(mesh, mesh.m_sub_meshes[0]).back() == 0xffff);
}

TEST(new_mesh_refused) {
	const auto original = made_original();
	const auto change = [&](const std::function<void(s_drawn_mesh&)>& call) {
		auto drawn = made_drawn(9);
		call(drawn);
		return refused([&] { replace_geometry(original, drawn); });
	};
	CHECK(!change([](s_drawn_mesh&) {}));
	CHECK(change([](s_drawn_mesh& drawn) { drawn.m_blends[4].m_bones[1] = 3; }) == problem_kind::not_supported);
	CHECK(change([](s_drawn_mesh& drawn) { drawn.m_blends[4].m_bones[1] = -1; }) == problem_kind::not_supported);
	CHECK(change([](s_drawn_mesh& drawn) { drawn.m_blends[4].m_weights = {}; }) == problem_kind::file_damaged);
	CHECK(change([](s_drawn_mesh& drawn) { drawn.m_blends[4].m_weights[0] = std::numeric_limits<float>::quiet_NaN(); }) == problem_kind::file_damaged);
	CHECK(change([](s_drawn_mesh& drawn) { drawn.m_sub_meshes[0].m_indices[2] = 9; }) == problem_kind::file_damaged); // a debug build also sees a read before the check
	CHECK(change([](s_drawn_mesh& drawn) { drawn.m_sub_meshes[1].m_indices = { 0, 1, 0xffffffff }; }) == problem_kind::file_damaged);
	CHECK(change([](s_drawn_mesh& drawn) { drawn.m_colors.pop_back(); }) == problem_kind::file_damaged);
	CHECK(change([](s_drawn_mesh& drawn) { drawn.m_sub_meshes.pop_back(); }) == problem_kind::not_supported);
	CHECK(change([](s_drawn_mesh& drawn) { drawn.m_uv_sets = 1; }) == problem_kind::not_supported);
	CHECK(change([](s_drawn_mesh& drawn) { drawn.m_sub_meshes[0].m_indices.clear(); }) == problem_kind::not_supported);

	// all texture coordinates in one point: there is no density, the game's number stays
	auto drawn = made_drawn(9);
	std::fill(drawn.m_uvs.begin(), drawn.m_uvs.end(), std::array<float, 2>{});
	CHECK(replace_geometry(original, drawn).m_uv_metrics[0] == 2.f);
}

// the mod replaces the vertices only, the game draws its own triangles with them
TEST(mesh_with_game_triangles) {
	const auto original = made_original();
	const auto made = [](uint32_t count) {
		s_mod_mesh mesh;
		mesh.m_name = "Eyes";
		mesh.m_game_triangles = true;
		const auto drawn = made_drawn(count);
		mesh.m_positions = drawn.m_positions;
		mesh.m_blends = drawn.m_blends;
		mesh.m_colors = drawn.m_colors;
		mesh.m_uv_sets = drawn.m_uv_sets;
		mesh.m_uvs = drawn.m_uvs;
		return mesh;
	};
	auto mesh = made(4);
	mesh.m_positions[3].m_normal = {}; // both are repaired from the game's triangles
	mesh.m_blends[3].m_weights = {};
	CHECK(take_game_triangles(original, mesh) && mesh.m_parts.size() == 2);
	if (mesh.m_parts.size() == 2) {
		CHECK((mesh.m_parts[0].m_indices == std::vector<uint32_t>{ 0, 1, 2 }) && (mesh.m_parts[1].m_indices == std::vector<uint32_t>{ 2, 1, 3 }) && mesh.m_parts[1].m_first_index == 3);
		CHECK(mesh.m_parts[0].m_drawn && mesh.m_parts[0].m_textures == texture_files{} && mesh.m_positions[3].m_normal[2] != 0.f && mesh.m_blends[3].m_weights[1] == .6f);
		s_problem problem;
		const auto drawn = drawn_mesh(mesh, first_indices(original), problem);
		CHECK(drawn && replace_geometry(original, *drawn).m_vertex_count == 4 && replace_geometry(original, *drawn).m_indices == original.m_indices);
	}
	mesh = made(9); // more than the game needs
	CHECK(take_game_triangles(original, mesh));

	const auto fits = [&](const std::function<void(s_mod_mesh&)>& change) {
		auto other = made(4);
		change(other);
		return take_game_triangles(original, other) || !other.m_parts.empty();
	};
	CHECK(fits([](s_mod_mesh&) {}));
	CHECK(!fits([](s_mod_mesh& other) { other.m_positions.pop_back(); })); // the game's triangles need the fourth vertex
	CHECK(!fits([](s_mod_mesh& other) { other.m_uv_sets = 1; }));
	CHECK(!fits([](s_mod_mesh& other) { other.m_blends[2].m_bones[1] = 3; })); // the skeleton has three
}

TEST(identity) {
	const auto id = [](std::string_view name) {
		const auto found = identity_of(name);
		return found ? found->m_character_id + "/" + found->m_character + "/" + found->m_outfit_id + "/" + found->m_outfit : std::string();
	};
	CHECK(id("Avatar_Lady_Pole_Somebody_Mat_Hair") == "somebody/Somebody/default/Default");
	CHECK(id("Avatar_Lady_Pole_SomebodyCostumeWinter_Mat_Body") == "somebody/Somebody/winter/Winter");
	CHECK(id("Avatar_Lady_Pole_Some.Body_Mat_Body") == "some_body/Some.Body/default/Default");
	CHECK(id("Avatar_Boy_Sword_PlayerBoy_Mat_Hair") == "playerboy/Aether/default/Default");
	CHECK(id("Avatar_Girl_Bow_AmborCostumeWic_Mat_Hair") == "ambor/Amber/wic/Wic");
	CHECK(id("Avatar_Boy_Sword_BennettCostumeSummer_Mat_Hair") == "bennett/Bennett/summer/Summer");
	CHECK(id("Avatar_Lady_Undefined_SomeOneNew_Mat_Hair") == "someonenew/Some One New/default/Default");
	CHECK(shown_name("Shougun") == "Raiden Shogun" && shown_name("Qin") == "Jean" && shown_name("PlayerGirl") == "Lumine");
	for (const auto* const other : { "", "Avatar_Default_Mat", "Avatar_Lady_Pole__Mat_Hair", "Avatar_Lady_Pole_Somebody", "Monster_Lady_Pole_Somebody_Mat_Hair", "Avatar_Lady_Pole_SomebodyCostume_Mat_Hair" })
		CHECK(id(other).empty());
}

TEST(output) {
	const auto folder = work / "model";
	std::filesystem::create_directories(folder);
	const byte_buffer data(40000000, uint8_t{ 7 });
	{
		c_output output(folder);
		CHECK(!output.prepare(1000));
		CHECK(!output.write("a.bin", data) && std::filesystem::file_size(folder / "a.bin") == data.size());
		CHECK(output.write("a.bin", data)); // it is there already
		CHECK(output.prepare(1000));        // not empty any more
	}
	CHECK(std::filesystem::is_empty(folder));
	{
		c_output output(folder);
		CHECK(!output.write("a.bin", {}));
		output.keep();
	}
	CHECK(std::filesystem::exists(folder / "a.bin"));
	std::filesystem::remove(folder / "a.bin");
	const auto full = c_output(folder).prepare(uint64_t{ 1 } << 60);
	CHECK(full && full->m_kind == problem_kind::disk_full && full->m_subject.ends_with(" MB"));
	CHECK(c_output(work / "nothing").prepare(1));
}
