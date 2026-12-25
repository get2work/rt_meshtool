// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/convert.h"

#include <algorithm>
#include <map>

#include "core/build/figure.h"
#include "core/build/guard.h"
#include "core/build/model_search.h"
#include "core/build/new_mesh.h"
#include "core/build/new_texture.h"
#include "core/image/texture.h"
#include "core/mod/mod.h"
#include "core/mod/recognise.h"

namespace fs = std::filesystem;

namespace rt_meshtool {
	namespace {
		constexpr uint32_t picture_side = 512; // of the textures on the figure, as on the card
		constexpr uint32_t smallest = 16, largest = 1024;

		// a mesh of the game that the mod replaces
		struct s_replaced {
			std::string m_name; // of the mod's mesh
			const s_renderer* m_renderer = nullptr;
			std::vector<uint32_t> m_first_indices;
			std::vector<s_material> m_materials;
		};

		class c_source final : public c_preview_source {
		public:
			c_source(fs::path mod, fs::path game) : m_mod(std::move(mod)), m_game_folder(std::move(game)) {}

			s_preview draw(std::span<const uint32_t> options, uint32_t size, std::stop_token cancel) override {
				return draw(options, size, 0.f, 0.f, cancel);
			}

			s_preview draw(std::span<const uint32_t> options, uint32_t size, float yaw, float pitch, std::stop_token cancel) override {
				s_preview result;
				try {
					if (auto failure = guarded([&] { draw_into(options, std::clamp(size, smallest, largest), yaw, pitch, cancel, result); })) {
						result = {};
						result.m_problems.push_back(std::move(*failure));
					}
				} catch (const s_cancelled&) {
					result = {};
				}
				if (cancel.stop_requested())
					result = {};
				explain(result.m_problems);
				return result;
			}

		private:
			void open(const s_mod& mod, std::stop_token cancel) {
				std::vector<s_replaced_mesh> wanted;
				for (const auto& mesh : mod.m_meshes) {
					s_replaced_mesh each{ mesh.m_name, mesh.m_hashes, {} };
					for (const auto& part : mesh.m_parts)
						if (std::ranges::find(each.m_first_indices, part.m_first_index) == each.m_first_indices.end())
							each.m_first_indices.push_back(part.m_first_index);
					std::ranges::sort(each.m_first_indices);
					wanted.push_back(std::move(each));
				}
				c_model_search search(*m_game);
				s_problem problem;
				const auto found = recognise(wanted, search, cancel, problem);
				if (cancel.stop_requested())
					throw s_cancelled{};
				if (!found)
					throw s_refused{ problem };
				m_warnings = found->m_warnings;
				m_prefab = read_prefab(*m_game, static_cast<uint32_t>(found->m_model.m_prefab));

				std::map<uint32_t, s_serialized_file> files;
				for (size_t i = 0; i < wanted.size(); ++i) {
					if (found->m_meshes[i] == left_out)
						continue;
					s_replaced replaced{ wanted[i].m_name, m_prefab.find(found->m_model.m_meshes[found->m_meshes[i]].m_name) };
					const auto bundle = replaced.m_renderer ? m_prefab.bundle_of(replaced.m_renderer->m_mesh) : std::nullopt;
					require_data(bundle.has_value(), "the mesh is not where the prefab says");
					if (!files.contains(*bundle))
						files.emplace(*bundle, parse_serialized_file(m_game->load(*bundle).m_files.at(0).m_data));
					const auto* const object = files.at(*bundle).find(replaced.m_renderer->m_mesh.m_id);
					require_data(object, "a mesh is not where the prefab says");
					const auto own = parse_mesh(object->m_data);
					if (!own.m_shape_vertices.empty()) {
						m_warnings.push_back({ problem_kind::not_supported, wanted[i].m_name, 0, "the new " + replaced.m_renderer->m_name + " is left out, the game's has expressions that the mod does not bring", false });
						continue;
					}
					replaced.m_first_indices = first_indices(own);
					for (const auto& material : replaced.m_renderer->m_materials) {
						const auto source = m_prefab.bundle_of(material);
						require_data(source.has_value(), "a material is not where the prefab says");
						replaced.m_materials.push_back(read_material(*m_game, *source));
					}
					m_replaced.push_back(std::move(replaced));
				}
				if (m_replaced.empty())
					throw s_refused{ m_warnings.back() };

				// the face's texture holds the brows and the eyes too, a new one shows on all of them
				const auto* const face = m_prefab.find("Face");
				const auto material = face && !face->m_materials.empty() ? m_prefab.bundle_of(face->m_materials[0]) : std::nullopt;
				m_face_bundle = material ? read_material(*m_game, *material).m_diffuse.value_or(0) : 0;
				m_opened = true;
			}

			const s_image* mod_picture(const fs::path& file) {
				auto known = m_mod_pictures.find(file);
				if (known == m_mod_pictures.end()) {
					s_problem ignored;
					const auto bytes = read_mod_file(m_mod, file, ignored);
					auto picture = bytes ? read_dds_picture(*bytes, true, picture_side) : std::nullopt;
					known = m_mod_pictures.emplace(file, picture ? std::move(*picture) : s_image{}).first;
				}
				return &known->second;
			}

