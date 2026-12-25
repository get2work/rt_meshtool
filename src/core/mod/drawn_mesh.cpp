// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/mod/mod.h"

#include <algorithm>
#include <utility>

namespace rt_meshtool {
	static std::string list_text(std::span<const uint32_t> numbers) {
		std::string text;
		for (const uint32_t each : numbers.subspan(0, (std::min)(numbers.size(), size_t{ 16 })))
			text += (text.empty() ? "" : ", ") + std::to_string(each);
		return text;
	}

	std::optional<s_drawn_mesh> drawn_mesh(const s_mod_mesh& mesh, std::span<const uint32_t> first_indices, s_problem& problem) {
		const auto refuse = [&](std::string detail) {
			problem = { problem_kind::not_supported, mesh.m_name, 0, std::move(detail) };
			return std::nullopt;
		};
		std::vector<uint32_t> own;
		for (const auto& part : mesh.m_parts)
			if (own.empty() || own.back() != part.m_first_index)
				own.push_back(part.m_first_index);
		const auto known = [](std::span<const uint32_t> list, uint32_t first) { return std::ranges::find(list, first) != list.end(); };
		const bool complete = mesh.m_hides_rest || std::ranges::all_of(first_indices, [&](uint32_t first) { return known(own, first); });
		if (!complete || !std::ranges::all_of(own, [&](uint32_t first) { return known(first_indices, first); }))
			return refuse("its parts start at index " + list_text(own) + " and the game's at " + list_text(first_indices) + ", so it was made for another model or version of the game");

		const size_t count = mesh.m_positions.size();
		s_drawn_mesh drawn;
		for (const uint32_t first : first_indices) {
			s_drawn_sub_mesh sub_mesh;
			for (const auto& part : mesh.m_parts) {
				if (part.m_first_index != first)
					continue;
				if (sub_mesh.m_name.empty())
					sub_mesh.m_name = part.m_name;
				if (!part.m_drawn || part.m_indices.empty())
					continue;
				if (sub_mesh.m_indices.empty()) {
					sub_mesh.m_name = part.m_name;
					sub_mesh.m_textures = part.m_textures;
				} else if (sub_mesh.m_textures != part.m_textures) {
					return refuse(sub_mesh.m_name + " is drawn with different textures, the game has room for one set");
				}
				sub_mesh.m_indices.insert(sub_mesh.m_indices.end(), part.m_indices.begin(), part.m_indices.end());
			}
			drawn.m_sub_meshes.push_back(std::move(sub_mesh));
		}

		constexpr uint32_t unused = ~0u;
		std::vector<uint32_t> place(count, unused);
		for (const auto& sub_mesh : drawn.m_sub_meshes)
			for (const uint32_t index : sub_mesh.m_indices) {
				if (index >= count)
					return refuse("a triangle uses a vertex that is not there");
				place[index] = 0;
			}
		uint32_t next = 0;
		for (auto& each : place)
			if (each != unused)
				each = next++;
		if (!next)
			return refuse("with these options it draws nothing");
		if (mesh.m_blends.size() != count || mesh.m_colors.size() != count || mesh.m_uvs.size() != count * mesh.m_uv_sets)
			return refuse("its buffers have different numbers of vertices");

		drawn.m_uv_sets = mesh.m_uv_sets;
		drawn.m_positions.reserve(next);
		drawn.m_blends.reserve(next);
		drawn.m_colors.reserve(next);
		drawn.m_uvs.reserve(size_t{ next } * mesh.m_uv_sets);
		for (size_t i = 0; i < count; ++i) {
			if (place[i] == unused)
				continue;
			drawn.m_positions.push_back(mesh.m_positions[i]);
			drawn.m_blends.push_back(mesh.m_blends[i]);
			drawn.m_colors.push_back(mesh.m_colors[i]);
			for (size_t set = 0; set < mesh.m_uv_sets; ++set)
				drawn.m_uvs.push_back(mesh.m_uvs[i * mesh.m_uv_sets + set]);
		}
		for (auto& sub_mesh : drawn.m_sub_meshes)
			for (auto& index : sub_mesh.m_indices)
				index = place[index];
		return drawn;
	}
}
