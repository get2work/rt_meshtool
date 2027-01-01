// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "core/sp/model_mesh.h"

namespace rt_meshtool::sp {
	/*
	* @brief How the game shares skin near a joint between a bone and its helpers, learned from the character's own body: a model of the user has no
	* helper bones, but the game's animations turn them, and skin that does not follow them folds at wrists, elbows and hips.
	*/
	class c_skin_example {
	public:
		explicit c_skin_example(const c_cooked_mesh& body);

		bool has_skirt() const { return !m_skirt.m_bones.empty(); }

		/*
		* @param bone - one of the game's main bones, like "lowerarm_l".
		* @param row - one place for each bone of the game, gets weight shared out.
		*/
		void share(const std::string& bone, const vec3& point, double weight, std::vector<double>& row) const;
		void share_skirt(const vec3& point, double weight, std::vector<double>& row) const;

	private:
		using influences = std::vector<std::pair<uint32_t, double>>; // bone, weight
		using feature = std::array<double, 4>; // a place as seen from the bone. compared by distance
		struct s_group {
			std::vector<uint32_t> m_bones;
			std::vector<feature> m_places;
			std::vector<double> m_shares; // of each place for each bone
			bool m_limb = false;          // seen along and around the bone from m_start on
			vec3 m_start{}, m_axis{};
		};

		static double on(const influences& weights, uint32_t bone);
		void add(s_group& group, const std::vector<influences>& weights, const std::vector<vec3>& points, double least) const;
		feature seen(const s_group& group, const vec3& point) const;
		feature seen_from_hips(const vec3& point) const;
		static void blend(const s_group& group, const feature& place, double weight, std::vector<double>& row);

		std::map<std::string, s_group> m_groups;
		s_group m_skirt;
		vec3 m_hips{};
	};
}
