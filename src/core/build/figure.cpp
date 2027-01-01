// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/build/figure.h"

#include "core/build/arm_pose.h"
#include "core/build/new_mesh.h"
#include "core/image/card.h"

namespace rt_meshtool {
	// in the game x points to the figure's right
	static void turn(s_figure_shape& shape) {
		for (auto* const vectors : { &shape.m_positions, &shape.m_normals })
			for (auto& vector : *vectors)
				vector[0] = -vector[0];
	}

	static s_figure_shape::s_piece piece_of(std::vector<uint32_t> indices, const s_material& material) {
		s_figure_shape::s_piece piece{ std::move(indices), material.m_diffuse.value_or(0) };
		if (material.m_normal_map != material.m_diffuse && material.m_normal_map != material.m_light_map)
			piece.m_normal_bundle = material.m_normal_map;
		return piece;
	}

	std::optional<s_figure_shape> game_shape(const c_game& game, const s_prefab& prefab, const s_renderer& renderer, uint32_t hidden) {
		try {
			const auto bundle = prefab.bundle_of(renderer.m_mesh);
			require_data(bundle.has_value(), "a mesh is not where the prefab says");
			const auto file = parse_serialized_file(game.load(*bundle).m_files.at(0).m_data);
			const auto* const object = file.find(renderer.m_mesh.m_id);
			require_data(object, "a mesh is not where the prefab says");
			const auto mesh = parse_mesh(object->m_data);
			s_figure_shape shape;
			for (size_t i = 0; i < mesh.m_sub_meshes.size() && i < renderer.m_materials.size(); ++i) {
				if (i < 32 && (hidden & (1u << i)))
					continue;
				const auto source = prefab.bundle_of(renderer.m_materials[i]);
				if (!source)
					continue;
				const auto material = read_material(game, *source);
				if (material.m_diffuse)
					shape.m_pieces.push_back(piece_of(sub_mesh_indices(mesh, mesh.m_sub_meshes[i]), material));
			}
			if (shape.m_pieces.empty())
				return std::nullopt;
			shape.m_positions = read_channel<3>(mesh, vertex_channel::position);
			shape.m_normals = read_channel<3>(mesh, vertex_channel::normal);
			shape.m_uvs = read_channel<2>(mesh, vertex_channel::uv0);
			turn(shape);
			bind_preview_arms(shape, renderer, mesh);
			return shape;
		} catch (const c_data_error&) {
			return std::nullopt;
		} catch (const std::out_of_range&) {
			return std::nullopt;
		}
	}

	s_figure_shape mod_shape(const s_drawn_mesh& drawn, std::span<const s_material> materials) {
		s_figure_shape shape;
		for (size_t i = 0; i < drawn.m_positions.size(); ++i) {
			shape.m_positions.push_back(drawn.m_positions[i].m_position);
			shape.m_normals.push_back(drawn.m_positions[i].m_normal);
			shape.m_uvs.push_back(drawn.m_uvs[i * drawn.m_uv_sets]);
		}
		const s_material missing;
		for (size_t i = 0; i < drawn.m_sub_meshes.size(); ++i)
			if (!drawn.m_sub_meshes[i].m_indices.empty())
				shape.m_pieces.push_back(piece_of(drawn.m_sub_meshes[i].m_indices, i < materials.size() ? materials[i] : missing));
		turn(shape);
		return shape;
	}

	static std::vector<s_card_part> parts_of(std::span<const s_figure_shape* const> shapes) {
		std::vector<s_card_part> parts;
		for (const auto* const shape : shapes)
			for (const auto& piece : shape->m_pieces)
				parts.push_back({ shape->m_positions, shape->m_normals, shape->m_uvs, piece.m_indices, piece.m_picture && !piece.m_picture->m_pixels.empty() ? piece.m_picture : nullptr,
					piece.m_surface ? &*piece.m_surface : nullptr });
		return parts;
	}

	s_image draw_shapes(std::span<const s_figure_shape* const> shapes, uint32_t side) {
		return draw_card(parts_of(shapes), side);
	}

	s_image draw_shapes(std::span<const s_figure_shape* const> shapes, uint32_t side, float yaw, float pitch) {
		return draw_card(parts_of(shapes), side, yaw, pitch);
	}
}
