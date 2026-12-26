// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/mod/mesh_reader.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <utility>

#include "core/mod/mod_files.h"
#include "core/mod/toggles.h"

#pragma fp_contract (off)

namespace rt_meshtool {
	static constexpr std::string_view override_word = "textureoverride";
	static constexpr uint64_t most_steps = 200'000, most_indices = 48'000'000, most_loaded = 1ull << 30;
	static constexpr size_t most_draws = 1024, most_vertices = 4'000'000, longest_condition = 500, most_components = 64;
	static constexpr int deepest_list = 8;

	static bool contains(std::string_view text, std::string_view part) { return text.find(part) != text.npos; }

	// they say when a section runs or how large a buffer is, not what is drawn
	static bool is_quiet(std::string_view key) {
		static constexpr std::string_view keys[] = { "hash", "match_first_index", "match_index_count", "match_vertex_count", "match_priority", "override_vertex_count", "override_byte_stride", "uav_byte_stride", "allow_duplicate_hash", "filter_index" };
		return std::ranges::find(keys, key) != std::end(keys);
	}

	// lists of the mod loader that only hand the textures to the game's shader
	static bool is_loader_list(std::string_view lower_name) {
		static constexpr std::string_view names[] = { "commandlist\\gimi\\settextures", "commandlist\\global\\orfix\\orfix", "commandlist\\global\\orfix\\nnfix" };
		return std::ranges::find(names, lower_name) != std::end(names);
	}

	static std::optional<texture_kind> kind_in(std::string_view lower_text) {
		static constexpr std::pair<std::string_view, texture_kind> kinds[] = {
			{ "diffuse", texture_kind::diffuse }, { "lightmap", texture_kind::light_map }, { "normalmap", texture_kind::normal_map }, { "materialmap", texture_kind::material_map },
		};
		for (const auto& [word, kind] : kinds)
			if (contains(lower_text, word))
				return kind;
		return std::nullopt;
	}

	static const s_ini_item* find_key(const std::vector<s_ini_item>& body, std::string_view key) {
		for (const auto& item : body) {
			if (item.m_branches.empty() && item.m_key == key)
				return &item;
			for (const auto& branch : item.m_branches)
				if (const auto* const found = find_key(branch.m_body, key))
					return found;
		}
		return nullptr;
	}

	c_mesh_reader::c_mesh_reader(const std::filesystem::path& folder, const std::filesystem::path& file, const s_ini& ini, ini_variables variables, s_problem& problem, mod_files::file_cache* cache)
		: m_folder(folder), m_file(file), m_ini(ini), m_variables(std::move(variables)), m_problem(problem), m_cache(cache) {}

	bool c_mesh_reader::refuse(uint32_t line, std::string detail, problem_kind kind) {
		m_problem = { kind, mod_files::shown(m_file), line, shortened(detail, 300) };
		return false;
	}

	bool c_mesh_reader::replaces_a_mesh(const s_ini& ini) {
		return std::ranges::any_of(ini.m_sections, [](const s_ini_section& section) { return find_key(section.m_body, "ib") != nullptr; });
	}

	static void find_lists(const s_ini& ini, const std::vector<s_ini_item>& body, std::set<const s_ini_section*>& lists) {
		for (const auto& item : body) {
			if (is_own_list(ini, item))
				lists.insert(ini.find(lower_case(item.m_value)));
			for (const auto& branch : item.m_branches)
				find_lists(ini, branch.m_body, lists);
		}
	}

	// also through other lists. asked for many sections, so it is found only once
	const std::set<const s_ini_section*>& c_mesh_reader::lists_that_set(std::string_view key) {
		if (const auto known = m_lists_that_set.find(key); known != m_lists_that_set.end())
			return known->second;
		std::map<const s_ini_section*, std::vector<const s_ini_section*>> callers;
		std::vector<const s_ini_section*> open;
		auto& result = m_lists_that_set[std::string(key)];
		for (const auto& section : m_ini.m_sections) {
			if (!lower_case(section.m_name).starts_with("commandlist"))
				continue;
			std::set<const s_ini_section*> called;
			find_lists(m_ini, section.m_body, called);
			for (const auto* const each : called)
				callers[each].push_back(&section);
			if (find_key(section.m_body, key) && result.insert(&section).second)
				open.push_back(&section);
		}
		while (!open.empty()) {
			const auto* const next = open.back();
			open.pop_back();
			for (const auto* const each : callers[next])
				if (result.insert(each).second)
					open.push_back(each);
		}
		return result;
	}

	// also in the lists that the body runs
	bool c_mesh_reader::sets(const std::vector<s_ini_item>& body, std::string_view key) {
		if (find_key(body, key))
			return true;
		const auto& lists = lists_that_set(key);
		if (lists.empty())
			return false;
		std::set<const s_ini_section*> called;
		find_lists(m_ini, body, called);
		return std::ranges::any_of(called, [&](const s_ini_section* each) { return lists.contains(each); });
	}

