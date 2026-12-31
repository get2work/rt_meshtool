// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/mod/mod.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace rt_meshtool {
	static std::string list_text(std::span<const uint32_t> numbers) {
		std::string text;
		for (const uint32_t each : numbers.subspan(0, (std::min)(numbers.size(), size_t{ 16 })))
			text += (text.empty() ? "" : ", ") + std::to_string(each);
		return text;
	}

	static std::optional<s_drawn_mesh> collect_parts(const s_mod_mesh& mesh, std::span<const uint32_t> first_indices, std::vector<uint32_t>* materials, s_problem& problem) {
		const auto refuse = [&](std::string detail) {
			problem = { problem_kind::not_supported, mesh.m_name, 0, std::move(detail) };
			return std::nullopt;
		};
		std::vector<uint32_t> own;
		for (const auto& part : mesh.m_parts) {
			if (!part.m_game_slices.empty())
				return refuse("its draws still need triangles from the game");
			if (own.empty() || own.back() != part.m_first_index)
				own.push_back(part.m_first_index);
		}
		const auto known = [](std::span<const uint32_t> list, uint32_t first) { return std::ranges::find(list, first) != list.end(); };
		const bool complete = mesh.m_hides_rest || std::ranges::all_of(first_indices, [&](uint32_t first) { return known(own, first); });
		if (!complete || !std::ranges::all_of(own, [&](uint32_t first) { return known(first_indices, first); }))
			return refuse("its parts start at index " + list_text(own) + " and the game's at " + list_text(first_indices) + ", so it was made for another model or version of the game");

		const size_t count = mesh.m_positions.size();
		s_drawn_mesh drawn;
		if (materials && first_indices.size() > 0xffffffff)
			return refuse("the mesh has too many parts");
		drawn.m_sub_meshes.reserve(first_indices.size());
		std::vector<uint32_t> ordinals;
		if (materials)
			ordinals.reserve(first_indices.size());
		for (size_t i = 0; i < first_indices.size(); ++i) {
			const uint32_t first = first_indices[i];
			s_drawn_sub_mesh sub_mesh;
			for (const auto& part : mesh.m_parts) {
				if (part.m_first_index != first)
					continue;
				if (sub_mesh.m_name.empty())
					sub_mesh.m_name = part.m_name;
				if (!part.m_drawn || part.m_indices.empty())
					continue;
				if (!sub_mesh.m_indices.empty() && sub_mesh.m_textures != part.m_textures) {
					if (!materials)
						return refuse(sub_mesh.m_name + " is drawn with different textures, the game has room for one set");
					constexpr size_t map = static_cast<size_t>(texture_kind::material_map);
					if (sub_mesh.m_textures[map] != part.m_textures[map])
						return refuse(sub_mesh.m_name + " is drawn with different material maps, which cannot be packed together");
					drawn.m_sub_meshes.push_back(std::move(sub_mesh));
					sub_mesh = {};
				}
				if (sub_mesh.m_indices.empty()) {
					sub_mesh.m_name = part.m_name;
					sub_mesh.m_textures = part.m_textures;
				}
				sub_mesh.m_indices.insert(sub_mesh.m_indices.end(), part.m_indices.begin(), part.m_indices.end());
			}
			drawn.m_sub_meshes.push_back(std::move(sub_mesh));
			if (materials)
				ordinals.resize(drawn.m_sub_meshes.size(), static_cast<uint32_t>(i));
		}

		constexpr uint32_t unused = ~0u;
		std::vector<uint32_t> place(count, unused);
		for (const auto& sub_mesh : drawn.m_sub_meshes)
			for (const uint32_t index : sub_mesh.m_indices) {
				if (index >= count)
					return refuse("a triangle uses a vertex that is not there");
				place[index] = 0;
			}
		// packing needs a vertex even when the mod explicitly hides every range
		if (materials && mesh.m_keep_unmatched && mesh.m_all_hidden && !mesh.m_game_triangles && !mesh.m_hides_rest && count &&
			mesh.m_blends.size() == count && mesh.m_uv_sets && std::ranges::equal(own, first_indices) && !own.empty() &&
			std::ranges::all_of(mesh.m_parts, [](const s_mod_part& part) { return part.m_drawn && part.m_indices.empty(); })) {
			const auto& weights = mesh.m_blends.front().m_weights;
			if (std::ranges::all_of(weights, [](float weight) { return weight >= 0.f && std::isfinite(weight); }) && std::ranges::max(weights) > 0.f) {
				place[0] = 0;
				drawn.m_sub_meshes.front().m_indices = { 0, 0, 0 };
				drawn.m_empty = true;
			}
		}
		uint32_t next = 0;
		for (auto& each : place)
			if (each != unused)
				each = next++;
		if (!next) {
			// hidden by the options, it still replaces the game's mesh with a triangle that covers nothing, as new_mesh does for a hidden part
			if (materials && count && mesh.m_uv_sets && !drawn.m_sub_meshes.empty() &&
				mesh.m_blends.size() == count && mesh.m_colors.size() == count && mesh.m_uvs.size() == count * mesh.m_uv_sets) {
				const auto& weights = mesh.m_blends[0].m_weights;
				if (std::ranges::all_of(weights, [](float weight) { return weight >= 0.f && std::isfinite(weight); }) && std::ranges::max(weights) > 0.f) {
					place[0] = 0;
					next = 1;
					drawn.m_sub_meshes.front().m_indices = { 0, 0, 0 };
					drawn.m_empty = true;
				}
			}
			if (!next)
				return refuse("with these options it draws nothing");
		}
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
		if (materials)
			*materials = std::move(ordinals);
		return drawn;
	}

	std::optional<s_drawn_mesh> drawn_mesh(const s_mod_mesh& mesh, std::span<const uint32_t> first_indices, s_problem& problem) {
		return collect_parts(mesh, first_indices, nullptr, problem);
	}

	std::optional<s_drawn_mesh> drawn_parts(const s_mod_mesh& mesh, std::span<const uint32_t> first_indices, std::vector<uint32_t>& materials, s_problem& problem) {
		return collect_parts(mesh, first_indices, &materials, problem);
	}

	void join_parts(s_drawn_mesh& mesh, std::span<const uint32_t> materials) {
		auto& parts = mesh.m_sub_meshes;
		if (parts.size() != materials.size())
			throw std::invalid_argument("join_parts");
		size_t count = 0;
		for (const uint32_t material : materials) {
			if (material == count)
				++count;
			else if (!count || material != count - 1)
				throw std::invalid_argument("join_parts");
		}
		if (count == parts.size())
			return;

		for (size_t first = 0; first < parts.size();) {
			const size_t material = materials[first];
			size_t end = first + 1;
			size_t indices = parts[first].m_indices.size();
			while (end < parts.size() && materials[end] == material)
				indices += parts[end++].m_indices.size();
			if (material != first)
				parts[material] = std::move(parts[first]);
			auto& joined = parts[material];
			if (end > first + 1) {
				joined.m_textures = {};
				joined.m_indices.reserve(indices);
				for (size_t i = first + 1; i < end; ++i)
					joined.m_indices.insert(joined.m_indices.end(), parts[i].m_indices.begin(), parts[i].m_indices.end());
			}
			first = end;
		}
		parts.resize(count);
	}

	bool all_hidden(std::span<const s_drawn_mesh* const> meshes) {
		bool present = false;
		for (const auto* const mesh : meshes) {
			if (!mesh)
				continue;
			present = true;
			if (!mesh->m_empty)
				return false;
		}
		return present;
	}

	s_problem hidden_mesh_note(const std::string& name) {
		return { problem_kind::not_supported, name, 0, name + " draws nothing with these options and is hidden", false };
	}
}
