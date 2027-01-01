// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <span>

#include "core/build/figure.h"
#include "core/unity/mesh.h"

namespace rt_meshtool {
	// only for partial palettes linked to this prefab's Body by read_renderers
	void share_body_arms(s_prefab& prefab, const s_mesh& body_mesh);

	/*
	* @param shape - in preview coordinates, after turn.
	* @param mesh - the original bind poses and bone hashes. Its skin is used only without mod blends.
	* @brief Leaves m_arms empty for an unsupported rig or skin.
	*/
	void bind_preview_arms(s_figure_shape& shape, const s_renderer& renderer, const s_mesh& mesh, std::span<const s_blend_vertex> blends = {});
}