	bool c_mesh_reader::find_hash(const s_ini_section& section, std::optional<uint32_t>& hash) {
		const auto* const item = find_key(section.m_body, "hash");
		if (!item)
			return refuse(section.m_line, "[" + section.m_name + "] has no hash");
		const auto& text = item->m_value;
		uint32_t value = 0;
		const auto result = std::from_chars(text.data(), text.data() + text.size(), value, 16);
		if (text.empty() || text.size() > 8 || result.ec != std::errc{} || result.ptr != text.data() + text.size())
			return refuse(item->m_line, "the hash of a buffer has 8 digits from 0 to f");
		hash = value;
		return true;
	}

	bool c_mesh_reader::find_first_index(const s_ini_section& section, uint32_t& first) {
		first = 0;
		const auto* const item = find_key(section.m_body, "match_first_index");
		if (!item)
			return true;
		const auto value = whole_number_in(item->m_value);
		if (!value)
			return refuse(item->m_line, "match_first_index is no whole number");
		first = *value;
		return true;
	}

	bool c_mesh_reader::find_components(std::vector<s_component>& components) {
		for (const auto& section : m_ini.m_sections) {
			const auto lower = lower_case(section.m_name);
			constexpr std::string_view end = "position";
			if (!lower.starts_with(override_word) || !lower.ends_with(end) || lower.size() < override_word.size() + end.size() || !sets(section.m_body, "vb0"))
				continue;
			s_component component;
			component.m_mesh.m_name = shortened(std::string_view(section.m_name).substr(override_word.size(), section.m_name.size() - override_word.size() - end.size()));
			if (components.size() == most_components)
				return refuse(section.m_line, "it replaces too many meshes");
			const auto start = lower.substr(0, lower.size() - end.size());
			component.m_position = &section;
			component.m_blend = m_ini.find(start + "blend");
			component.m_texcoord = m_ini.find(start + "texcoord");
			component.m_index = m_ini.find(start + "ib");
			for (const auto& [part, name] : { std::pair(component.m_blend, "Blend"), std::pair(component.m_texcoord, "Texcoord") })
				if (!part)
					return refuse(section.m_line, "there is no [TextureOverride" + component.m_mesh.m_name + name + "] beside this section");

			auto& hashes = component.m_mesh.m_hashes;
			if (!find_hash(section, hashes.m_position) || !find_hash(*component.m_blend, hashes.m_blend) || !find_hash(*component.m_texcoord, hashes.m_texcoord))
				return false;
			if (!component.m_index) {
				components.push_back(std::move(component));
				continue;
			}
			if (!find_hash(*component.m_index, hashes.m_index))
				return false;
			for (const auto& part : m_ini.m_sections) {
				if (&part == component.m_index || !lower_case(part.m_name).starts_with(override_word) || !find_key(part.m_body, "hash"))
					continue;
				const auto text = lower_case(find_key(part.m_body, "hash")->m_value);
				if (text != lower_case(find_key(component.m_index->m_body, "hash")->m_value))
					continue;
				uint32_t first = 0;
				if (!find_first_index(part, first))
					return false;
				component.m_parts.push_back(&part);
				component.m_mesh.m_first_indices.push_back(first);
			}
			if (component.m_parts.empty())
				return refuse(component.m_index->m_line, component.m_mesh.m_name + " draws nothing");
			auto& firsts = component.m_mesh.m_first_indices;
			std::ranges::sort(firsts);
			firsts.erase(std::unique(firsts.begin(), firsts.end()), firsts.end());
			components.push_back(std::move(component));
		}

		for (const auto& section : m_ini.m_sections) {
			if (!lower_case(section.m_name).starts_with(override_word) || !sets(section.m_body, "ib"))
				continue;
			const auto* const item = find_key(section.m_body, "ib");
			const bool known = std::ranges::any_of(components, [&](const s_component& each) { return each.m_index == &section || std::ranges::find(each.m_parts, &section) != each.m_parts.end(); });
			if (!known && !(item && lower_case(item->m_value) == "null"))
				return refuse(section.m_line, "[" + section.m_name + "] replaces triangles, but no section replaces the positions that belong to them");
		}
		return !components.empty() || refuse(0, "no section replaces the positions of a mesh");
	}

	std::optional<std::vector<s_replaced_mesh>> c_mesh_reader::describe() {
		std::vector<s_component> components;
		if (!find_components(components))
			return std::nullopt;
		std::vector<s_replaced_mesh> meshes;
		for (auto& each : components)
			meshes.push_back(std::move(each.m_mesh));
		return meshes;
	}

