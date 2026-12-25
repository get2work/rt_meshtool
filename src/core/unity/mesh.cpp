// SPDX-License-Identifier: GPL-3.0-or-later
// The order of the fields follows AnimeStudio (MIT), see THIRD_PARTY.md.
#include "core/unity/mesh.h"

#include <algorithm>

#include "core/mod/buffer_hash.h"
#include "core/unity/object_fields.h"

namespace rt_meshtool {
	using namespace object_fields;

	// of s_mesh::m_packed: vertices, uv, normals, tangents, weights, normal signs, tangent signs, colors, bone indices, triangles
	static constexpr bool packed_is_float(size_t index) {
		return index < 4 || index == 7;
	}

	static s_packed_values read_packed(c_reader& in, bool floats) {
		s_packed_values values;
		values.m_count = in.read<uint32_t>();
		if (floats) {
			values.m_range = in.read<float>();
			values.m_start = in.read<float>();
		}
		values.m_data = read_blob(in);
		values.m_bits = in.read<uint8_t>();
		in.align(4);
		return values;
	}

	static void write_packed(c_writer& out, const s_packed_values& values, bool floats) {
		out.write(values.m_count);
		if (floats) {
			out.write(values.m_range);
			out.write(values.m_start);
		}
		write_blob(out, values.m_data);
		out.write(values.m_bits);
		out.align(4);
	}

	s_mesh parse_mesh(byte_view object) {
		c_reader in(object);
		s_mesh mesh;
		mesh.m_name = read_text(in);
		mesh.m_sub_meshes = in.counted_list<s_sub_mesh>();
		mesh.m_shape_vertices = in.counted_list<s_shape_vertex>();
		mesh.m_shapes = in.counted_list<s_shape>();
		for (uint32_t left = in.read<uint32_t>(); left; --left) {
			s_shape_channel channel;
			channel.m_name = read_text(in);
			channel.m_name_hash = in.read<uint32_t>();
			channel.m_first = in.read<int32_t>();
			channel.m_count = in.read<int32_t>();
			mesh.m_shape_channels.push_back(std::move(channel));
		}
		mesh.m_shape_weights = in.counted_list<float>();
		mesh.m_bind_poses = in.counted_list<std::array<float, 16>>();
		mesh.m_bone_hashes = in.counted_list<uint32_t>();
		mesh.m_root_hash = in.read<uint32_t>();
		mesh.m_compression = in.read<uint8_t>();
		mesh.m_readable = in.read<uint8_t>();
		mesh.m_keep_vertices = in.read<uint8_t>();
		mesh.m_keep_indices = in.read<uint8_t>();
		in.align(4);
		mesh.m_skin_in_uv = read_flag(in);
		mesh.m_index_format = in.read<uint32_t>();
		mesh.m_indices = read_blob(in);
		mesh.m_skin = in.counted_list<s_skin_weight>();
		mesh.m_current_channels = in.read<uint32_t>();
		mesh.m_vertex_count = in.read<uint32_t>();
		mesh.m_channels = in.counted_list<s_channel>();
		mesh.m_vertices = read_blob(in);
		for (size_t i = 0; i < mesh.m_packed.size(); ++i)
			mesh.m_packed[i] = read_packed(in, packed_is_float(i));
		mesh.m_uv_info = in.read<uint32_t>();
		mesh.m_center = in.read<std::array<float, 3>>();
		mesh.m_extent = in.read<std::array<float, 3>>();
		mesh.m_usage = in.read<int32_t>();
		mesh.m_convex_collision = read_blob(in);
		mesh.m_triangle_collision = read_blob(in);
		mesh.m_uv_metrics = in.read<std::array<float, 2>>();
		mesh.m_metrics_dirty = read_flag(in);
		mesh.m_no_dynamic_compression = read_flag(in);
		mesh.m_streaming = read_flag(in);
		require_data(in.left() == 0, "a mesh goes on behind its last field");
		return mesh;
	}

