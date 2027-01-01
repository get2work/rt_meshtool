// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/convert.h"

#include <algorithm>
#include <bit>
#include <map>
#include <memory>
#include <new>
#include <system_error>
#include <utility>

#include "core/build/attachments.h"
#include "core/build/figure.h"
#include "core/build/guard.h"
#include "core/build/model_search.h"
#include "core/build/new_mesh.h"
#include "core/build/new_texture.h"
#include "core/build/output.h"
#include "core/build/prefab.h"
#include "core/build/saved_preview.h"
#include "core/build/sharing.h"
#include "core/game/hash.h"
#include "core/game/smoothing.h"
#include "core/image/atlas.h"
#include "core/image/card.h"
#include "core/image/texture.h"
#include "core/manifest.h"
#include "core/mod/mod.h"
#include "core/mod/recognise.h"
#include "core/version.h"

namespace rt_meshtool {
	static constexpr uint32_t card_texture = 512;

	namespace {
		struct s_level {
			int64_t m_id = 0;
			s_mesh m_mesh;
		};

		// one mesh of the mod and what it replaces
		struct s_target {
			const s_renderer* m_renderer = nullptr;
			uint32_t m_bundle = 0;
			std::vector<s_level> m_levels; // the mesh itself, then those for a larger distance
			std::vector<s_material> m_materials; // one for each original sub-mesh
			std::vector<uint32_t> m_slots; // original material of each piece until the textures are packed
			s_drawn_mesh m_drawn;
		};

		struct s_new_texture {
			uint32_t m_bundle = 0;
			s_game_texture m_original;
			s_texture m_texture;
			uint32_t m_largest_side = largest_texture;
			size_t m_native = 0; // index in m_pictures, one-based
			std::shared_ptr<const s_bc_chain> m_detail;
			bool m_detailed_atlas = false;
		};

		struct s_native_picture {
			std::filesystem::path m_file;
			size_t m_bytes = 0;
			size_t m_uses = 0;
		};

		class c_conversion {
		public:
			c_conversion(const s_convert_request& request, const progress_callback& progress, std::stop_token cancel)
				: m_request(request), m_progress(progress), m_cancel(std::move(cancel)) {}

			std::vector<s_problem> run(); // returns the warnings

		private:
			void report(convert_stage stage, float fraction);
			void find_targets();
			void collect_textures();
			void read_pictures(const std::vector<size_t>& group);
			void read_face();
			void share(const std::vector<size_t>& group);
			bool share_below(const std::vector<size_t>& group);
			void add_texture(uint32_t bundle, s_texture texture, uint32_t largest_side = largest_texture, bool detailed_atlas = false);
			size_t picture_number(const std::filesystem::path& file, bool srgb);
			s_texture read_texture(const std::filesystem::path& file, byte_view content, bool srgb, size_t budget, size_t& retained, std::span<const s_texture> pictures = {});
			const s_texture& packing_picture(size_t number);
			void add_direct(uint32_t bundle, size_t number);
			s_texture limited_texture(uint32_t bundle, size_t picture);
			s_drawn_sub_mesh& sub_mesh_of(const s_sharing_part& part) { return m_targets[part.m_mesh].m_drawn.m_sub_meshes[part.m_sub_mesh]; }
			void same_square(s_part_textures& textures);
			void pack(uint32_t bundle, const char* role, const s_container& original, std::span<const s_bundle_file> files);
			void write_meshes();
			void write_variants();
			void write_textures();
			void write_smoothing();
			byte_buffer make_card();
			s_image picture_of(uint32_t bundle);
			void save(byte_view card);

			const s_convert_request& m_request;
			const progress_callback& m_progress;
			const std::stop_token m_cancel;

			std::unique_ptr<c_game> m_game;
			s_mod m_mod;
			s_game_model m_model;
			s_prefab m_prefab;
			std::vector<s_target> m_targets;
			std::vector<std::pair<s_attachment_binding, uint32_t>> m_attachments; // only those with hidden slots
			std::vector<s_sharing_part> m_parts;       // all that are drawn
			std::vector<picture_numbers> m_brought;    // for each part: as m_pictures, but copies of the game's have their number
			std::vector<s_texture> m_pictures;         // number 1 is the first
			std::map<std::pair<std::filesystem::path, bool>, size_t> m_picture_numbers;
			std::map<uint32_t, size_t> m_whole_pictures; // of textures that the mod replaces wherever they are used
			// A picture can feed several bundles, so limit both the source cache and the output.
			size_t m_source_budget = 96 << 20, m_output_budget = 96 << 20;
			std::map<size_t, s_native_picture> m_native;
			std::map<size_t, s_texture> m_normalized;
			std::vector<s_new_texture> m_textures;
			std::map<uint32_t, std::vector<int64_t>> m_replaced; // the changed meshes of each bundle
			std::vector<uint32_t> m_variant_prefabs; // the element forms' prefabs, for the manifest hashes
			std::vector<s_manifest_bundle> m_bundles;
			c_writer m_block;
			byte_buffer m_preview;
		};
	}

	static s_replaced_mesh description_of(const s_mod_mesh& mesh) {
		s_replaced_mesh result{ mesh.m_name, mesh.m_hashes, {} };
		for (const auto& part : mesh.m_parts)
			result.m_first_indices.push_back(part.m_first_index);
		std::sort(result.m_first_indices.begin(), result.m_first_indices.end());
		result.m_first_indices.erase(std::unique(result.m_first_indices.begin(), result.m_first_indices.end()), result.m_first_indices.end());
		return result;
	}

	static s_problem not_supported(const std::string& subject, const std::string& detail, bool blocks = true) {
		return { problem_kind::not_supported, subject, 0, detail, blocks };
	}

	static const std::filesystem::path& file_of(const s_drawn_sub_mesh& sub_mesh, texture_kind kind) { return sub_mesh.m_textures[static_cast<size_t>(kind)]; }

