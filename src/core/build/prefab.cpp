// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/build/prefab.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

namespace rt_meshtool {
	static constexpr size_t materials_offset = 80; // in the object of a renderer
	static constexpr size_t levels_offset = 20;    // in the object that lists the levels
	static constexpr size_t reference_size = 12;
	static constexpr size_t most_materials = 64, most_bones = 1024, most_levels = 8;

	static s_reference read_reference(c_reader& reader) {
		s_reference result;
		result.m_file = reader.read<int32_t>();
		result.m_id = reader.read<int64_t>();
		return result;
	}

	static s_reference reference_at(byte_view object, size_t offset) {
		c_reader reader(object, offset);
		return read_reference(reader);
	}

	static std::string read_name(byte_view object, size_t offset) {
		c_reader reader(object, offset);
		const auto text = reader.view(reader.read<uint32_t>());
		return { reinterpret_cast<const char*>(text.data()), text.size() };
	}

	namespace {
		struct s_node {
			int64_t m_object = 0;
			int64_t m_parent = 0;
		};
		struct s_part {
			std::string m_name;
			bool m_active = false;
		};
	}

	static s_part read_part(byte_view object) {
		c_reader reader(object);
		const size_t components = reader.read<uint32_t>();
		require_data(components <= reader.left() / reference_size, "an object has more parts than fit into it");
		reader.skip(reference_size * components + sizeof(uint32_t)); // and the layer
		s_part part;
		part.m_name = read_name(object, reader.position());
		reader.skip(sizeof(uint32_t) + part.m_name.size());
		reader.skip((4 - reader.position() % 4) % 4 + sizeof(uint16_t)); // and the tag
		part.m_active = reader.read<uint8_t>() != 0;
		return part;
	}

	static s_node read_node(byte_view object) {
		c_reader reader(object);
		s_node node{ read_reference(reader).m_id };
		reader.skip(10 * sizeof(float)); // rotation, position, scale
		const size_t children = reader.read<uint32_t>();
		require_data(children <= reader.left() / reference_size, "an object has more children than fit into it");
		reader.skip(reference_size * children);
		node.m_parent = read_reference(reader).m_id;
		return node;
	}

	static std::vector<std::optional<uint32_t>> find_externals(const c_game& game, const s_serialized_file& file, uint32_t owner) {
		std::unordered_map<std::string, uint32_t> names;
		for (const uint32_t bundle : game.dependencies(owner))
			if (game.row(bundle))
				names.emplace(game.cab(bundle), bundle);
		std::vector<std::optional<uint32_t>> result;
		for (const auto& external : file.m_externals) {
			const auto found = names.find(external.cab());
			result.push_back(found == names.end() ? std::nullopt : std::optional(found->second));
		}
		return result;
	}

	// the list of bones is behind fields of changing length: it is the first count that is followed by that many transforms of this file
	static std::optional<s_reference> find_mesh(byte_view object, size_t after, const std::unordered_set<int64_t>& transforms) {
		for (size_t at = after; at + reference_size + sizeof(uint32_t) <= object.size(); at += 4) {
			const auto count = c_reader(object, at).read<uint32_t>();
			if (!count || count >= most_bones || count > (object.size() - at - 4) / reference_size)
				continue;
			c_reader bones(object, at + 4);
			uint32_t good = 0;
			for (; good < count; ++good)
				if (const auto bone = read_reference(bones); bone.m_file || !transforms.contains(bone.m_id))
					break;
			if (good == count)
				return reference_at(object, at - reference_size);
		}
		return std::nullopt;
	}

	std::optional<uint32_t> s_prefab::bundle_of(const s_reference& reference) const {
		const auto index = static_cast<size_t>(reference.m_file) - 1;
		return reference.m_file > 0 && index < m_externals.size() ? m_externals[index] : std::nullopt;
	}

	const s_renderer* s_prefab::find(std::string_view name) const {
		const auto found = std::find_if(m_renderers.begin(), m_renderers.end(), [&](const s_renderer& each) { return each.m_name == name; });
		return found == m_renderers.end() ? nullptr : &*found;
	}

