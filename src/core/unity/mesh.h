// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "core/unity/bytes.h"

namespace rt_meshtool {
	struct s_sub_mesh {
		uint32_t m_first_byte = 0; // in the index buffer
		uint32_t m_index_count = 0;
		int32_t m_topology = 0; // 0: triangles
		uint32_t m_base_vertex = 0;
		uint32_t m_first_vertex = 0;
		uint32_t m_vertex_count = 0;
		std::array<float, 3> m_center{};
		std::array<float, 3> m_extent{}; // half the size
	};
	static_assert(sizeof(s_sub_mesh) == 48);

	struct s_skin_weight {
		std::array<float, 4> m_weights{};
		std::array<int32_t, 4> m_bones{};
	};
	static_assert(sizeof(s_skin_weight) == 32);

	enum class vertex_channel : uint8_t { position, normal, color, uv0, uv1, uv2, uv3, tangent, count };
	enum class vertex_format : uint8_t { float32, float16, color, unorm8, snorm8, unorm16, snorm16, uint8, sint8, uint16, sint16, uint32, sint32, count };

	struct s_channel {
		uint8_t m_stream = 0;
		uint8_t m_offset = 0;
		vertex_format m_format = vertex_format::float32;
		uint8_t m_dimension = 0; // the lower four bits count. 0: the mesh has no such channel
	};
	static_assert(sizeof(s_channel) == 4);

	struct s_shape_vertex {
		std::array<float, 3> m_position{};
		std::array<float, 3> m_normal{};
		std::array<float, 3> m_tangent{};
		uint32_t m_vertex = 0;
	};
	static_assert(sizeof(s_shape_vertex) == 40);

	struct s_shape {
		uint32_t m_first = 0;
		uint32_t m_count = 0;
		uint8_t m_normals = 0;
		uint8_t m_tangents = 0;
		std::array<uint8_t, 2> m_padding{};
	};
	static_assert(sizeof(s_shape) == 12);

	struct s_shape_channel {
		std::string m_name;
		uint32_t m_name_hash = 0;
		int32_t m_first = 0;
		int32_t m_count = 0;
	};

	struct s_packed_values {
		uint32_t m_count = 0;
		float m_range = 0.f; // range and start only stand in the file for floats, see mesh.cpp
		float m_start = 0.f;
		byte_buffer m_data;
		uint8_t m_bits = 0;
	};

	// every field of the object, in the order of the file
	struct s_mesh {
		std::string m_name;
		std::vector<s_sub_mesh> m_sub_meshes;
		std::vector<s_shape_vertex> m_shape_vertices;
		std::vector<s_shape> m_shapes;
		std::vector<s_shape_channel> m_shape_channels;
		std::vector<float> m_shape_weights;
		std::vector<std::array<float, 16>> m_bind_poses;
		std::vector<uint32_t> m_bone_hashes;
		uint32_t m_root_hash = 0;
		uint8_t m_compression = 0;
		uint8_t m_readable = 0;
		uint8_t m_keep_vertices = 0;
		uint8_t m_keep_indices = 0;
		uint8_t m_skin_in_uv = 0;
		uint32_t m_index_format = 0; // 0: 16 bits, 1: 32 bits
		byte_buffer m_indices;
		std::vector<s_skin_weight> m_skin;
		uint32_t m_current_channels = 0;
		uint32_t m_vertex_count = 0;
		std::vector<s_channel> m_channels; // one for each vertex_channel
		byte_buffer m_vertices;                  // all streams, each begins at a multiple of 16
		std::array<s_packed_values, 10> m_packed;
		uint32_t m_uv_info = 0;
		std::array<float, 3> m_center{};
		std::array<float, 3> m_extent{};
		int32_t m_usage = 0;
		byte_buffer m_convex_collision;
		byte_buffer m_triangle_collision;
		std::array<float, 2> m_uv_metrics{};
		uint8_t m_metrics_dirty = 0;
		uint8_t m_no_dynamic_compression = 0;
		uint8_t m_streaming = 0;

		size_t index_size() const { return m_index_format ? 4 : 2; }
	};

	/*
	* @brief Refuses an object that build_mesh would not give back byte for byte. What the numbers point at is not checked:
	* indices, bones and the size of m_vertices are only as good as the file. mesh_streams checks the last one.
	*/
	s_mesh parse_mesh(byte_view object);
	byte_buffer build_mesh(const s_mesh& mesh);

	struct s_stream_channel {
		vertex_channel m_channel = vertex_channel::position;
		uint8_t m_offset = 0;
		vertex_format m_format = vertex_format::float32;
		uint8_t m_dimension = 0;

		bool operator==(const s_stream_channel&) const = default;
	};

	struct s_vertex_stream {
		size_t m_offset = 0; // in s_mesh::m_vertices
		size_t m_stride = 0;
		std::vector<s_stream_channel> m_channels;
	};

	/*
	* @return The streams, all of them inside s_mesh::m_vertices. Throws c_data_error if they are not.
	*/
	std::vector<s_vertex_stream> mesh_streams(const s_mesh& mesh);

	// the triangles' vertices of one sub-mesh, with its base vertex added. each is checked to be below m_vertex_count
	std::vector<uint32_t> sub_mesh_indices(const s_mesh& mesh, const s_sub_mesh& sub_mesh);

	// what a mod names the buffers of a mesh by. the index buffer has a hash too, but it does not follow from the file
	struct s_mesh_hashes {
		uint32_t m_position = 0; // stream 0
		uint32_t m_blend = 0;    // the skin weights
		uint32_t m_texcoord = 0; // stream 1. 0: the mesh has none
	};
	s_mesh_hashes mesh_hashes(const s_mesh& mesh);
}
