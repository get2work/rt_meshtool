// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/build/arm_pose.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "core/sp/model_math.h"

namespace rt_meshtool {
	namespace {
		using influence = std::array<float, 4>;

		bool joint_position(const std::array<float, 16>& bind, sp::vec3& point) {
			// these serialized rows map mesh coordinates into bone space
			if (std::abs(bind[12]) > 1e-5 || std::abs(bind[13]) > 1e-5 || std::abs(bind[14]) > 1e-5 || std::abs(bind[15] - 1.) > 1e-5)
				return false;
			const sp::mat3 linear{ { { bind[0], bind[1], bind[2] }, { bind[4], bind[5], bind[6] }, { bind[8], bind[9], bind[10] } } };
			const double scale = (std::max)({ sp::length(linear[0]), sp::length(linear[1]), sp::length(linear[2]) });
			if (scale < 1e-6 || scale > 1e6 || std::abs(sp::determinant(linear)) < 1e-6 * scale * scale * scale)
				return false;
			point = sp::inverse(sp::s_affine{ linear, { bind[3], bind[7], bind[11] } }).m_move;
			point[0] = -point[0]; // turn in figure.cpp
			return std::ranges::all_of(point, [](double value) { return std::isfinite(value) && std::abs(value) <= 10000.; });
		}

		bool rest_pose(const s_arm_rig& rig, const s_mesh& mesh, std::array<influence, 2>& rest) {
			const size_t count = rig.m_sides.size();
			if (!count || count >= 1024 || mesh.m_bind_poses.size() != count || mesh.m_bone_hashes.size() != count)
				return false;
			for (const auto& bind : mesh.m_bind_poses)
				for (const float value : bind)
					if (!std::isfinite(value))
						return false;
			if (rig.m_partial) {
				if (!rig.m_body_rest)
					return false;
				for (size_t i = 0; i < count; ++i) {
					sp::vec3 point{};
					if (rig.m_sides[i] && !joint_position(mesh.m_bind_poses[i], point))
						return false;
				}
				rest = *rig.m_body_rest;
				return true;
			}
			if (count < 6)
				return false;
			sp::vec3 shoulders[2], elbows[2], wrists[2];
			for (size_t i = 0; i < 2; ++i) {
				const auto read = [&](size_t index, sp::vec3& point) {
					return index < count && rig.m_sides[index] == i + 1 && joint_position(mesh.m_bind_poses[index], point);
				};
				if (!read(rig.m_shoulders[i], shoulders[i]) || !read(rig.m_elbows[i], elbows[i]) || !read(rig.m_wrists[i], wrists[i]))
					return false;
			}
			const auto& a = shoulders[0];
			const auto& b = shoulders[1];
			const double width = std::abs(a[0] - b[0]);
			if (a[0] * b[0] >= 0. || width < 1e-4 || std::hypot(a[0] + b[0], a[1] - b[1], a[2] - b[2]) > .2 * width)
				return false;
			using sp::operator-;
			double lengths[2]{};
			for (size_t i = 0; i < 2; ++i) {
				const auto& pivot = shoulders[i];
				const auto upper = elbows[i] - pivot, lower = wrists[i] - elbows[i];
				const double outward = pivot[0] > 0. ? upper[0] : -upper[0];
				const double length = sp::length(upper), forearm = sp::length(lower);
				if (length < .25 * width || length > 1.6 * width || outward < .12 * length || std::abs(upper[2]) > .55 * length ||
					forearm < .35 * length || forearm > 1.6 * length || sp::dot(upper, lower) <= 0.)
					return false;
				lengths[i] = length;
				rest[i] = { static_cast<float>(pivot[0]), static_cast<float>(pivot[1]), 0.f, static_cast<float>(std::atan2(upper[1], outward)) };
			}
			return std::abs(lengths[0] - lengths[1]) <= .2 * width && std::abs(rest[0][3] - rest[1][3]) <= .35f;
		}

		template <typename vertex>
		void bind_skin(s_figure_shape& shape, const s_arm_rig& rig, const std::array<influence, 2>& rest, std::span<const vertex> skin) {
			if (skin.size() != shape.m_positions.size() || skin.empty() || skin.size() > (512u << 10))
				return;
			std::vector<influence> arms;
			for (size_t i = 0; i < skin.size(); ++i) {
				double weights[3]{};
				for (size_t k = 0; k < 4; ++k) {
					const float weight = skin[i].m_weights[k];
					if (weight == 0.f)
						continue;
					const auto bone = static_cast<size_t>(skin[i].m_bones[k]);
					if (weight < 0.f || !std::isfinite(weight) || bone >= rig.m_sides.size() || rig.m_sides[bone] > 2)
						return;
					weights[rig.m_sides[bone]] += weight;
				}
				const double sum = weights[0] + weights[1] + weights[2];
				if (sum <= 0. || (weights[1] > 0. && weights[2] > 0.)) // a single pivot cannot turn about both shoulders
					return;
				if (weights[1] == 0. && weights[2] == 0.)
					continue;
				if (arms.empty())
					arms.resize(skin.size());
				const size_t side = weights[1] > 0. ? 1 : 2;
				arms[i] = rest[side - 1];
				arms[i][2] = static_cast<float>(weights[side] / sum);
			}
			shape.m_arms = std::move(arms);
		}
	}

	void share_body_arms(s_prefab& prefab, const s_mesh& body_mesh) {
		const auto* body = prefab.find("Body");
		std::array<influence, 2> rest{};
		const bool valid = body && !body->m_arm_rig.m_partial && rest_pose(body->m_arm_rig, body_mesh, rest);
		for (auto& renderer : prefab.m_renderers) {
			auto& rig = renderer.m_arm_rig;
			if (rig.m_partial) {
				rig.m_body_rest.reset();
				if (valid)
					rig.m_body_rest = rest;
			}
		}
	}

	void bind_preview_arms(s_figure_shape& shape, const s_renderer& renderer, const s_mesh& mesh, std::span<const s_blend_vertex> blends) {
		shape.m_arms.clear();
		const auto& rig = renderer.m_arm_rig;
		std::array<influence, 2> rest{};
		if (!rest_pose(rig, mesh, rest))
			return;
		if (!blends.empty())
			bind_skin(shape, rig, rest, blends);
		else if (mesh.m_vertex_count == mesh.m_skin.size())
			bind_skin(shape, rig, rest, std::span(mesh.m_skin));
	}
}
