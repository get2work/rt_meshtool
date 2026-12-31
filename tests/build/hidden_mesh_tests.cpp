// SPDX-License-Identifier: GPL-3.0-or-later
#include <cstdint>
#include <string>
#include <vector>

#include "core/mod/mod.h"
#include "test.h"

using namespace rt_meshtool;

namespace {
	// one mesh of four vertices and one part at index 0, as a mod's aura accessory or body
	s_mod_mesh one_part(std::string name, bool drawn, std::vector<uint32_t> indices) {
		s_mod_mesh mesh;
		mesh.m_name = std::move(name);
		mesh.m_uv_sets = 1;
		for (uint32_t i = 0; i < 4; ++i) {
			mesh.m_positions.push_back({ { static_cast<float>(i), 0.f, 0.f }, { 0.f, 0.f, 1.f }, {} });
			mesh.m_blends.push_back({ { 1.f, 0.f, 0.f, 0.f }, { 0, 0, 0, 0 } });
			mesh.m_colors.push_back({ 255, 255, 255, 255 });
			mesh.m_uvs.push_back({ 0.f, 0.f });
		}
		s_mod_part part;
		part.m_name = mesh.m_name;
		part.m_first_index = 0;
		part.m_indices = std::move(indices);
		part.m_drawn = drawn;
		mesh.m_parts.push_back(std::move(part));
		return mesh;
	}
}

TEST(build_hidden_mesh_drawn_parts) {
	const uint32_t firsts[] = { 0 };
	std::vector<uint32_t> materials;
	s_problem problem;

	// the options hide it, yet it comes back as one triangle that covers nothing, ready to be written hidden
	const auto hidden = drawn_parts(one_part("Aura", true, {}), firsts, materials, problem);
	CHECK(hidden && hidden->m_empty);
	CHECK(hidden && hidden->m_positions.size() == 1 && hidden->m_sub_meshes.size() == 1);
	CHECK(hidden && (hidden->m_sub_meshes[0].m_indices == std::vector<uint32_t>{ 0, 0, 0 }));
	CHECK(hidden && materials.size() == hidden->m_sub_meshes.size());

	// a part switched off entirely is hidden the same way
	const auto off = drawn_parts(one_part("Aura", false, { 0, 1, 2 }), firsts, materials, problem);
	CHECK(off && off->m_empty);

	// a mesh that draws is unchanged
	const auto shown = drawn_parts(one_part("Body", true, { 0, 1, 2 }), firsts, materials, problem);
	CHECK(shown && !shown->m_empty && shown->m_positions.size() == 3);
	CHECK(shown && (shown->m_sub_meshes[0].m_indices == std::vector<uint32_t>{ 0, 1, 2 }));

	// drawn_mesh keeps its strict per-mesh refusal, which the mod tests rely on
	s_problem strict;
	CHECK(!drawn_mesh(one_part("Aura", true, {}), firsts, strict));
	CHECK(strict.m_kind == problem_kind::not_supported && strict.m_detail == "with these options it draws nothing");
}

TEST(build_hidden_mesh_decision) {
	const uint32_t firsts[] = { 0 };
	std::vector<uint32_t> slots;
	s_problem problem;
	const auto aura = drawn_parts(one_part("Aura", true, {}), firsts, slots, problem);
	const auto body = drawn_parts(one_part("Body", true, { 0, 1, 2 }), firsts, slots, problem);
	const auto hair = drawn_parts(one_part("Hair", true, { 0, 1, 2 }), firsts, slots, problem);
	CHECK(aura && body && hair);
	if (!aura || !body || !hair)
		return;

	// the preview and convert loop: a warning for each hidden mesh, refusal only when none draws
	std::vector<s_problem> warnings;
	const auto assemble = [&](std::vector<const s_drawn_mesh*> meshes) {
		warnings.clear();
		for (const auto* const mesh : meshes)
			if (mesh && mesh->m_empty)
				warnings.push_back(hidden_mesh_note("Aura"));
		return all_hidden(meshes);
	};

	// one empty mesh among others drawing: succeeds with one nonblocking warning
	CHECK(!assemble({ &*aura, &*body, &*hair }));
	CHECK(warnings.size() == 1 && !warnings[0].m_blocks);

	// every mesh draws nothing: still refused
	CHECK(assemble({ &*aura, &*aura }));

	// none present, they all stay the game's: not a refusal here
	CHECK(!assemble({ nullptr, nullptr }));

	// the default, all drawing: no warning and no refusal
	CHECK(!assemble({ &*body, &*hair }));
	CHECK(warnings.empty());
}

TEST(build_hidden_mesh_warning) {
	const auto note = hidden_mesh_note("Aura");
	CHECK(note.m_kind == problem_kind::not_supported && !note.m_blocks);
	CHECK(note.m_subject == "Aura");
	CHECK(note.m_detail.find("Aura") != std::string::npos && note.m_detail.find("draws nothing") != std::string::npos);
}
