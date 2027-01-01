// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "core/sp/cooked_package.h"
#include "core/sp/model_source.h"
#include "core/unity/bytes.h"

namespace rt_meshtool::sp {
	// a material slot of the character's body
	struct s_body_slot {
		std::string m_name;
		std::string m_package;             // the game's material in it, like "/Game/Folder/MI_Name"
		std::optional<uint32_t> m_material; // in s_model_source::m_materials. nothing: no triangle uses the slot any more
		bool m_skin = false;               // the game shades this one as skin
	};

	struct s_body_report {
		std::vector<s_body_slot> m_slots; // in the order of the mesh
		bool m_own_skeleton = false;      // the model already has the game's bones in the game's pose
		double m_scale = 1;               // centimetres of the game for one unit of the file
		std::map<std::string, std::string> m_bones; // the game's -> the model's
		double m_weight_lost = 0, m_most_weight_lost = 0; // by the limit of four bones, 0 to 1
		uint32_t m_head_triangles = 0;    // left out
		std::vector<std::pair<uint32_t, uint32_t>> m_lods; // vertices, triangles
	};

	/*
	* @brief Which slot gets which material. One slot has one set of textures, so more materials than slots are refused.
	* @param slots - names of the body's slots.
	* @return For each slot an index in s_model_source::m_materials, or nothing.
	*/
	std::vector<std::optional<uint32_t>> assign_slots(const s_model_source& source, const std::vector<std::string>& slots);

	/*
	* @param reference - as in build_body. Empty: not known, then only what the file itself shows is checked.
	* @param report - optional, filled only with a reference and without the LODs.
	* @brief Throws what build_body would throw for this model, without the work of building it.
	*/
	void check_body(const s_model_source& source, byte_view reference, std::stop_token cancel, s_body_report* report = nullptr);

	/*
	* @param reference - the character's whole body package as the game ships it: skeleton, slots and the way skin is weighted come from it.
	* @param report - optional, what was done.
	* @brief The model on the game's skeleton, as a package with the name of the reference. Uses several threads, the bytes do not depend on them.
	* Throws c_data_error with a reason to show for a model that does not fit, s_cancelled after a cancel.
	*/
	s_cooked_package build_body(const s_model_source& source, byte_view reference, std::stop_token cancel, s_body_report* report = nullptr);
}