			const s_image* game_picture(uint32_t bundle) {
				auto known = m_game_pictures.find(bundle);
				if (known == m_game_pictures.end()) {
					s_image picture;
					try {
						const auto texture = load_texture(*m_game, bundle);
						auto width = static_cast<uint32_t>(texture.m_object.m_width), height = static_cast<uint32_t>(texture.m_object.m_height);
						uint32_t level = 0;
						while (level + 1 < static_cast<uint32_t>(texture.m_object.m_levels) && (std::max)(width, height) > picture_side) {
							width = (std::max)(width / 2, 1u);
							height = (std::max)(height / 2, 1u);
							++level;
						}
						picture = decode_bc7(texture.level(level), width, height);
					} catch (const c_data_error&) {
						// grey
					}
					known = m_game_pictures.emplace(bundle, std::move(picture)).first;
				}
				return &known->second;
			}

			const s_figure_shape* game_shape_of(const s_renderer& renderer) {
				auto known = m_game_shapes.find(&renderer);
				if (known == m_game_shapes.end())
					known = m_game_shapes.emplace(&renderer, game_shape(*m_game, m_prefab, renderer)).first;
				return known->second ? &*known->second : nullptr;
			}

			void draw_into(std::span<const uint32_t> options, uint32_t size, float yaw, float pitch, std::stop_token cancel, s_preview& result) {
				s_problem problem;
				auto mod = read_mod(m_mod, options, cancel, problem, &m_cache);
				if (cancel.stop_requested())
					throw s_cancelled{};
				if (!mod)
					throw s_refused{ problem };
				if (!m_game)
					m_game = std::make_unique<c_game>(m_game_folder);
				if (!m_opened)
					open(*mod, cancel);

				// the assembled figure is kept for the next angle: a turn is then only the raster
				const std::vector<uint32_t> chosen(options.begin(), options.end());
				if (!m_assembled || m_assembled->m_options != chosen) {
					std::vector<s_figure_shape> own;
					own.reserve(m_replaced.size());
					std::vector<const s_figure_shape*> shapes;
					const auto picture_of = [&](uint32_t bundle) {
						return bundle && bundle == m_face_bundle && !mod->m_face_diffuse.empty() ? mod_picture(mod->m_face_diffuse) : game_picture(bundle);
					};
					for (const auto& renderer : m_prefab.m_renderers) {
						const auto replaced = std::ranges::find(m_replaced, &renderer, &s_replaced::m_renderer);
						if (replaced == m_replaced.end()) {
							if (!renderer.m_shown)
								continue;
							if (const auto* const shape = game_shape_of(renderer)) {
								for (auto& piece : m_game_shapes.at(&renderer)->m_pieces)
									piece.m_picture = picture_of(piece.m_bundle);
								shapes.push_back(shape);
							}
							continue;
						}
						const auto mesh = std::ranges::find(mod->m_meshes, replaced->m_name, &s_mod_mesh::m_name);
						if (mesh == mod->m_meshes.end())
							continue;
						const auto drawn = drawn_mesh(*mesh, replaced->m_first_indices, problem);
						if (!drawn)
							throw s_refused{ problem };
						auto& shape = own.emplace_back(mod_shape(*drawn, replaced->m_materials));
						size_t piece = 0;
						for (const auto& sub_mesh : drawn->m_sub_meshes) {
							if (sub_mesh.m_indices.empty())
								continue;
							const auto& file = sub_mesh.m_textures[static_cast<size_t>(texture_kind::diffuse)];
							auto& each = shape.m_pieces[piece++];
							each.m_picture = file.empty() ? picture_of(each.m_bundle) : mod_picture(file);
						}
						shapes.push_back(&shape);
					}
					m_assembled = { chosen, std::move(own), std::move(shapes), mod->m_warnings };
				}
				if (cancel.stop_requested())
					throw s_cancelled{};
				const auto image = draw_shapes(m_assembled->m_shapes, size, yaw, pitch);
				result.m_width = image.m_width;
				result.m_height = image.m_height;
				result.m_rgba.resize(image.m_pixels.size() * 4);
				std::memcpy(result.m_rgba.data(), image.m_pixels.data(), result.m_rgba.size());
				result.m_problems = m_warnings;
				result.m_problems.insert(result.m_problems.end(), m_assembled->m_warnings.begin(), m_assembled->m_warnings.end());
			}

			const fs::path m_mod, m_game_folder;
			s_mod_cache m_cache;
			std::unique_ptr<c_game> m_game;
			bool m_opened = false;
			s_prefab m_prefab;
			std::vector<s_replaced> m_replaced;
			std::vector<s_problem> m_warnings;
			uint32_t m_face_bundle = 0;
			std::map<fs::path, s_image> m_mod_pictures;
			std::map<uint32_t, s_image> m_game_pictures;
			std::map<const s_renderer*, std::optional<s_figure_shape>> m_game_shapes;

			// the figure of the options last drawn, so that another angle is only the raster
			struct s_assembled {
				std::vector<uint32_t> m_options;
				std::vector<s_figure_shape> m_own;
				std::vector<const s_figure_shape*> m_shapes; // into m_own and m_game_shapes
				std::vector<s_problem> m_warnings;
			};
			std::optional<s_assembled> m_assembled;
		};
	}

	std::unique_ptr<c_preview_source> open_preview(const fs::path& mod, const fs::path& game) {
		return std::make_unique<c_source>(mod, game);
	}

	s_preview preview(const s_preview_request& request, std::stop_token cancel) {
		return open_preview(request.m_mod, request.m_game)->draw(request.m_options, request.m_size, request.m_yaw, request.m_pitch, cancel);
	}
}
