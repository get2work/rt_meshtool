// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/build/model_search.h"

#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <set>
#include <unordered_map>
#include <utility>

#include "core/build/prefab.h"
#include "core/image/parallel.h"
#include "core/unity/mesh.h"

namespace rt_meshtool {
	static constexpr uint64_t known_prefabs[] = { 0xfe0e3a4fadcd4803, 0xfd081dc6ea3bc3f7 }; // hashes of their paths, which stay the same
	static constexpr size_t fewest_users = 1000, most_users = 20000;                        // of a bundle that all characters need
	static constexpr size_t batch = 128;
	static constexpr size_t most_sub_meshes = 64;

	// those that need most of the shared bundles first
	static std::vector<uint32_t> find_candidates(const c_game& game) {
		std::vector<uint32_t> shared;
		bool first = true;
		for (const uint64_t hash : known_prefabs) {
			const auto prefab = game.bundle_of(hash);
			if (!prefab)
				continue;
			const auto needed = game.dependencies(*prefab);
			if (std::exchange(first, false))
				shared.assign(needed.begin(), needed.end());
			else
				std::erase_if(shared, [&](uint32_t bundle) { return std::find(needed.begin(), needed.end(), bundle) == needed.end(); });
		}
		std::sort(shared.begin(), shared.end());
		shared.erase(std::unique(shared.begin(), shared.end()), shared.end());

		std::unordered_map<uint32_t, uint32_t> scores;
		for (const uint32_t bundle : shared)
			if (const auto users = game.dependents(bundle); users.size() >= fewest_users && users.size() <= most_users)
				for (const uint32_t user : users)
					++scores[user];
		std::vector<uint32_t> result;
		for (const auto& [bundle, score] : scores)
			result.push_back(bundle);
		std::sort(result.begin(), result.end(), [&](uint32_t a, uint32_t b) { return scores[a] != scores[b] ? scores[a] > scores[b] : a < b; });
		return result;
	}

	// from the start of the object, the rest of the mesh is not unpacked
	static std::vector<uint32_t> read_first_indices(const c_game& game, uint32_t bundle, int64_t mesh) {
		const auto table = game.objects(bundle);
		const auto* const place = table.find(mesh);
		if (!place || place->m_class != class_id::mesh)
			return {};
		const auto start = game.read(bundle, place->m_offset, (std::min)(place->m_size, 4096u));
		c_reader reader(start);
		reader.skip(reader.read<uint32_t>());
		reader.align(4);
		const auto count = reader.read<uint32_t>();
		if (!count || count > most_sub_meshes)
			return {};
		std::vector<uint32_t> result;
		uint32_t at = 0;
		for (const auto& sub_mesh : reader.list<s_sub_mesh>(count)) {
			result.push_back(at);
			at += sub_mesh.m_index_count;
		}
		return result;
	}

	static s_mesh load_mesh(const s_serialized_file& file, int64_t id) {
		const auto* const object = file.find(id);
		require_data(object && file.class_of(*object) == class_id::mesh, "a mesh is not where the prefab says");
		return parse_mesh(object->m_data);
	}

	static s_serialized_file load_file(const c_game& game, uint32_t bundle) {
		const auto content = game.load(bundle);
		require_data(!content.m_files.empty(), "a bundle without a file");
		return parse_serialized_file(content.m_files[0].m_data);
	}

	static bool same(const std::optional<uint32_t>& wanted, uint32_t found) { return !wanted || *wanted == found; }

	static bool matches(const c_game& game, uint32_t bundle, int64_t id, const s_replaced_mesh& wanted) {
		// a mod can leave some parts alone, so it names not always all of them
		const auto starts = read_first_indices(game, bundle, id);
		if (starts.empty() || !std::includes(starts.begin(), starts.end(), wanted.m_first_indices.begin(), wanted.m_first_indices.end()))
			return false;
		const auto hashes = mesh_hashes(load_mesh(load_file(game, bundle), id));
		return same(wanted.m_hashes.m_position, hashes.m_position) && same(wanted.m_hashes.m_blend, hashes.m_blend) && same(wanted.m_hashes.m_texcoord, hashes.m_texcoord);
	}

