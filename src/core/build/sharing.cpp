// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/build/sharing.h"

#include <algorithm>
#include <bit>
#include <utility>

#include "core/build/new_mesh.h"

namespace rt_meshtool {
	std::optional<uint32_t> texture_of(const s_material& material, texture_kind kind) {
		return kind == texture_kind::diffuse ? material.m_diffuse : kind == texture_kind::light_map ? material.m_light_map : material.m_normal_map;
	}

	uint32_t read_uv_sets(const s_material& material) { return material.m_second_uvs ? 3 : 1; }

	std::vector<std::vector<size_t>> sharing_groups(std::span<const s_sharing_part> parts) {
		std::vector<std::vector<size_t>> groups;
		std::vector<std::set<uint32_t>> textures;
		for (size_t i = 0; i < parts.size(); ++i) {
			std::vector<size_t> group{ i };
			std::set<uint32_t> own;
			for (const auto kind : carried_textures)
				if (const auto bundle = texture_of(*parts[i].m_material, kind))
					own.insert(*bundle);
			// one part can bring several groups together
			size_t place = groups.size();
			for (size_t k = groups.size(); k-- > 0;) {
				if (std::ranges::none_of(own, [&](uint32_t bundle) { return textures[k].contains(bundle); }))
					continue;
				group.insert(group.end(), groups[k].begin(), groups[k].end());
				own.insert(textures[k].begin(), textures[k].end());
				groups.erase(groups.begin() + static_cast<ptrdiff_t>(k));
				textures.erase(textures.begin() + static_cast<ptrdiff_t>(k));
				place = k;
			}
			std::ranges::sort(group);
			groups.insert(groups.begin() + static_cast<ptrdiff_t>(place), std::move(group));
			textures.insert(textures.begin() + static_cast<ptrdiff_t>(place), std::move(own));
		}
		return groups;
	}

	bool want_different_pictures(std::span<const s_sharing_part> parts, std::span<const size_t> group) {
		std::map<uint32_t, size_t> pictures;
		for (const size_t i : group)
			for (size_t kind = 0; kind < carried_textures.size(); ++kind)
				if (const auto bundle = texture_of(*parts[i].m_material, carried_textures[kind]))
					if (pictures.try_emplace(*bundle, parts[i].m_pictures[kind]).first->second != parts[i].m_pictures[kind])
						return true;
		return false;
	}

	std::vector<std::array<float, 2>> fixed_corners(const c_game& game, const s_prefab& prefab, std::span<const s_renderer* const> replaced, const std::set<uint32_t>& textures) {
		std::vector<std::array<float, 2>> corners;
		for (const auto& renderer : prefab.m_renderers) {
			if (std::ranges::find(replaced, &renderer) != replaced.end())
				continue;
			try {
				std::optional<s_mesh> mesh;
				for (size_t i = 0; i < renderer.m_materials.size(); ++i) {
					const auto source = prefab.bundle_of(renderer.m_materials[i]);
					if (!source)
						continue;
					const auto material = read_material(game, *source);
					if (std::ranges::none_of(carried_textures, [&](texture_kind kind) { const auto bundle = texture_of(material, kind); return bundle && textures.contains(*bundle); }))
						continue;
					if (!mesh) {
						const auto bundle = prefab.bundle_of(renderer.m_mesh);
						require_data(bundle.has_value(), "a mesh is not where the prefab says");
						const auto file = parse_serialized_file(game.load(*bundle).m_files.at(0).m_data);
						const auto* const object = file.find(renderer.m_mesh.m_id);
						require_data(object, "a mesh is not where the prefab says");
						mesh = parse_mesh(object->m_data);
					}
					if (i >= mesh->m_sub_meshes.size())
						break;
					for (const auto channel : { vertex_channel::uv0, vertex_channel::uv1 }) {
						if (channel == vertex_channel::uv1 && !material.m_second_uvs)
							continue;
						const auto uvs = read_channel<2>(*mesh, channel);
						if (uvs.empty())
							continue;
						for (const uint32_t index : sub_mesh_indices(*mesh, mesh->m_sub_meshes[i]))
							corners.push_back(uvs.at(index));
					}
				}
			} catch (const c_data_error&) {
				// it is not drawn from here either
			} catch (const std::out_of_range&) {
			}
		}
		return corners;
	}

	s_pack_source limited_size(uint32_t width, uint32_t height) {
		while ((std::max)(width, height) > largest_texture) {
			width = (std::max)(width / 2, 1u);
			height = (std::max)(height / 2, 1u);
		}
		return { width, height };
	}

