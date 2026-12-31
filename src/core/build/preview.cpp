// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/convert.h"

#include <algorithm>
#include <map>
#include <set>
#include <tuple>

#include "core/build/attachments.h"
#include "core/build/figure.h"
#include "core/build/guard.h"
#include "core/build/model_search.h"
#include "core/build/new_mesh.h"
#include "core/build/new_texture.h"
#include "core/build/sharing.h"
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
			std::optional<s_mesh> m_own; // the game's, only where the mod draws with its triangles
		};

		// renderer pointers in the replacements and attachments belong to this prefab
		struct s_preview_model {
			s_prefab m_prefab;
			std::vector<s_replaced> m_replaced;
			std::vector<s_attachment_binding> m_attachments;
			std::vector<s_problem> m_warnings;
			uint32_t m_face_bundle = 0;

			s_preview_model(const s_preview_model&) = delete;
			s_preview_model& operator=(const s_preview_model&) = delete;

			s_preview_model(const c_game& game, const s_mod& mod, std::stop_token cancel) {
				std::vector<s_replaced_mesh> wanted;
				for (const auto& mesh : mod.m_meshes) {
					s_replaced_mesh each{ mesh.m_name, mesh.m_hashes, {} };
					for (const auto& part : mesh.m_parts)
						if (std::ranges::find(each.m_first_indices, part.m_first_index) == each.m_first_indices.end())
							each.m_first_indices.push_back(part.m_first_index);
					std::ranges::sort(each.m_first_indices);
					wanted.push_back(std::move(each));
				}
				c_model_search search(game);
				s_problem problem;
				const auto found = recognise(wanted, search, cancel, problem);
				if (cancel.stop_requested())
					throw s_cancelled{};
				if (!found)
					throw s_refused{ problem };
				m_warnings = found->m_warnings;
				m_prefab = read_prefab(game, static_cast<uint32_t>(found->m_model.m_prefab));

				std::map<uint32_t, s_serialized_file> files;
				for (size_t i = 0; i < wanted.size(); ++i) {
					if (found->m_meshes[i] == left_out)
						continue;
					s_replaced replaced{ wanted[i].m_name, m_prefab.find(found->m_model.m_meshes[found->m_meshes[i]].m_name) };
					const auto bundle = replaced.m_renderer ? m_prefab.bundle_of(replaced.m_renderer->m_mesh) : std::nullopt;
					require_data(bundle.has_value(), "the mesh is not where the prefab says");
					if (!files.contains(*bundle))
						files.emplace(*bundle, parse_serialized_file(game.load(*bundle).m_files.at(0).m_data));
					const auto* const object = files.at(*bundle).find(replaced.m_renderer->m_mesh.m_id);
					require_data(object, "a mesh is not where the prefab says");
					auto own = parse_mesh(object->m_data);
					if (!own.m_shape_vertices.empty()) {
						m_warnings.push_back({ problem_kind::not_supported, wanted[i].m_name, 0, "the new " + replaced.m_renderer->m_name + " is left out, the game's has expressions that the mod does not bring", false });
						continue;
					}
					replaced.m_first_indices = first_indices(own);
					if (mod.m_meshes[i].needs_game_triangles())
						replaced.m_own = std::move(own);
					for (const auto& material : replaced.m_renderer->m_materials) {
						const auto source = m_prefab.bundle_of(material);
						require_data(source.has_value(), "a material is not where the prefab says");
						replaced.m_materials.push_back(read_material(game, *source));
					}
					m_replaced.push_back(std::move(replaced));
				}
				if (m_replaced.empty())
					throw s_refused{ m_warnings.back() };

				// the face's texture holds the brows and the eyes too, a new one shows on all of them
				const auto* const face = m_prefab.find("Face");
				const auto material = face && !face->m_materials.empty() ? m_prefab.bundle_of(face->m_materials[0]) : std::nullopt;
				m_face_bundle = material ? read_material(game, *material).m_diffuse.value_or(0) : 0;
				m_attachments = bind_attachments(game, m_prefab, mod, m_warnings);
			}
		};

		class c_source final : public c_preview_source {
		public:
			c_source(fs::path mod, fs::path game) : m_mod(std::move(mod)), m_game_folder(std::move(game)) {}
			c_source(const c_source&) = delete;
			c_source& operator=(const c_source&) = delete;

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

			std::unique_ptr<c_preview_source> fork_preview() const override {
				if (!m_model)
					return {};
				auto source = std::make_unique<c_source>(m_mod, m_game_folder);
				source->m_game = m_game;
				source->m_model = m_model;
				source->m_mod_pictures = m_mod_pictures;
				source->m_game_pictures = m_game_pictures;
				source->m_mod_sizes = m_mod_sizes;
				source->m_game_sizes = m_game_sizes;
				source->m_same_files = m_same_files;
				source->m_same_as_game = m_same_as_game;
				return source;
			}

		private:
			const s_image* mod_picture(const fs::path& file) {
				auto known = m_mod_pictures.find(file);
				if (known == m_mod_pictures.end()) {
					s_problem ignored;
					const auto bytes = read_mod_file(m_mod, file, ignored);
					auto picture = bytes ? read_dds_picture(*bytes, true, picture_side) : std::nullopt;
					known = m_mod_pictures.emplace(file, std::make_shared<const s_image>(picture ? std::move(*picture) : s_image{})).first;
				}
				return known->second.get();
			}

			// what the converter would do with the parts that share a texture in the game. m_pictures of a part counts in files
			std::vector<s_problem> share(std::span<s_sharing_part> parts, std::span<const s_drawn_mesh* const> meshes, const std::vector<fs::path>& files, size_t face, std::stop_token cancel) {
				std::vector<s_problem> notes;
				m_agreed.clear();
				std::map<uint32_t, size_t> whole;
				if (m_model->m_face_bundle && face)
					whole.emplace(m_model->m_face_bundle, face);
				const auto add_face = [&](std::span<s_sharing_part> to, const std::vector<size_t>& group) {
					for (const size_t i : group)
						if (const auto& diffuse = to[i].m_material->m_diffuse; diffuse && whole.contains(*diffuse) && !to[i].m_pictures[0])
							to[i].m_pictures[0] = whole.at(*diffuse);
				};
				for (const auto& group : sharing_groups(parts)) {
					std::vector<s_sharing_part> by_name(parts.begin(), parts.end());
					add_face(by_name, group);
					if (want_different_pictures(by_name, group)) // the pictures are read only if it matters
						number_by_content(parts, group, files);
					add_face(parts, group);
					if (!want_different_pictures(parts, group)) {
						for (const size_t i : group)
							if (parts[i].m_material->m_diffuse && parts[i].m_pictures[0])
								m_agreed[*parts[i].m_material->m_diffuse] = mod_picture(files[parts[i].m_pictures[0] - 1]);
						continue;
					}
					std::set<uint32_t> textures;
					for (const size_t i : group)
						for (const auto kind : carried_textures)
							if (const auto bundle = texture_of(*parts[i].m_material, kind))
								textures.insert(*bundle);
					const auto& replacements = m_model->m_replaced;
					std::vector<const s_renderer*> replaced;
					for (size_t i = 0; i < replacements.size(); ++i)
						if (meshes[i])
							replaced.push_back(replacements[i].m_renderer);
					const auto size_of = [&](uint32_t bundle, size_t picture) { 
						const auto size = picture ? mod_picture_size(files[picture - 1]) : game_picture_size(bundle);
						return s_pack_source{ (std::max)(size.m_width, 1u), (std::max)(size.m_height, 1u) };
					};
					s_problem problem;
					const auto layout = lay_out(parts, group, meshes, fixed_corners(*m_game, m_model->m_prefab, replaced, textures), whole, size_of, cancel, problem);
					if (cancel.stop_requested())
						throw s_cancelled{};
					if (!layout)
						throw s_refused{ problem };
					notes.insert(notes.end(), layout->m_notes.begin(), layout->m_notes.end());
				}
				return notes;
			}

			// the converter's numbers: 0 for a copy of the game's picture, and one for files with the same content
			void number_by_content(std::span<s_sharing_part> parts, const std::vector<size_t>& group, const std::vector<fs::path>& files) {
				for (size_t kind = 0; kind < carried_textures.size(); ++kind) {
					const auto is_alike = [&](size_t a, size_t b) {
						return std::ranges::all_of(carried_textures, [&](texture_kind each) { return texture_of(*parts[a].m_material, each) == texture_of(*parts[b].m_material, each); });
					};
					std::vector<size_t> numbers;
					for (const size_t i : group) {
						size_t number = parts[i].m_pictures[kind];
						// one that cannot be read is left out for all parts with the same textures
						if (carried_textures[kind] == texture_kind::normal_map && std::ranges::any_of(group, [&](size_t other) { return is_alike(i, other) && parts[other].m_pictures[kind] && !mod_picture_size(files[parts[other].m_pictures[kind] - 1]).m_width; }))
							number = 0;
						if (number && is_same_as_game(files[number - 1], *texture_of(*parts[i].m_material, carried_textures[kind])))
							number = 0;
						for (size_t first = 1; first < number; ++first)
							if (is_same_file(files[first - 1], files[number - 1], !kind))
								number = first;
						numbers.push_back(number);
					}
					for (size_t i = 0; i < group.size(); ++i)
						parts[group[i]].m_pictures[kind] = numbers[i];
				}
			}

			bool is_same_file(const fs::path& a, const fs::path& b, bool srgb) {
				const auto [known, added] = m_same_files.try_emplace({ a, b, srgb });
				if (added && mod_picture_size(a) == mod_picture_size(b)) {
					s_problem ignored;
					const auto first = read_mod_file(m_mod, a, ignored), second = read_mod_file(m_mod, b, ignored);
					known->second = first && second && is_same_texture(*first, *second, srgb);
				}
				return known->second;
			}

			bool is_same_as_game(const fs::path& file, uint32_t bundle) {
				const auto [known, added] = m_same_as_game.try_emplace({ file, bundle });
				if (added && mod_picture_size(file) == game_picture_size(bundle)) {
					const auto game = load_texture(*m_game, bundle);
					const auto blocks = game.level(0);
					const auto original = write_dds({ static_cast<uint32_t>(game.m_object.m_width), static_cast<uint32_t>(game.m_object.m_height), game.srgb(), { { blocks.begin(), blocks.end() } } });
					s_problem ignored;
					const auto bytes = read_mod_file(m_mod, file, ignored);
					known->second = bytes && is_same_texture(*bytes, original, game.srgb(), true);
				}
				return known->second;
			}

			// 0 x 0: it cannot be read
			s_pack_source mod_picture_size(const fs::path& file) {
				const auto [known, added] = m_mod_sizes.try_emplace(file);
				if (added) {
					s_problem ignored;
					const auto bytes = read_mod_file(m_mod, file, ignored);
					if (const auto texture = bytes ? read_dds(*bytes, {}, true, ignored, true, {}, largest_texture) : std::nullopt)
						known->second = limited_size(texture->m_width, texture->m_height);
				}
				return known->second;
			}

			s_pack_source game_picture_size(uint32_t bundle) {
				const auto [known, added] = m_game_sizes.try_emplace(bundle);
				if (added) {
					const auto texture = load_texture(*m_game, bundle).m_object;
					known->second = { static_cast<uint32_t>(texture.m_width), static_cast<uint32_t>(texture.m_height) };
				}
				return known->second;
			}

			static size_t picture_number(const fs::path& file, std::vector<fs::path>& files) {
				if (file.empty())
					return 0;
				const auto number = static_cast<size_t>(std::ranges::find(files, file) - files.begin()) + 1;
				if (number > files.size())
					files.push_back(file);
				return number;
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
					known = m_game_pictures.emplace(bundle, std::make_shared<const s_image>(std::move(picture))).first;
				}
				return known->second.get();
			}

			s_figure_shape* game_shape_of(const s_renderer& renderer, const s_mod& mod) {
				uint32_t hidden = 0;
				for (const auto& binding : m_model->m_attachments)
					if (binding.m_renderer == &renderer)
						hidden |= hidden_slots(binding, mod);
				const auto key = std::pair{ &renderer, hidden };
				auto known = m_game_shapes.find(key);
				if (known == m_game_shapes.end())
					known = m_game_shapes.emplace(key, game_shape(*m_game, m_model->m_prefab, renderer, hidden)).first;
				return known->second ? &*known->second : nullptr;
			}

			void draw_into(std::span<const uint32_t> options, uint32_t size, float yaw, float pitch, std::stop_token cancel, s_preview& result) {
				// the assembled figure is kept for the next angle: a turn is then only the raster
				if (!m_assembled || !std::ranges::equal(m_assembled->m_options, options)) {
					s_problem problem;
					auto mod = read_mod(m_mod, options, cancel, problem, &m_cache);
					if (cancel.stop_requested())
						throw s_cancelled{};
					if (!mod)
						throw s_refused{ problem };
					if (!m_game)
						m_game = std::make_shared<const c_game>(m_game_folder);
					if (!m_model)
						m_model = std::make_shared<const s_preview_model>(*m_game, *mod, cancel);

					const auto& replacements = m_model->m_replaced;
					std::vector<s_figure_shape> own;
					own.reserve(replacements.size());
					std::vector<const s_figure_shape*> shapes;
					const auto picture_of = [&](uint32_t bundle) {
						if (const auto agreed = m_agreed.find(bundle); agreed != m_agreed.end())
							return agreed->second;
						return bundle && bundle == m_model->m_face_bundle && !mod->m_face_diffuse.empty() ? mod_picture(mod->m_face_diffuse) : game_picture(bundle);
					};

					std::vector<std::optional<s_drawn_mesh>> drawn_meshes(replacements.size());
					std::vector<const s_drawn_mesh*> meshes(replacements.size());
					std::vector<std::vector<s_material>> expanded(replacements.size());
					std::vector<s_sharing_part> parts;
					std::vector<fs::path> files;
					for (size_t index = 0; index < replacements.size(); ++index) {
						const auto& replaced = replacements[index];
						const auto mesh = std::ranges::find(mod->m_meshes, replaced.m_name, &s_mod_mesh::m_name);
						if (mesh == mod->m_meshes.end())
							continue;
						if (mesh->needs_game_triangles() && !(replaced.m_own && take_game_triangles(*replaced.m_own, *mesh))) {
							if (mesh->m_keep_unmatched)
								throw s_refused{ { problem_kind::not_supported, mesh->m_name, 0, "the mod's mesh does not fit the parts it keeps from the game" } };
							mod->m_warnings.push_back({ problem_kind::not_supported, mesh->m_name, 0, mesh->m_name + " stays the game's, the mod has new vertices for it but no triangles, and those of the game do not fit", false });
							continue;
						}
						if (auto note = material_slots_note(mesh->m_name, replaced.m_renderer->m_name, replaced.m_materials.size(), replaced.m_first_indices.size()))
							mod->m_warnings.push_back(std::move(*note));
						std::vector<uint32_t> slots;
						auto& drawn = drawn_meshes[index];
						drawn = drawn_parts(*mesh, replaced.m_first_indices, slots, problem);
						if (!drawn)
							throw s_refused{ problem };
						clamp_material_slots(slots, replaced.m_materials.size());
						meshes[index] = &*drawn;
						if (drawn->m_empty)
							mod->m_warnings.push_back(hidden_mesh_note(mesh->m_name));
						require_data(slots.size() == drawn->m_sub_meshes.size(), "a drawn part has no material slot");
						expanded[index].reserve(slots.size());
						for (uint32_t i = 0; i < slots.size(); ++i) {
							require_data(slots[i] < replaced.m_materials.size(), "a drawn part has no material");
							const auto& material = replaced.m_materials[slots[i]];
							expanded[index].push_back(material);
							if (drawn->m_sub_meshes[i].m_indices.empty())
								continue;
							s_sharing_part part{ index, i, &material };
							for (size_t kind = 0; kind < carried_textures.size(); ++kind)
								if (texture_of(*part.m_material, carried_textures[kind]))
									part.m_pictures[kind] = picture_number(drawn->m_sub_meshes[i].m_textures[static_cast<size_t>(carried_textures[kind])], files);
							parts.push_back(part);
						}
					}
					if (all_hidden(meshes))
						throw s_refused{ { problem_kind::not_supported, {}, 0, "with these options it draws nothing" } };
					const size_t face = picture_number(mod->m_face_diffuse, files);
					// check that the pictures fit, but draw from their files with the original coordinates
					auto notes = share(parts, meshes, files, face, cancel);
					m_assembled.reset(); // the cached shapes may now get different pictures
					for (const auto& renderer : m_model->m_prefab.m_renderers) {
						const auto replaced = std::ranges::find(replacements, &renderer, &s_replaced::m_renderer);
						const size_t index = static_cast<size_t>(replaced - replacements.begin());
						if (replaced == replacements.end() || !meshes[index]) {
							if (!renderer.m_shown)
								continue;
							if (auto* const shape = game_shape_of(renderer, *mod)) {
								for (auto& piece : shape->m_pieces)
									piece.m_picture = picture_of(piece.m_bundle);
								shapes.push_back(shape);
							}
							continue;
						}
						const auto* const drawn = meshes[index];
						auto& shape = own.emplace_back(mod_shape(*drawn, expanded[index]));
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
					notes.insert(notes.begin(), mod->m_warnings.begin(), mod->m_warnings.end());
					m_assembled = { { options.begin(), options.end() }, std::move(own), std::move(shapes), std::move(notes) };
				}
				if (cancel.stop_requested())
					throw s_cancelled{};
				const auto image = draw_shapes(m_assembled->m_shapes, size, yaw, pitch);
				result.m_width = image.m_width;
				result.m_height = image.m_height;
				result.m_rgba.resize(image.m_pixels.size() * 4);
				std::memcpy(result.m_rgba.data(), image.m_pixels.data(), result.m_rgba.size());
				result.m_problems = m_model->m_warnings;
				result.m_problems.insert(result.m_problems.end(), m_assembled->m_warnings.begin(), m_assembled->m_warnings.end());
			}

			const fs::path m_mod, m_game_folder;
			s_mod_cache m_cache;
			std::shared_ptr<const c_game> m_game;
			std::shared_ptr<const s_preview_model> m_model;
			std::map<fs::path, std::shared_ptr<const s_image>> m_mod_pictures;
			std::map<uint32_t, std::shared_ptr<const s_image>> m_game_pictures;
			std::map<fs::path, s_pack_source> m_mod_sizes;
			std::map<uint32_t, s_pack_source> m_game_sizes;
			std::map<std::tuple<fs::path, fs::path, bool>, bool> m_same_files;
			std::map<std::pair<fs::path, uint32_t>, bool> m_same_as_game;
			std::map<uint32_t, const s_image*> m_agreed; // textures of the game that all parts replace by the same picture, so what the mod leaves alone shows it too
			std::map<std::pair<const s_renderer*, uint32_t>, std::optional<s_figure_shape>> m_game_shapes;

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
