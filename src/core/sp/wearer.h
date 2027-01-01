// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <set>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "core/build/figure.h"
#include "core/sp/look.h"
#include "core/sp/packages.h"

// a character as the game would show it: the meshes of a model, and for the rest those of the game
namespace rt_meshtool::sp {
	struct s_dressed {
		std::vector<s_figure_shape> m_shapes; // their pictures lie in m_looks
		std::vector<s_look> m_looks;
		std::vector<std::string> m_missing;   // parts that the character has in the game but that cannot be read, like "face"
		bool m_locked = false;                // because the key of an archive is missing
		bool m_effects = false;               // something that only the shaders of the game can draw is left out
	};

	/*
	* @param mesh - package of one of the character's meshes, like "/Game/Folder/SK_SusanDefault_C_Body01".
	* @return "/Game/Folder/SK_SusanDefault_C_". Empty: it does not belong to the body of a character, for example a weapon.
	*/
	std::string wearer_of(std::string_view mesh);

	/*
	* @param shapes, materials - of the model, one package of a material for each shape.
	* @param wearer - from wearer_of. Empty: nothing of the game is added.
	* @param own - what the model brings or takes away, in lower case like "body01".
	* @brief Pictures for the shapes, and the character's other parts from packages. All parts lie in the same pose. Throws s_cancelled after a cancel.
	*/
	s_dressed dress(std::vector<s_figure_shape> shapes, std::vector<std::string> materials, std::string_view wearer, const std::set<std::string>& own,
		const c_packages& packages, std::stop_token cancel);
}