	std::optional<s_texture> packed_replacement(const s_packing& packing, std::span<const s_texture* const> pictures, std::span<const s_texture* const> native,
		uint32_t shift, size_t& budget, std::stop_token cancel) {
		auto base = packed_texture(packing, pictures, shift, cancel);
		if (cancel.stop_requested())
			return std::nullopt;
		if (!base || shift || native.size() != pictures.size() || packing.m_width > largest_shared_side / 2 || packing.m_height > largest_shared_side / 2 ||
			packing.m_width * packing.m_height > largest_shared_pixels / 4)
			return base;

		// Keep the grid and every cell address. Only the pixels per cell change, not the mesh or the shifts applied to it.
		size_t bytes = 0;
		for (uint32_t w = packing.m_width * 2, h = packing.m_height * 2; w || h; w /= 2, h /= 2)
			bytes += static_cast<size_t>(bc7_size((std::max)(w, 1u), (std::max)(h, 1u)));
		if (bytes > budget)
			return base;
		std::vector<const s_texture*> full(pictures.begin(), pictures.end());
		bool improved = false;
		size_t scaled = 0;
		for (size_t i = 0; i < pictures.size(); ++i) {
			if (!pictures[i])
				continue;
			const auto size = i < packing.m_sources.size() ? packing.m_sources[i] : s_pack_source{ packing.m_width, packing.m_height };
			if (size.m_width > largest_shared_side / 2 || size.m_height > largest_shared_side / 2 || size.m_width * size.m_height > largest_shared_pixels / 4)
				return base;
			if (native[i] && native[i]->m_width == size.m_width * 2 && native[i]->m_height == size.m_height * 2 && native[i]->m_srgb == pictures[i]->m_srgb) {
				full[i] = native[i];
				improved = true;
			} else {
				scaled += size_t{ size.m_width } * size.m_height * 4;
				if (scaled > largest_shared_pixels)
					return base;
			}
		}
		if (!improved)
			return base;
		s_packing dense{ packing.m_width * 2, packing.m_height * 2, packing.m_unit * 2, packing.m_sources, packing.m_cells };
		for (auto& size : dense.m_sources) {
			size.m_width *= 2;
			size.m_height *= 2;
		}
		auto top = packed_texture(dense, full, 0, cancel);
		if (!top || !complete_levels(*base, largest_shared_side, cancel))
			return std::nullopt;
		for (auto& level : base->m_levels)
			top->m_levels.push_back(std::move(level));
		budget -= bytes;
		return top;
	}

	static std::string list_text(const std::vector<std::string>& names) {
		std::string text;
		for (size_t i = 0; i < names.size(); ++i)
			text += (i ? i + 1 == names.size() ? " and " : ", " : "") + names[i];
		return text;
	}

