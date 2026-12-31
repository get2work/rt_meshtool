// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <string>
#include <vector>

#include "core/build/figure.h"
#include "core/build/guard.h"
#include "core/build/sharing.h"

using namespace rt_meshtool;

namespace {
	// a mod mesh with one triangle per part, each its own index range of the game
	s_mod_mesh made_parts(uint32_t count) {
		s_mod_mesh mesh;
		mesh.m_name = "Outfit";
		mesh.m_uv_sets = 1;
		for (uint32_t i = 0; i < count; ++i) {
			const uint32_t first = 3 * i;
			for (uint32_t k = 0; k < 3; ++k) {
				mesh.m_positions.push_back({ { static_cast<float>(k), static_cast<float>(i), 0.f }, { 0.f, 0.f, 1.f }, { 1.f, 0.f, 0.f, 1.f } });
				mesh.m_blends.push_back({ { 1.f, 0.f, 0.f, 0.f }, { 0, 0, 0, 0 } });
				mesh.m_colors.push_back({ 255, 255, 255, 255 });
				mesh.m_uvs.push_back({ k == 1 ? 1.f : 0.f, k == 2 ? 1.f : 0.f });
			}
			mesh.m_parts.push_back({ "Part" + std::to_string(i), first, { first, first + 1, first + 2 }, {} });
		}
		return mesh;
	}

	std::vector<uint32_t> firsts(uint32_t count) {
		std::vector<uint32_t> result;
		for (uint32_t i = 0; i < count; ++i)
			result.push_back(3 * i);
		return result;
	}

	s_material material(uint32_t diffuse) { return { "Mat", diffuse, {}, {}, false }; }
}

// more material slots than parts: the extra ones stay unused, the parts keep their own material
TEST(material_slots_extra_ignored) {
	const auto mesh = made_parts(2);
	const std::vector<s_material> materials{ material(10), material(20), material(30), material(40) };
	const auto note = material_slots_note(mesh.m_name, "Headwear", materials.size(), firsts(2).size());
	CHECK(note && !note->m_blocks);
	std::vector<uint32_t> slots;
	s_problem problem;
	auto drawn = drawn_parts(mesh, firsts(2), slots, problem);
	CHECK(drawn && slots == std::vector<uint32_t>({ 0, 1 }));
	if (!drawn)
		return;
	clamp_material_slots(slots, materials.size());
	CHECK(slots == std::vector<uint32_t>({ 0, 1 }));
	join_parts(*drawn, slots);
	CHECK(drawn->m_sub_meshes.size() == 2);
	const auto shape = mod_shape(*drawn, materials);
	CHECK(shape.m_pieces.size() == 2 && shape.m_pieces[0].m_bundle == 10 && shape.m_pieces[1].m_bundle == 20);
}

// fewer material slots than parts: the last material draws the remaining parts, as in the game
TEST(material_slots_fewer_clamp) {
	const auto mesh = made_parts(4);
	const std::vector<s_material> materials{ material(10), material(20) };
	const auto note = material_slots_note(mesh.m_name, "Headwear", materials.size(), firsts(4).size());
	CHECK(note && !note->m_blocks);
	std::vector<uint32_t> slots;
	s_problem problem;
	auto drawn = drawn_parts(mesh, firsts(4), slots, problem);
	CHECK(drawn && slots == std::vector<uint32_t>({ 0, 1, 2, 3 }));
	if (!drawn)
		return;
	clamp_material_slots(slots, materials.size());
	CHECK(slots == std::vector<uint32_t>({ 0, 1, 1, 1 }));
	if (slots != std::vector<uint32_t>({ 0, 1, 1, 1 }))
		return;
	std::vector<s_sharing_part> parts;
	for (uint32_t i = 0; i < slots.size(); ++i) {
		CHECK(slots[i] < materials.size());
		parts.push_back({ 0, i, &materials[slots[i]], {} });
	}
	// the last three parts hang together through the one material they now share
	const auto groups = sharing_groups(parts);
	CHECK(groups.size() == 2 && groups[1] == std::vector<size_t>({ 1, 2, 3 }));
	join_parts(*drawn, slots);
	CHECK(drawn->m_sub_meshes.size() == 2 && drawn->m_sub_meshes[1].m_indices.size() == 9);
	const auto shape = mod_shape(*drawn, materials);
	CHECK(shape.m_pieces.size() == 2 && shape.m_pieces[0].m_bundle == 10 && shape.m_pieces[1].m_bundle == 20);
}

// equal counts: nothing changes and there is no warning
TEST(material_slots_equal_unchanged) {
	const auto mesh = made_parts(3);
	const std::vector<s_material> materials{ material(10), material(20), material(30) };
	CHECK(!material_slots_note(mesh.m_name, "Headwear", materials.size(), firsts(3).size()));
	std::vector<uint32_t> slots;
	s_problem problem;
	auto drawn = drawn_parts(mesh, firsts(3), slots, problem);
	CHECK(drawn && slots == std::vector<uint32_t>({ 0, 1, 2 }));
	if (!drawn)
		return;
	clamp_material_slots(slots, materials.size());
	CHECK(slots == std::vector<uint32_t>({ 0, 1, 2 }));
	join_parts(*drawn, slots);
	CHECK(drawn->m_sub_meshes.size() == 3);
	const auto shape = mod_shape(*drawn, materials);
	CHECK(shape.m_pieces.size() == 3 && shape.m_pieces[2].m_bundle == 30);
}

// no material at all with parts to draw: a clear refusal, not a warning
TEST(material_slots_zero_refused) {
	const auto mesh = made_parts(2);
	auto failure = guarded([&] { material_slots_note(mesh.m_name, "Headwear", 0, firsts(2).size()); });
	CHECK(failure && failure->m_blocks && failure->m_kind == problem_kind::game_unreadable);
	if (failure) {
		explain(*failure);
		CHECK(failure->m_text.find("without materials") != std::string::npos);
	}
}
