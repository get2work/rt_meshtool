// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/model_skin.h"

#include <algorithm>
#include <numeric>
#include <set>

namespace rt_meshtool::sp {
	namespace {
		constexpr size_t most_places = 1500; // enough for each joint, and more only cost time
		constexpr size_t most_bones = 256;
		constexpr double blur = 1.5;         // centimetres

		// main bone -> the bones that share its part of the body. cloth, hair and what swings is not among them
		std::map<std::string, std::vector<std::string>> groups() {
			std::map<std::string, std::vector<std::string>> result{ { "pelvis", { "pelvis" } }, { "spine_03", { "spine_01", "spine_02", "spine_03" } },
				{ "neck_01", { "neck_01" } }, { "head", { "head" } } };
			static const std::pair<const char*, std::vector<const char*>> limbs[] = {
				{ "clavicle", { "clavicle", "clavicle_out" } },
				{ "upperarm", { "upperarm", "upperarm_twist_01", "upperarm_ft_01", "upperarm_in", "upperarm_out", "upperarm_fwd", "upperarm_bck" } },
				{ "lowerarm", { "lowerarm", "lowerarm_twist_01", "wrist_correctiveRoot", "lowerarm_correctiveRoot", "lowerarm_fwd", "lowerarm_bck" } },
				{ "hand", { "hand", "hand_in", "hand_out" } },
				{ "thigh", { "thigh", "thigh_twist_01", "body_thigh01", "thigh_fwd", "thigh_bck", "thigh_out", "body_thigh02_bck" } },
				{ "calf", { "calf", "calf_twist_01", "calf_fwd", "calf_bck" } },
				{ "foot", { "foot", "foot_fwd", "foot_bck" } },
				{ "ball", { "ball" } }
			};
			for (const std::string side : { "_l", "_r" }) {
				for (const auto& [main, bones] : limbs)
					for (const auto bone : bones)
						result[main + side].push_back(bone + side);
				for (const auto finger : { "thumb", "index", "middle", "ring", "pinky" })
					for (const auto k : { "_01", "_02", "_03" })
						result[finger + (k + side)] = { finger + (k + side) };
			}
			return result;
		}

		bool is_skirt(const std::string& bone) {
			constexpr std::string_view start = "dyn_skirt_";
			return bone.starts_with(start) && !bone.ends_with("_end") &&
				std::any_of(bone.begin() + start.size(), bone.end(), [](char c) { return c >= '0' && c <= '9'; });
		}
	}

	double c_skin_example::on(const influences& weights, uint32_t bone) {
		double sum = 0;
		for (const auto& [each, weight] : weights)
			sum += each == bone ? weight : 0;
		return sum;
	}

	c_skin_example::c_skin_example(const c_cooked_mesh& body) {
		const auto& skeleton = body.skeleton();
		const auto& names = skeleton.m_names;
		const auto& lod = body.m_lods.front();
		m_hips = skeleton.m_joints[skeleton.at("pelvis")];

		std::vector<uint8_t> is_body(names.size()), swings(names.size());
		for (const auto& [main, bones] : groups()) {
			auto& group = m_groups[main];
			for (const auto& bone : bones)
				if (const auto found = skeleton.find(bone)) {
					group.m_bones.push_back(*found);
					is_body[*found] = true;
				}
			const auto side = main.size() > 2 && main[main.size() - 2] == '_' ? main.substr(main.size() - 2) : std::string();
			static const std::map<std::string, std::string> ends{ { "upperarm", "lowerarm" }, { "lowerarm", "hand" }, { "thigh", "calf" }, { "calf", "foot" } };
			if (const auto end = ends.find(main.substr(0, main.size() - side.size())); end != ends.end()) {
				group.m_limb = true;
				group.m_start = skeleton.m_joints[skeleton.at(main)];
				group.m_axis = unit(skeleton.m_joints[skeleton.at(end->second + side)] - group.m_start);
			} else if (main == "spine_03") {
				group.m_limb = true;
				group.m_start = skeleton.m_joints[skeleton.at("spine_01")];
				group.m_axis = unit(skeleton.m_joints[skeleton.at("neck_01")] - group.m_start);
			}
		}
		for (uint32_t i = 0; i < names.size(); ++i) {
			swings[i] = names[i].starts_with("chest_01_") || names[i].starts_with("chest_02_"); // counts as chest
			if (is_skirt(names[i]))
				m_skirt.m_bones.push_back(i);
		}

		if (m_skirt.m_bones.size() > most_bones)
			m_skirt = {};

		std::vector<influences> skin, cloth;
		std::vector<vec3> skin_points, cloth_points;
		const auto chest = skeleton.at("spine_03");
		for (const auto& section : lod.m_sections)
			for (size_t i = section.m_first_vertex; i < size_t{ section.m_first_vertex } + section.m_vertices; ++i) {
				influences row;
				const auto& w = lod.m_weights[i];
				const double total = w[4] + w[5] + w[6] + w[7];
				double on_body = 0, on_cloth = 0;
				for (size_t k = 0; k < 4; ++k) {
					if (!w[4 + k])
						continue;
					const uint32_t bone = swings[section.m_bones[w[k]]] ? chest : section.m_bones[w[k]];
					const double share = w[4 + k] / total;
					row.emplace_back(bone, share);
					on_body += is_body[bone] ? share : 0;
					on_cloth += std::ranges::binary_search(m_skirt.m_bones, bone) ? share : 0;
				}
				const auto& p = lod.m_positions[i];
				if (on_body > .95) {
					skin_points.push_back({ p[0], p[1], p[2] });
					skin.push_back(std::move(row));
				} else if (on_cloth > .601) {
					cloth_points.push_back({ p[0], p[1], p[2] });
					cloth.push_back(std::move(row));
				}
			}
		for (auto& [main, group] : m_groups)
			if (group.m_bones.size() > 1)
				add(group, skin, skin_points, .201);
		add(m_skirt, cloth, cloth_points, 0);
		if (m_skirt.m_places.empty())
			m_skirt = {};
	}

