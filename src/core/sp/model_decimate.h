// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstdint>
#include <span>
#include <stop_token>
#include <vector>

#include "core/sp/model_math.h"

namespace rt_meshtool::sp {
	using triangle_list = std::vector<std::array<uint32_t, 3>>;

	/*
	* @param targets - wanted numbers of vertices, largest first.
	* @brief Fewer vertices for figures far away, by joining edges with the smallest error. Only vertices that are there already are used, so uvs, weights
	* and normals stay real ones. A vertex on a seam moves only along it, one on a border only along the border, and nothing may fold: there are no new holes.
	* A mesh of many seams can keep more vertices than wanted.
	* @return For each target the triangles that are left, as indices of the given vertices.
	*/
	std::vector<triangle_list> fewer_triangles(std::span<const vec3> points, std::span<const vec3> normals, const triangle_list& triangles,
		std::span<const size_t> targets, std::stop_token cancel);

	// one number for all vertices in the same place, to 1/10000 of a centimetre. in the order of the places
	std::vector<uint32_t> places_of(std::span<const vec3> points);
}
