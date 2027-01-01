// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <algorithm>

#include "core/build/figure.h"

using namespace rt_meshtool;

TEST(turned_normals_ignore_translation) {
	s_figure_shape shape{
		{ { -1.f, -1.f, 0.f }, { 1.f, -1.f, 0.f }, { 0.f, 1.f, 0.f } },
		std::vector<std::array<float, 3>>(3, { 0.f, 0.f, 1.f }),
		{}, { { { 0, 1, 2 } } }
	};
	const s_figure_shape* drawn[]{ &shape };
	const auto reference = draw_shapes(drawn, 64, 25.f, -20.f);
	CHECK(std::ranges::any_of(reference.m_pixels, [](auto p) { return p[3] == 255; }));
	for (auto& p : shape.m_positions) {
		p[0] += 4.f;
		p[1] += 8.f;
		p[2] -= 2.f;
	}
	CHECK(draw_shapes(drawn, 64, 25.f, -20.f).m_pixels == reference.m_pixels);
	for (auto& n : shape.m_normals)
		n = { 0.f, -1.f, 0.f };
	CHECK(draw_shapes(drawn, 64, 25.f, -20.f).m_pixels != reference.m_pixels);
}