	void c_conversion::report(convert_stage stage, float fraction) {
		if (m_cancel.stop_requested())
			throw s_cancelled{};
		if (m_progress)
			m_progress({ stage, fraction });
	}

	std::vector<s_problem> c_conversion::run() {
		report(convert_stage::reading_game, 0.f);
		m_game = std::make_unique<c_game>(m_request.m_game);
		if (!m_game->version().empty() && m_game->version() != m_request.m_game_version)
			throw s_refused{ { problem_kind::game_unreadable, {}, 0, "the game was updated meanwhile" } };
		report(convert_stage::reading_game, 0.05f);

		s_problem problem;
		auto mod = read_mod(m_request.m_mod, m_request.m_options, m_cancel, problem);
		report(convert_stage::reading_game, 0.08f);
		if (!mod)
			throw s_refused{ problem };
		m_mod = std::move(*mod);
		find_targets();

		report(convert_stage::building_model, 0.2f);
		collect_textures();
		report(convert_stage::building_model, 0.25f);
		write_meshes();
		write_variants();
		report(convert_stage::textures, 0.3f);
		write_textures();
		report(convert_stage::textures, 0.86f);
		write_smoothing();
		report(convert_stage::picture, 0.88f);
		const auto card = make_card();
		report(convert_stage::saving, 0.95f);
		save(card);
		return std::move(m_mod.m_warnings);
	}

	void c_conversion::find_targets() {
		std::vector<s_replaced_mesh> wanted;
		for (const auto& mesh : m_mod.m_meshes)
			wanted.push_back(description_of(mesh));
		c_model_search search(*m_game);
		s_problem problem;
		const auto found = recognise(wanted, search, m_cancel, problem);
		report(convert_stage::reading_game, 0.18f);
		if (!found)
			throw s_refused{ problem };
		m_model = found->m_model;
		m_prefab = read_prefab(*m_game, static_cast<uint32_t>(m_model.m_prefab));

		std::map<uint32_t, s_serialized_file> files;
		m_mod.m_warnings.insert(m_mod.m_warnings.end(), found->m_warnings.begin(), found->m_warnings.end());
		for (size_t i = 0; i < m_mod.m_meshes.size(); ++i) {
			if (found->m_meshes[i] == left_out)
				continue;
			s_target target;
			target.m_renderer = m_prefab.find(m_model.m_meshes[found->m_meshes[i]].m_name);
			const auto bundle = target.m_renderer ? m_prefab.bundle_of(target.m_renderer->m_mesh) : std::nullopt;
			require_data(bundle.has_value(), "the mesh is not where the prefab says");
			target.m_bundle = *bundle;
			if (!files.contains(*bundle))
				files.emplace(*bundle, parse_serialized_file(m_game->load(*bundle).m_files.at(0).m_data));
			const auto load = [&](int64_t id) {
				const auto* const object = files.at(*bundle).find(id);
				require_data(object && files.at(*bundle).class_of(*object) == class_id::mesh, "a mesh is not where the prefab says");
				return parse_mesh(object->m_data);
			};
			const auto own = load(target.m_renderer->m_mesh.m_id);
			auto& replacement = m_mod.m_meshes[i];
			const auto& name = replacement.m_name;
			if (!own.m_shape_vertices.empty()) {
				// a mod's buffers hold no expressions, the character could not blink any more
				m_mod.m_warnings.push_back(not_supported(name, "the new " + target.m_renderer->m_name + " is left out, the game's has expressions that the mod does not bring", false));
				continue;
			}
			if (replacement.needs_game_triangles() && !take_game_triangles(own, replacement)) {
				if (replacement.m_keep_unmatched)
					throw s_refused{ not_supported(name, "the mod's mesh does not fit the parts it keeps from the game") };
				m_mod.m_warnings.push_back(not_supported(name, name + " stays the game's, the mod has new vertices for it but no triangles, and those of the game do not fit", false));
				continue;
			}
			for (const int64_t id : detail_levels(m_prefab, target.m_renderer->m_mesh)) {
				auto mesh = load(id);
				if (mesh.m_bone_hashes != own.m_bone_hashes || !mesh.m_shape_vertices.empty())
					m_mod.m_warnings.push_back(not_supported(name, "at a large distance the original is shown, it has another skeleton there", false));
				else
					target.m_levels.push_back({ id, std::move(mesh) });
			}

			for (const auto& material : target.m_renderer->m_materials) {
				const auto source = m_prefab.bundle_of(material);
				require_data(source.has_value(), "a material is not where the prefab says");
				target.m_materials.push_back(read_material(*m_game, *source));
			}
			if (auto note = material_slots_note(name, target.m_renderer->m_name, target.m_materials.size(), own.m_sub_meshes.size()))
				m_mod.m_warnings.push_back(std::move(*note));

			auto drawn = drawn_parts(replacement, first_indices(own), target.m_slots, problem);
			if (!drawn)
				throw s_refused{ problem };
			clamp_material_slots(target.m_slots, target.m_materials.size());
			target.m_drawn = std::move(*drawn);
			if (target.m_drawn.m_empty)
				m_mod.m_warnings.push_back(hidden_mesh_note(name));
			m_targets.push_back(std::move(target));
		}
		if (m_targets.empty())
			throw s_refused{ m_mod.m_warnings.back() };
		std::vector<const s_drawn_mesh*> drawn;
		drawn.reserve(m_targets.size());
		for (const auto& target : m_targets)
			drawn.push_back(&target.m_drawn);
		if (all_hidden(drawn))
			throw s_refused{ { problem_kind::not_supported, {}, 0, "with these options it draws nothing" } };

		for (auto& binding : bind_attachments(*m_game, m_prefab, m_mod, m_mod.m_warnings)) {
			const uint32_t mask = hidden_slots(binding, m_mod);
			if (!mask)
				continue;
			require_data(binding.m_renderer && std::ranges::find(binding.m_levels, binding.m_renderer->m_mesh.m_id) != binding.m_levels.end(), "the attachment has no base mesh");
			// a level shared with another renderer would hide part of that renderer too
			for (const auto& renderer : m_prefab.m_renderers) {
				if (&renderer == binding.m_renderer || m_prefab.bundle_of(renderer.m_mesh) != binding.m_bundle)
					continue;
				for (const int64_t id : detail_levels(m_prefab, renderer.m_mesh))
					if (std::ranges::find(binding.m_levels, id) != binding.m_levels.end())
						throw s_refused{ not_supported(binding.m_name, "another part uses the same mesh as the attachment") };
			}
			m_attachments.emplace_back(std::move(binding), mask);
		}
	}

