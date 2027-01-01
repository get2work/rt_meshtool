// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <span>
#include <stop_token>
#include <string>
#include <string_view>

#include "core/sp/cooked_package.h"
#include "core/unity/bytes.h"

namespace rt_meshtool::sp {
	// the three files of a container, all with the same name
	struct s_container_files {
		byte_buffer m_pak, m_toc, m_data; // .pak, .utoc, .ucas
	};

	/*
	* @param stem - the name of the files without their extension. Two containers that are used together need different ones: the id comes from it.
	* @brief Writes packages the way the game's own containers look that are neither encrypted nor compressed.
	* The game takes a package from the container with the highest order, which a name that ends in _99_P asks for.
	* @return All empty after a cancel. Throws c_data_error for a package that is not valid or not called as it says.
	*/
	s_container_files make_container(std::string_view stem, std::span<const s_cooked_package> packages, std::stop_token cancel = {});

	byte_view empty_companion_pak(); // the writer's placeholder-only .pak, valid for the life of the process

	std::string file_of_package(std::string_view package); // "/Game/A/B" is "SilverPalace/Content/A/B" in the game's file system
}