	bool c_mesh_reader::find_resource(const std::string& name, uint32_t line, s_resource& resource) {
		auto lower = lower_case(trimmed(name));
		for (const std::string_view word : { "ref ", "copy " })
			if (lower.starts_with(word))
				lower = trimmed(std::string_view(lower).substr(word.size()));
		const auto* const section = lower.starts_with("resource") ? m_ini.find(lower) : nullptr;
		if (!section)
			return refuse(line, "'" + shortened(name) + "' is no resource of this file");
		const auto* const file = find_key(section->m_body, "filename");
		if (!file)
			return refuse(section->m_line, "[" + section->m_name + "] names no file");
		const auto path = mod_files::inside(m_file, file->m_value);
		if (!path)
			return refuse(file->m_line, "this file lies outside of the mod's folder");
		if (mod_files::state_of(m_folder, *path) == mod_files::file_state::missing) {
			m_problem = { problem_kind::file_missing, mod_files::shown(*path), 0, "named in " + mod_files::shown(m_file) + ", line " + std::to_string(file->m_line) };
			return false;
		}
		resource.m_file = *path;
		resource.m_line = file->m_line;
		if (const auto* const item = find_key(section->m_body, "stride"))
			resource.m_stride = item->m_value;
		if (const auto* const item = find_key(section->m_body, "format"))
			resource.m_format = lower_case(item->m_value);
		return true;
	}

	std::optional<std::vector<uint8_t>> c_mesh_reader::load(const s_resource& resource) {
		auto content = mod_files::read(m_folder, resource.m_file, mod_files::largest_file, m_problem, m_cache);
		if (content && (m_loaded += content->size()) > most_loaded) {
			refuse(resource.m_line, "its buffers are too large");
			return std::nullopt;
		}
		return content;
	}

	bool c_mesh_reader::set_texture(const s_ini_item& item, std::string_view slot, s_state& state) {
		if (lower_case(item.m_value) == "null")
			return true;
		s_resource resource;
		if (!find_resource(item.m_value, item.m_line, resource))
			return false;
		std::optional<texture_kind> kind;
		if (!slot.starts_with("ps-t"))
			kind = kind_in(slot);
		if (!kind)
			kind = kind_in(lower_case(mod_files::shown(resource.m_file.filename())));
		if (!kind)
			kind = kind_in(lower_case(item.m_value));
		if (kind) // others are shadow ramps and the like, which the game keeps
			state.m_textures[static_cast<size_t>(*kind)] = resource.m_file;
		return true;
	}

	bool c_mesh_reader::run_if(const s_ini_item& item, s_state& state, const std::string& condition, bool on, int depth) {
		const s_state before = state;
		bool done = false;
		std::string failed;
		for (const auto& branch : item.m_branches) {
			double value = 1.;
			if (branch.m_condition && !done && on) {
				std::string error;
				const auto result = evaluate(*branch.m_condition, m_variables, error);
				if (!result)
					return refuse(branch.m_line, std::move(error));
				value = *result;
			}
			const bool taken = on && !done && value != 0.;
			done |= taken;

			auto text = branch.m_condition ? *branch.m_condition : failed;
			if (failed.size() < longest_condition && branch.m_condition)
				failed += (failed.empty() ? "not (" : " and not (") + *branch.m_condition + ")";
			if (!condition.empty())
				text = condition + " and " + text;
			text = shortened(text, longest_condition);

			auto inside = before;
			if (taken) {
				if (!run(branch.m_body, inside, text, true, depth))
					return false;
				state = std::move(inside);
			} else {
				// only to know what else there is. a choice that cannot be converted is refused when it is chosen
				const auto kept = m_problem;
				if (!run(branch.m_body, inside, text, false, depth)) {
					if (m_steps > most_steps)
						return false;
					m_problem = kept;
				}
			}
		}
		if (m_known_ifs.insert(&item).second)
			for (const auto& branch : item.m_branches)
				m_buffers_switch |= sets(branch.m_body, "vb0") || sets(branch.m_body, "vb1");
		return true;
	}

