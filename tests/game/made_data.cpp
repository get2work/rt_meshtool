// SPDX-License-Identifier: GPL-3.0-or-later
#include "game/made_data.h"

#include <algorithm>
#include <fstream>

using namespace rt_meshtool;

byte_buffer made_bytes(uint32_t kind, uint32_t seed, size_t size) {
	c_random random(seed);
	c_writer out;
	switch (kind) {
	case 0: {
		std::vector<std::string> words(64);
		for (auto& word : words) {
			const uint32_t length = 2 + random.below(7);
			for (uint32_t i = 0; i < length; ++i)
				word += "etaoinshrdlu"[random.below(12)];
		}
		while (out.size() < size)
			out.add(words[random.below(1 + random.below(64))] + " ");
		break;
	}
	case 1:
		for (uint32_t i = 0; out.size() < size; ++i) {
			out.write(i * 37);
			out.write(static_cast<uint16_t>(i * i >> 7));
			out.write(static_cast<uint8_t>(random.below(3)));
			out.write(static_cast<uint8_t>(i));
			out.write(i >> 3);
			out.write(random.below(200));
		}
		break;
	case 2:
		for (uint32_t i = 0; i < size; ++i)
			out.write(static_cast<uint8_t>(i * 3 / 7 + (random.below(50) == 0 ? 5 : 0)));
		break;
	case 3:
		for (uint32_t i = 0; i < size; ++i)
			out.write(static_cast<uint8_t>(random.below(33) ? 0 : 1 + random.below(9)));
		break;
	case 4:
		for (uint32_t vertex = 0; out.size() < size;) {
			vertex += random.below(4);
			out.write(static_cast<uint16_t>(vertex));
			out.write(static_cast<uint16_t>(vertex + 1 + random.below(4)));
			out.write(static_cast<uint16_t>(vertex + 2));
		}
		break;
	case 5:
		for (uint32_t i = 0; i < size; ++i) {
			const uint32_t a = random.below(256), b = random.below(256), c = random.below(256);
			out.write(static_cast<uint8_t>(a & b & c));
		}
		break;
	default: {
		byte_buffer mixed;
		while (mixed.size() < size) {
			const uint32_t part_kind = random.below(6), part_seed = random.below(1000), part_size = 500 + random.below(4000);
			const auto part = made_bytes(part_kind, part_seed, part_size);
			mixed.insert(mixed.end(), part.begin(), part.end());
			const size_t first = random.below(static_cast<uint32_t>(mixed.size()));
			const size_t length = (std::min)(size_t{ random.below(3000) }, mixed.size() - first);
			const byte_buffer again(mixed.begin() + first, mixed.begin() + first + length);
			mixed.insert(mixed.end(), again.begin(), again.end());
		}
		out.add(mixed);
	}
	}
	auto made = out.take();
	made.resize(size);
	return made;
}

byte_buffer from_base64(std::string_view text) {
	byte_buffer data;
	uint32_t bits = 0;
	int count = 0;
	for (const char c : text) {
		if (c == '=')
			break;
		const uint32_t value = c >= 'a' ? c - 'a' + 26 : c >= 'A' ? c - 'A' : c >= '0' ? c - '0' + 52 : c == '+' ? 62 : 63;
		bits = bits << 6 | value;
		count += 6;
		if (count >= 8) {
			count -= 8;
			data.push_back(static_cast<uint8_t>(bits >> count));
		}
	}
	return data;
}

container_nonce made_nonce() {
	container_nonce nonce;
	for (size_t i = 0; i < nonce.size(); ++i)
		nonce[i] = static_cast<uint8_t>(i * 29 + 7);
	return nonce;
}

