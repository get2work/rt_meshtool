// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/build/attachments.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <string_view>
#include <utility>

namespace rt_meshtool {
	namespace {
		struct s_level {
			uint32_t m_vertices, m_first, m_second = 0; // index counts in material order
		};

		struct s_layout {
			std::string_view m_group;
			uint32_t m_hash;
			std::string_view m_renderer;
			s_level m_levels[4];
		};

		// the ini's index hashes are tags, not hashes of the serialized triangles
		constexpr s_layout layouts[] = {
			{ "InnerDress", 0xb0fc8478, "Gauze01", { { 1069, 882, 4824 }, { 636, 480, 2274 }, { 435, 390, 1254 }, { 88, 48, 282 } } },
			{ "Fur", 0x89eb3afd, "Shell", { { 862, 4344 } } },
			{ "Fur", 0x89eb3afd, "Fur", { { 4618, 19932 }, { 2940, 10788 }, { 1873, 5412 }, { 286, 822 } } },
			{ "Cape", 0x2f8947ce, "Gauze02", { { 110, 489 }, { 90, 366 }, { 44, 129 }, { 21, 51 } } },
			{ "Ribbon", 0xca3c15a7, "Gauze", { { 166, 720 }, { 142, 606 }, { 129, 426 }, { 59, 108 } } },
		};

		bool valid_ranges(const s_mesh& mesh) {
			if (mesh.m_compression || mesh.m_index_format > 1 || mesh.m_indices.size() % mesh.index_size())
				return false;
			size_t end = 0;
			for (const auto& part : mesh.m_sub_meshes) {
				if (part.m_topology || !part.m_index_count || part.m_index_count % 3 || part.m_first_byte != end)
					return false;
				end += mesh.index_size() * part.m_index_count;
				const uint64_t limit = uint64_t{ part.m_first_vertex } + part.m_vertex_count;
				if (end > mesh.m_indices.size() || limit > mesh.m_vertex_count)
					return false;
				for (const uint32_t vertex : sub_mesh_indices(mesh, part))
					if (vertex < part.m_first_vertex || vertex >= limit)
						return false;
			}
			return end == mesh.m_indices.size();
		}

		bool matches(const s_mesh& mesh, const s_level& level) {
			const auto& parts = mesh.m_sub_meshes;
			return mesh.m_vertex_count == level.m_vertices && mesh.m_index_format == 0 && parts.size() == (level.m_second ? 2u : 1u) &&
				parts[0].m_index_count == level.m_first && (!level.m_second || parts[1].m_index_count == level.m_second) &&
				!mesh_streams(mesh).empty() && valid_ranges(mesh);
		}
	}