	bool c_mesh_reader::run_command(const s_ini_item& item, s_state& state, const std::string& condition, bool on, int depth) {
		std::string_view key = item.m_key;
		const auto value = lower_case(item.m_value);
		if (key.starts_with("pre "))
			key.remove_prefix(4);
		if (key.starts_with("local "))
			key.remove_prefix(6);
		if (key.starts_with("post $") || is_quiet(key))
			return true;
		if (key.starts_with('$')) {
			std::string error;
			const auto result = evaluate(item.m_value, m_variables, error);
			if (on && result)
				m_variables[std::string(key)] = *result;
			else if (on)
				m_variables.erase(std::string(key)); // refused where something depends on it
			return true;
		}
		if (key == "handling" && value == "skip") {
			state.m_skips = true;
			return true;
		}
		if (key == "vb0" || key == "vb1" || key == "ib" || key == "draw") {
			(key == "vb0" ? state.m_positions : key == "vb1" ? state.m_blends : key == "ib" ? state.m_indices : state.m_draw) = s_place{ item.m_value, item.m_line };
			return true;
		}
		constexpr std::string_view loader = "resource\\gimi\\";
		const bool slot = key.starts_with("ps-t") && whole_number_in(key.substr(4));
		if (slot || (key.starts_with(loader) && kind_in(key)))
			return set_texture(item, slot ? key : key.substr(loader.size()), state);
		if (key == "run" && is_loader_list(value))
			return true;
		if (key == "run" && is_own_list(m_ini, item)) {
			if (depth >= deepest_list)
				return refuse(item.m_line, "command lists call each other too often");
			return run(m_ini.find(value)->m_body, state, condition, on, depth + 1);
		}
		if (key == "drawindexed" || key == "drawindexedinstanced") {
			auto range = item.m_value;
			if (key == "drawindexedinstanced") {
				// count, instances, first, base, first instance
				std::array<std::string, 5> numbers;
				size_t count = 0;
				for (std::string_view rest = value; count < 5; ++count) {
					const size_t comma = rest.find(',');
					numbers[count] = trimmed(rest.substr(0, comma));
					if (comma == rest.npos)
						break;
					rest.remove_prefix(comma + 1);
				}
				if (count != 4 || (numbers[1] != "instance_count" && numbers[1] != "1") || (numbers[4] != "first_instance" && numbers[4] != "0"))
					return refuse(item.m_line, "cannot read '" + shortened(item.m_value) + "'");
				range = numbers[0] + "," + numbers[2] + "," + numbers[3];
			}
			if (m_draws.size() >= most_draws)
				return refuse(item.m_line, "it draws too many pieces");
			m_draws.push_back({ state, condition, std::move(range), item.m_line, on });
			return true;
		}
		// what changes the shape cannot be left out. the rest sets shaders, effects and the like, which a converted model has not
		const bool shapes = key.starts_with("vb") || key.starts_with("draw") || key.starts_with("dispatch") || key == "handling" || key.starts_with("vs-t") || key.starts_with("cs-");
		if (shapes)
			return refuse(item.m_line, "does not understand '" + shortened(item.m_key + (item.m_value.empty() ? "" : " = ") + item.m_value, 120) + "'");
		if (on && m_left_out.size() < 20 && std::ranges::find(m_left_out, item.m_line, &s_left_out::m_line) == m_left_out.end())
			m_left_out.push_back({ item.m_line, shortened(item.m_key + (item.m_value.empty() ? "" : " = ") + item.m_value, 80) });
		return true;
	}

	bool c_mesh_reader::run(const std::vector<s_ini_item>& body, s_state& state, const std::string& condition, bool on, int depth) {
		for (const auto& item : body) {
			if (++m_steps > most_steps)
				return refuse(item.m_line, "it runs too many commands");
			if (!(item.m_branches.empty() ? run_command(item, state, condition, on, depth) : run_if(item, state, condition, on, depth)))
				return false;
		}
		return true;
	}

	// for sections that must not draw
	bool c_mesh_reader::run_section(const s_ini_section& section, s_state& state) {
		m_draws.clear();
		if (!run(section.m_body, state, {}, true, 0))
			return false;
		if (!m_draws.empty())
			return refuse(m_draws[0].m_line, "[" + section.m_name + "] draws triangles itself");
		return true;
	}

	bool c_mesh_reader::read_buffer(const std::optional<s_place>& place, const s_ini_section& section, std::string_view what, std::span<const uint32_t> strides, std::vector<uint8_t>& bytes, uint32_t& stride) {
		if (!place)
			return refuse(section.m_line, "[" + section.m_name + "] sets no buffer with " + std::string(what));
		s_resource resource;
		if (!find_resource(place->m_value, place->m_line, resource))
			return false;
		const auto wanted = whole_number_in(resource.m_stride);
		if (!wanted || std::ranges::find(strides, *wanted) == strides.end())
			return refuse(resource.m_line, "the buffer with " + std::string(what) + " has " + (wanted ? std::to_string(*wanted) + " bytes for each vertex, which this program does not know" : "no stride"));
		stride = *wanted;
		auto content = load(resource);
		if (!content)
			return false;
		bytes = std::move(*content);
		const auto damaged = [&](std::string detail) {
			m_problem = { problem_kind::file_damaged, mod_files::shown(resource.m_file), 0, std::move(detail) };
			return false;
		};
		if (bytes.size() < stride)
			return damaged("it has not one whole vertex of " + std::to_string(stride) + " bytes");
		bytes.resize(bytes.size() / stride * stride); // the game reads whole vertices only
		return bytes.size() / stride <= most_vertices || refuse(resource.m_line, "it has more than " + std::to_string(most_vertices / 1'000'000) + " million vertices");
	}

