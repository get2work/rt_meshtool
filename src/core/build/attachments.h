// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "core/build/prefab.h"
#include "core/mod/mod.h"
#include "core/unity/mesh.h"

namespace rt_meshtool {
	struct s_attachment_binding {
		const s_renderer* m_renderer = nullptr; // belongs to the prefab
		uint32_t m_bundle = 0;
		std::vector<int64_t> m_levels;
		std::string m_name; // of the attachment in the mod, shared by linked renderers
	};

	// once after recognition, even for attachments visible with the first options
	std::vector<s_attachment_binding> bind_attachments(const c_game& game, const s_prefab& prefab, const s_mod& mod, std::vector<s_problem>& warnings);

	// one bit per original material, in the same order at every level of detail
	uint32_t hidden_slots(const s_attachment_binding& binding, const s_mod& mod);

	// repeats the first index of each hidden range. false leaves the entire mesh untouched
	bool hide_slots(s_mesh& mesh, uint32_t mask);
}