	s_texture c_conversion::read_texture(const std::filesystem::path& file, byte_view content, bool srgb, size_t budget, size_t& retained, std::span<const s_texture> pictures) {
		s_problem problem;
		const auto name = file.filename().u8string();
		const std::string_view shown(reinterpret_cast<const char*>(name.data()), name.size());
		auto texture = read_replacement(content, shown, srgb, budget, retained, problem, m_cancel, pictures);
		if (m_cancel.stop_requested())
			throw s_cancelled{};
		if (!texture)
			throw s_refused{ problem };
		if (texture->m_width != texture->m_file_width || texture->m_height != texture->m_file_height) {
			const auto size = [](uint32_t width, uint32_t height) { return std::to_string(width) + " x " + std::to_string(height); };
			s_problem note{ problem_kind::not_supported, std::string(shown), 0,
				std::string(shown) + " is " + size(texture->m_file_width, texture->m_file_height) + ", it was scaled to " + size(texture->m_width, texture->m_height) + ".", false };
			if (std::ranges::none_of(m_mod.m_warnings, [&](const s_problem& each) { return each.m_detail == note.m_detail; }))
				m_mod.m_warnings.push_back(std::move(note));
		}
		if (texture->m_space_changed) {
			s_problem note{ problem_kind::not_supported, std::string(shown), 0,
				std::string(shown) + " was saved as " + (srgb ? "linear" : "sRGB") + ", the game keeps its own texture as " + (srgb ? "sRGB" : "linear") + "; its values were converted so that the look stays", false };
			if (std::ranges::none_of(m_mod.m_warnings, [&](const s_problem& each) { return each.m_detail == note.m_detail; }))
				m_mod.m_warnings.push_back(std::move(note));
		}
		return std::move(*texture);
	}

	void c_conversion::add_texture(uint32_t bundle, s_texture texture, uint32_t largest_side, bool detailed_atlas) {
		if (std::none_of(m_textures.begin(), m_textures.end(), [&](const s_new_texture& each) { return each.m_bundle == bundle; })) // else it is the same picture
			m_textures.push_back({ bundle, load_texture(*m_game, bundle), std::move(texture), largest_side, 0, {}, detailed_atlas });
	}

	size_t c_conversion::picture_number(const std::filesystem::path& file, bool srgb) {
		const auto [known, added] = m_picture_numbers.try_emplace({ file, srgb });
		if (!added)
			return known->second;
		try {
			s_problem problem;
			const auto content = read_mod_file(m_request.m_mod, file, problem);
			if (!content)
				throw s_refused{ problem };
			size_t retained = 0;
			auto texture = read_texture(file, *content, srgb, m_source_budget, retained, m_pictures);
			known->second = matching_picture(m_pictures, texture);
			if (!known->second) {
				known->second = m_pictures.size() + 1;
				if (retained) {
					m_source_budget -= retained;
					m_native.emplace(known->second, s_native_picture{ file, retained });
				}
				m_pictures.push_back(std::move(texture));
			}
			return known->second;
		} catch (...) {
			m_picture_numbers.erase(known);
			throw;
		}
	}

	// group: parts that have the same textures in the game
	void c_conversion::read_pictures(const std::vector<size_t>& group) {
		for (size_t kind = 0; kind < carried_textures.size(); ++kind) {
			const auto file = [&](size_t part) -> const std::filesystem::path& { return file_of(sub_mesh_of(m_parts[part]), carried_textures[kind]); };
			if (std::all_of(group.begin(), group.end(), [&](size_t part) { return file(part).empty(); }))
				continue; // the game's stays
			const bool is_normal_map = carried_textures[kind] == texture_kind::normal_map;
			const auto bundle = texture_of(*m_parts[group[0]].m_material, carried_textures[kind]);
			const auto& name = sub_mesh_of(m_parts[group[0]]).m_name;
			if (!bundle) {
				if (is_normal_map)
					m_mod.m_warnings.push_back(not_supported(name, "the normal map of " + name + " is left out, the game's character has none there", false));
				else // the importer draws it with the game's material too
					m_mod.m_warnings.push_back(not_supported(name, name + " brings a texture that the game's part has not, the game keeps its own look there", false));
				continue;
			}
			const auto original = load_texture(*m_game, *bundle);
			std::vector<size_t> numbers(group.size());
			try {
				for (size_t i = 0; i < group.size(); ++i)
					if (!file(group[i]).empty())
						numbers[i] = picture_number(file(group[i]), original.srgb());
			} catch (const s_refused& refused) {
				if (!is_normal_map)
					throw;
				// light falls a little differently without it, the rest is the same
				m_mod.m_warnings.push_back({ problem_kind::not_supported, refused.m_problem.m_subject, 0, "unreadable normal map: " + refused.m_problem.m_detail, false });
				continue;
			}
			for (size_t i = 0; i < group.size(); ++i) {
				m_brought[group[i]][kind] = numbers[i];
				m_parts[group[i]].m_pictures[kind] = numbers[i] && !has_same_picture(original, m_pictures[numbers[i] - 1]) ? numbers[i] : 0;
			}
			report(convert_stage::building_model, 0.22f);
		}
	}

