// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <optional>
#include <span>
#include <string>

#include "core/sp/cooked_package.h"
#include "core/unity/bytes.h"

namespace rt_meshtool::sp {
	struct s_material_texture {
		std::string m_parameter; // of the game's material, like "BaseMap"
		std::string m_package;
	};

	struct s_new_material {
		std::string m_package;                      // its name, can be one of the game's
		std::vector<s_material_texture> m_textures; // all that it will have
		std::optional<std::array<float, 3>> m_glow;
		bool m_keep_numbers = false;                // of the sample, else the parent's are used
	};

	/*
	* @param sample - a material instance of the game without compiled shaders of its own. The new one has the same parent, so the shaders exist.
	* For m_glow the parent has to be one that glows: whether it is cannot be seen here.
	*/
	s_cooked_package make_material(byte_view sample, const s_new_material& wanted);
}
