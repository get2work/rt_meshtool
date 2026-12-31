// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/mod/recognise.h"

#include <algorithm>
#include <numeric>
#include <utility>

namespace rt_meshtool {
	static bool same_mesh(const s_buffer_hashes& wanted, const s_buffer_hashes& found) {
		const auto fits = [](const std::optional<uint32_t>& a, const std::optional<uint32_t>& b) { return !a || a == b; };
		return (wanted.m_position || wanted.m_blend || wanted.m_texcoord) && fits(wanted.m_position, found.m_position) && fits(wanted.m_blend, found.m_blend) && fits(wanted.m_texcoord, found.m_texcoord);
	}

	std::optional<s_game_model> c_model_source::find_best(std::span<const s_replaced_mesh> meshes, std::stop_token cancel, s_problem& problem) {
		// a body has the most parts, and they narrow the search most
		std::vector<size_t> order(meshes.size());
		std::iota(order.begin(), order.end(), size_t{ 0 });
		std::ranges::stable_sort(order, std::greater{}, [&](size_t i) { return meshes[i].m_first_indices.size(); });

		// several characters can show the same mesh: ask for every part and keep each candidate once
		std::vector<s_game_model> candidates;
		for (const size_t i : order) {
			s_problem trouble{ problem_kind::internal, {}, 0, {}, false };
			auto model = find(meshes[i], cancel, trouble);
			if (cancel.stop_requested())
				return std::nullopt;
			if (model) {
				if (std::ranges::find(candidates, model->m_prefab, &s_game_model::m_prefab) == candidates.end())
					candidates.push_back(std::move(*model));
			} else if (trouble.m_blocks) {
				problem = std::move(trouble);
				return std::nullopt;
			}
		}
		if (candidates.empty())
			return std::nullopt;

		// the character that fits the most of the mod wins; of equal ones the first found, so the result stays stable
		std::vector<size_t> coverage(candidates.size());
		for (size_t c = 0; c < candidates.size(); ++c)
			for (const auto& mesh : meshes)
				if (std::ranges::any_of(candidates[c].m_meshes, [&](const s_model_mesh& each) { return same_mesh(mesh.m_hashes, each.m_hashes); }))
					++coverage[c];
		return std::move(candidates[std::ranges::max_element(coverage) - coverage.begin()]);
	}

	std::optional<s_recognised> recognise(std::span<const s_replaced_mesh> meshes, c_model_source& source, std::stop_token cancel, s_problem& problem) {
		s_problem trouble{ problem_kind::internal, {}, 0, {}, false };
		auto model = source.find_best(meshes, cancel, trouble);
		if (cancel.stop_requested())
			return std::nullopt;
		if (!model) {
			problem = trouble.m_blocks ? std::move(trouble) : s_problem{ problem_kind::unknown_character, {}, 0, "no character of the installed game has the buffers that the ini names" };
			return std::nullopt;
		}
		s_recognised result;
		result.m_model = std::move(*model);

		for (const auto& mesh : meshes) {
			const auto& known = result.m_model.m_meshes;
			const auto place = std::ranges::find_if(known, [&](const s_model_mesh& each) { return same_mesh(mesh.m_hashes, each.m_hashes); });
			const auto index = static_cast<size_t>(place - known.begin());
			if (place == known.end()) { // like a weapon of another mod in the same folder: the importer draws what it finds
				result.m_warnings.push_back({ problem_kind::not_supported, mesh.m_name, 0, mesh.m_name + " is left out, it does not belong to " + result.m_model.m_character, false });
				result.m_meshes.push_back(left_out);
				continue;
			}
			if (std::ranges::find(result.m_meshes, index) != result.m_meshes.end()) {
				problem = { problem_kind::not_supported, mesh.m_name, 0, "it replaces " + known[index].m_name + " of " + result.m_model.m_character + " twice" };
				return std::nullopt;
			}
			// any other mesh can stay the game's if this does not fit, but without the body there is no mod
			if (known[index].m_name == "Body" && !mesh.m_hashes.m_index && mesh.m_first_indices.empty()) {
				problem = { problem_kind::not_supported, mesh.m_name, 0, "it is incomplete, it replaces the vertices of the body but has no section for its triangles" };
				return std::nullopt;
			}
			result.m_meshes.push_back(index);
		}
		if (std::ranges::all_of(result.m_meshes, [](size_t each) { return each == left_out; })) {
			problem = { problem_kind::unknown_character, {}, 0, "no character of the installed game has the buffers that the ini names" };
			return std::nullopt;
		}
		return result;
	}
}