	bool c_mesh_reader::check_vertices(const s_component& component, const s_mod_mesh& mesh) {
		const auto damaged = [&](const char* detail) { return refuse(component.m_position->m_line, mesh.m_name + ": " + detail, problem_kind::file_damaged); };
		const auto finite = [](const auto& values) { return std::ranges::all_of(values, [](float each) { return std::isfinite(each); }); };
		for (const auto& each : mesh.m_positions)
			if (!finite(each.m_position) || !finite(each.m_normal) || !finite(each.m_tangent))
				return damaged("a position holds something that is no number");
		for (const auto& each : mesh.m_uvs)
			if (!finite(each))
				return damaged("a texture coordinate holds something that is no number");
		for (const auto& each : mesh.m_blends) {
			const auto& weights = each.m_weights;
			const float sum = weights[0] + weights[1] + weights[2] + weights[3];
			// a vertex without any weight is given one after the triangles are known
			if (!finite(weights) || !std::isfinite(sum) || std::ranges::min(weights) < 0.f)
				return damaged("a vertex has a negative weight");
			for (size_t i = 0; i < 4; ++i)
				if (weights[i] > 0.f && each.m_bones[i] < 0)
					return damaged("the number of a bone is negative");
		}
		return true;
	}

	bool c_mesh_reader::read_vertices(const s_component& component, const s_state& position, s_mod_mesh& mesh) {
		static constexpr uint32_t position_strides[] = { 40 }, blend_strides[] = { 32 }, texcoord_strides[] = { 12, 20, 28 };
		s_state blend, texcoord;
		if (!run_section(*component.m_blend, blend) || !run_section(*component.m_texcoord, texcoord))
			return false;

		std::vector<uint8_t> bytes;
		uint32_t stride = 0;
		if (!read_buffer(position.m_positions, *component.m_position, "positions", position_strides, bytes, stride))
			return false;
		const size_t count = bytes.size() / stride;
		mesh.m_positions.resize(count);
		std::memcpy(mesh.m_positions.data(), bytes.data(), bytes.size());

		// the game reads zeros behind the end of a buffer, a triangle there would collapse. only what all buffers have is used
		size_t usable = count;
		const auto same_count = [&](const s_ini_section&, size_t other) {
			usable = (std::min)(usable, other);
			return true;
		};
		if (!read_buffer(blend.m_blends, *component.m_blend, "weights", blend_strides, bytes, stride) || !same_count(*component.m_blend, bytes.size() / stride))
			return false;
		mesh.m_blends.resize(count);
		std::memcpy(mesh.m_blends.data(), bytes.data(), (std::min)(bytes.size(), count * sizeof(s_blend_vertex)));

		if (!read_buffer(texcoord.m_blends, *component.m_texcoord, "texture coordinates", texcoord_strides, bytes, stride) || !same_count(*component.m_texcoord, bytes.size() / stride))
			return false;
		mesh.m_uv_sets = (stride - 4) / 8;
		mesh.m_colors.resize(count);
		mesh.m_uvs.resize(count * mesh.m_uv_sets);
		for (size_t i = 0; i < count && i < bytes.size() / stride; ++i) {
			std::memcpy(&mesh.m_colors[i], bytes.data() + i * stride, 4);
			std::memcpy(&mesh.m_uvs[i * mesh.m_uv_sets], bytes.data() + i * stride + 4, stride - 4);
		}

		// the importer often counts a few more than the buffer has, the game skins as many as both have
		if (blend.m_draw) {
			const std::string_view range = blend.m_draw->m_value;
			const size_t comma = range.find(',');
			const auto drawn = whole_number_in(range.substr(0, comma)), first = comma == range.npos ? std::nullopt : whole_number_in(range.substr(comma + 1));
			if (!drawn || !first)
				return refuse(blend.m_draw->m_line, "cannot read what is drawn in '" + shortened(range) + "'");
			if (*first != 0)
				return refuse(blend.m_draw->m_line, "it skins only the vertices from " + std::to_string(*first) + " on");
			usable = (std::min)(usable, size_t{ *drawn });
		}
		if (usable < count) {
			mesh.m_positions.resize(usable);
			mesh.m_blends.resize(usable);
			mesh.m_colors.resize(usable);
			mesh.m_uvs.resize(usable * mesh.m_uv_sets);
		}
		return check_vertices(component, mesh);
	}

