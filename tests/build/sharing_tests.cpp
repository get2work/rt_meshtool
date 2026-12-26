// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <algorithm>

#include "core/build/guard.h"
#include "core/build/sharing.h"

using namespace rt_meshtool;

namespace {
	// one mesh with a square for each part, which uses the picture from 0 to the given edge
	s_drawn_mesh made_mesh(const std::vector<std::pair<const char*, float>>& parts) {
		s_drawn_mesh mesh;
		mesh.m_uv_sets = 1;
		for (const auto& [name, edge] : parts) {
			const auto first = static_cast<uint32_t>(mesh.m_positions.size());
			mesh.m_positions.resize(first + 4);
			mesh.m_blends.resize(first + 4);
			mesh.m_colors.resize(first + 4);
			for (const uint32_t i : { 0u, 1u, 2u, 3u })
				mesh.m_uvs.push_back({ i % 2 ? edge : 0.f, i / 2 ? edge : 0.f });
			mesh.m_sub_meshes.push_back({ name, { first, first + 1, first + 2, first + 1, first + 3, first + 2 }, {} });
		}
		return mesh;
	}

	struct s_made {
		std::vector<s_material> m_materials;
		std::vector<s_sharing_part> m_parts;
		std::vector<std::array<float, 2>> m_fixed;
		std::map<uint32_t, size_t> m_whole;
		std::map<size_t, s_pack_source> m_sizes; // of a picture. others: 256 x 256
		s_problem m_problem;

		std::optional<s_shared_layout> lay_out_all(const s_drawn_mesh& mesh) {
			std::vector<size_t> group;
			for (size_t i = 0; i < m_parts.size(); ++i) {
				m_parts[i].m_material = &m_materials[i];
				m_parts[i].m_sub_mesh = static_cast<uint32_t>(i);
				group.push_back(i);
			}
			const s_drawn_mesh* const meshes[]{ &mesh };
			const auto size_of = [&](uint32_t, size_t picture) { return m_sizes.contains(picture) ? m_sizes.at(picture) : s_pack_source{ 256, 256 }; };
			return lay_out(m_parts, group, meshes, m_fixed, m_whole, size_of, {}, m_problem);
		}
	};

	s_material material(std::optional<uint32_t> diffuse, std::optional<uint32_t> light_map, std::optional<uint32_t> normal_map = {}) { return { "Mat", diffuse, light_map, normal_map, false }; }
}

TEST(sharing_groups_hang_together) {
	const std::vector<s_material> materials{ material(1, 2), material(3, 4), material(1, 5), material(6, 5), material(7, 8, 9), material({}, {}) };
	std::vector<s_sharing_part> parts;
	for (const auto& each : materials)
		parts.push_back({ 0, 0, &each });
	const auto groups = sharing_groups(parts);
	CHECK((groups == std::vector<std::vector<size_t>>{ { 0, 2, 3 }, { 1 }, { 4 }, { 5 } }));
	CHECK(!want_different_pictures(parts, groups[0]));
	parts[3].m_pictures = { 0, 7, 0 }; // the light map that it shares with the third
	CHECK(want_different_pictures(parts, groups[0]));
	parts[2].m_pictures = { 0, 7, 0 };
	CHECK(!want_different_pictures(parts, groups[0]));
	parts[0].m_pictures = { 3, 0, 0 };
	CHECK(want_different_pictures(parts, groups[0]));

	// a later part brings two groups together
	const std::vector<s_material> late{ material(1, 2), material(3, 4), material(1, 4) };
	parts = { { 0, 0, &late[0] }, { 0, 0, &late[1] }, { 0, 0, &late[2] } };
	CHECK((sharing_groups(parts) == std::vector<std::vector<size_t>>{ { 0, 1, 2 } }));
}

TEST(sharing_layouts) {
	const auto mesh = made_mesh({ { "Body", 1.f }, { "Dress", 1.f } });
	// only the light map differs: the diffuse map has to be laid out in the same way
	s_made made{ { material(1, 2), material(1, 2) }, { { 0, 0, nullptr, { 5, 6, 0 } }, { 0, 0, nullptr, { 5, 7, 0 } } } };
	auto layout = made.lay_out_all(mesh);
	CHECK(layout && layout->m_sources.size() == 2 && layout->m_textures.size() == 2 && layout->m_notes.empty());

	// one part brings pictures, the other one keeps the game's
	made.m_parts = { { 0, 0, nullptr, { 5, 6, 0 } }, { 0, 0, nullptr, {} } };
	layout = made.lay_out_all(mesh);
	CHECK(layout && layout->m_sources.size() == 2 && layout->m_sources[1].m_pictures == picture_numbers{} && layout->m_sources[1].m_textures[0] == 1u);

	// with a normal map, and a light map that is half as large for both
	made.m_materials = { material(1, 2, 3), material(1, 2, 3) };
	made.m_parts = { { 0, 0, nullptr, { 4, 5, 6 } }, { 0, 0, nullptr, { 7, 8, 9 } } };
	made.m_sizes = { { 5, { 128, 128 } }, { 8, { 128, 128 } }, { 6, { 64, 64 } } };
	layout = made.lay_out_all(mesh);
	CHECK(layout && layout->m_textures.size() == 3 && layout->m_packing.m_unit == 8);
	if (layout)
		CHECK(layout->m_textures[0].m_shift == 0 && layout->m_textures[1].m_shift == 1 && layout->m_textures[2].m_shift == 0 && layout->m_packing.m_sources[0] == (s_pack_source{ 256, 256 }));

	// the same diffuse map, but two light maps in the game: both get the one layout
	made.m_materials = { material(1, 2), material(1, 3) };
	made.m_parts = { { 0, 0, nullptr, { 4, 0, 0 } }, { 0, 0, nullptr, { 5, 0, 0 } } };
	layout = made.lay_out_all(mesh);
	CHECK(layout && layout->m_textures.size() == 3);
}