	std::optional<s_shared_layout> lay_out(std::span<const s_sharing_part> parts, std::span<const size_t> group, std::span<const s_drawn_mesh* const> meshes, std::vector<std::array<float, 2>> fixed,
		const std::map<uint32_t, size_t>& whole_pictures, const picture_size& size_of, std::stop_token cancel, s_problem& problem) {
		s_shared_layout result;
		result.m_fixed = !fixed.empty();
		const auto fixed_picture = [&](uint32_t bundle) {
			const auto known = whole_pictures.find(bundle);
			return known == whole_pictures.end() ? size_t{ 0 } : known->second;
		};
		const auto rounded = [&](uint32_t bundle, size_t picture) {
			const auto size = size_of(bundle, picture);
			return s_pack_source{ std::bit_ceil(size.m_width), std::bit_ceil(size.m_height) };
		};

		std::vector<std::vector<std::string>> names;
		std::vector<std::string> all_names;
		for (const size_t i : group) {
			const auto& part = parts[i];
			const auto& mesh = *meshes[part.m_mesh];
			const auto& sub_mesh = mesh.m_sub_meshes[part.m_sub_mesh];
			const uint32_t sets = read_uv_sets(*part.m_material);
			s_shared_layout::s_source source;
			bool stays = result.m_fixed;
			for (size_t kind = 0; kind < carried_textures.size(); ++kind) {
				const auto bundle = texture_of(*part.m_material, carried_textures[kind]);
				if (!bundle)
					continue;
				source.m_textures[kind] = bundle;
				source.m_pictures[kind] = part.m_pictures[kind];
				stays &= part.m_pictures[kind] == fixed_picture(*bundle);
				if (std::ranges::none_of(result.m_textures, [&](const auto& each) { return each.m_bundle == *bundle; }))
					result.m_textures.push_back({ *bundle, kind });
			}
			if (stays) {
				for (uint32_t set = 0; set < mesh.m_uv_sets; ++set)
					if (sets >> set & 1)
						for (const uint32_t index : sub_mesh.m_indices)
							fixed.push_back(mesh.m_uvs[size_t{ index } * mesh.m_uv_sets + set]);
				continue;
			}
			const auto known = std::ranges::find(result.m_sources, source);
			const auto number = static_cast<size_t>(known - result.m_sources.begin());
			if (known == result.m_sources.end()) {
				result.m_sources.push_back(source);
				names.emplace_back();
			}
			names[number].push_back(sub_mesh.m_name);
			all_names.push_back(sub_mesh.m_name);
			result.m_parts.push_back({ part.m_mesh, part.m_sub_mesh, number, sets });
		}

		// the textures of a source lie over each other: it counts with the largest size, and the smaller ones stay smaller where all sources allow it
		std::vector<s_pack_source> sizes(result.m_sources.size());
		s_pack_fixed stays{ 0, 0, std::move(fixed) };
		const auto for_textures = [&](const auto& work) { // the picture that each one has in this texture
			for (auto& texture : result.m_textures) {
				for (size_t i = 0; i < sizes.size(); ++i)
					for (size_t kind = 0; kind < carried_textures.size(); ++kind)
						if (result.m_sources[i].m_textures[kind] == texture.m_bundle)
							work(texture, sizes[i].m_width, sizes[i].m_height, rounded(texture.m_bundle, result.m_sources[i].m_pictures[kind]));
				if (result.m_fixed)
					work(texture, stays.m_width, stays.m_height, rounded(texture.m_bundle, fixed_picture(texture.m_bundle)));
			}
		};
		for_textures([](auto&, uint32_t& width, uint32_t& height, const s_pack_source& size) {
			width = (std::max)(width, size.m_width);
			height = (std::max)(height, size.m_height);
		});
		constexpr uint32_t most_shift = 2;
		for (auto& texture : result.m_textures)
			texture.m_shift = most_shift;
		uint32_t unit = 4;
		for_textures([](auto& texture, uint32_t width, uint32_t height, const s_pack_source& size) {
			texture.m_shift = (std::min)({ texture.m_shift, static_cast<uint32_t>(std::bit_width(width / size.m_width)) - 1, static_cast<uint32_t>(std::bit_width(height / size.m_height)) - 1 });
		});
		for (const auto& texture : result.m_textures)
			unit = (std::max)(unit, 4u << texture.m_shift);
		for_textures([&](auto&, uint32_t& width, uint32_t& height, const s_pack_source&) {
			width = (std::max)(width, unit);
			height = (std::max)(height, unit);
		});

		pack_failure failed{};
		size_t refused = 0;
		auto packing = pack(meshes, result.m_parts, sizes, result.m_fixed ? &stays : nullptr, unit, cancel, failed, refused);
		if (!packing) {
			if (cancel.stop_requested())
				return std::nullopt;
			problem = { problem_kind::not_supported, {}, 0, failed == pack_failure::repeats ?
				"the picture of " + list_text(names[refused]) + " repeats more often than one texture can hold, and the game has one texture for " + list_text(all_names) :
				failed == pack_failure::too_many_pieces ?
				"the pictures of " + list_text(all_names) + " are cut into too many small pieces to put them into the one texture that the game has for them" :
				!result.m_fixed ?
				"the pictures of " + list_text(all_names) + " do not fit into the one texture that the game has for them, not even when they are scaled down" :
				"the game draws other parts with the same texture, and they leave no room for " + list_text(all_names) };
			return std::nullopt;
		}
		std::vector<std::string> scaled;
		for (size_t i = 0; i < sizes.size(); ++i)
			if (packing->m_sources[i] != sizes[i])
				scaled.insert(scaled.end(), names[i].begin(), names[i].end());
		if (!scaled.empty())
			result.m_notes.push_back({ problem_kind::not_supported, {}, 0, "the pictures of " + list_text(scaled) + " are scaled down to fit into the one texture that the game has for " + list_text(all_names), false });
		result.m_packing = std::move(*packing);
		return result;
	}
}