	void c_skin_example::add(s_group& group, const std::vector<influences>& weights, const std::vector<vec3>& points, double least) const {
		const bool skirt = &group == &m_skirt;
		std::vector<std::pair<size_t, double>> held;
		for (size_t i = 0; i < weights.size(); ++i) {
			double total = 0;
			for (const auto bone : group.m_bones)
				total += on(weights[i], bone);
			if (total > least)
				held.emplace_back(i, total);
		}
		const auto count = (std::min)(held.size(), most_places);
		for (size_t k = 0; k < count; ++k) {
			const auto [i, total] = held[k * held.size() / count];
			group.m_places.push_back(skirt ? seen_from_hips(points[i]) : seen(group, points[i]));
			for (const auto bone : group.m_bones)
				group.m_shares.push_back(on(weights[i], bone) / total);
		}
	}

	// place along a limb and around it, so that a thick and a thin arm are compared at the same spot
	c_skin_example::feature c_skin_example::seen(const s_group& group, const vec3& point) const {
		if (!group.m_limb)
			return { point[0], point[1], point[2], 0 };
		const auto d = point - group.m_start;
		const double along = dot(d, group.m_axis);
		const auto out = d - group.m_axis * along;
		const double size = (std::max)(length(out), 1e-6);
		return { along, 4 * out[0] / size, 4 * out[1] / size, 4 * out[2] / size };
	}

	// hanging cloth: height, and direction from the hips
	c_skin_example::feature c_skin_example::seen_from_hips(const vec3& point) const {
		const vec3 out{ point[0] - m_hips[0], point[1] - m_hips[1], 0 };
		const double size = (std::max)(length(out), 1e-6);
		return { point[2], 10 * out[0] / size, 10 * out[1] / size, 0 };
	}

	void c_skin_example::blend(const s_group& group, const feature& place, double weight, std::vector<double>& row) {
		const auto count = group.m_bones.size();
		std::array<double, most_places> distances;
		double nearest = HUGE_VAL, total = 0;
		for (size_t i = 0; i < group.m_places.size(); ++i) {
			double sum = 0;
			for (size_t k = 0; k < place.size(); ++k)
				sum += (place[k] - group.m_places[i][k]) * (place[k] - group.m_places[i][k]);
			distances[i] = sum;
			nearest = (std::min)(nearest, sum);
		}
		std::array<double, most_bones> sums{};
		for (size_t i = 0; i < group.m_places.size(); ++i) {
			const double far = (distances[i] - nearest) / (2 * blur * blur);
			if (far > 40) // less than a rounding error of the sum
				continue;
			const double w = std::exp(-far);
			total += w;
			for (size_t k = 0; k < count; ++k)
				sums[k] += w * group.m_shares[i * count + k];
		}
		for (size_t k = 0; k < count; ++k)
			row[group.m_bones[k]] += weight * (sums[k] / total);
	}

	void c_skin_example::share(const std::string& bone, const vec3& point, double weight, std::vector<double>& row) const {
		const auto found = m_groups.find(bone);
		if (found == m_groups.end() || found->second.m_bones.empty())
			refuse_data("the game's body lacks a bone that the model needs", problem_kind::not_supported);
		const auto& group = found->second;
		if (group.m_places.empty())
			row[group.m_bones.front()] += weight;
		else
			blend(group, seen(group, point), weight, row);
	}

	void c_skin_example::share_skirt(const vec3& point, double weight, std::vector<double>& row) const {
		blend(m_skirt, seen_from_hips(point), weight, row);
	}
}