	// the buffers as describe gives them, so coverage counts what recognise counts
	static s_buffer_hashes as_model_hashes(const s_mesh_hashes& hashes) {
		return { hashes.m_position, hashes.m_blend, hashes.m_texcoord ? std::optional(hashes.m_texcoord) : std::nullopt, std::nullopt };
	}

	static bool covers(const s_buffer_hashes& wanted, const s_buffer_hashes& found) {
		const auto fits = [](const std::optional<uint32_t>& a, const std::optional<uint32_t>& b) { return !a || a == b; };
		return fits(wanted.m_position, found.m_position) && fits(wanted.m_blend, found.m_blend) && fits(wanted.m_texcoord, found.m_texcoord);
	}

	std::optional<s_game_model> c_model_search::find(const s_replaced_mesh& mesh, std::stop_token cancel, s_problem& problem) {
		const auto& wanted = mesh.m_hashes;
		if (!wanted.m_position && !wanted.m_blend && !wanted.m_texcoord)
			return std::nullopt;
		const auto candidates = find_candidates(m_game);
		if (candidates.empty()) {
			problem = { problem_kind::game_unknown, {}, 0, "the known characters are not in the index of this game" };
			return std::nullopt;
		}

		std::map<std::pair<uint32_t, int64_t>, bool> known; // many prefabs show the same mesh
		std::mutex lock;
		std::atomic<size_t> readable = 0;
		const auto shows = [&](uint32_t bundle) {
			const auto prefab = read_prefab(m_game, bundle);
			++readable;
			for (const auto& renderer : prefab.m_renderers) {
				const auto source = prefab.bundle_of(renderer.m_mesh);
				if (!source)
					continue;
				const std::pair key(*source, renderer.m_mesh.m_id);
				std::optional<bool> result;
				{
					const std::lock_guard guard(lock);
					if (const auto entry = known.find(key); entry != known.end())
						result = entry->second;
				}
				if (!result) {
					try {
						result = matches(m_game, *source, renderer.m_mesh.m_id, mesh);
					} catch (const c_data_error&) {
						result = false; // a layout that no character has
					}
					const std::lock_guard guard(lock);
					known[key] = *result;
				}
				if (*result)
					return true;
			}
			return false;
		};

		for (size_t start = 0; start < candidates.size(); start += batch) {
			// in batches: the first one in their order counts, whatever thread is faster
			std::vector<uint8_t> found((std::min)(batch, candidates.size() - start));
			in_parallel(found.size(), 0, cancel, [&](size_t i) {
				try {
					found[i] = shows(candidates[start + i]);
				} catch (const c_data_error&) {
					// not every bundle in the list is a character
				}
			});
			if (cancel.stop_requested())
				return std::nullopt;
			if (const auto hit = std::find(found.begin(), found.end(), uint8_t{ 1 }); hit != found.end())
				return describe(candidates[start + static_cast<size_t>(hit - found.begin())]);
		}
		if (!readable)
			problem = { problem_kind::game_unreadable, {}, 0, "none of the characters could be read" };
		return std::nullopt;
	}