	s_prefab read_prefab(const c_game& game, uint32_t bundle) {
		const auto content = game.load(bundle);
		require_data(!content.m_files.empty(), "a bundle without a file");
		s_prefab prefab;
		prefab.m_bundle = bundle;
		prefab.m_file = parse_serialized_file(content.m_files[0].m_data);

		std::unordered_map<int64_t, s_part> parts;
		std::unordered_map<int64_t, s_node> nodes;
		std::unordered_map<int64_t, int64_t> node_of;
		std::unordered_set<int64_t> transforms;
		bool draws = false;
		for (const auto& object : prefab.m_file.m_objects) {
			const int32_t kind = prefab.m_file.class_of(object);
			if (kind == class_id::game_object)
				parts.emplace(object.m_id, read_part(object.m_data));
			if (kind == class_id::transform) {
				const auto node = read_node(object.m_data);
				transforms.insert(object.m_id);
				nodes.emplace(object.m_id, node);
				node_of.emplace(node.m_object, object.m_id);
			}
			draws |= kind == class_id::skinned_renderer;
		}
		if (!draws)
			return prefab;

		// an object is only seen when everything it hangs on is switched on too
		const auto shown = [&](int64_t object) {
			for (size_t steps = 0; steps <= nodes.size(); ++steps) {
				const auto part = parts.find(object);
				const auto node = node_of.find(object);
				if (part == parts.end() || !part->second.m_active || node == node_of.end())
					return false;
				const auto parent = nodes.find(nodes.at(node->second).m_parent);
				if (parent == nodes.end())
					return true;
				object = parent->second.m_object;
			}
			return false;
		};
		for (const auto& object : prefab.m_file.m_objects) {
			if (prefab.m_file.class_of(object) != class_id::skinned_renderer)
				continue;
			const int64_t owner = reference_at(object.m_data, 0).m_id;
			const auto part = parts.find(owner);
			c_reader reader(object.m_data, materials_offset);
			const auto count = reader.read<uint32_t>();
			if (part == parts.end() || count > most_materials || prefab.find(part->second.m_name))
				continue;
			s_renderer renderer;
			renderer.m_name = part->second.m_name;
			renderer.m_shown = shown(owner);
			for (uint32_t i = 0; i < count; ++i)
				renderer.m_materials.push_back(read_reference(reader));
			if (const auto mesh = find_mesh(object.m_data, reader.position(), transforms)) {
				renderer.m_mesh = *mesh;
				prefab.m_renderers.push_back(std::move(renderer));
			}
		}
		prefab.m_externals = find_externals(game, prefab.m_file, bundle);
		return prefab;
	}

	std::vector<int64_t> detail_levels(const s_prefab& prefab, const s_reference& mesh) {
		uint8_t wanted[reference_size];
		std::memcpy(wanted, &mesh.m_file, sizeof(mesh.m_file));
		std::memcpy(wanted + sizeof(mesh.m_file), &mesh.m_id, sizeof(mesh.m_id));

		std::vector<int64_t> levels;
		for (const auto& object : prefab.m_file.m_objects) {
			const auto& data = object.m_data;
			if (prefab.m_file.class_of(object) != class_id::lod_meshes || std::search(data.begin(), data.end(), std::begin(wanted), std::end(wanted)) == data.end())
				continue;
			for (size_t at = levels_offset; at + reference_size <= data.size() && levels.size() < most_levels; at += reference_size) {
				const auto level = reference_at(data, at);
				if ((level.m_file && level.m_file != mesh.m_file) || (!level.m_file && level.m_id))
					break;
				// an unused level is 0, 0, and one mesh can be used for two
				if (level.m_file && std::find(levels.begin(), levels.end(), level.m_id) == levels.end())
					levels.push_back(level.m_id);
			}
		}
		if (levels.empty())
			levels.push_back(mesh.m_id);
		return levels;
	}

	// where the value of a property starts
	static std::optional<size_t> find_property(byte_view material, std::string_view name) {
		c_writer key;
		key.write(static_cast<uint32_t>(name.size()));
		key.add(name);
		const auto wanted = key.take();
		const auto found = std::search(material.begin(), material.end(), wanted.begin(), wanted.end());
		if (found == material.end())
			return std::nullopt;
		return static_cast<size_t>(found - material.begin()) + (wanted.size() + 3) / 4 * 4;
	}

