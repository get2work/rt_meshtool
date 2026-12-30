// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/mod/mod.h"

#include <algorithm>
#include <bit>
#include <map>
#include <set>
#include <utility>

#include "core/image/texture.h"
#include "core/mod/mesh_reader.h"
#include "core/mod/mod_files.h"
#include "core/mod/toggles.h"
#include "core/mod/wardrobe.h"

namespace rt_meshtool {
	namespace fs = std::filesystem;

	namespace {
		struct s_mod_ini {
			fs::path m_file; // relative to the folder
			s_ini m_ini;
			ini_variables m_variables;
			std::vector<s_toggle> m_toggles;
			std::optional<s_wardrobe> m_wardrobe;
			std::vector<s_replaced_mesh> m_meshes; // empty: it replaces none
		};

		// everything that is known without the buffers
		struct s_mod_text {
			std::vector<s_mod_ini> m_inis; // those with meshes first
			std::vector<fs::path> m_mods;
			std::vector<s_problem> m_warnings;
		};

		fs::path without_file(const fs::path& path) { return path.has_parent_path() ? path.parent_path() : fs::path(L"."); }

		// where the folders of two mods for the same mesh part from each other
		void split_mods(const std::vector<s_mod_ini>& inis, const std::set<size_t>& rivals, std::vector<fs::path>& mods) {
			const auto first = without_file(inis[*rivals.begin()].m_file);
			std::vector<fs::path> common(first.begin(), first.end());
			for (const size_t i : rivals) {
				const auto folder = without_file(inis[i].m_file);
				const auto end = std::ranges::mismatch(common, folder).in1;
				common.erase(end, common.end());
			}
			for (const auto& each : inis) {
				if (each.m_meshes.empty())
					continue;
				const auto folder = without_file(each.m_file);
				auto at = folder.begin();
				fs::path mod;
				bool below = true;
				for (const auto& part : common) {
					below &= at != folder.end() && *at == part;
					if (below)
						mod /= *at++;
				}
				if (!below || at == folder.end())
					continue;
				mod /= *at;
				if (std::ranges::find(mods, mod) == mods.end())
					mods.push_back(mod);
			}
		}

		bool warn_about_rest(const s_mod_ini& each, std::vector<s_problem>& warnings) {
			const auto subject = mod_files::shown(each.m_file);
			for (const auto& section : each.m_ini.m_sections) {
				const auto lower = lower_case(section.m_name);
				if (lower.starts_with("customshader")) {
					warnings.push_back({ problem_kind::not_supported, subject, section.m_line, "it changes shapes while the game runs, this is left out", false });
					return true;
				}
			}
			for (const auto& section : each.m_ini.m_sections) {
				const auto lower = lower_case(section.m_name);
				if (!lower.starts_with("textureoverride") || c_mesh_reader::is_face_section(lower))
					continue;
				if (std::ranges::any_of(section.m_body, [](const s_ini_item& item) { return item.m_key == "this" || item.m_key.starts_with("ps-t"); })) {
					warnings.push_back({ problem_kind::not_supported, subject, section.m_line, "it replaces single textures, this is left out", false });
					return true;
				}
			}
			return false;
		}

		// "; Merged Mod: .\1 - Aether\TravelerBoy.ini, .\2 - AetherMaskless\TravelerBoy.ini" in the first line of a merged mod
		std::vector<std::string> merged_parts(std::string_view content) {
			constexpr std::string_view mark = "; merged mod:";
			const auto line = trimmed(content.substr(0, content.find('\n')));
			if (!lower_case(line.substr(0, mark.size())).starts_with(mark))
				return {};
			std::vector<std::string> folders;
			for (std::string_view rest = line.substr(mark.size()); !rest.empty();) {
				const size_t comma = (std::min)(rest.find(", "), rest.size());
				auto path = trimmed(rest.substr(0, comma));
				rest.remove_prefix((std::min)(comma + 2, rest.size()));
				const size_t slash = path.find_last_of("\\/");
				path = slash == path.npos ? std::string_view() : path.substr(0, slash);
				const size_t before = path.find_last_of("\\/");
				folders.emplace_back(before == path.npos ? path : path.substr(before + 1));
			}
			return folders;
		}

