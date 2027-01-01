// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

#include "core/image/card.h"
#include "core/sp/cooked_package.h"
#include "core/sp/packages.h"

namespace rt_meshtool::sp {
	// what of a material a plain renderer can show
	struct s_look {
		std::shared_ptr<const s_image> m_color, m_normal; // null: there is none
		s_surface m_surface;     // m_normal points into the one above
		bool m_hidden = false;   // nothing of it can be shown, for example an effect that only shaders make
	};

	/*
	* @param materials - packages, like "/Game/Folder/MI_Name". Empty: none.
	* @brief One for each, in their order. The same picture is read and held once. Uses several threads.
	* What cannot be read leaves a plain look behind: a mod with a damaged texture can still be looked at. Throws s_cancelled after a cancel.
	*/
	std::vector<s_look> read_looks(const c_packages& packages, std::span<const std::string> materials, std::stop_token cancel);

	s_look look_of(const s_source_material& material); // the same of a user's file, as it looks after converting
}
