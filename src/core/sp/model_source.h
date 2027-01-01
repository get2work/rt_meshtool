// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <filesystem>
#include <map>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "core/sp/cooked_package.h"
#include "core/sp/model_math.h"
#include "core/unity/bytes.h"

// a rigged model of the user, as its file has it: glTF axes, the file's own bones and units
namespace rt_meshtool::sp {
	struct s_source_bone {
		std::string m_name;
		int32_t m_parent = -1; // can come after its child
		s_affine m_bind;       // in the space of the vertices
	};

	// the triangles of one material in one mesh, bound but not posed
	struct s_source_part {
		std::string m_name;
		uint32_t m_material = 0; // in s_model_source::m_materials
		std::vector<std::array<uint32_t, 3>> m_triangles;
		std::vector<vec3> m_positions;
		std::vector<vec3> m_normals;                 // empty: the file has none
		std::vector<std::array<double, 4>> m_tangents; // and the sign. empty: none
		std::vector<std::vector<std::array<double, 2>>> m_uvs; // the set of the textures first
		std::vector<std::array<uint8_t, 4>> m_colors; // empty: none
		uint32_t m_influences = 0;                   // for each vertex
		std::vector<uint16_t> m_joints;
		std::vector<double> m_weights;
	};

	// what the user can say in a .json next to the model. all of it is optional
	struct s_model_options {
		std::map<std::string, std::string> m_bones;    // the game's bone, like "upperarm_l" -> the model's
		std::map<std::string, uint32_t> m_materials;   // the model's material -> slot of the body
		std::vector<std::string> m_skin;               // the material that gets the slot with the game's skin shading
		bool m_guess_skin = true;                      // nothing said: the first with "skin" in its name
		bool m_keep_head = false;                      // the game draws face and hair of its own
		std::vector<double> m_lods{ 1, .5, .25, .1, .04 }; // share of the vertices
	};

	struct s_model_source {
		std::vector<s_source_bone> m_bones;
		std::map<std::string, uint32_t> m_humanoid; // bones that the file itself names by their part of the body (VRM)
		std::vector<s_source_part> m_parts;
		std::vector<s_source_material> m_materials; // only those that are used. different names
		s_model_options m_options;
		std::vector<std::string> m_notes; // what of the file is left out or changed, to show as warnings
		size_t m_most_materials = SIZE_MAX; // with more the body cannot be made, then their pictures were not read either
	};

	bool named_skin(const std::string& name); // how a material is taken for skin if nobody says which one is

	[[noreturn]] void refuse_materials(const s_model_source& source, size_t slots); // too many, with the names of the smallest

	/*
	* @param json - {"bones": {"upperarm_l": "Arm.L"}, "materials": {"Cloth": 0}, "skin": ["Face"], "head": "keep", "lods": [1, 0.5]}
	*/
	s_model_options read_model_options(std::string_view json);

	/*
	* @brief One skinned glTF 2.0 model in a .glb with its images inside: PNG, JPEG, and WebP where windows can read it.
	* Throws c_data_error for everything that is damaged or not supported, s_cancelled after a cancel.
	* @param most_materials - slots of the body. Only if the file has more, materials that differ in nothing but their name become one.
	*/
	s_model_source read_model_source(byte_view glb, std::stop_token cancel, s_model_options options = {}, size_t most_materials = SIZE_MAX);

	/*
	* @param options - the .json of read_model_options. Empty: none.
	*/
	s_model_source read_model_source(const std::filesystem::path& glb, const std::filesystem::path& options, std::stop_token cancel, size_t most_materials = SIZE_MAX);
}
