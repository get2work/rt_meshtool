// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/sp/model_math.h"
#include "core/sp/model_source.h"

// which bone of a model is which, and how its bind pose is laid onto the reference pose of the game's skeleton
namespace rt_meshtool::sp {
	// of a character's body: x to its left, y to its front, z up, in centimetres
	struct s_game_skeleton {
		std::vector<std::string> m_names;
		std::vector<int32_t> m_parents; // always before the child
		std::vector<vec3> m_joints;

		std::optional<uint32_t> find(std::string_view name) const;
		uint32_t at(std::string_view name) const; // throws c_data_error
	};

	/*
	* @brief Roles are named like the game's bones ("upperarm_l"), and "spine:0", "neck:0" and on for what a model has between hips and head.
	* The user's own table goes before the file's (VRM), and that before the names. Throws c_data_error if a needed bone is not found.
	* @return Role -> bone of the model.
	*/
	std::map<std::string, uint32_t, std::less<>> find_roles(const s_model_source& source);

	class c_rig_fit {
	public:
		struct s_role {
			std::string m_name, m_game; // the game's bone that takes its weight: several spine roles share one
			int32_t m_parent = -1;      // always before the child
			uint32_t m_bone = 0;
			std::vector<uint32_t> m_children;
		};
		struct s_placed {
			std::vector<vec3> m_positions, m_normals;
			std::vector<std::array<double, 4>> m_tangents;
		};

		/*
		* @param ground - height of the soles of the game's body.
		*/
		c_rig_fit(const s_model_source& source, const s_game_skeleton& skeleton, double ground);

		const std::vector<s_role>& roles() const { return m_roles; }
		double scale() const { return m_scale; }

		// for each vertex the weight of each role, together 1
		const std::vector<double>& weights(size_t part) const { return m_weights[part]; }

		// how much of each vertex hangs on bones of a skirt
		std::vector<double> loose_weights(size_t part) const;

		// the vertices from first on in the reference pose of the game, from several threads
		void place(size_t part, size_t first, size_t count, s_placed& out) const;

	private:
		struct s_bend {
			mat3 m_turn = no_turn, m_stretch = no_turn;
			bool m_twists = false;
			vec3 m_axis{};
			double m_twist = 0, m_length = 1;
			std::vector<vec3> m_offsets; // of each child's joint
		};

		void plant_tree(const std::map<std::string, uint32_t, std::less<>>& roles);
		void align(const s_game_skeleton& skeleton);
		void set_targets(const s_game_skeleton& skeleton);
		void share_weights();
		void solve(const s_game_skeleton& skeleton, double ground);
		void solve_hand(uint32_t role, const mat3& base, const s_game_skeleton& skeleton);
		void solve_foot(uint32_t role, double ground);
		std::optional<uint32_t> role(std::string_view name) const;
		std::optional<vec3> middle(uint32_t role) const;
		vec3 moved(uint32_t role, const vec3& point, bool warp) const;

		const s_model_source& m_source;
		std::vector<s_role> m_roles;
		std::vector<uint32_t> m_owners; // bone of the model -> role
		std::vector<uint8_t> m_loose;   // bone of the model: part of a skirt
		s_affine m_align;
		double m_scale = 1;
		std::vector<vec3> m_from, m_to; // joint of each role
		std::vector<std::vector<vec3>> m_points; // of each part, aligned
		std::vector<std::vector<double>> m_weights;
		std::vector<s_bend> m_bends;
	};
}