s_mesh made_mesh(uint32_t vertices) {
	s_mesh mesh;
	mesh.m_name = "Made";
	s_sub_mesh part;
	part.m_index_count = 3;
	part.m_vertex_count = vertices;
	part.m_center = { 1.f, 2.f, 3.f };
	part.m_extent = { .5f, .25f, .125f };
	mesh.m_sub_meshes = { part, part };
	mesh.m_sub_meshes[1].m_first_byte = 6;
	mesh.m_shape_vertices.resize(2);
	mesh.m_shape_vertices[1].m_vertex = 5;
	mesh.m_shapes = { { 0, 2, 1, 0, {} } };
	mesh.m_shape_channels = { { "smile", 0x1234abcd, 0, 1 } };
	mesh.m_shape_weights = { 100.f };
	mesh.m_bind_poses.resize(2);
	mesh.m_bind_poses[1][5] = -4.5f;
	mesh.m_bone_hashes = { 0xaabbccdd, 0x11223344 };
	mesh.m_root_hash = 0xaabbccdd;
	mesh.m_readable = 1;
	mesh.m_indices = { 0, 0, 1, 0, 2, 0, 2, 0, 1, 0, 3, 0 };
	mesh.m_skin.resize(vertices);
	for (uint32_t i = 0; i < vertices; ++i)
		mesh.m_skin[i] = { { .75f, .25f, 0.f, 0.f }, { static_cast<int32_t>(i % 2), 1, 0, 0 } };
	mesh.m_current_channels = 0x8f;
	mesh.m_vertex_count = vertices;
	mesh.m_channels = { { 0, 0, vertex_format::float32, 3 }, { 0, 12, vertex_format::float32, 3 }, { 1, 0, vertex_format::color, 4 }, { 1, 4, vertex_format::float32, 2 },
		{}, {}, {}, { 0, 24, vertex_format::float32, 4 } };
	const size_t second = (40 * size_t{ vertices } + 15) / 16 * 16;
	mesh.m_vertices = made_bytes(5, vertices, second + 12 * size_t{ vertices });
	std::fill(mesh.m_vertices.begin() + 40 * vertices, mesh.m_vertices.begin() + second, uint8_t{ 0 });
	mesh.m_packed[7] = { 3, 2.f, 1.f, { 9, 8, 7 }, 5 };
	mesh.m_packed[9] = { 1, 0.f, 0.f, { 6 }, 4 };
	mesh.m_center = { 1.f, 0.f, -1.f };
	mesh.m_extent = { 2.f, 2.f, 2.f };
	mesh.m_usage = 1;
	mesh.m_triangle_collision = { 1, 2, 3, 4, 5 };
	mesh.m_uv_metrics = { 2.5f, 1.f };
	mesh.m_streaming = 1;
	return mesh;
}

s_texture_object made_texture() {
	s_texture_object texture;
	texture.m_name = "Made_Diffuse";
	texture.m_fallback_format = 4;
	texture.m_width = 8;
	texture.m_height = 4;
	texture.m_image_size = 64;
	texture.m_format = texture_format_bc7;
	texture.m_levels = 4;
	texture.m_flag2 = 1;
	texture.m_group = 3;
	texture.m_images = 1;
	texture.m_dimension = 2;
	texture.m_filter = 1;
	texture.m_aniso = 1;
	texture.m_level_bias = -.5f;
	texture.m_color_space = 1;
	texture.m_pixels = { 1, 2, 3 };
	texture.m_stream_size = 64;
	texture.m_stream_path = "archive:/CAB-made/CAB-made.resS";
	return texture;
}

s_serialized_file made_file() {
	const auto type = [](int32_t id) {
		c_writer raw;
		raw.write(id);
		raw.add(made_bytes(5, static_cast<uint32_t>(id), id == class_id::script ? 35 : 19));
		return s_object_type{ id, raw.take() };
	};
	s_serialized_file file;
	file.m_unity = "2017.4.30f1";
	file.m_platform = 19;
	file.m_types = { type(class_id::asset_bundle), type(class_id::script), type(class_id::mesh), type(class_id::texture) };
	// the places are not in the order of the table
	file.m_objects = { { -5, 2, 2, build_mesh(made_mesh(5)) }, { 1, 0, 1, made_bytes(0, 3, 101) }, { 7, 1, 0, made_bytes(1, 4, 33) }, { 9, 3, 3, build_texture(made_texture()) } };
	file.m_scripts = { { 1, 77 }, { 2, -78 } };
	s_external_file external;
	external.m_guid[3] = 9;
	external.m_kind = 3;
	external.m_path = "archive:/CAB-Other/CAB-Other";
	file.m_externals = { external };
	return file;
}

s_container made_original() {
	s_container original;
	original.m_version = 5;
	original.m_nonce = made_nonce();
	original.m_block_shift = 12;
	return original;
}

bool refuses(const std::function<void()>& call) {
	try {
		call();
	} catch (const c_data_error&) {
		return true;
	}
	return false;
}

void damage(std::span<const uint8_t> data, uint32_t rounds, const std::function<void(std::span<const uint8_t> damaged)>& read) {
	const auto size = static_cast<uint32_t>(data.size());
	c_random random(size);
	for (uint32_t i = 0; i < rounds; ++i) {
		// a buffer of its own and of the exact size, so that the address sanitizer sees a read behind the end
		byte_buffer changed(data.begin(), data.begin() + (i % 4 ? size : random.below(size)));
		for (uint32_t changes = changed.empty() ? 0 : random.below(4) + (i % 4 != 0); changes; --changes) {
			const auto last = static_cast<uint32_t>(changed.size());
			const uint32_t at = random.below(i % 2 ? (std::min)(last, 64u) : last); // the start says how the rest is read
			switch (random.below(3)) {
			case 0: changed[at] ^= static_cast<uint8_t>(1 << random.below(8)); break;
			case 1: changed[at] = random.below(2) ? 0xff : 0; break;
			default: changed[at] = static_cast<uint8_t>(random.below(256)); break;
			}
		}
		refuses([&] { read(changed); });
	}
}

void write_file(const std::filesystem::path& path, std::span<const uint8_t> content) {
	std::filesystem::create_directories(path.parent_path());
	std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(content.data()), content.size());
}
