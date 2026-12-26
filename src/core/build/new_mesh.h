// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "core/mod/mod.h"
#include "core/unity/mesh.h"

namespace rt_meshtool {
	/*
	* @brief Surface for each unit of texture surface. The game keeps a number for each mesh that grows with it.
	*/
	double uv_density(std::span<const std::array<float, 3>> positions, std::span<const std::array<float, 2>> uvs, std::span<const uint32_t> indices);

	std::vector<uint32_t> first_indices(const s_mesh& mesh); // where each sub-mesh starts in the index buffer

	/*
	* @param mesh - with m_game_triangles. Its parts become those of the game's mesh, without textures.
	* @return False if they do not fit its vertices: the mesh has to stay the game's.
	*/
	bool take_game_triangles(const s_mesh& original, s_mod_mesh& mesh);

	/*
	* @brief The game's mesh with the triangles, vertices and weights of the mod. The skeleton and everything else stays.
	* Throws c_data_error for a mesh whose vertices are built in another way than the mod's.
	*/
	s_mesh replace_geometry(const s_mesh& original, const s_drawn_mesh& drawn);

	/*
	* @return The values of one channel, or nothing if the mesh has none of this size as float32.
	*/
	template <size_t dimension>
	std::vector<std::array<float, dimension>> read_channel(const s_mesh& mesh, vertex_channel wanted) {
		std::vector<std::array<float, dimension>> values;
		for (const auto& stream : mesh_streams(mesh))
			for (const auto& channel : stream.m_channels) {
				if (channel.m_channel != wanted || channel.m_format != vertex_format::float32 || channel.m_dimension != dimension)
					continue;
				values.resize(mesh.m_vertex_count);
				for (size_t i = 0; i < values.size(); ++i)
					std::memcpy(&values[i], mesh.m_vertices.data() + stream.m_offset + i * stream.m_stride + channel.m_offset, sizeof(values[i]));
			}
		return values;
	}
}