	std::vector<s_attachment_binding> bind_attachments(const c_game& game, const s_prefab& prefab, const s_mod& mod, std::vector<s_problem>& warnings) {
		if (mod.m_attachments.empty())
			return {};

		std::map<uint32_t, s_serialized_file> files;
		const auto load = [&](uint32_t bundle, int64_t id) {
			if (!files.contains(bundle)) {
				const auto content = game.load(bundle);
				require_data(!content.m_files.empty(), "a bundle without a file");
				files.emplace(bundle, parse_serialized_file(content.m_files[0].m_data));
			}
			const auto& file = files.at(bundle);
			const auto* const object = file.find(id);
			require_data(id && object && file.class_of(*object) == class_id::mesh && std::ranges::count(file.m_objects, id, &s_object::m_id) == 1, "a mesh is not unique in its bundle");
			return parse_mesh(object->m_data);
		};
		const auto anchor = [&](std::string_view name, std::string_view original, const s_buffer_hashes& wanted) {
			const auto part = std::ranges::find(mod.m_meshes, name, &s_mod_mesh::m_name);
			const auto* const renderer = prefab.find(original);
			const auto bundle = renderer ? prefab.bundle_of(renderer->m_mesh) : std::nullopt;
			if (!bundle || !renderer->m_shown || std::ranges::count(prefab.m_renderers, original, &s_renderer::m_name) != 1 ||
				part == mod.m_meshes.end() || part->m_hashes != wanted)
				return false;
			const auto hashes = mesh_hashes(load(*bundle, renderer->m_mesh.m_id));
			return hashes.m_position == wanted.m_position && hashes.m_blend == wanted.m_blend && hashes.m_texcoord == wanted.m_texcoord;
		};

		// an edit of one object must not change another renderer, even at a distance
		std::map<std::pair<uint32_t, int64_t>, size_t> uses;
		bool known = false;
		try {
			known = mod.m_meshes.size() == 2 &&
				anchor("AnastasyaLayerBody", "Body", { 0x9cb0acd9, 0xc4036278, 0xd4ce83a7, 0x4be1b75c }) &&
				anchor("AnastasyaLayerDress", "Cloth01", { 0x8efab0cf, 0x9ef5362a, 0x494f133d, 0xbb588298 });
			if (known) {
				for (const auto& renderer : prefab.m_renderers) {
					const auto bundle = prefab.bundle_of(renderer.m_mesh);
					if (!bundle)
						continue;
					const auto levels = detail_levels(prefab, renderer.m_mesh);
					if (std::ranges::find(levels, renderer.m_mesh.m_id) == levels.end())
						++uses[{ *bundle, renderer.m_mesh.m_id }];
					for (const auto id : levels)
						++uses[{ *bundle, id }];
				}
			}
		} catch (const c_data_error&) {
			known = false;
		}

		std::vector<s_attachment_binding> result;
		const auto bind = [&](const s_attachment& group, const s_layout& layout) {
			const auto* const renderer = prefab.find(layout.m_renderer);
			const auto bundle = renderer ? prefab.bundle_of(renderer->m_mesh) : std::nullopt;
			const auto& starts = group.m_first_indices;
			if (!bundle || !renderer->m_shown || std::ranges::count(prefab.m_renderers, layout.m_renderer, &s_renderer::m_name) != 1)
				return false;
			const auto& base = layout.m_levels[0];
			if (group.m_hash != layout.m_hash || renderer->m_materials.size() != starts.size() || starts.size() != (base.m_second ? 2u : 1u) ||
				starts[0] || (base.m_second && starts[1] != base.m_first))
				return false;
			if (std::ranges::any_of(group.m_hidden, [&](uint32_t first) { return std::ranges::find(starts, first) == starts.end(); }))
				return false;
			auto levels = detail_levels(prefab, renderer->m_mesh);
			const auto expected = std::ranges::count_if(layout.m_levels, [](const s_level& level) { return level.m_vertices != 0; });
			if (levels.size() != static_cast<size_t>(expected) || levels.empty() || levels.front() != renderer->m_mesh.m_id)
				return false;
			for (size_t i = 0; i < levels.size(); ++i)
				if (uses[{ *bundle, levels[i] }] != 1 || !matches(load(*bundle, levels[i]), layout.m_levels[i]))
					return false;
			result.push_back({ renderer, *bundle, std::move(levels), group.m_name });
			return true;
		};
		for (const auto& group : mod.m_attachments) {
			const auto before = result.size();
			bool fits = known && std::ranges::count(mod.m_attachments, group.m_name, &s_attachment::m_name) == 1 &&
				std::ranges::count(mod.m_attachments, group.m_hash, &s_attachment::m_hash) == 1;
			try {
				for (const auto& layout : layouts)
					if (fits && layout.m_group == group.m_name)
						fits = bind(group, layout);
			} catch (const c_data_error&) {
				fits = false;
			}
			if (!fits || result.size() == before) {
				result.resize(before); // both layers of fur or neither
				warnings.push_back({ problem_kind::not_supported, group.m_name, 0, "the wardrobe's " + group.m_name + " attachment could not be matched, it stays original", false });
			}
		}
		return result;
	}

	uint32_t hidden_slots(const s_attachment_binding& binding, const s_mod& mod) {
		const auto group = std::ranges::find(mod.m_attachments, binding.m_name, &s_attachment::m_name);
		if (group == mod.m_attachments.end() || std::ranges::count(mod.m_attachments, binding.m_name, &s_attachment::m_name) != 1)
			return 0;
		const auto& starts = group->m_first_indices;
		if (starts.size() > 32 || !binding.m_renderer || starts.size() != binding.m_renderer->m_materials.size() ||
			!std::ranges::is_sorted(starts) || std::ranges::adjacent_find(starts) != starts.end())
			return 0;
		uint32_t mask = 0;
		for (const auto first : group->m_hidden) {
			const auto slot = std::ranges::find(starts, first);
			if (slot == starts.end())
				return 0;
			mask |= 1u << (slot - starts.begin());
		}
		return mask;
	}

	bool hide_slots(s_mesh& mesh, uint32_t mask) {
		if (!mask)
			return true;
		const auto count = mesh.m_sub_meshes.size();
		if (count > 32 || (count < 32 && (mask >> count)))
			return false;
		try {
			if (!valid_ranges(mesh))
				return false;
		} catch (const c_data_error&) {
			return false;
		}
		const auto width = mesh.index_size();
		for (size_t i = 0; i < count; ++i) {
			if (!(mask & (1u << i)))
				continue;
			const auto& part = mesh.m_sub_meshes[i];
			auto* const first = mesh.m_indices.data() + part.m_first_byte;
			for (size_t j = 1; j < part.m_index_count; ++j)
				std::memcpy(first + j * width, first, width);
		}
		return true;
	}
}