	void c_conversion::read_face() {
		if (m_mod.m_face_diffuse.empty())
			return;
		const auto* const face = m_prefab.find("Face");
		const auto material = face && !face->m_materials.empty() ? m_prefab.bundle_of(face->m_materials[0]) : std::nullopt;
		const auto bundle = material ? read_material(*m_game, *material).m_diffuse : std::nullopt;
		if (!bundle)
			throw s_refused{ not_supported({}, "it changes the face, but the game's character has none") };
		const size_t number = picture_number(m_mod.m_face_diffuse, load_texture(*m_game, *bundle).srgb());
		m_whole_pictures.emplace(*bundle, number);
		for (auto& part : m_parts)
			if (part.m_material->m_diffuse == bundle && !part.m_pictures[0])
				part.m_pictures[0] = number;
	}

	const s_texture& c_conversion::packing_picture(size_t number) {
		const auto& source = m_pictures[number - 1];
		if (std::has_single_bit(source.m_width) && std::has_single_bit(source.m_height))
			return source;
		const auto [known, added] = m_normalized.try_emplace(number);
		if (added) {
			// Normalize only the top, from the same snapshot that was used to compare the parts.
			auto file = write_dds({ source.m_width, source.m_height, source.m_srgb });
			const auto& top = source.m_levels.front();
			file.insert(file.end(), top.begin(), top.end());
			size_t ignored = 0;
			known->second = read_texture(m_native.at(number).m_file, file, source.m_srgb, 0, ignored);
		}
		return known->second;
	}

	void c_conversion::add_direct(uint32_t bundle, size_t number) {
		if (std::ranges::find(m_textures, bundle, &s_new_texture::m_bundle) != m_textures.end())
			return;
		const auto source = m_native.find(number);
		if (source == m_native.end() || source->second.m_bytes > m_output_budget) {
			add_texture(bundle, packing_picture(number));
			return;
		}
		m_output_budget -= source->second.m_bytes;
		++source->second.m_uses;
		m_textures.push_back({ bundle, load_texture(*m_game, bundle), {}, 0, number });
	}

	void c_conversion::collect_textures() {
		// parts that have the same textures in the game, in the order they are drawn
		std::vector<std::vector<size_t>> alike;
		for (size_t target = 0; target < m_targets.size(); ++target) {
			const auto& mesh = m_targets[target];
			const auto& pieces = mesh.m_drawn.m_sub_meshes;
			require_data(mesh.m_slots.size() == pieces.size(), "a drawn part has no material slot");
			for (uint32_t i = 0; i < pieces.size(); ++i) {
				require_data(mesh.m_slots[i] < mesh.m_materials.size(), "a drawn part has no material");
				if (pieces[i].m_indices.empty())
					continue;
				const auto& material = mesh.m_materials[mesh.m_slots[i]];
				const auto group = std::find_if(alike.begin(), alike.end(), [&](const std::vector<size_t>& each) {
					return std::all_of(carried_textures.begin(), carried_textures.end(), [&](texture_kind kind) { return texture_of(*m_parts[each[0]].m_material, kind) == texture_of(material, kind); });
				});
				if (group == alike.end())
					alike.push_back({ m_parts.size() });
				else
					group->push_back(m_parts.size());
				m_parts.push_back({ target, i, &material });
			}
		}
		m_brought.resize(m_parts.size());
		for (const auto& group : alike)
			read_pictures(group);
		read_face();

		const auto groups = sharing_groups(m_parts);
		std::vector<const std::vector<size_t>*> shared;
		for (const auto& group : alike) {
			const auto& all = *std::find_if(groups.begin(), groups.end(), [&](const std::vector<size_t>& each) { return std::find(each.begin(), each.end(), group[0]) != each.end(); });
			if (want_different_pictures(m_parts, all)) {
				if (std::find(shared.begin(), shared.end(), &all) == shared.end()) {
					shared.push_back(&all);
					share(all);
				}
				continue;
			}
			for (size_t kind = 0; kind < carried_textures.size(); ++kind)
				if (const size_t number = m_brought[group[0]][kind]; number && std::all_of(group.begin(), group.end(), [&](size_t part) { return m_brought[part][kind] == number; }))
					add_direct(*texture_of(*m_parts[group[0]].m_material, carried_textures[kind]), number);
		}
		for (const auto& [bundle, number] : m_whole_pictures)
			add_direct(bundle, number);
		m_normalized.clear();
		for (size_t i = 0; i < m_pictures.size(); ++i) {
			const auto source = m_native.find(i + 1);
			if (source == m_native.end() || !source->second.m_uses)
				m_pictures[i] = {};
		}

		// every layout still addresses the separate pieces
		for (auto& target : m_targets)
			join_parts(target.m_drawn, target.m_slots);
	}

	// the first level, of a size that the game should have
	s_texture c_conversion::limited_texture(uint32_t bundle, size_t picture) {
		if (!picture) {
			const auto original = load_texture(*m_game, bundle);
			const auto blocks = original.level(0);
			return { static_cast<uint32_t>(original.m_object.m_width), static_cast<uint32_t>(original.m_object.m_height), original.srgb(), { { blocks.begin(), blocks.end() } } };
		}
		const auto& texture = packing_picture(picture);
		const auto size = limited_size(texture.m_width, texture.m_height);
		size_t level = 0;
		while ((std::max)(texture.m_width >> level, 1u) != size.m_width || (std::max)(texture.m_height >> level, 1u) != size.m_height)
			++level;
		s_texture result{ size.m_width, size.m_height, texture.m_srgb };
		if (level < texture.m_levels.size()) {
			result.m_levels = { texture.m_levels[level] };
			return result;
		}
		auto image = decode_bc7(texture.m_levels[0], texture.m_width, texture.m_height);
		for (; level; --level)
			image = halved(image, texture.m_srgb);
		result.m_levels = { encode_bc7(image, m_cancel) };
		if (m_cancel.stop_requested())
			throw s_cancelled{};
		return result;
	}

