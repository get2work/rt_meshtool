// SPDX-License-Identifier: GPL-3.0-or-later
#include <algorithm>

#include "core/game/hash.h"
#include "core/mod/buffer_hash.h"
#include "game/made_data.h"
#include "test.h"

using namespace rt_meshtool;

// the hashes of built data are those of what the python converter builds from the same values

TEST(sha256) {
	CHECK(sha256({}) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
	const byte_buffer abc = { 'a', 'b', 'c' };
	CHECK(sha256(abc) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

TEST(mesh) {
	const auto mesh = made_mesh(5);
	const auto object = build_mesh(mesh);
	CHECK(sha256(object) == "11475a1958c137ac284af65c8fd437aabb3a38f8b2a687b19608646b23b86cb6");
	const auto parsed = parse_mesh(object);
	CHECK(build_mesh(parsed) == object);
	CHECK(parsed.m_name == mesh.m_name && parsed.m_vertices == mesh.m_vertices && parsed.m_packed[7].m_range == 2.f);

	const auto streams = mesh_streams(parsed);
	CHECK(streams.size() == 2);
	CHECK(streams[0].m_offset == 0 && streams[0].m_stride == 40 && streams[0].m_channels.size() == 3);
	CHECK(streams[1].m_offset == 208 && streams[1].m_stride == 12); // 5 x 40 bytes, up to a multiple of 16
	CHECK((streams[1].m_channels[1] == s_stream_channel{ vertex_channel::uv0, 4, vertex_format::float32, 2 }));

	const auto hashes = mesh_hashes(parsed);
	CHECK(hashes.m_position == 0x7c3736ca && hashes.m_blend == 0xe67f7c2d && hashes.m_texcoord == 0xba2829a9);
	CHECK(hashes.m_texcoord == buffer_hash(byte_view(parsed.m_vertices).subspan(208, 60)));

	CHECK((sub_mesh_indices(parsed, parsed.m_sub_meshes[1]) == std::vector<uint32_t>{ 2, 1, 3 }));
	auto part = parsed.m_sub_meshes[1];
	part.m_base_vertex = 1;
	CHECK((sub_mesh_indices(parsed, part) == std::vector<uint32_t>{ 3, 2, 4 }));
	for (const uint32_t base : { 2u, 0xffffffffu }) { // vertex 5 of 5, and one that would wrap around
		part.m_base_vertex = base;
		CHECK(refuses([&] { sub_mesh_indices(parsed, part); }));
	}
	part.m_base_vertex = 0;
	for (const uint32_t count : { 4u, 0xffffffffu }) {
		part.m_index_count = count;
		CHECK(refuses([&] { sub_mesh_indices(parsed, part); }));
	}

	auto damaged = parsed;
	damaged.m_vertices.pop_back();
	CHECK(refuses([&] { mesh_streams(damaged); }));
	damaged = parsed;
	damaged.m_vertex_count = 0xffffffff;
	CHECK(refuses([&] { mesh_streams(damaged); }));
	damaged = parsed;
	damaged.m_channels[2].m_format = vertex_format::count;
	CHECK(refuses([&] { mesh_streams(damaged); }));
}

TEST(texture_object) {
	const auto object = build_texture(made_texture());
	CHECK(sha256(object) == "d10af99832b0b4815ff26e5f8217e514ae7a523f739c3548395571513a49dd28");
	const auto parsed = parse_texture(object);
	CHECK(build_texture(parsed) == object);
	CHECK(parsed.m_width == 8 && parsed.m_height == 4 && parsed.m_color_space == 1 && parsed.m_level_bias == -.5f);

	CHECK(full_level_count(2048, 1024) == 12 && full_level_count(1, 1) == 1);
	CHECK((bc7_level_sizes(8, 4, 4) == std::vector<size_t>{ 32, 16, 16, 16 }));
	size_t sum = 0;
	for (const size_t each : bc7_level_sizes(2048, 2048, 12))
		sum += each;
	CHECK(sum == 5592432);
	for (const auto& [width, height, levels] : { std::array{ 0u, 4u, 1u }, std::array{ 4u, 32768u, 1u }, std::array{ 4u, 4u, 4u } }) {
		bool refused = false;
		try {
			bc7_level_sizes(width, height, levels);
		} catch (const std::invalid_argument&) {
			refused = true;
		}
		CHECK(refused);
	}
}

// what a reader accepts it also writes back: damaged data is refused or stays as it is
template <typename function> static void damage_and_build(byte_view data, const function& again) {
	damage(data, 20000, [&](byte_view damaged) {
		const byte_buffer built = again(damaged);
		CHECK(std::equal(built.begin(), built.end(), damaged.begin(), damaged.end()));
	});
	for (size_t size = 0; size < data.size(); size += size < 1000 ? 1 : 97)
		CHECK(refuses([&] { again(data.first(size)); }));
}

TEST(objects_damaged) {
	const auto mesh = build_mesh(made_mesh(5));
	damage_and_build(mesh, [](byte_view data) { return build_mesh(parse_mesh(data)); });
	damage_and_build(build_texture(made_texture()), [](byte_view data) { return build_texture(parse_texture(data)); });
	damage(mesh, 20000, [](byte_view data) {
		const auto parsed = parse_mesh(data);
		mesh_hashes(parsed);
		for (const auto& each : parsed.m_sub_meshes)
			sub_mesh_indices(parsed, each);
	});
}

TEST(serialized_file) {
	const auto file = made_file();
	const auto data = build_serialized_file(file);
	CHECK(sha256(data) == "d847fd16d9e4cfc92e1c67e5986a857a698974173fe08a85ba234787d1b74046");
	auto parsed = parse_serialized_file(data);
	CHECK(build_serialized_file(parsed) == data);
	CHECK(parsed.m_objects.size() == 4 && parsed.m_externals.size() == 1 && parsed.m_scripts[1].m_id == -78);
	CHECK(parsed.m_externals[0].cab() == "cab-other");
	CHECK(parsed.find(9) && parsed.class_of(*parsed.find(9)) == class_id::texture && !parsed.find(10));
	CHECK(parsed.first_of(class_id::mesh) == parsed.find(-5));
	for (size_t i = 0; i < 4; ++i)
		CHECK(parsed.m_objects[i].m_data == file.m_objects[i].m_data && parsed.m_objects[i].m_place == file.m_objects[i].m_place);

	const size_t table_size = object_table_size(byte_view(data).first(serialized_header_size));
	const auto table = parse_object_table(byte_view(data).first(table_size));
	CHECK(table.m_objects.size() == 4 && table.m_externals[0].cab() == "cab-other");
	for (const auto& each : parsed.m_objects) {
		const auto* const place = table.find(each.m_id);
		CHECK(place && place->m_class == parsed.class_of(each) && place->m_size == each.m_data.size());
		CHECK(place && std::equal(each.m_data.begin(), each.m_data.end(), data.begin() + place->m_offset));
	}

	// an object that grew
	parsed.find(1)->m_data.resize(5000, 3);
	const auto again = parse_serialized_file(build_serialized_file(parsed));
	CHECK(again.find(1)->m_data == parsed.find(1)->m_data && again.find(-5)->m_data == parsed.find(-5)->m_data);

	auto dirty = data;
	dirty[4000] = 1; // between the table and the objects
	CHECK(refuses([&] { parse_serialized_file(dirty); }));
	damage_and_build(data, [](byte_view damaged) { return build_serialized_file(parse_serialized_file(damaged)); });
	damage(byte_view(data).first(table_size), 20000, [](byte_view damaged) {
		object_table_size(damaged);
		parse_object_table(damaged);
	});
}
