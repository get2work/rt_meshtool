// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/build/new_mesh.h"

#include <algorithm>
#include <cmath>

namespace rt_meshtool {
	// adds in the order numpy does: the reference is written with it, and the last bit depends on the order
	static double sum_in_pairs(const double* values, size_t count) {
		if (count < 8) {
			double sum = 0.;
			for (size_t i = 0; i < count; ++i)
				sum += values[i];
			return sum;
		}
		if (count <= 128) {
			std::array<double, 8> part;
			std::copy_n(values, 8, part.begin());
			size_t i = 8;
			for (; i + 8 <= count; i += 8)
				for (size_t k = 0; k < 8; ++k)
					part[k] += values[i + k];
			double sum = ((part[0] + part[1]) + (part[2] + part[3])) + ((part[4] + part[5]) + (part[6] + part[7]));
			for (; i < count; ++i)
				sum += values[i];
			return sum;
		}
		const size_t half = count / 2 / 8 * 8;
		return sum_in_pairs(values, half) + sum_in_pairs(values + half, count - half);
	}

	double uv_density(std::span<const std::array<float, 3>> positions, std::span<const std::array<float, 2>> uvs, std::span<const uint32_t> indices) {
		std::vector<double> surface, texture;
		surface.reserve(indices.size() / 3);
		texture.reserve(indices.size() / 3);
		for (size_t i = 0; i + 3 <= indices.size(); i += 3) {
			const auto &a = positions[indices[i]], &b = positions[indices[i + 1]], &c = positions[indices[i + 2]];
			std::array<double, 3> u, v;
			for (size_t k = 0; k < 3; ++k) {
				u[k] = double{ b[k] } - double{ a[k] };
				v[k] = double{ c[k] } - double{ a[k] };
			}
			const double x = u[1] * v[2] - u[2] * v[1], y = u[2] * v[0] - u[0] * v[2], z = u[0] * v[1] - u[1] * v[0];
			surface.push_back(std::sqrt(x * x + y * y + z * z));

			const auto &p = uvs[indices[i]], &q = uvs[indices[i + 1]], &r = uvs[indices[i + 2]];
			const double qx = double{ q[0] } - double{ p[0] }, qy = double{ q[1] } - double{ p[1] };
			const double rx = double{ r[0] } - double{ p[0] }, ry = double{ r[1] } - double{ p[1] };
			texture.push_back(std::fabs(qx * ry - qy * rx));
		}
		return sum_in_pairs(surface.data(), surface.size()) / sum_in_pairs(texture.data(), texture.size());
	}

	std::vector<uint32_t> first_indices(const s_mesh& mesh) {
		std::vector<uint32_t> result;
		for (const auto& sub_mesh : mesh.m_sub_meshes)
			result.push_back(sub_mesh.m_first_byte / static_cast<uint32_t>(mesh.index_size()));
		return result;
	}

	namespace {
		struct s_bounds {
			std::array<float, 3> m_low, m_high;

			explicit s_bounds(const std::array<float, 3>& first) : m_low(first), m_high(first) {}

			void add(const std::array<float, 3>& point) {
				for (size_t k = 0; k < 3; ++k) {
					m_low[k] = (std::min)(m_low[k], point[k]);
					m_high[k] = (std::max)(m_high[k], point[k]);
				}
			}
			std::array<float, 3> center() const { return { (m_low[0] + m_high[0]) / 2.f, (m_low[1] + m_high[1]) / 2.f, (m_low[2] + m_high[2]) / 2.f }; }
			std::array<float, 3> extent() const { return { (m_high[0] - m_low[0]) / 2.f, (m_high[1] - m_low[1]) / 2.f, (m_high[2] - m_low[2]) / 2.f }; }
		};
	}

	static bool has_layout(const s_mesh& mesh, uint32_t uv_sets) {
		using enum vertex_channel;
		constexpr auto number = vertex_format::float32;
		const std::vector<s_stream_channel> first{ { position, 0, number, 3 }, { normal, 12, number, 3 }, { tangent, 24, number, 4 } };
		std::vector<s_stream_channel> second{ { color, 0, vertex_format::color, 4 } };
		for (uint32_t i = 0; i < uv_sets; ++i)
			second.push_back({ static_cast<vertex_channel>(static_cast<uint32_t>(uv0) + i), static_cast<uint8_t>(4 + 8 * i), number, 2 });
		const auto streams = mesh_streams(mesh);
		return streams.size() == 2 && streams[0].m_stride == 40 && streams[0].m_channels == first && streams[1].m_stride == 4 + 8 * size_t{ uv_sets } && streams[1].m_channels == second;
	}