	s_material read_material(const c_game& game, uint32_t bundle) {
		const auto content = game.load(bundle);
		require_data(!content.m_files.empty(), "a bundle without a file");
		const auto file = parse_serialized_file(content.m_files[0].m_data);
		const auto* const object = file.first_of(class_id::material);
		require_data(object, "the bundle of a material holds none");

		const auto externals = find_externals(game, file, bundle);
		const auto texture = [&](std::string_view slot) -> std::optional<uint32_t> {
			const auto place = find_property(object->m_data, slot);
			const auto reference = place ? std::optional(reference_at(object->m_data, *place)) : std::nullopt;
			const auto index = reference ? static_cast<size_t>(reference->m_file) - 1 : externals.size();
			return reference && reference->m_file > 0 && index < externals.size() ? externals[index] : std::nullopt;
		};
		const auto is_on = [&](std::string_view name) {
			const auto place = find_property(object->m_data, name);
			return !place || c_reader(object->m_data, *place).read<float>() != 0.f;
		};
		return { read_name(object->m_data, 0), texture("_MainTex"), texture("_LightMapTex"), texture("_BumpMap"), is_on("_UseBackFaceUV2") || is_on("_BackFaceAlphaClipWithUV1") };
	}

	static std::string make_id(std::string_view text) {
		std::string id;
		for (const char c : text) {
			const char letter = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 'a' - 'A') : c;
			id += (letter >= 'a' && letter <= 'z') || (letter >= '0' && letter <= '9') ? letter : '_';
		}
		return id;
	}

	// the names in the game's files that differ from those players know
	static constexpr std::pair<std::string_view, std::string_view> known_names[] = {
		{ "Alhatham", "Alhaitham" }, { "Ambor", "Amber" }, { "Feiyan", "Yanfei" }, { "Heizo", "Heizou" }, { "Hutao", "Hu Tao" },
		{ "Lanyan", "Lan Yan" }, { "Liney", "Lyney" }, { "Linette", "Lynette" }, { "Liuyun", "Xianyun" }, { "Momoka", "Kirara" },
		{ "Noel", "Noelle" }, { "Olorun", "Ororon" }, { "PlayerBoy", "Aether" }, { "PlayerGirl", "Lumine" }, { "Qin", "Jean" },
		{ "Shougun", "Raiden Shogun" }, { "Tohma", "Thoma" }, { "Yae", "Yae Miko" }, { "Yunjin", "Yun Jin" },
	};

	std::string shown_name(std::string_view internal) {
		const auto known = std::ranges::find(known_names, internal, &std::pair<std::string_view, std::string_view>::first);
		if (known != std::end(known_names))
			return std::string(known->second);
		std::string text;
		for (size_t i = 0; i < internal.size(); ++i) {
			const char each = internal[i];
			if (i && each >= 'A' && each <= 'Z' && internal[i - 1] >= 'a' && internal[i - 1] <= 'z')
				text += ' ';
			text += each;
		}
		return text;
	}

	std::optional<s_identity> identity_of(std::string_view material) {
		static constexpr std::string_view start = "Avatar_", costume = "Costume";
		auto name = material.substr(0, material.rfind("_Mat_"));
		if (name.size() == material.size() || !name.starts_with(start))
			return std::nullopt;
		name.remove_prefix(start.size());
		for (int i = 0; i < 2; ++i) { // the body and the weapon
			const size_t end = name.find('_');
			if (end == name.npos)
				return std::nullopt;
			name.remove_prefix(end + 1);
		}
		const size_t split = name.find(costume);
		auto character = name.substr(0, split);
		auto outfit = split == name.npos ? std::string_view("Default") : name.substr(split + costume.size());
		while (character.ends_with('_'))
			character.remove_suffix(1);
		while (outfit.starts_with('_'))
			outfit.remove_prefix(1);
		if (character.empty() || outfit.empty())
			return std::nullopt;
		return s_identity{ make_id(character), shown_name(character), make_id(outfit), shown_name(outfit) };
	}
}