	// the parts want different pictures in one texture of the game
	void c_conversion::share(const std::vector<size_t>& group) {
		std::set<uint32_t> textures;
		for (const size_t part : group)
			for (const auto kind : carried_textures)
				if (const auto bundle = texture_of(*m_parts[part].m_material, kind))
					textures.insert(*bundle);
		std::vector<const s_renderer*> replaced;
		std::vector<s_drawn_mesh*> meshes;
		for (auto& target : m_targets) {
			replaced.push_back(target.m_renderer);
			meshes.push_back(&target.m_drawn);
		}
		auto fixed = fixed_corners(*m_game, m_prefab, replaced, textures);
		if (fixed.empty() && share_below(group))
			return;

		std::map<std::pair<uint32_t, size_t>, s_texture> pictures; // the bundle counts only for the game's own
		const auto picture = [&](uint32_t bundle, size_t number) -> const s_texture& {
			const auto [known, added] = pictures.try_emplace({ number ? 0 : bundle, number });
			if (added)
				known->second = limited_texture(bundle, number);
			return known->second;
		};
		const auto size_of = [&](uint32_t bundle, size_t number) {
			const auto& each = picture(bundle, number);
			return s_pack_source{ each.m_width, each.m_height };
		};
		s_problem problem;
		const auto layout = lay_out(m_parts, group, std::vector<const s_drawn_mesh*>(meshes.begin(), meshes.end()), std::move(fixed), m_whole_pictures, size_of, m_cancel, problem);
		report(convert_stage::building_model, 0.23f);
		if (!layout)
			throw s_refused{ problem };
		m_mod.m_warnings.insert(m_mod.m_warnings.end(), layout->m_notes.begin(), layout->m_notes.end());
		for (const auto& texture : layout->m_textures) {
			std::vector<const s_texture*> used, native;
			const auto use = [&](size_t number) {
				used.push_back(&picture(texture.m_bundle, number));
				const auto& source = number ? m_pictures[number - 1] : *used.back();
				const bool eligible = carried_textures[texture.m_kind] != texture_kind::normal_map && m_native.contains(number) &&
					(std::max)(source.m_width, source.m_height) > largest_texture && std::has_single_bit(source.m_width) && std::has_single_bit(source.m_height);
				native.push_back(eligible ? &source : nullptr);
			};
			for (const auto& source : layout->m_sources) {
				const auto kind = std::find(source.m_textures.begin(), source.m_textures.end(), texture.m_bundle);
				if (kind != source.m_textures.end())
					use(source.m_pictures[static_cast<size_t>(kind - source.m_textures.begin())]);
				else {
					used.push_back(nullptr);
					native.push_back(nullptr);
				}
			}
			if (layout->m_fixed) {
				const auto whole = m_whole_pictures.find(texture.m_bundle);
				use(whole == m_whole_pictures.end() ? 0 : whole->second);
			}
			auto packed = packed_replacement(layout->m_packing, used, native, texture.m_shift, m_output_budget, m_cancel);
			if (!packed)
				throw s_cancelled{};
			const bool detailed = packed->m_levels.size() > 1;
			add_texture(texture.m_bundle, std::move(*packed), largest_shared_side, detailed);
			report(convert_stage::building_model, 0.24f);
		}
		apply_packing(layout->m_packing, meshes, layout->m_parts);
	}

	// the simple case: what the smaller of two pictures uses fits below everything in the larger one
	bool c_conversion::share_below(const std::vector<size_t>& group) {
		if (group.size() != 2)
			return false;
		const auto &first = m_parts[group[0]], &second = m_parts[group[1]];
		if (first.m_material == second.m_material) // two draws of one original sub-mesh can share vertices
			return false;
		const auto& material = *first.m_material;
		if (first.m_mesh != second.m_mesh || material.m_normal_map || second.m_material->m_normal_map || material.m_diffuse != second.m_material->m_diffuse || material.m_light_map != second.m_material->m_light_map)
			return false;
		std::array<s_part_textures, 2> parts;
		std::array<uint32_t, 2> sides{};
		for (size_t i = 0; i < 2; ++i) {
			const auto &brought = m_brought[group[i]], &other = m_brought[group[1 - i]];
			if (!brought[0] || !brought[1] || brought[0] == other[0] || brought[1] == other[1])
				return false;
			const auto &diffuse = packing_picture(brought[0]), &light_map = packing_picture(brought[1]);
			sides[i] = (std::min)({ diffuse.m_width, diffuse.m_height, light_map.m_width, light_map.m_height });
		}
		auto& mesh = m_targets[first.m_mesh].m_drawn;
		const std::array sub_meshes{ first.m_sub_mesh, second.m_sub_mesh };
		if (sides[0] < 4 || sides[1] < 4 || !can_share_textures(mesh, sub_meshes, sides, { read_uv_sets(material), read_uv_sets(*second.m_material) }))
			return false;
		for (size_t i = 0; i < 2; ++i) {
			parts[i] = { packing_picture(m_brought[group[i]][0]), packing_picture(m_brought[group[i]][1]) };
			same_square(parts[i]);
		}
		s_problem problem;
		auto shared = share_textures(mesh, sub_meshes, parts, problem);
		if (!shared)
			throw s_refused{ problem };
		add_texture(*material.m_diffuse, std::move(shared->m_textures.m_diffuse));
		add_texture(*material.m_light_map, std::move(shared->m_textures.m_light_map));
		return true;
	}