	static bool resolve_slices(const s_mesh& original, const s_sub_mesh& range, s_mod_part& part) {
		if (!part.m_indices.empty() || range.m_base_vertex)
			return false;
		const uint64_t end = uint64_t{ part.m_first_index } + range.m_index_count;
		for (const auto& [first, count] : part.m_game_slices) {
			if (!count || count % 3 || first < part.m_first_index || (first - part.m_first_index) % 3 || uint64_t{ first } + count > end)
				return false;
			if (first > 0xffffffff / original.index_size() || uint64_t{ first } + count > 0xffffffff || count > 0xffffffff - part.m_indices.size())
				return false;
			auto slice = range;
			slice.m_first_byte = static_cast<uint32_t>(first * original.index_size());
			slice.m_index_count = count;
			try {
				const auto indices = sub_mesh_indices(original, slice);
				part.m_indices.insert(part.m_indices.end(), indices.begin(), indices.end());
			} catch (const c_data_error&) {
				return false;
			}
		}
		part.m_game_slices.clear();
		return true;
	}

	bool take_game_triangles(const s_mesh& original, s_mod_mesh& mesh) {
		if (mesh.m_game_triangles == mesh.m_keep_unmatched || mesh.m_hides_rest || mesh.m_positions.size() != mesh.m_blends.size())
			return false;
		if (original.m_compression || original.m_index_format > 1 || original.m_sub_meshes.empty() || !has_layout(original, mesh.m_uv_sets))
			return false;
		for (const auto& blend : mesh.m_blends)
			for (size_t k = 0; k < 4; ++k)
				if (blend.m_weights[k] > 0.f && static_cast<size_t>(blend.m_bones[k]) >= original.m_bone_hashes.size())
					return false;

		const auto fits = [&](std::span<const uint32_t> indices) {
			return indices.size() % 3 == 0 && std::ranges::all_of(indices, [&](uint32_t index) { return index < mesh.m_positions.size(); });
		};
		s_mod_mesh staged;
		std::span<const s_mod_part> parts;
		if (mesh.m_keep_unmatched)
			parts = mesh.m_parts;
		else if (std::ranges::any_of(mesh.m_parts, [](const s_mod_part& part) { return !part.m_game_slices.empty(); }))
			return false;
		const auto starts = first_indices(original);
		uint64_t end = 0;
		for (size_t i = 0; i < starts.size(); ++i) {
			const auto& range = original.m_sub_meshes[i];
			if (range.m_topology != 0 || range.m_first_byte % original.index_size() || range.m_index_count % 3)
				return false;
			if (mesh.m_keep_unmatched && (starts[i] < end || !range.m_index_count))
				return false;
			end = uint64_t{ starts[i] } + range.m_index_count;
			if (end > original.m_indices.size() / original.index_size())
				return false;

			// an empty active part hides the range
			const size_t before = staged.m_parts.size();
			bool slices = false;
			while (!parts.empty() && parts.front().m_first_index == starts[i]) {
				const auto& part = parts.front();
				if (part.m_drawn) {
					if (staged.m_parts.size() != before && slices != !part.m_game_slices.empty())
						return false;
					slices = !part.m_game_slices.empty();
					auto& copy = staged.m_parts.emplace_back(part);
					if (slices && !resolve_slices(original, range, copy))
						return false;
					if (!fits(copy.m_indices))
						return false;
				}
				parts = parts.subspan(1);
			}
			if (staged.m_parts.size() != before)
				continue;
			auto indices = sub_mesh_indices(original, range);
			if (!fits(indices))
				return false;
			staged.m_parts.push_back({ mesh.m_name, starts[i], std::move(indices), {}, {}, true });
		}
		if (!parts.empty())
			return false;

		// repair can fail after changing normals and weights
		staged.m_positions = mesh.m_positions;
		staged.m_blends = mesh.m_blends;
		if (!repair_vertices(staged))
			return false;
		mesh.m_all_hidden = mesh.m_keep_unmatched && std::ranges::all_of(staged.m_parts, [](const s_mod_part& part) { return part.m_indices.empty(); });
		mesh.m_parts = std::move(staged.m_parts);
		mesh.m_positions = std::move(staged.m_positions);
		mesh.m_blends = std::move(staged.m_blends);
		return true;
	}

	static std::vector<s_skin_weight> make_skin(std::span<const s_blend_vertex> blends, size_t bones) {
		std::vector<s_skin_weight> skin(blends.size());
		for (size_t i = 0; i < blends.size(); ++i) {
			const auto& blend = blends[i];
			double sum = 0.;
			for (const float weight : blend.m_weights)
				sum += weight;
			if (!(sum > 0. && std::isfinite(sum)))
				refuse_data("a vertex of the mod hangs on no bone", problem_kind::file_damaged);
			for (size_t k = 0; k < 4; ++k) {
				if (!(blend.m_weights[k] > 0.f)) // the game's own meshes name bone 0 for a weight of 0
					continue;
				if (blend.m_bones[k] < 0 || static_cast<size_t>(blend.m_bones[k]) >= bones)
					refuse_data("the mod uses bones that the game's skeleton does not have", problem_kind::not_supported);
				skin[i].m_weights[k] = static_cast<float>(blend.m_weights[k] / sum);
				skin[i].m_bones[k] = blend.m_bones[k];
			}
		}
		return skin;
	}