	byte_buffer build_mesh(const s_mesh& mesh) {
		c_writer out;
		out.reserve(mesh.m_indices.size() + mesh.m_vertices.size() + mesh.m_skin.size() * sizeof(s_skin_weight) + 64 * 1024);
		write_text(out, mesh.m_name);
		write_list(out, mesh.m_sub_meshes);
		write_list(out, mesh.m_shape_vertices);
		write_list(out, mesh.m_shapes);
		out.write(static_cast<uint32_t>(mesh.m_shape_channels.size()));
		for (const auto& each : mesh.m_shape_channels) {
			write_text(out, each.m_name);
			out.write(each.m_name_hash);
			out.write(each.m_first);
			out.write(each.m_count);
		}
		write_list(out, mesh.m_shape_weights);
		write_list(out, mesh.m_bind_poses);
		write_list(out, mesh.m_bone_hashes);
		out.write(mesh.m_root_hash);
		out.write(mesh.m_compression);
		out.write(mesh.m_readable);
		out.write(mesh.m_keep_vertices);
		out.write(mesh.m_keep_indices);
		out.align(4);
		write_flag(out, mesh.m_skin_in_uv);
		out.write(mesh.m_index_format);
		write_blob(out, mesh.m_indices);
		write_list(out, mesh.m_skin);
		out.write(mesh.m_current_channels);
		out.write(mesh.m_vertex_count);
		write_list(out, mesh.m_channels);
		write_blob(out, mesh.m_vertices);
		for (size_t i = 0; i < mesh.m_packed.size(); ++i)
			write_packed(out, mesh.m_packed[i], packed_is_float(i));
		out.write(mesh.m_uv_info);
		out.write(mesh.m_center);
		out.write(mesh.m_extent);
		out.write(mesh.m_usage);
		write_blob(out, mesh.m_convex_collision);
		write_blob(out, mesh.m_triangle_collision);
		out.write(mesh.m_uv_metrics);
		write_flag(out, mesh.m_metrics_dirty);
		write_flag(out, mesh.m_no_dynamic_compression);
		write_flag(out, mesh.m_streaming);
		return out.take();
	}

	std::vector<s_vertex_stream> mesh_streams(const s_mesh& mesh) {
		static constexpr std::array<uint8_t, static_cast<size_t>(vertex_format::count)> sizes = { 4, 2, 1, 1, 1, 2, 2, 1, 1, 2, 2, 4, 4 };
		require_data(mesh.m_channels.size() <= static_cast<size_t>(vertex_channel::count), "a mesh has more channels than expected");

		size_t count = 0;
		for (const auto& each : mesh.m_channels)
			if (each.m_dimension)
				count = (std::max)(count, size_t{ each.m_stream } + 1);

		std::vector<s_vertex_stream> streams(count);
		size_t offset = 0;
		for (size_t stream = 0; stream < count; ++stream) {
			auto& made = streams[stream];
			for (size_t i = 0; i < mesh.m_channels.size(); ++i) {
				const auto& channel = mesh.m_channels[i];
				const auto dimension = static_cast<uint8_t>(channel.m_dimension & 15);
				if (!dimension || channel.m_stream != stream)
					continue;
				require_data(channel.m_format < vertex_format::count, "a mesh has an unknown vertex format");
				made.m_channels.push_back({ static_cast<vertex_channel>(i), channel.m_offset, channel.m_format, dimension });
				made.m_stride += size_t{ sizes[static_cast<size_t>(channel.m_format)] } * dimension;
			}
			for (const auto& each : made.m_channels)
				require_data(each.m_offset + size_t{ sizes[static_cast<size_t>(each.m_format)] } * each.m_dimension <= made.m_stride, "a channel of a mesh is outside its vertex");
			made.m_offset = offset;
			const size_t end = offset + made.m_stride * mesh.m_vertex_count;
			require_data(end <= mesh.m_vertices.size(), "a mesh has less vertices than it says");
			offset = (end + 15) / 16 * 16;
		}
		return streams;
	}

	std::vector<uint32_t> sub_mesh_indices(const s_mesh& mesh, const s_sub_mesh& sub_mesh) {
		const size_t size = mesh.index_size();
		const size_t first = sub_mesh.m_first_byte / size;
		require_data(first + sub_mesh.m_index_count <= mesh.m_indices.size() / size, "a part of a mesh is outside its triangles");

		std::vector<uint32_t> indices(sub_mesh.m_index_count);
		for (size_t i = 0; i < indices.size(); ++i) {
			uint32_t index = 0;
			std::memcpy(&index, mesh.m_indices.data() + (first + i) * size, size);
			const uint64_t vertex = uint64_t{ index } + sub_mesh.m_base_vertex;
			require_data(vertex < mesh.m_vertex_count, "a triangle of a mesh names a vertex that is not there");
			indices[i] = static_cast<uint32_t>(vertex);
		}
		return indices;
	}

	s_mesh_hashes mesh_hashes(const s_mesh& mesh) {
		const auto streams = mesh_streams(mesh);
		require_data(!streams.empty(), "a mesh has no vertices");
		const auto stream_hash = [&](const s_vertex_stream& stream) {
			return buffer_hash(byte_view(mesh.m_vertices).subspan(stream.m_offset, stream.m_stride * mesh.m_vertex_count));
		};
		s_mesh_hashes hashes;
		hashes.m_position = stream_hash(streams[0]);
		hashes.m_blend = buffer_hash(byte_view(reinterpret_cast<const uint8_t*>(mesh.m_skin.data()), mesh.m_skin.size() * sizeof(s_skin_weight)));
		if (streams.size() > 1)
			hashes.m_texcoord = stream_hash(streams[1]);
		return hashes;
	}
}