	// sharing needs square pictures of one size for each part. the texture coordinates count from 0 to 1, so stretching changes nothing on the model
	void c_conversion::same_square(s_part_textures& textures) {
		const uint32_t side = (std::min)({ textures.m_diffuse.m_width, textures.m_diffuse.m_height, textures.m_light_map.m_width, textures.m_light_map.m_height });
		for (auto* const texture : { &textures.m_diffuse, &textures.m_light_map }) {
			if (texture->m_width == side && texture->m_height == side)
				continue;
			const auto picture = resized(decode_bc7(texture->m_levels[0], texture->m_width, texture->m_height), side, side, texture->m_srgb);
			texture->m_levels = { encode_bc7(picture, m_cancel) };
			texture->m_width = texture->m_height = side;
			if (m_cancel.stop_requested())
				throw s_cancelled{};
		}
	}

	void c_conversion::pack(uint32_t bundle, const char* role, const s_container& original, std::span<const s_bundle_file> files) {
		const auto* const row = m_game->row(bundle);
		require_data(row, "a bundle is not in the index");
		const auto packed = pack_bundle(original, files);
		m_bundles.push_back({ bundle, role, m_block.size(), packed.m_data.size(), packed.m_first_read, row->m_block, row->m_offset, row->m_first_read, {} });
		m_block.add(packed.m_data);
	}

	void c_conversion::write_meshes() {
		const auto write_bundle = [&](uint32_t bundle) {
			if (m_replaced.contains(bundle))
				return;
			auto content = m_game->load(bundle);
			auto file = parse_serialized_file(content.m_files.at(0).m_data);
			auto& replaced = m_replaced[bundle];
			const auto claim = [&](int64_t id) -> s_object& {
				if (std::ranges::find(replaced, id) != replaced.end())
					throw s_refused{ not_supported({}, "it replaces one mesh of the game twice") };
				auto* const object = file.find(id);
				require_data(object && file.class_of(*object) == class_id::mesh && std::ranges::count(file.m_objects, id, &s_object::m_id) == 1, "a mesh is missing or ambiguous");
				replaced.push_back(id);
				return *object;
			};
			for (const auto& target : m_targets) {
				if (target.m_bundle != bundle)
					continue;
				for (const auto& level : target.m_levels) {
					auto& object = claim(level.m_id);
					object.m_data = build_mesh(replace_geometry(level.m_mesh, target.m_drawn));
					report(convert_stage::building_model, 0.28f);
				}
			}
			for (const auto& [binding, mask] : m_attachments) {
				if (binding.m_bundle != bundle)
					continue;
				for (const int64_t id : binding.m_levels) {
					auto& object = claim(id);
					auto mesh = parse_mesh(object.m_data);
					if (!hide_slots(mesh, mask))
						throw s_refused{ not_supported(binding.m_name, "the attachment's triangles do not fit its slots") };
					object.m_data = build_mesh(mesh);
					report(convert_stage::building_model, 0.28f);
				}
			}
			content.m_files[0].m_data = build_serialized_file(file);
			pack(bundle, "mesh", content.m_container, content.m_files);
		};
		for (const auto& target : m_targets)
			write_bundle(target.m_bundle);
		for (const auto& attachment : m_attachments)
			write_bundle(attachment.first.m_bundle);
	}

	// The Traveler's element forms load the same body under another bundle id, with their own object ids and cab.
	// Rebuild each with the mod's geometry so the variant prefab's references resolve; the base redirect alone never loads.
	void c_conversion::write_variants() {
		if (m_model.m_character_id != "playerboy" && m_model.m_character_id != "playergirl")
			return;
		const s_target* body_target = nullptr;
		for (const auto& target : m_targets)
			if (target.m_renderer->m_name == "Body")
				body_target = &target;
		if (!body_target || body_target->m_levels.empty())
			return;
		const auto& own = body_target->m_levels[0].m_mesh;
		const auto hashes = mesh_hashes(own);
		s_replaced_mesh body;
		body.m_name = "Body";
		body.m_hashes = { hashes.m_position ? std::optional(hashes.m_position) : std::nullopt,
			hashes.m_blend ? std::optional(hashes.m_blend) : std::nullopt,
			hashes.m_texcoord ? std::optional(hashes.m_texcoord) : std::nullopt, std::nullopt };
		body.m_first_indices = first_indices(own);
		std::vector<uint32_t> base_bundles;
		for (const auto& target : m_targets)
			base_bundles.push_back(target.m_bundle);
		const auto variants = traveler_variants(*m_game, m_model.m_character_id, body, base_bundles, m_cancel);
		for (const uint32_t bundle : variants) {
			if (m_replaced.contains(bundle))
				continue;
			auto content = m_game->load(bundle);
			auto file = parse_serialized_file(content.m_files.at(0).m_data);
			auto& replaced = m_replaced[bundle];
			int64_t body_id = 0;
			for (const auto& target : m_targets) {
				for (size_t l = 0; l < target.m_levels.size(); ++l) {
					const auto want = mesh_hashes(target.m_levels[l].m_mesh);
					for (auto& object : file.m_objects) {
						if (file.class_of(object) != class_id::mesh)
							continue;
						if (std::find(replaced.begin(), replaced.end(), object.m_id) != replaced.end())
							continue;
						const auto mesh = parse_mesh(object.m_data);
						const auto each = mesh_hashes(mesh);
						if (each.m_position != want.m_position || each.m_blend != want.m_blend || each.m_texcoord != want.m_texcoord)
							continue;
						object.m_data = build_mesh(replace_geometry(mesh, target.m_drawn));
						replaced.push_back(object.m_id);
						if (target.m_renderer->m_name == "Body" && l == 0)
							body_id = object.m_id;
						break;
					}
				}
			}
			if (replaced.empty()) {
				m_replaced.erase(bundle);
				continue;
			}
			content.m_files[0].m_data = build_serialized_file(file);
			pack(bundle, "mesh", content.m_container, content.m_files);
			m_bundles.back().m_alternative_of = body_target->m_bundle; // the element forms are exclusive: either mesh loads
			if (body_id)
				for (const uint32_t prefab : prefabs_with(*m_game, bundle, body_id))
					m_variant_prefabs.push_back(prefab);
			report(convert_stage::building_model, 0.29f);
		}
	}