		bool read_text(const fs::path& folder, s_mod_text& text, s_problem& problem, mod_files::file_cache* cache) {
			const auto files = mod_files::find_inis(folder, problem);
			if (!files)
				return false;
			std::vector<s_mod_ini> others;
			for (const auto& file : *files) {
				const auto bytes = mod_files::read(folder, file, mod_files::largest_ini, problem, cache);
				if (!bytes)
					return false;
				const std::string_view content(reinterpret_cast<const char*>(bytes->data()), bytes->size());
				s_mod_ini each;
				each.m_file = file;
				s_problem unreadable;
				auto ini = parse_ini(content, mod_files::shown(file), unreadable);
				if (!ini) {
					// settings of some other program can lie beside a mod
					if (content.find('\0') == content.npos && lower_case(content).find("[textureoverride") == std::string::npos)
						continue;
					problem = std::move(unreadable);
					return false;
				}
				each.m_ini = std::move(*ini);
				each.m_ini.m_merged = merged_parts(content);
				each.m_variables = default_variables(each.m_ini);
				const bool replaces = c_mesh_reader::replaces_a_mesh(each.m_ini);
				if (replaces)
					each.m_wardrobe = find_wardrobe(each.m_ini, each.m_variables, each.m_toggles);
				if (!each.m_wardrobe) {
					each.m_toggles = find_toggles(each.m_ini, each.m_variables, [&](const std::string& name) {
						return replaces ? name.starts_with("textureoverride") : c_mesh_reader::is_face_section(name);
					});
				}
				if (!replaces) {
					warn_about_rest(each, text.m_warnings);
					others.push_back(std::move(each));
					continue;
				}
				auto meshes = c_mesh_reader(folder, each.m_file, each.m_ini, each.m_variables, problem, cache).describe();
				if (!meshes)
					return false;
				each.m_meshes = std::move(*meshes);
				text.m_inis.push_back(std::move(each));
			}
			if (text.m_inis.empty()) {
				problem = { problem_kind::no_mod, {}, 0, "no ini file in the folder replaces a mesh" };
				return false;
			}

			if (std::ranges::any_of(text.m_inis, [](const auto& ini) { return ini.m_wardrobe.has_value(); }))
				text.m_warnings.push_back({ problem_kind::not_supported, {}, 0,
					"the outfit cannot switch automatically offline. Separate game attachments that could not be matched, such as fur, capes and ribbons, stay original", false });

			std::map<uint32_t, size_t> seen;
			std::set<size_t> rivals;
			for (size_t i = 0; i < text.m_inis.size(); ++i)
				for (const auto& mesh : text.m_inis[i].m_meshes)
					if (const auto [first, is_new] = seen.try_emplace(*mesh.m_hashes.m_position, i); !is_new)
						rivals.insert({ first->second, i });
			if (!rivals.empty()) {
				split_mods(text.m_inis, rivals, text.m_mods);
				if (text.m_mods.size() < 2) {
					text.m_mods.clear();
					problem = { problem_kind::not_supported, mod_files::shown(text.m_inis[*rivals.rbegin()].m_file), 0, "two places replace the same mesh, only one of them can stay" };
					return false;
				}
			}
			text.m_inis.insert(text.m_inis.end(), std::make_move_iterator(others.begin()), std::make_move_iterator(others.end()));
			return true;
		}

		size_t toggle_count(const s_mod_text& text) {
			size_t count = 0;
			for (const auto& ini : text.m_inis)
				count += ini.m_toggles.size();
			return count;
		}

		// one for each toggle, also the hidden ones
		bool set_all(s_mod_text& text, std::span<const uint32_t> all) {
			size_t next = 0;
			for (auto& ini : text.m_inis) {
				ini.m_variables = default_variables(ini.m_ini);
				for (const auto& toggle : ini.m_toggles) {
					const uint32_t option = all[next++];
					if (option >= toggle.m_options.size())
						return false;
					const auto& values = toggle.m_options[option];
					const auto& shown = toggle.m_shown;
					if (shown.m_parent_distance) {
						const auto parent = all[next - 1 - shown.m_parent_distance];
						if (shown.applies_to(parent)) {
							// one variable per set bit, in slot order. leave the other profiles at their defaults
							const size_t field = std::popcount(shown.m_parent_mask & ((1u << parent) - 1));
							ini.m_variables[toggle.m_variables[field]] = values[field];
						}
						continue;
					}
					for (size_t i = 0; i < values.size(); ++i)
						ini.m_variables[toggle.m_variables[i]] = values[i];
				}
				if (ini.m_wardrobe && !apply_wardrobe(ini.m_ini, *ini.m_wardrobe, ini.m_variables))
					return false;
			}
			return true;
		}

		std::vector<uint32_t> defaults_of(const s_mod_text& text) {
			std::vector<uint32_t> all;
			for (const auto& ini : text.m_inis)
				for (const auto& toggle : ini.m_toggles)
					all.push_back(toggle.m_shown.m_default);
			return all;
		}

		// options: one for each toggle that is not hidden
		bool choose(s_mod_text& text, std::span<const uint8_t> hidden, std::span<const uint32_t> options, s_problem& problem) {
			auto all = defaults_of(text);
			const auto shown = static_cast<size_t>(std::ranges::count(hidden, uint8_t{ 0 }));
			bool fits = options.empty() || options.size() == shown;
			for (size_t i = 0, next = 0; fits && !options.empty() && i < all.size(); ++i)
				if (!hidden[i])
					all[i] = options[next++];
			fits = fits && set_all(text, all);
			if (!fits)
				problem = { problem_kind::internal, {}, 0, "the chosen options do not fit the mod, it was changed in the meantime" };
			return fits;
		}