	static float new_metric(const s_mesh& original, const s_drawn_mesh& drawn) {
		std::vector<uint32_t> before, after;
		for (const auto& sub_mesh : original.m_sub_meshes) {
			const auto indices = sub_mesh_indices(original, sub_mesh);
			before.insert(before.end(), indices.begin(), indices.end());
		}
		for (const auto& sub_mesh : drawn.m_sub_meshes)
			after.insert(after.end(), sub_mesh.m_indices.begin(), sub_mesh.m_indices.end());
		std::vector<std::array<float, 3>> positions;
		std::vector<std::array<float, 2>> uvs;
		for (size_t i = 0; i < drawn.m_positions.size(); ++i) {
			positions.push_back(drawn.m_positions[i].m_position);
			uvs.push_back(drawn.m_uvs[i * drawn.m_uv_sets]);
		}
		const double density = uv_density(positions, uvs, after);
		const double was = uv_density(read_channel<3>(original, vertex_channel::position), read_channel<2>(original, vertex_channel::uv0), before);
		const auto metric = static_cast<float>(double{ original.m_uv_metrics[0] } * density / was);
		return std::isfinite(metric) ? metric : original.m_uv_metrics[0]; // all of the mod's texture coordinates in one point
	}

	s_mesh replace_geometry(const s_mesh& original, const s_drawn_mesh& drawn) {
		const size_t count = drawn.m_positions.size();
		if (!has_layout(original, drawn.m_uv_sets) || !original.m_shape_vertices.empty() || original.m_compression)
			refuse_data("the game's mesh is built in another way than the mod's", problem_kind::not_supported);
		if (drawn.m_sub_meshes.size() != original.m_sub_meshes.size() || std::any_of(original.m_sub_meshes.begin(), original.m_sub_meshes.end(), [](const s_sub_mesh& each) { return each.m_topology != 0; }))
			refuse_data("the mod has other parts than the game's mesh", problem_kind::not_supported);
		if (!count || count > 0xffffffff || drawn.m_blends.size() != count || drawn.m_colors.size() != count || drawn.m_uvs.size() != count * drawn.m_uv_sets)
			refuse_data("the mod's buffers do not fit together", problem_kind::file_damaged);
		for (const auto& sub_mesh : drawn.m_sub_meshes)
			if (std::any_of(sub_mesh.m_indices.begin(), sub_mesh.m_indices.end(), [count](uint32_t index) { return index >= count; }))
				refuse_data("an index of the mod is beyond its vertices", problem_kind::file_damaged);

		s_mesh mesh = original;
		mesh.m_uv_metrics[0] = new_metric(original, drawn);
		mesh.m_vertex_count = static_cast<uint32_t>(count);
		mesh.m_skin = make_skin(drawn.m_blends, original.m_bone_hashes.size());

		const bool wide = count > 0xffff;
		mesh.m_index_format = wide ? 1 : 0;
		c_writer indices;
		const auto first_drawn = std::find_if(drawn.m_sub_meshes.begin(), drawn.m_sub_meshes.end(), [](const s_drawn_sub_mesh& each) { return !each.m_indices.empty(); });
		if (first_drawn == drawn.m_sub_meshes.end())
			refuse_data("the mod draws nothing", problem_kind::not_supported);
		uint32_t last_index = first_drawn->m_indices[0];
		for (size_t i = 0; i < drawn.m_sub_meshes.size(); ++i) {
			auto& sub_mesh = mesh.m_sub_meshes[i];
			sub_mesh = {};
			sub_mesh.m_first_byte = static_cast<uint32_t>(indices.size());
			// no mesh of the game has a part without triangles, so a hidden one gets one that covers nothing
			const std::vector<uint32_t> nothing(3, last_index);
			const auto& used = drawn.m_sub_meshes[i].m_indices.empty() ? nothing : drawn.m_sub_meshes[i].m_indices;
			const auto [low, high] = std::minmax_element(used.begin(), used.end());
			s_bounds bounds(drawn.m_positions[*low].m_position);
			for (const uint32_t index : used) {
				bounds.add(drawn.m_positions[index].m_position);
				if (wide)
					indices.write(index);
				else
					indices.write(static_cast<uint16_t>(index));
			}
			last_index = used.back();
			sub_mesh.m_index_count = static_cast<uint32_t>(used.size());
			sub_mesh.m_first_vertex = *low;
			sub_mesh.m_vertex_count = *high - *low + 1;
			sub_mesh.m_center = bounds.center();
			sub_mesh.m_extent = bounds.extent();
		}
		mesh.m_indices = indices.take();

		c_writer vertices;
		vertices.reserve(count * (44 + 8 * size_t{ drawn.m_uv_sets }) + 16);
		vertices.list(std::span(drawn.m_positions));
		vertices.align(16);
		for (size_t i = 0; i < count; ++i) {
			vertices.write(drawn.m_colors[i]);
			vertices.list(std::span(drawn.m_uvs).subspan(i * drawn.m_uv_sets, drawn.m_uv_sets));
		}
		mesh.m_vertices = vertices.take();

		s_bounds bounds(drawn.m_positions[0].m_position);
		for (const auto& vertex : drawn.m_positions)
			bounds.add(vertex.m_position);
		mesh.m_center = bounds.center();
		mesh.m_extent = bounds.extent();
		return mesh;
	}
}