	void c_conversion::write_textures() {
		float all = 1.f, done = 0.f;
		const auto weight = [&](const s_new_texture& each) {
			const auto& texture = each.m_native ? m_pictures[each.m_native - 1] : each.m_texture;
			return static_cast<float>(texture.m_width) * static_cast<float>(texture.m_height);
		};
		for (const auto& each : m_textures)
			all += weight(each);
		for (auto& each : m_textures) {
			const float cost = weight(each);
			if (each.m_native || each.m_detailed_atlas) {
				auto& texture = each.m_native ? m_pictures[each.m_native - 1] : each.m_texture;
				auto files = replace_pixels(each.m_original, texture);
				auto& blocks = files[1].m_data;
				const auto& object = each.m_original.m_object;
				const bool same = has_same_picture(each.m_original, texture) && static_cast<size_t>(object.m_levels) == texture.m_levels.size() &&
					std::ranges::equal(blocks, byte_view(each.m_original.m_content.m_files[1].m_data).subspan(object.m_stream_offset, blocks.size()));
				if (!each.m_native || !--m_native.at(each.m_native).m_uses)
					texture.m_levels.clear();
				if (!same)
					pack(each.m_bundle, "texture", each.m_original.m_content.m_container, files);
				if (m_whole_pictures.contains(each.m_bundle) || std::ranges::any_of(m_parts, [&](const s_sharing_part& part) { return part.m_material->m_diffuse == each.m_bundle; }))
					each.m_detail = std::make_shared<const s_bc_chain>(s_bc_chain{ 7, texture.m_width, texture.m_height, std::move(blocks) });
			} else if (!has_same_picture(each.m_original, each.m_texture)) {
				if (!complete_levels(each.m_texture, each.m_largest_side, m_cancel))
					throw s_cancelled{};
				pack(each.m_bundle, "texture", each.m_original.m_content.m_container, replace_pixels(each.m_original, each.m_texture));
			}
			report(convert_stage::textures, 0.3f + 0.55f * ((done += cost) / all));
		}
		m_pictures.clear();
	}

	// the game draws the old triangles of the smoothing data instead of the new mesh, so the two always go together
	void c_conversion::write_smoothing() {
		for (const auto& [bundle, meshes] : m_replaced)
			for (const auto& emptied : empty_smoothing(*m_game, bundle, meshes)) {
				pack(emptied.m_bundle, "smoothing", emptied.m_content.m_container, emptied.m_content.m_files);
				m_bundles.back().m_needs = { bundle };
				std::find_if(m_bundles.begin(), m_bundles.end(), [&](const s_manifest_bundle& each) { return each.m_id == bundle; })->m_needs.push_back(emptied.m_bundle);
			}
	}

	s_image c_conversion::picture_of(uint32_t bundle) {
		const auto made = std::find_if(m_textures.begin(), m_textures.end(), [&](const s_new_texture& each) { return each.m_bundle == bundle; });
		if (made != m_textures.end()) {
			if (made->m_native || made->m_detailed_atlas) {
				auto picture = direct_texture_picture(made->m_detail);
				if (!made->m_original.srgb())
					picture.m_detail.reset();
				return picture;
			}
			// one that holds the pictures of several parts is larger, each part should look as good as alone
			const uint32_t side = (std::max)(made->m_texture.m_width, made->m_texture.m_height), wanted = card_texture * (std::max)(side / largest_texture, 1u);
			size_t level = 0;
			while (level + 1 < made->m_texture.m_levels.size() && side >> level > wanted)
				++level;
			return decode_bc7(made->m_texture.m_levels[level], (std::max)(made->m_texture.m_width >> level, 1u), (std::max)(made->m_texture.m_height >> level, 1u));
		}
		const auto original = load_texture(*m_game, bundle);
		const auto width = static_cast<uint32_t>(original.m_object.m_width), height = static_cast<uint32_t>(original.m_object.m_height);
		uint32_t level = 0;
		while (level + 1 < static_cast<uint32_t>(original.m_object.m_levels) && (std::max)(width, height) >> level > card_texture)
			++level;
		return decode_bc7(original.level(level), (std::max)(width >> level, 1u), (std::max)(height >> level, 1u));
	}

	byte_buffer c_conversion::make_card() {
		std::vector<s_figure_shape> shapes;
		for (const auto& renderer : m_prefab.m_renderers) {
			const auto target = std::find_if(m_targets.begin(), m_targets.end(), [&](const s_target& each) { return each.m_renderer == &renderer; });
			if (target != m_targets.end())
				shapes.push_back(mod_shape(target->m_drawn, target->m_materials));
			else if (renderer.m_shown) {
				uint32_t hidden = 0;
				for (const auto& [binding, mask] : m_attachments)
					if (binding.m_renderer == &renderer)
						hidden = mask;
				if (auto shape = game_shape(*m_game, m_prefab, renderer, hidden))
					shapes.push_back(std::move(*shape));
			}
		}
		std::map<uint32_t, s_image> pictures;
		std::vector<const s_figure_shape*> drawn;
		for (auto& shape : shapes) {
			for (auto& piece : shape.m_pieces) {
				if (!pictures.contains(piece.m_bundle)) {
					try {
						pictures.emplace(piece.m_bundle, picture_of(piece.m_bundle));
					} catch (const c_data_error&) {
						pictures.emplace(piece.m_bundle, s_image{}); // grey
					}
					report(convert_stage::picture, 0.9f);
				}
				piece.m_picture = &pictures.at(piece.m_bundle);
			}
			drawn.push_back(&shape);
		}
		m_preview = encode_preview(drawn, m_cancel);
		if (m_cancel.stop_requested())
			throw s_cancelled{};
		if (m_preview.empty())
			m_mod.m_warnings.push_back(not_supported({}, "only the front picture could be saved for this model", false));
		return write_png(draw_shapes(drawn, card_side));
	}