	bool c_mesh_reader::read_indices(const s_draw& draw, uint32_t vertices, std::vector<uint32_t>& indices) {
		if (!draw.m_state.m_indices || lower_case(draw.m_state.m_indices->m_value) == "null")
			return refuse(draw.m_line, "it draws the game's own triangles with the vertices of the mod");
		s_resource resource;
		if (!find_resource(draw.m_state.m_indices->m_value, draw.m_state.m_indices->m_line, resource))
			return false;
		auto file = m_index_files.find(resource.m_file);
		if (file == m_index_files.end()) {
			const bool wide = resource.m_format.ends_with("r32_uint");
			if (!wide && !resource.m_format.ends_with("r16_uint"))
				return refuse(resource.m_line, "the index format '" + shortened(resource.m_format) + "' is not known");
			const auto bytes = load(resource);
			if (!bytes)
				return false;
			std::vector<uint32_t> all(bytes->size() / (wide ? 4 : 2));
			if (wide) {
				std::memcpy(all.data(), bytes->data(), all.size() * 4);
			} else {
				for (size_t i = 0; i < all.size(); ++i)
					all[i] = (*bytes)[2 * i] | (*bytes)[2 * i + 1] << 8;
			}
			file = m_index_files.emplace(resource.m_file, std::move(all)).first;
		}
		const auto& all = file->second;

		uint64_t count = all.size(), start = 0, base = 0;
		if (lower_case(trimmed(draw.m_range)) != "auto") {
			std::array<uint64_t*, 3> numbers{ &count, &start, &base };
			std::string_view rest = draw.m_range;
			for (size_t i = 0; i < 3; ++i) {
				const size_t comma = rest.find(',');
				const auto value = whole_number_in(rest.substr(0, comma));
				if (!value || (i < 2) == (comma == rest.npos))
					return refuse(draw.m_line, "cannot read what is drawn in '" + shortened(draw.m_range) + "'");
				*numbers[i] = *value;
				rest.remove_prefix(comma == rest.npos ? rest.size() : comma + 1);
			}
		}
		// the game reads zeros behind the end, which makes triangles without a surface
		if (start + count > all.size() || count % 3) {
			const uint64_t kept = start < all.size() ? (std::min)(count, all.size() - start) / 3 * 3 : 0;
			if (!kept)
				return refuse(draw.m_line, "it draws " + std::to_string(count) + " indices from " + std::to_string(start) + ", but " + mod_files::shown(resource.m_file) + " has " + std::to_string(all.size()));
			if (std::ranges::find(m_cut_draws, draw.m_line) == m_cut_draws.end())
				m_cut_draws.push_back(draw.m_line);
			count = kept;
		}
		if ((m_index_count += count) > most_indices)
			return refuse(draw.m_line, "it draws too many triangles");
		indices.reserve(indices.size() + static_cast<size_t>(count));
		for (size_t i = 0; i < count; ++i) {
			const uint64_t index = all[static_cast<size_t>(start) + i] + base;
			if (index >= vertices)
				return refuse(draw.m_line, "a triangle uses vertex " + std::to_string(index) + " of " + std::to_string(vertices));
			indices.push_back(static_cast<uint32_t>(index));
		}
		return true;
	}

	// "$Skirt == 1" to "Skirt", else the condition without blanks
	static std::string piece_name(std::string_view condition) {
		const auto names = variables_in(condition);
		if (condition.starts_with('$') && names.size() == 1) {
			const auto rest = trimmed(condition.substr(names[0].size()));
			if (rest.empty() || (rest.starts_with("==") && trimmed(rest.substr(2)) == "1"))
				return names[0].substr(1);
		}
		std::string text(condition);
		std::erase_if(text, [](char each) { return each == '$' || each == ' '; });
		return text;
	}

	bool c_mesh_reader::read_parts(const s_ini_section& section, bool rest_is_hidden, s_mod_mesh& mesh) {
		s_state state;
		m_draws.clear();
		if (!run(section.m_body, state, {}, true, 0))
			return false;
		s_mod_part base;
		base.m_name = shortened(std::string_view(section.m_name).substr(override_word.size()));
		if (!find_first_index(section, base.m_first_index))
			return false;
		base.m_textures = state.m_textures;

		const bool hides = state.m_indices && lower_case(state.m_indices->m_value) == "null";
		if (m_draws.empty() && state.m_indices && !hides && !state.m_skips)
			m_draws.push_back({ state, {}, "auto", state.m_indices->m_line, true });
		const bool any_on = std::ranges::any_of(m_draws, &s_draw::m_on);
		if (!any_on && !hides && !state.m_skips && !rest_is_hidden && m_draws.empty())
			return refuse(section.m_line, "[" + section.m_name + "] keeps the game's triangles, but the mod replaces their vertices");

		std::vector<s_mod_part> pieces;
		if (!any_on)
			pieces.push_back(base); // hidden
		const auto vertices = static_cast<uint32_t>(mesh.m_positions.size());
		std::optional<size_t> plain;
		for (const auto& draw : m_draws) {
			if (!draw.m_on && m_buffers_switch)
				continue;
			std::vector<uint32_t> indices;
			const auto kept = m_problem;
			if (!read_indices(draw, vertices, indices)) {
				if (draw.m_on || m_index_count > most_indices)
					return false;
				m_problem = kept;
				continue;
			}
			const auto same = std::ranges::find_if(pieces, [&](const s_mod_part& each) {
				return each.m_condition == draw.m_condition && each.m_drawn == draw.m_on && each.m_textures == draw.m_state.m_textures && (any_on || &each != &pieces[0]);
			});
			if (same != pieces.end()) {
				same->m_indices.insert(same->m_indices.end(), indices.begin(), indices.end());
				continue;
			}
			auto piece = base;
			if (!draw.m_condition.empty())
				piece.m_name += "." + piece_name(draw.m_condition);
			else if (plain)
				piece.m_name += "." + std::to_string(pieces.size() + 1);
			else
				plain = pieces.size();
			piece.m_indices = std::move(indices);
			piece.m_textures = draw.m_state.m_textures;
			piece.m_condition = draw.m_condition;
			piece.m_drawn = draw.m_on;
			pieces.push_back(std::move(piece));
		}
		if (plain) // what is always drawn comes first
			std::rotate(pieces.begin(), pieces.begin() + static_cast<ptrdiff_t>(*plain), pieces.begin() + static_cast<ptrdiff_t>(*plain) + 1);
		mesh.m_parts.insert(mesh.m_parts.end(), std::make_move_iterator(pieces.begin()), std::make_move_iterator(pieces.end()));
		return true;
	}

