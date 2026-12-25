// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "core/game/container.h"
#include "core/game/game.h"

// the game keeps a second triangle list for the smoothing of a mesh and draws that one instead of the mesh's own
namespace rt_meshtool {
	struct s_smoothing {
		std::string m_name;
		int32_t m_sub_meshes = 0;   // 0: the game draws the mesh itself
		size_t m_count_offset = 0;  // of m_sub_meshes in the object
		size_t m_mesh_offset = 0;   // behind the packed triangles. the reference to the mesh is somewhere after it
	};
	s_smoothing parse_smoothing(byte_view object);

	struct s_emptied_smoothing {
		uint32_t m_bundle = 0;
		std::string m_name;
		int64_t m_mesh = 0;       // the one of the replaced meshes it belongs to
		int32_t m_sub_meshes = 0; // that it had
		s_bundle m_content;       // ready for pack_bundle
	};

	/*
	* @param mesh_bundle - the bundle that holds the replaced meshes.
	* @param replaced - their object ids.
	* @return The smoothing of these meshes with 0 sub-meshes, nothing else changed. Empty: they have none.
	*/
	std::vector<s_emptied_smoothing> empty_smoothing(const c_game& game, uint32_t mesh_bundle, std::span<const int64_t> replaced);
}