// the face's texture is replaced for all that use it, and a part of the mod wants another picture there
TEST(sharing_with_the_face) {
	const auto mesh = made_mesh({ { "Star", .2f } });
	s_made made{ { material(1, {}) }, { { 0, 0, nullptr, { 5, 0, 0 } } }, { { 0.f, 0.f }, { .9f, 0.f }, { 0.f, .9f } }, { { 1, 8 } } };
	auto layout = made.lay_out_all(mesh);
	CHECK(layout && layout->m_fixed && layout->m_parts.size() == 1);

	made.m_parts[0].m_pictures = { 8, 0, 0 }; // the same one: it can stay where it is
	layout = made.lay_out_all(mesh);
	CHECK(layout && layout->m_parts.empty());

	made.m_parts[0].m_pictures = { 5, 0, 0 };
	made.m_fixed = { { 0.f, 0.f }, { 2.f, 0.f }, { 0.f, 2.f } };
	CHECK(!made.lay_out_all(mesh) && made.m_problem.m_kind == problem_kind::not_supported);
	explain(made.m_problem);
	CHECK(made.m_problem.m_text == "This mod cannot be converted: The game draws other parts with the same texture, and they leave no room for Star.");
}

TEST(sharing_texts) {
	const auto has_rows = [](const std::string& text) { return text.find("row") != std::string::npos || text.find("Row") != std::string::npos; };
	auto mesh = made_mesh({ { "Body", 1.f }, { "Dress", 1.f }, { "Hair", 1.f } });
	s_made made{ { material(1, 2), material(1, 2), material(1, 2) }, { { 0, 0, nullptr, { 1, 2, 0 } }, { 0, 0, nullptr, { 3, 4, 0 } }, { 0, 0, nullptr, { 5, 6, 0 } } } };
	for (const size_t picture : { 1, 2, 3, 4 })
		made.m_sizes[picture] = { 2048, 2048 };
	auto layout = made.lay_out_all(mesh);
	CHECK(layout && layout->m_notes.size() == 1);
	if (layout && !layout->m_notes.empty()) {
		explain(layout->m_notes);
		const auto& text = layout->m_notes[0].m_text;
		CHECK(!layout->m_notes[0].m_blocks && !has_rows(text));
		CHECK(text.starts_with("The pictures of ") && text.find("less sharp") != std::string::npos && text.find("one texture for Body, Dress and Hair") != std::string::npos);
	}

	mesh.m_uvs[5][0] = 700.f;
	CHECK(!made.lay_out_all(mesh));
	explain(made.m_problem);
	CHECK(made.m_problem.m_text == "This mod cannot be converted: The picture of Dress repeats more often than one texture can hold, and the game has one texture for Body, Dress and Hair.");
}

TEST(sharing_too_many_pictures) {
	const auto mesh = made_mesh(std::vector<std::pair<const char*, float>>(200, { "Part", 1.f }));
	s_made made;
	for (size_t i = 0; i < 200; ++i) {
		made.m_materials.push_back(material(1, 2));
		made.m_parts.push_back({ 0, 0, nullptr, { i + 1, 0, 0 } });
		made.m_sizes[i + 1] = { 2048, 2048 };
	}
	CHECK(!made.lay_out_all(mesh));
	explain(made.m_problem);
	CHECK(made.m_problem.m_text.starts_with("This mod cannot be converted: The pictures of Part, Part, ") && made.m_problem.m_text.ends_with(" do not fit into the one texture that the game has for them, not even when they are scaled down."));
}

TEST(sharing_too_many_pieces) {
	auto mesh = made_mesh({ { "Body", 1.f }, { "Dress", 1.f } });
	auto& indices = mesh.m_sub_meshes[1].m_indices;
	const auto two_triangles = indices;
	for (int i = 0; i < 400000; ++i)
		indices.insert(indices.end(), two_triangles.begin(), two_triangles.end());
	s_made made{ { material(1, 2), material(1, 2) }, { { 0, 0, nullptr, { 1, 2, 0 } }, { 0, 0, nullptr, { 3, 4, 0 } } } };
	for (const size_t picture : { 1, 2, 3, 4 })
		made.m_sizes[picture] = { 2048, 2048 };
	CHECK(!made.lay_out_all(mesh));
	explain(made.m_problem);
	CHECK(made.m_problem.m_text == "This mod cannot be converted: The pictures of Body and Dress are cut into too many small pieces to put them into the one texture that the game has for them.");
}

TEST(sharing_sizes) {
	CHECK(limited_size(8192, 4096) == (s_pack_source{ 2048, 1024 }) && limited_size(2048, 16) == (s_pack_source{ 2048, 16 }) && limited_size(8192, 2) == (s_pack_source{ 2048, 1 }));
}