		bool read_meshes(const fs::path& folder, const s_mod_text& text, std::stop_token cancel, s_mod& mod, s_problem& problem, mod_files::file_cache* cache) {
			for (const auto& each : text.m_inis) {
				c_mesh_reader reader(folder, each.m_file, each.m_ini, each.m_variables, problem, cache);
				if (!each.m_meshes.empty() && !reader.read(cancel, mod.m_meshes, mod.m_warnings))
					return false;
				if (mod.m_face_diffuse.empty() && !c_mesh_reader(folder, each.m_file, each.m_ini, each.m_variables, problem, cache).read_face(mod.m_face_diffuse, mod.m_warnings))
					return false;
			}
			return true;
		}

		// what can be seen of the model, not how it was found
		uint64_t look_of(const s_mod& mod) {
			uint64_t hash = 0xcbf29ce484222325;
			const auto add = [&hash](const void* data, size_t size) {
				for (size_t i = 0; i < size; ++i)
					hash = (hash ^ static_cast<const uint8_t*>(data)[i]) * 0x100000001b3;
			};
			const auto add_path = [&](const fs::path& path) {
				const auto text = path.lexically_normal().native();
				add(text.data(), text.size() * sizeof(wchar_t) + 2);
			};
			for (const auto& mesh : mod.m_meshes) {
				// until the game's ranges are known, any vertex might be used
				std::vector<uint8_t> used(mesh.m_positions.size(), mesh.needs_game_triangles());
				for (const auto& part : mesh.m_parts) {
					if (!part.m_drawn || (part.m_indices.empty() && part.m_game_slices.empty() && !mesh.m_keep_unmatched))
						continue;
					add(&part.m_first_index, sizeof(part.m_first_index));
					if (part.m_indices.empty() && part.m_game_slices.empty()) // hiding a range differs from leaving it alone
						continue;
					const size_t slices = part.m_game_slices.size();
					add(&slices, sizeof(slices));
					for (const auto& slice : part.m_game_slices)
						add(slice.data(), slice.size() * sizeof(uint32_t));
					add(part.m_indices.data(), part.m_indices.size() * sizeof(uint32_t));
					for (const auto& file : part.m_textures)
						add_path(file);
					for (const uint32_t index : part.m_indices)
						used[index] = 1;
				}
				for (size_t i = 0; i < used.size(); ++i)
					if (used[i]) {
						add(&mesh.m_positions[i], sizeof(mesh.m_positions[i]));
						add(&mesh.m_blends[i], sizeof(mesh.m_blends[i]));
						if (mesh.m_keep_unmatched)
							add(&mesh.m_colors[i], sizeof(mesh.m_colors[i]));
						add(&mesh.m_uvs[i * mesh.m_uv_sets], sizeof(mesh.m_uvs[0]) * mesh.m_uv_sets);
					}
			}
			add_path(mod.m_face_diffuse);
			return hash;
		}

		// a comparison with the game leaves no replacement to convert. a partial mesh or a bad command is not a comparison
		bool bypasses_all(const fs::path& folder, const s_mod_text& text, const s_mod_ini& ini) {
			if (ini.m_meshes.empty() || std::ranges::any_of(text.m_inis, [&](const s_mod_ini& each) { return &each != &ini && !each.m_meshes.empty(); }))
				return false;
			s_problem ignored;
			fs::path diffuse;
			std::vector<s_problem> warnings;
			return c_mesh_reader(folder, ini.m_file, ini.m_ini, ini.m_variables, ignored).bypasses_meshes() &&
				c_mesh_reader(folder, ini.m_file, ini.m_ini, ini.m_variables, ignored).read_face(diffuse, warnings);
		}

		// keep unreadable choices except a binary switch back to the game with a readable default
		std::vector<uint8_t> find_hidden(const fs::path& folder, s_mod_text& text, s_mod_cache& cache) {
			const auto defaults = defaults_of(text);
			std::vector<uint8_t> hidden(defaults.size());
			if (std::ranges::none_of(text.m_inis, [](const auto& ini) { return !ini.m_wardrobe && !ini.m_toggles.empty(); }))
				return hidden;

			// option zero need not be the default. compare every choice with the same readable model
			uint64_t base = 0;
			{
				s_problem ignored;
				s_mod mod;
				if (!set_all(text, defaults) || !read_meshes(folder, text, {}, mod, ignored, &cache.m_files))
					return hidden;
				base = look_of(mod);
			}
			size_t next = 0;
			for (const auto& ini : text.m_inis)
				for (const auto& toggle : ini.m_toggles) {
					const size_t number = next++;
					if (ini.m_wardrobe) // a choice may only change another outfit
						continue;
					bool same = true;
					for (uint32_t option = 0; same && option < toggle.m_options.size(); ++option) {
						if (option == defaults[number])
							continue;
						auto all = defaults;
						all[number] = option;
						s_problem ignored;
						s_mod mod;
						if (!set_all(text, all))
							same = false;
						else if (read_meshes(folder, text, {}, mod, ignored, &cache.m_files))
							same = look_of(mod) == base;
						else
							same = toggle.m_options.size() == 2 && bypasses_all(folder, text, ini);
					}
					hidden[number] = same;
				}
			set_all(text, defaults);
			return hidden;
		}