	std::optional<s_game_model> c_model_search::find_best(std::span<const s_replaced_mesh> meshes, std::stop_token cancel, s_problem& problem) {
		std::vector<const s_replaced_mesh*> wanted;
		for (const auto& mesh : meshes)
			if (mesh.m_hashes.m_position || mesh.m_hashes.m_blend || mesh.m_hashes.m_texcoord)
				wanted.push_back(&mesh);
		if (wanted.empty())
			return std::nullopt;
		const auto candidates = find_candidates(m_game);
		if (candidates.empty()) {
			problem = { problem_kind::game_unknown, {}, 0, "the known characters are not in the index of this game" };
			return std::nullopt;
		}

		// one pass over the characters: each mesh is read once, however many parts of the mod name it
		struct s_parsed {
			std::vector<uint32_t> m_first_indices;
			std::optional<s_mesh_hashes> m_hashes; // only read when a part narrows the search to this mesh
			bool m_bad = false;
		};
		std::map<std::pair<uint32_t, int64_t>, s_parsed> known;
		std::mutex lock;
		std::atomic<size_t> readable = 0;
		const auto parsed = [&](uint32_t bundle, int64_t id, bool with_hashes) {
			const std::pair key(bundle, id);
			{
				const std::lock_guard guard(lock);
				if (const auto entry = known.find(key); entry != known.end()) {
					const auto& data = entry->second;
					if (data.m_bad || !with_hashes || data.m_hashes || data.m_first_indices.empty())
						return data;
				}
			}
			s_parsed data;
			try {
				data.m_first_indices = read_first_indices(m_game, bundle, id);
				if (with_hashes && !data.m_first_indices.empty())
					data.m_hashes = mesh_hashes(load_mesh(load_file(m_game, bundle), id));
			} catch (const c_data_error&) {
				data.m_bad = true; // a layout that no character has
			}
			const std::lock_guard guard(lock);
			known[key] = data;
			return data;
		};

		std::vector<size_t> coverage(candidates.size(), 0);
		std::vector<uint8_t> shows(candidates.size(), 0);
		const auto tally = [&](size_t slot) {
			const auto prefab = read_prefab(m_game, candidates[slot]);
			++readable;
			bool any = false;
			for (const auto& renderer : prefab.m_renderers) {
				const auto source = prefab.bundle_of(renderer.m_mesh);
				if (!source)
					continue;
				auto data = parsed(*source, renderer.m_mesh.m_id, false);
				if (data.m_bad || data.m_first_indices.empty())
					continue;
				bool narrows = false;
				for (const auto* mesh : wanted)
					if (std::includes(data.m_first_indices.begin(), data.m_first_indices.end(), mesh->m_first_indices.begin(), mesh->m_first_indices.end())) {
						narrows = true;
						break;
					}
				if (!narrows)
					continue;
				data = parsed(*source, renderer.m_mesh.m_id, true);
				if (data.m_bad || !data.m_hashes)
					continue;
				for (const auto* mesh : wanted)
					if (std::includes(data.m_first_indices.begin(), data.m_first_indices.end(), mesh->m_first_indices.begin(), mesh->m_first_indices.end()) &&
						same(mesh->m_hashes.m_position, data.m_hashes->m_position) && same(mesh->m_hashes.m_blend, data.m_hashes->m_blend) && same(mesh->m_hashes.m_texcoord, data.m_hashes->m_texcoord)) {
						any = true;
						break;
					}
				if (any)
					break;
			}
			if (!any)
				return;
			shows[slot] = 1;
			// how many of the mod's meshes this character has, by their buffers alone
			std::vector<uint8_t> counted(wanted.size(), 0);
			for (const auto& renderer : prefab.m_renderers) {
				const auto source = prefab.bundle_of(renderer.m_mesh);
				if (!source)
					continue;
				const auto data = parsed(*source, renderer.m_mesh.m_id, true);
				if (data.m_bad || !data.m_hashes)
					continue;
				const auto found = as_model_hashes(*data.m_hashes);
				for (size_t i = 0; i < wanted.size(); ++i)
					if (!counted[i] && covers(wanted[i]->m_hashes, found))
						counted[i] = 1;
			}
			coverage[slot] = static_cast<size_t>(std::count(counted.begin(), counted.end(), uint8_t{ 1 }));
		};

		in_parallel(candidates.size(), 0, cancel, [&](size_t i) {
			try {
				tally(i);
			} catch (const c_data_error&) {
				// not every bundle in the list is a character
			}
		});
		if (cancel.stop_requested())
			return std::nullopt;

		// the first in their order counts, whatever thread is faster
		size_t best = candidates.size();
		for (size_t i = 0; i < candidates.size(); ++i)
			if (shows[i] && (best == candidates.size() || coverage[i] > coverage[best]))
				best = i;
		if (best == candidates.size()) {
			if (!readable)
				problem = { problem_kind::game_unreadable, {}, 0, "none of the characters could be read" };
			return std::nullopt;
		}
		return describe(candidates[best]);
	}