	// from the triangles around them, also from those that a toggle hides
	static void repair_normals(s_mod_mesh& mesh) {
		std::vector<uint8_t> flat(mesh.m_positions.size());
		bool any = false;
		for (size_t i = 0; i < flat.size(); ++i) {
			const auto& normal = mesh.m_positions[i].m_normal;
			flat[i] = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]) < .5f;
			any |= flat[i] != 0;
		}
		if (!any)
			return;

		std::vector<std::array<double, 3>> sums(flat.size());
		for (const auto& part : mesh.m_parts)
			for (size_t corner = 0; corner < 3; ++corner) // all first corners, then the second ones: the order decides the last bit
				for (size_t i = 0; i < part.m_indices.size(); i += 3) {
					const uint32_t vertex = part.m_indices[i + corner];
					if (!flat[vertex])
						continue;
					double u[3], v[3];
					for (size_t axis = 0; axis < 3; ++axis) {
						const double from = mesh.m_positions[part.m_indices[i]].m_position[axis];
						u[axis] = mesh.m_positions[part.m_indices[i + 1]].m_position[axis] - from;
						v[axis] = mesh.m_positions[part.m_indices[i + 2]].m_position[axis] - from;
					}
					auto& sum = sums[vertex];
					sum[0] += u[1] * v[2] - u[2] * v[1];
					sum[1] += u[2] * v[0] - u[0] * v[2];
					sum[2] += u[0] * v[1] - u[1] * v[0];
				}
		for (size_t i = 0; i < flat.size(); ++i) {
			if (!flat[i])
				continue;
			const auto& sum = sums[i];
			const double length = std::sqrt(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]);
			auto& normal = mesh.m_positions[i].m_normal;
			normal = { 0.f, 1.f, 0.f };
			if (length > 0. && std::isfinite(length))
				for (size_t axis = 0; axis < 3; ++axis)
					normal[axis] = static_cast<float>(sum[axis] / (std::max)(length, 1e-30));
		}
	}

	static bool has_no_weight(const s_blend_vertex& vertex) {
		return vertex.m_weights[0] + vertex.m_weights[1] + vertex.m_weights[2] + vertex.m_weights[3] <= 0.f;
	}

	// what the importer leaves at the feet: the weights of the nearest vertex of the same triangles, or of the nearest of all
	static size_t give_weights(s_mod_mesh& mesh) {
		constexpr size_t most_searched = 100'000'000; // pairs of vertices
		std::vector<uint32_t> lacking;
		for (uint32_t i = 0; i < mesh.m_blends.size(); ++i)
			if (has_no_weight(mesh.m_blends[i]))
				lacking.push_back(i);
		if (lacking.empty())
			return 0;
		const auto distance = [&](uint32_t a, uint32_t b) {
			double sum = 0.;
			for (size_t axis = 0; axis < 3; ++axis) {
				const double step = double{ mesh.m_positions[a].m_position[axis] } - mesh.m_positions[b].m_position[axis];
				sum += step * step;
			}
			return sum;
		};
		std::vector<uint32_t> best(mesh.m_blends.size(), ~0u);
		for (const auto& part : mesh.m_parts)
			for (size_t i = 0; i + 2 < part.m_indices.size(); i += 3)
				for (size_t corner = 0; corner < 3; ++corner) {
					const uint32_t vertex = part.m_indices[i + corner];
					if (!has_no_weight(mesh.m_blends[vertex]))
						continue;
					for (size_t other = 1; other < 3; ++other) {
						const uint32_t near = part.m_indices[i + (corner + other) % 3];
						if (!has_no_weight(mesh.m_blends[near]) && (best[vertex] == ~0u || distance(vertex, near) < distance(vertex, best[vertex])))
							best[vertex] = near;
					}
				}
		const bool search_all = lacking.size() * mesh.m_blends.size() <= most_searched;
		size_t given = 0;
		for (const uint32_t vertex : lacking) {
			if (best[vertex] == ~0u && search_all) // in no triangle with a weighted vertex
				for (uint32_t other = 0; other < mesh.m_blends.size(); ++other)
					if (!has_no_weight(mesh.m_blends[other]) && (best[vertex] == ~0u || distance(vertex, other) < distance(vertex, best[vertex])))
						best[vertex] = other;
			if (best[vertex] == ~0u)
				return ~size_t{ 0 };
			mesh.m_blends[vertex] = mesh.m_blends[best[vertex]];
			++given;
		}
		return given;
	}

	std::optional<size_t> repair_vertices(s_mod_mesh& mesh) {
		repair_normals(mesh);
		const size_t given = give_weights(mesh);
		return given == ~size_t{ 0 } ? std::nullopt : std::optional(given);
	}

	bool c_mesh_reader::read(std::stop_token cancel, std::vector<s_mod_mesh>& meshes, std::vector<s_problem>& warnings) {
		std::vector<s_component> components;
		if (!find_components(components))
			return false;

		// a position section runs before any part is drawn, what it sets is what a toggle's condition sees
		std::vector<s_state> positions(components.size());
		for (size_t i = 0; i < components.size(); ++i)
			if (!run_section(*components[i].m_position, positions[i]))
				return false;

		for (size_t i = 0; i < components.size(); ++i) {
			if (cancel.stop_requested())
				return false;
			const auto& component = components[i];
			s_mod_mesh mesh;
			mesh.m_name = component.m_mesh.m_name;
			mesh.m_hashes = component.m_mesh.m_hashes;
			if (!read_vertices(component, positions[i], mesh))
				return false;
			if (!component.m_index) {
				mesh.m_game_triangles = true;
				meshes.push_back(std::move(mesh));
				continue;
			}

			s_state index;
			m_draws.clear();
			if (!run(component.m_index->m_body, index, {}, true, 0))
				return false;
			mesh.m_hides_rest = index.m_skips && m_draws.empty();
			for (const auto* const part : component.m_parts) {
				const size_t known = mesh.m_parts.size();
				if (cancel.stop_requested() || !read_parts(*part, mesh.m_hides_rest, mesh))
					return false;
				const auto bare = std::find_if(mesh.m_parts.begin() + static_cast<ptrdiff_t>(known), mesh.m_parts.end(), [](const s_mod_part& each) {
					return each.m_drawn && !each.m_indices.empty() && each.m_textures[static_cast<size_t>(texture_kind::diffuse)].empty();
				});
				if (bare != mesh.m_parts.end())
					warnings.push_back({ problem_kind::not_supported, mod_files::shown(m_file), part->m_line, bare->m_name + " brings no diffuse texture, the one of the game stays", false });
			}
			std::ranges::stable_sort(mesh.m_parts, {}, &s_mod_part::m_first_index);
			if (const auto given = repair_vertices(mesh); !given)
				return refuse(component.m_position->m_line, mesh.m_name + ": some vertices hang on no bone, and no vertex near them does", problem_kind::file_damaged);
			else if (*given)
				warnings.push_back({ problem_kind::file_damaged, mod_files::shown(m_file), component.m_blend->m_line,
					mesh.m_name + ": " + std::to_string(*given) + " vertices hang on no bone, they move with the nearest one now", false });
			m_index_files.clear();
			meshes.push_back(std::move(mesh));
		}
		const auto subject = mod_files::shown(m_file);
		for (const auto& each : m_left_out)
			warnings.push_back({ problem_kind::not_supported, subject, each.m_line, "'" + each.m_command + "' is left out, it does not change the shape", false });
		for (const uint32_t line : m_cut_draws)
			warnings.push_back({ problem_kind::file_damaged, subject, line, "it draws more triangles than its index file has, those are left out", false });
		return true;
	}

	bool c_mesh_reader::is_face_section(std::string_view lower_name) {
		return lower_name.starts_with(override_word) && lower_name.ends_with("faceheaddiffuse");
	}

	bool c_mesh_reader::read_face(std::filesystem::path& diffuse, std::vector<s_problem>& warnings) {
		const auto section = std::ranges::find_if(m_ini.m_sections, [](const s_ini_section& each) { return is_face_section(lower_case(each.m_name)); });
		if (section == m_ini.m_sections.end())
			return true;
		// other commands in it do not matter, the face's mesh stays
		const auto walk = [&](const auto& self, const std::vector<s_ini_item>& body) -> bool {
			for (const auto& item : body) {
				for (const auto& branch : item.m_branches) {
					std::string error;
					const auto holds = branch.m_condition ? evaluate(*branch.m_condition, m_variables, error) : std::optional(1.);
					if (!holds)
						return refuse(branch.m_line, std::move(error));
					if (*holds == 0.)
						continue;
					if (!self(self, branch.m_body))
						return false;
					break;
				}
				const auto& key = item.m_key;
				if (key == "resource\\gimi\\lightmap")
					warnings.push_back({ problem_kind::not_supported, mod_files::shown(m_file), item.m_line, "the light map of the face is left out, the game uses it for several characters", false });
				if ((key != "this" && key != "ps-t0" && key != "resource\\gimi\\diffuse") || lower_case(item.m_value) == "null")
					continue;
				s_resource resource;
				if (!find_resource(item.m_value, item.m_line, resource))
					return false;
				diffuse = resource.m_file;
			}
			return true;
		};
		return walk(walk, section->m_body);
	}
}