	void c_conversion::save(byte_view card) {
		s_manifest manifest;
		manifest.m_app = version();
		manifest.m_name = m_request.m_name;
		manifest.m_edition = m_request.m_edition;
		manifest.m_version = m_request.m_game_version;
		manifest.m_index_sha256 = m_game->index_sha256();
		manifest.m_character_id = m_model.m_character_id;
		manifest.m_character = m_model.m_character;
		manifest.m_outfit_id = m_model.m_outfit_id;
		manifest.m_outfit = m_model.m_outfit;

		std::vector<uint32_t> prefabs;
		for (const auto& target : m_targets) {
			const auto users = prefabs_with(*m_game, target.m_bundle, target.m_renderer->m_mesh.m_id);
			prefabs.insert(prefabs.end(), users.begin(), users.end());
		}
		std::sort(prefabs.begin(), prefabs.end());
		prefabs.erase(std::unique(prefabs.begin(), prefabs.end()), prefabs.end());
		for (const uint32_t prefab : prefabs)
			for (const uint64_t hash : m_game->path_hashes(prefab))
				manifest.m_prefab_hashes.push_back(hash);
		// the element forms' prefabs too, so the backend sees them; appended, the base order stays the same
		for (const uint32_t prefab : m_variant_prefabs)
			for (const uint64_t hash : m_game->path_hashes(prefab))
				if (std::find(manifest.m_prefab_hashes.begin(), manifest.m_prefab_hashes.end(), hash) == manifest.m_prefab_hashes.end())
					manifest.m_prefab_hashes.push_back(hash);

		const auto variants = inspect_mod(m_request.m_mod).m_variants;
		for (size_t i = 0; i < variants.size(); ++i) {
			const uint32_t option = m_request.m_options.empty() ? variants[i].m_default : i < m_request.m_options.size() ? m_request.m_options[i] : ~0u;
			const size_t distance = variants[i].m_parent_distance;
			if (option >= variants[i].m_options.size() || distance > i)
				throw s_refused{ { problem_kind::internal, {}, 0, "an option that the mod does not have was chosen" } };
			if (distance) {
				const size_t parent = i - distance;
				if (!variants[i].applies_to(m_request.m_options.empty() ? variants[parent].m_default : m_request.m_options[parent]))
					continue;
			}
			manifest.m_variants.emplace_back(variants[i].m_name, variants[i].m_options[option]);
		}
		const auto block = m_block.take();
		manifest.m_files = { { std::string(model_name), block.size(), sha256(block) }, { std::string(card_name), card.size(), sha256(card) } };
		if (!m_preview.empty())
			manifest.m_files.push_back({ std::string(saved_preview_name), m_preview.size(), sha256(m_preview) });
		manifest.m_bundles = m_bundles;
		const auto text = manifest_text(manifest);
		if (!parse_manifest(text))
			throw s_refused{ { problem_kind::internal, {}, 0, "the description of the model cannot be read back" } };

		c_output output(m_request.m_output);
		const auto check = [](const std::optional<s_problem>& problem) {
			if (problem)
				throw s_refused{ *problem };
		};
		check(output.prepare(block.size() + card.size() + m_preview.size() + text.size()));
		check(output.write(std::string(model_name), block));
		report(convert_stage::saving, 0.98f);
		check(output.write(std::string(card_name), card));
		if (!m_preview.empty()) {
			report(convert_stage::saving, 0.985f);
			check(output.write(std::string(saved_preview_name), m_preview));
		}
		report(convert_stage::saving, 0.99f);
		// the last one: without it nobody takes the folder for a model
		check(output.write(std::string(manifest_name), byte_view(reinterpret_cast<const uint8_t*>(text.data()), text.size())));
		report(convert_stage::saving, 1.f);
		output.keep();
	}

	s_inspection inspect(const std::filesystem::path& mod, const std::filesystem::path& game, std::stop_token cancel) {
		s_inspection result;
		auto failure = guarded([&] {
			auto info = inspect_mod(mod);
			result.m_problems = std::move(info.m_problems);
			result.m_mods = std::move(info.m_mods);
			const bool blocked = std::any_of(result.m_problems.begin(), result.m_problems.end(), [](const s_problem& problem) { return problem.m_blocks; });
			if (!result.m_mods.empty() || blocked || cancel.stop_requested())
				return;
			result.m_name = proposed_name(mod);
			result.m_variants = std::move(info.m_variants);

			const c_game installed(game);
			c_model_search search(installed);
			s_problem problem;
			const auto found = recognise(info.m_meshes, search, cancel, problem);
			if (cancel.stop_requested())
				return;
			if (!found)
				throw s_refused{ problem };
			result.m_problems.insert(result.m_problems.end(), found->m_warnings.begin(), found->m_warnings.end());
			result.m_character_id = found->m_model.m_character_id;
			result.m_character = found->m_model.m_character;
			result.m_outfit_id = found->m_model.m_outfit_id;
			result.m_outfit = found->m_model.m_outfit;
		});
		if (failure)
			result.m_problems.insert(result.m_problems.begin(), std::move(*failure));
		explain(result.m_problems);
		return result;
	}

	s_convert_result convert(const s_convert_request& request, const progress_callback& progress, std::stop_token cancel) {
		s_convert_result result;
		auto failure = guarded([&] {
			try {
				result.m_problems = c_conversion(request, progress, cancel).run();
				result.m_status = convert_status::done;
			} catch (const s_cancelled&) {
				result.m_status = convert_status::cancelled;
			}
		});
		if (failure) {
			result.m_status = cancel.stop_requested() ? convert_status::cancelled : convert_status::failed;
			result.m_problems = { std::move(*failure) };
		}
		explain(result.m_problems);
		return result;
	}
}