	s_game_model c_model_search::describe(uint32_t bundle) const {
		const auto prefab = read_prefab(m_game, bundle);
		s_game_model model;
		model.m_prefab = bundle;

		std::map<uint32_t, s_serialized_file> files;
		for (const auto& renderer : prefab.m_renderers) {
			const auto source = prefab.bundle_of(renderer.m_mesh);
			if (!source)
				continue;
			try {
				if (!files.contains(*source))
					files.emplace(*source, load_file(m_game, *source));
				const auto hashes = mesh_hashes(load_mesh(files.at(*source), renderer.m_mesh.m_id));
				model.m_meshes.push_back({ renderer.m_name, { hashes.m_position, hashes.m_blend, hashes.m_texcoord ? std::optional(hashes.m_texcoord) : std::nullopt, std::nullopt } });
			} catch (const c_data_error&) {
				// a mod cannot replace what this program cannot read
			}
		}

		const auto name = [&](const s_renderer& renderer) -> std::optional<s_identity> {
			for (const auto& material : renderer.m_materials)
				if (const auto source = prefab.bundle_of(material))
					if (auto identity = identity_of(read_material(m_game, *source).m_name))
						return identity;
			return std::nullopt;
		};
		const auto* const body = prefab.find("Body");
		auto identity = body ? name(*body) : std::nullopt;
		for (size_t i = 0; !identity && i < prefab.m_renderers.size(); ++i)
			identity = name(prefab.m_renderers[i]);
		require_data(identity.has_value(), "the materials of the character have names of another form");
		model.m_character_id = identity->m_character_id;
		model.m_character = identity->m_character;
		model.m_outfit_id = identity->m_outfit_id;
		model.m_outfit = identity->m_outfit;
		return model;
	}

	std::vector<uint32_t> prefabs_with(const c_game& game, uint32_t mesh_bundle, int64_t mesh) {
		const auto users = game.dependents(mesh_bundle);
		std::vector<uint8_t> found(users.size());
		in_parallel(users.size(), 0, {}, [&](size_t i) {
			if (!game.row(users[i]))
				return;
			try {
				const auto prefab = read_prefab(game, users[i]);
				found[i] = std::any_of(prefab.m_renderers.begin(), prefab.m_renderers.end(), [&](const s_renderer& each) {
					return each.m_mesh.m_id == mesh && prefab.bundle_of(each.m_mesh) == mesh_bundle;
				});
			} catch (const c_data_error&) {
				// no prefab
			}
		});
		std::vector<uint32_t> result;
		for (size_t i = 0; i < found.size(); ++i)
			if (found[i])
				result.push_back(users[i]);
		return result;
	}

	std::vector<uint32_t> traveler_variants(const c_game& game, std::string_view character_id,
		const s_replaced_mesh& body, const std::vector<uint32_t>& base_bundles, std::stop_token cancel) {
		std::vector<uint32_t> result;
		if (character_id != "playerboy" && character_id != "playergirl")
			return result;
		std::set<uint32_t> seen(base_bundles.begin(), base_bundles.end());
		for (const uint32_t candidate : find_candidates(game)) {
			if (cancel.stop_requested())
				break;
			try {
				const auto prefab = read_prefab(game, candidate);
				const auto* const renderer = prefab.find("Body");
				if (!renderer)
					continue;
				const auto source = prefab.bundle_of(renderer->m_mesh);
				if (!source || seen.contains(*source))
					continue;
				seen.insert(*source);
				if (!matches(game, *source, renderer->m_mesh.m_id, body))
					continue;
				std::optional<s_identity> identity;
				for (const auto& material : renderer->m_materials)
					if (const auto mat_bundle = prefab.bundle_of(material))
						if (auto each = identity_of(read_material(game, *mat_bundle).m_name)) {
							identity = each;
							break;
						}
				if (identity && identity->m_character_id == character_id)
					result.push_back(*source);
			} catch (const c_data_error&) {
				// not a character this program can read
			}
		}
		std::sort(result.begin(), result.end());
		result.erase(std::unique(result.begin(), result.end()), result.end());
		return result;
	}
}
