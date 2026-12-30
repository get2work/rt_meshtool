// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <algorithm>

#include "core/build/attachments.h"
#include "core/build/prefab.h"
#include "core/mod/mod.h"
#include "core/unity/mesh.h"

using namespace rt_meshtool;

TEST(attachment_option_lookup) {
	const s_renderer renderer{ "Dress", { 0, 10 }, { { 0, 20 }, { 0, 21 } }, true };
	const s_attachment_binding binding{ &renderer, 7, { 10, 11 }, "Original" };
	s_mod mod;
	mod.m_attachments = { { "Dress", 1, { 0, 3 }, { 0 } }, { "Original", 2, { 0, 3 }, { 3 } } };
	CHECK(hidden_slots(binding, mod) == 2);
	std::reverse(mod.m_attachments.begin(), mod.m_attachments.end());
	CHECK(hidden_slots(binding, mod) == 2);

	auto& hidden = mod.m_attachments.front().m_hidden;
	hidden = { 0, 3 };
	CHECK(hidden_slots(binding, mod) == 3);
	hidden = { 0 };
	CHECK(hidden_slots(binding, mod) == 1);
	hidden.clear();
	CHECK(hidden_slots(binding, mod) == 0);
	hidden = { 3 };
	CHECK(hidden_slots(binding, mod) == 2);
	mod.m_attachments.erase(mod.m_attachments.begin());
	CHECK(hidden_slots(binding, mod) == 0);
}

static s_mesh original_attachment(uint32_t format) {
	s_mesh mesh;
	mesh.m_name = "Dress";
	mesh.m_index_format = format;
	const uint32_t first = format ? 0x10003u : 3u;
	mesh.m_vertex_count = 7 + first + 2;
	mesh.m_sub_meshes = { { 0, 3, 0, 0, 0, 3 }, { format ? 12u : 6u, 6, 0, 7, 7, first + 2 } };
	c_writer indices;
	for (const uint32_t index : { 2u, 0u, 1u, first, 0u, 1u, 1u, 0u, first + 1 }) {
		if (format)
			indices.write(index);
		else
			indices.write(static_cast<uint16_t>(index));
	}
	mesh.m_indices = indices.take();
	return mesh;
}

TEST(attachment_original_slots) {
	for (const uint32_t format : { 0u, 1u }) {
		const auto original = original_attachment(format);
		for (const uint32_t mask : { 0u, 1u, 2u, 3u }) {
			auto mesh = original;
			CHECK(hide_slots(mesh, mask));
			CHECK(mesh.m_indices.size() == original.m_indices.size());
			const auto saved = parse_mesh(build_mesh(mesh));
			CHECK(saved.m_sub_meshes.size() == 2);
			if (saved.m_sub_meshes.size() != 2)
				return;
			// the second range stores raw indices, without its base vertex
			const uint32_t vertex = format ? 0x1000au : 10u;
			const auto skirt = mask & 1 ? std::vector<uint32_t>(3, 2) : std::vector<uint32_t>{ 2, 0, 1 };
			const auto sleeves = mask & 2 ? std::vector<uint32_t>(6, vertex) : std::vector<uint32_t>{ vertex, 7, 8, 8, 7, vertex + 1 };
			CHECK(sub_mesh_indices(saved, saved.m_sub_meshes[0]) == skirt);
			CHECK(sub_mesh_indices(saved, saved.m_sub_meshes[1]) == sleeves);
			mesh.m_indices = original.m_indices;
			CHECK(build_mesh(mesh) == build_mesh(original));
		}
	}
}

TEST(attachment_invalid_range_is_atomic) {
	for (const uint32_t format : { 0u, 1u }) {
		const auto original = original_attachment(format);
		// a bad second range must not leave the first one hidden
		const auto reject = [&](auto change, uint32_t mask = 3) {
			auto mesh = original;
			change(mesh);
			const auto before = build_mesh(mesh);
			CHECK(!hide_slots(mesh, mask));
			CHECK(build_mesh(mesh) == before);
		};
		reject([](s_mesh&) {}, 5); // no third slot
		reject([](s_mesh& mesh) { mesh.m_indices.pop_back(); });
		reject([](s_mesh& mesh) { mesh.m_sub_meshes[1].m_index_count = 5; });
		reject([](s_mesh& mesh) { mesh.m_sub_meshes[1].m_first_byte = 0xfffffffcu; });
		reject([](s_mesh& mesh) {
			++mesh.m_sub_meshes[1].m_first_byte;
			mesh.m_sub_meshes[1].m_index_count = 3; // misaligned but still inside the buffer
		});
		reject([](s_mesh& mesh) { mesh.m_sub_meshes[1].m_topology = 1; });
		reject([](s_mesh& mesh) { --mesh.m_vertex_count; }); // only the last index is out of bounds
	}
}