		const std::vector<uint8_t>& hidden_of(const fs::path& folder, s_mod_text& text, s_mod_cache& cache) {
			if (!cache.m_hidden_known) {
				cache.m_hidden = find_hidden(folder, text, cache);
				cache.m_hidden_known = true;
			}
			return cache.m_hidden;
		}

		// the mod's textures that the converter takes over, as far as the default options show them
		bool check_textures(const fs::path& folder, const s_mod& mod, s_problem& problem) {
			std::map<fs::path, bool> srgb;
			for (const auto& mesh : mod.m_meshes)
				for (const auto& part : mesh.m_parts) {
					if (!part.m_drawn || (part.m_indices.empty() && part.m_game_slices.empty()))
						continue;
					for (const auto kind : { texture_kind::diffuse, texture_kind::light_map })
						if (const auto& file = part.m_textures[static_cast<size_t>(kind)]; !file.empty())
							srgb.emplace(file, kind == texture_kind::diffuse);
				}
			if (!mod.m_face_diffuse.empty())
				srgb.emplace(mod.m_face_diffuse, true);
			for (const auto& [file, is_srgb] : srgb) {
				const auto bytes = read_mod_file(folder, file, problem);
				if (!bytes || !read_dds(*bytes, mod_files::shown(file), is_srgb, problem, true))
					return false;
			}
			return true;
		}
	}

	std::optional<s_mod> read_mod(const fs::path& folder, std::span<const uint32_t> options, std::stop_token cancel, s_problem& problem, s_mod_cache* cache) {
		s_mod_cache own;
		auto& files = cache ? *cache : own;
		s_mod_text text;
		if (!read_text(folder, text, problem, &files.m_files))
			return std::nullopt;
		if (!text.m_mods.empty()) {
			problem = { problem_kind::not_supported, {}, 0, "there are several mods for the same character in this folder" };
			return std::nullopt;
		}
		s_mod mod;
		mod.m_warnings = std::move(text.m_warnings);
		if (toggle_count(text) && !files.m_hidden_known && options.empty() == false)
			hidden_of(folder, text, files);
		const auto hidden = files.m_hidden_known ? files.m_hidden : std::vector<uint8_t>(toggle_count(text));
		if (!choose(text, hidden, options, problem) || !read_meshes(folder, text, cancel, mod, problem, &files.m_files))
			return std::nullopt;
		return mod;
	}

	s_mod_info inspect_mod(const fs::path& folder, s_mod_cache* cache) {
		s_mod_cache own;
		auto& files = cache ? *cache : own;
		s_mod_info info;
		s_mod_text text;
		s_problem problem;
		if (!read_text(folder, text, problem, &files.m_files)) {
			info.m_problems.push_back(std::move(problem));
			return info;
		}
		if (!text.m_mods.empty()) {
			for (const auto& each : text.m_mods)
				info.m_mods.push_back(folder / each);
			return info;
		}
		const auto& hidden = hidden_of(folder, text, files);
		size_t next = 0;
		for (const auto& ini : text.m_inis) {
			info.m_meshes.insert(info.m_meshes.end(), ini.m_meshes.begin(), ini.m_meshes.end());
			for (const auto& toggle : ini.m_toggles) {
				if (hidden[next++])
					continue;
				info.m_variants.push_back(toggle.m_shown);
				if (ini.m_meshes.empty() && info.m_variants.back().m_name == "Variant")
					info.m_variants.back().m_name = "Face";
			}
		}
		s_mod mod;
		if (!choose(text, hidden, {}, problem) || !read_meshes(folder, text, {}, mod, problem, &files.m_files) || !check_textures(folder, mod, problem))
			info.m_problems.push_back(std::move(problem));
		info.m_problems.insert(info.m_problems.end(), std::make_move_iterator(text.m_warnings.begin()), std::make_move_iterator(text.m_warnings.end()));
		info.m_problems.insert(info.m_problems.end(), std::make_move_iterator(mod.m_warnings.begin()), std::make_move_iterator(mod.m_warnings.end()));
		return info;
	}
}
