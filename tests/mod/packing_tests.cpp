// SPDX-License-Identifier: GPL-3.0-or-later
// parts that share one texture in the game and have pictures of their own
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <set>

#include "core/image/atlas.h"
#include "core/image/packing.h"
#include "mod/made_mod.h"
#include "test.h"

using namespace rt_meshtool;

namespace {
	using uv = std::array<float, 2>;
	struct s_box {
		float m_left, m_top, m_right, m_bottom;
	};

	s_drawn_mesh empty_mesh(uint32_t sets = 1) {
		s_drawn_mesh mesh;
		mesh.m_uv_sets = sets;
		return mesh;
	}

	// two triangles for each box. every set gets the same coordinates
	void add_part(s_drawn_mesh& mesh, const char* name, const std::vector<s_box>& boxes) {
		s_drawn_sub_mesh sub_mesh{ name, {}, {} };
		for (const auto& box : boxes) {
			const auto first = static_cast<uint32_t>(mesh.m_positions.size());
			for (const uv& at : { uv{ box.m_left, box.m_top }, uv{ box.m_right, box.m_top }, uv{ box.m_left, box.m_bottom }, uv{ box.m_right, box.m_bottom } }) {
				mesh.m_positions.push_back({ { static_cast<float>(mesh.m_positions.size()), 0.f, 0.f }, {}, {} });
				mesh.m_blends.push_back({ { 1.f, 0.f, 0.f, 0.f }, { static_cast<int32_t>(mesh.m_blends.size()), 0, 0, 0 } });
				mesh.m_colors.push_back({ static_cast<uint8_t>(mesh.m_colors.size()), 0, 0, 0 });
				for (uint32_t set = 0; set < mesh.m_uv_sets; ++set)
					mesh.m_uvs.push_back(at);
			}
			for (const uint32_t corner : { 0u, 1u, 2u, 1u, 3u, 2u })
				sub_mesh.m_indices.push_back(first + corner);
		}
		mesh.m_sub_meshes.push_back(std::move(sub_mesh));
	}

	struct s_case {
		std::vector<s_drawn_mesh> m_meshes;
		std::vector<s_pack_part> m_parts;
		std::vector<s_pack_source> m_sources;
		std::optional<s_pack_fixed> m_fixed;
		uint32_t m_unit = 4;

		std::optional<s_packing> m_result;
		pack_failure m_failed = pack_failure::none;
		size_t m_refused = 99;
		std::vector<s_drawn_mesh> m_moved;

		bool run() {
			std::vector<const s_drawn_mesh*> meshes;
			for (const auto& mesh : m_meshes)
				meshes.push_back(&mesh);
			m_moved = m_meshes;
			m_failed = pack_failure::none;
			m_result = pack(meshes, m_parts, m_sources, m_fixed ? &*m_fixed : nullptr, m_unit, {}, m_failed, m_refused);
			if (!m_result)
				return false;
			std::vector<s_drawn_mesh*> moved;
			for (auto& mesh : m_moved)
				moved.push_back(&mesh);
			apply_packing(*m_result, moved, m_parts);
			return true;
		}

		bool unscaled() const { return m_result && m_result->m_sources == m_sources; }

		/*
		* @param around - pixels. 0: only what is inside, for pictures that are used up to their edge.
		* @param every - to look at only some of very many triangles.
		* @brief Looks at points of every triangle and around it: there the new picture has to show what the source shows there.
		*/
		bool shows_the_same(double around = 3.5, size_t every = 1) const {
			const auto& packing = *m_result;
			const uint32_t across = packing.m_width / packing.m_unit, down = packing.m_height / packing.m_unit;
			for (const auto& part : m_parts) {
				const auto &was = m_meshes[part.m_mesh], &now = m_moved[part.m_mesh];
				const auto &old_indices = was.m_sub_meshes[part.m_sub_mesh].m_indices, &indices = now.m_sub_meshes[part.m_sub_mesh].m_indices;
				if (old_indices.size() != indices.size())
					return false;
				const auto& source = packing.m_sources[part.m_source];
				for (size_t i = 0; i < indices.size(); ++i) {
					const auto &a = was.m_positions[old_indices[i]], &b = now.m_positions[indices[i]];
					if (a.m_position != b.m_position || was.m_blends[old_indices[i]].m_bones != now.m_blends[indices[i]].m_bones || was.m_colors[old_indices[i]] != now.m_colors[indices[i]])
						return false;
				}
				for (uint32_t set = 0; set < was.m_uv_sets; ++set) {
					if (!(part.m_sets >> set & 1))
						continue;
					for (size_t i = 0; i < indices.size(); i += 3 * every) {
						constexpr int steps = 12;
						for (int point = 0; point < (steps + 1) * (steps + 1) * 5; ++point) {
							const double p = point / 5 % (steps + 1) / double{ steps }, q = point / 5 / (steps + 1) / double{ steps };
							if (p + q > 1.)
								continue;
							const double inwards = around > 0. ? 0. : .02;
							const double part_of[3]{ (1. - p - q) * (1. - inwards) + inwards / 3., p * (1. - inwards) + inwards / 3., q * (1. - inwards) + inwards / 3. };
							double from[2]{}, to[2]{};
							for (size_t k = 0; k < 3; ++k)
								for (size_t axis = 0; axis < 2; ++axis) {
									from[axis] += part_of[k] * was.m_uvs[old_indices[i + k] * was.m_uv_sets + set][axis];
									to[axis] += part_of[k] * now.m_uvs[indices[i + k] * was.m_uv_sets + set][axis];
								}
							constexpr double sides[5][2]{ { 0., 0. }, { 1., 0. }, { -1., 0. }, { 0., 1. }, { 0., -1. } };
							const auto on_a_line = [&](double at, double add) { return std::fabs(at + add + 1e-3 - std::round(at + add + 1e-3)) < 5e-4; };
							if (on_a_line(from[0] * source.m_width, sides[point % 5][0] * around) || on_a_line(from[1] * source.m_height, sides[point % 5][1] * around))
								continue; // the last bit of a float decides which pixel it is
							// the middle of the pixel, so that nothing depends on the last bit
							const auto pixel = [](double at, double add) { return static_cast<int64_t>(std::floor(at + add + 1e-3)); };
							const int64_t from_x = pixel(from[0] * source.m_width, sides[point % 5][0] * around), from_y = pixel(from[1] * source.m_height, sides[point % 5][1] * around);
							const int64_t to_x = pixel(to[0] * packing.m_width, sides[point % 5][0] * around), to_y = pixel(to[1] * packing.m_height, sides[point % 5][1] * around);
							const auto wrap = [](int64_t at, int64_t side) { return (at % side + side) % side; };
							const int64_t unit = packing.m_unit;
							const auto& cell = packing.m_cells[static_cast<size_t>(wrap(to_y, packing.m_height) / unit * across + wrap(to_x, packing.m_width) / unit)];
							if (cell.m_source != part.m_source || cell.m_x * unit + wrap(to_x, unit) != wrap(from_x, source.m_width) || cell.m_y * unit + wrap(to_y, unit) != wrap(from_y, source.m_height))
								return false;
						}
					}
				}
			}
			return packing.m_cells.size() == size_t{ across } * down;
		}
	};

	constexpr s_box whole{ 0.f, 0.f, 1.f, 1.f };

	// two parts of one mesh
	s_case two(const std::vector<s_box>& first, const std::vector<s_box>& second, s_pack_source a, s_pack_source b, uint32_t sets = 1) {
		s_case made;
		made.m_meshes.push_back(empty_mesh(sets));
		add_part(made.m_meshes[0], "Body", first);
		add_part(made.m_meshes[0], "Dress", second);
		made.m_parts = { { 0, 0, 0 }, { 0, 1, 1 } };
		made.m_sources = { a, b };
		return made;
	}

	bool fits_below(const s_case& made) {
		return can_share_textures(made.m_meshes[0], { 0, 1 }, { made.m_sources[0].m_width, made.m_sources[1].m_width }, { made.m_parts[0].m_sets, made.m_parts[1].m_sets });
	}
}

// the body uses the first and the last row, but there is a hole in the middle
TEST(packing_free_places) {
	auto made = two({ { 0.f, 0.f, 1.f, .25f }, { 0.f, .75f, 1.f, 1.f } }, { { .25f, .25f, .5f, .5f } }, { 512, 512 }, { 512, 512 });
	CHECK(!fits_below(made));
	CHECK(made.run() && made.unscaled() && made.m_result->m_width == 512 && made.m_result->m_height == 512 && made.shows_the_same());
	CHECK(std::equal(made.m_meshes[0].m_uvs.begin(), made.m_meshes[0].m_uvs.begin() + 8, made.m_moved[0].m_uvs.begin())); // the larger one stays

	// room at the bottom, but the pieces are wider than the picture if they stand side by side
	std::vector<s_box> strips;
	for (int i = 0; i < 5; ++i)
		strips.push_back({ 0.f, .02f + .2f * i, .5f, .06f + .2f * i });
	made = two({ { 0.f, 0.f, 1.f, .3f } }, strips, { 512, 512 }, { 512, 512 });
	CHECK(!fits_below(made));
	CHECK(made.run() && made.unscaled() && made.m_result->m_width == 512 && made.m_result->m_height == 512 && made.shows_the_same());

	// the mod whose picture started it: twice as wide as high, a small part high up, the other one reaches almost to the bottom
	made = two({ { .002f, .003f, .6f, .9738f } }, { { .7719f, .0369f, .837f, .23f } }, { 2048, 1024 }, { 2048, 1024 });
	CHECK(made.run() && made.unscaled() && made.m_result->m_width == 2048 && made.m_result->m_height == 1024 && made.shows_the_same());
}

TEST(packing_grows) {
	auto made = two({ whole }, { whole }, { 256, 256 }, { 256, 256 });
	CHECK(!fits_below(made));
	CHECK(made.run() && made.unscaled() && made.m_result->m_width * made.m_result->m_height == 2 * 256 * 256 && made.shows_the_same(0.));

	// as large as it can be: side by side, with nothing around the edge of each
	made = two({ whole }, { whole }, { 2048, 2048 }, { 2048, 2048 });
	CHECK(made.run() && made.unscaled() && made.m_result->m_width * made.m_result->m_height == largest_shared_pixels && (std::max)(made.m_result->m_width, made.m_result->m_height) == largest_shared_side && made.shows_the_same(0.));

	made = two({ { 0.f, 0.f, .9f, .9f } }, { { 0.f, 0.f, .9f, .9f } }, { 512, 128 }, { 128, 512 });
	CHECK(made.run() && made.unscaled() && made.shows_the_same());
}

TEST(packing_scales_down) {
	s_case made;
	made.m_meshes.push_back(empty_mesh());
	for (uint32_t i = 0; i < 4; ++i) {
		add_part(made.m_meshes[0], "Part", { whole });
		made.m_parts.push_back({ 0, i, i });
		made.m_sources.push_back({ i == 3 ? 256u : 2048u, i == 3 ? 256u : 2048u });
	}
	CHECK(made.run() && !made.unscaled() && made.m_result->m_width * made.m_result->m_height <= largest_shared_pixels && made.shows_the_same(0.));
	if (!made.m_result)
		return;
	CHECK(made.m_result->m_sources[3] == made.m_sources[3]); // the small one gives no room
	for (size_t i = 0; i < 3; ++i)
		CHECK(made.m_result->m_sources[i].m_width >= 1024 && made.m_result->m_sources[i].m_width < 2048 && made.m_result->m_sources[i].m_width % 4 == 0);
}

// the coordinates of two pieces that touch belong to one or the other by their triangles, not by where they lie
TEST(packing_touching_pieces) {
	auto made = two({ { 0.f, 0.f, 1.f, .4f } }, { { 0.f, 0.f, .25f, .25f }, { .25f, .25f, .5f, .5f }, { .5f, .25f, .75f, .75f }, { 0.f, .25f, .25f, .5f } }, { 256, 256 }, { 128, 128 });
	CHECK(made.run() && made.unscaled() && made.shows_the_same());
}

TEST(packing_repeats) {
	// whole pictures away, for both
	auto made = two({ { 1.f, -2.f, 2.f, -1.6f } }, { { 5.1f, 3.1f, 5.4f, 3.4f }, { .1f, .1f, .4f, .4f } }, { 256, 256 }, { 256, 256 });
	CHECK(!fits_below(made));
	CHECK(made.run() && made.unscaled() && made.m_result->m_width == 256 && made.m_result->m_height == 256 && made.shows_the_same());

	// over the edge
	made = two({ { 0.f, .2f, 1.f, .8f } }, { { -.25f, -.125f, .25f, .125f } }, { 256, 256 }, { 256, 256 });
	CHECK(made.run() && made.unscaled() && made.shows_the_same());

	// three times across, both the one that moves and the one that stays while the picture grows
	made = two({ { 0.f, 0.f, 1.f, .5f } }, { { 0.f, 0.f, 3.f, 1.f } }, { 256, 256 }, { 128, 128 });
	CHECK(made.run() && made.unscaled() && made.shows_the_same());
	made = two({ { 0.f, 0.f, 3.f, 1.f } }, { whole }, { 256, 256 }, { 128, 128 });
	CHECK(made.run() && made.unscaled() && made.shows_the_same());

	// many small triangles that run on and on need the picture only once
	std::vector<s_box> tiles;
	for (int i = 0; i < 300; ++i)
		tiles.push_back({ i * .25f, .1f, i * .25f + .25f, .3f });
	made = two({ { 0.f, 0.f, 1.f, .5f } }, tiles, { 256, 256 }, { 256, 256 });
	auto& indices = made.m_meshes[0].m_sub_meshes[1].m_indices; // hang them together
	for (size_t i = 6; i < indices.size(); i += 6)
		for (const size_t k : { 0, 2, 5 })
			indices[i + k] = k ? indices[i - 2] : indices[i - 5];
	const size_t before = made.m_meshes[0].m_positions.size();
	CHECK(made.run() && made.unscaled() && made.m_result->m_width == 256 && made.m_result->m_height == 256 && made.shows_the_same());
	CHECK(made.m_moved[0].m_positions.size() > before);

	// it can go on forever if it stays where it is, also if it is the smaller one
	for (const uint32_t side : { 1024u, 256u }) {
		made = two({ whole }, { { 0.f, 0.f, 500.f, 1.f } }, { 512, 512 }, { side, side });
		CHECK(made.run() && made.unscaled() && made.shows_the_same(0.));
	}

	// in both directions so often that it only fits when it is scaled down, and too often even for that
	made = two({ whole }, { { 0.f, 0.f, 12.f, 12.f } }, { 512, 512 }, { 1024, 1024 });
	CHECK(made.run() && made.m_result->m_sources[1].m_width < 1024 && made.shows_the_same(0.));
	made = two({ whole }, { { 0.f, 0.f, 500.f, 500.f } }, { 512, 512 }, { 1024, 1024 });
	CHECK(!made.run() && made.m_failed == pack_failure::repeats && made.m_refused == 1);
}

// the part that stays lies wholly in another tile, and there is only room for a margin that ends at the edge
TEST(packing_kept_in_another_tile) {
	for (const uv& tile : { uv{ 0.f, 0.f }, uv{ 1.f, 0.f }, uv{ -3.f, 2.f } }) {
		auto made = two({ { tile[0], tile[1], tile[0] + 1.f, tile[1] + .25f } }, { { 0.f, 0.f, 1.f, .25f } }, { 64, 64 }, { 64, 64 });
		CHECK(made.run() && made.unscaled() && made.m_result->m_width == 64 && made.m_result->m_height == 64 && made.shows_the_same(0.));
	}
}

// two parts with the same picture and the same vertices, but the game reads the second set only for one of them
TEST(packing_shared_vertices_and_sets) {
	for (const size_t reads : { 0, 1 }) {
		auto made = two({ { .2f, .2f, .5f, .5f } }, { { .2f, .2f, .5f, .5f } }, { 128, 128 }, { 128, 128 }, 2);
		auto& mesh = made.m_meshes[0];
		mesh.m_sub_meshes[1].m_indices = mesh.m_sub_meshes[0].m_indices;
		for (size_t vertex = 0; vertex < 4; ++vertex)
			mesh.m_uvs[vertex * 2 + 1][0] += .125f; // both sets overlap, so they move together
		add_part(mesh, "Hair", { whole });
		made.m_parts = { { 0, 0, 0 }, { 0, 1, 0 }, { 0, 2, 1 } };
		made.m_parts[reads].m_sets = 3;
		made.m_sources = { { 128, 128 }, { 256, 256 } };
		CHECK(made.run() && made.unscaled() && made.shows_the_same(0.));
		const auto& moved = made.m_moved[0];
		for (const uint32_t index : moved.m_sub_meshes[1 - reads].m_indices) // nobody reads it there, so it stays
			CHECK(moved.m_uvs[index * 2 + 1][1] == .2f || moved.m_uvs[index * 2 + 1][1] == .5f);
	}
}

namespace {
	// islands beside each other, each a grid of squares
	void add_grids(s_drawn_mesh& mesh, uint32_t across, uint32_t down, uint32_t side, float used) {
		s_drawn_sub_mesh part{ "Part", {}, {} };
		for (uint32_t island = 0; island < across * down; ++island) {
			const auto first = static_cast<uint32_t>(mesh.m_positions.size());
			for (uint32_t i = 0; i < (side + 1) * (side + 1); ++i) {
				const float x = used * static_cast<float>(i % (side + 1)) / static_cast<float>(side), y = used * static_cast<float>(i / (side + 1)) / static_cast<float>(side);
				mesh.m_uvs.push_back({ (static_cast<float>(island % across) + x) / static_cast<float>(across), (static_cast<float>(island / across) + y) / static_cast<float>(down) });
			}
			for (uint32_t i = 0; i < side * side; ++i) {
				const uint32_t corner = first + i / side * (side + 1) + i % side, below = corner + side + 1;
				part.m_indices.insert(part.m_indices.end(), { corner, corner + 1, below, corner + 1, below + 1, below });
			}
			mesh.m_positions.resize(mesh.m_uvs.size());
			mesh.m_blends.resize(mesh.m_uvs.size());
			mesh.m_colors.resize(mesh.m_uvs.size());
		}
		mesh.m_sub_meshes.push_back(std::move(part));
	}

	s_case grids(uint32_t parts, uint32_t across, uint32_t down, uint32_t side, float used) {
		s_case made;
		made.m_meshes.push_back(empty_mesh());
		for (uint32_t i = 0; i < parts; ++i) {
			add_grids(made.m_meshes[0], across, down, side, used);
			made.m_parts.push_back({ 0, i, i });
			made.m_sources.push_back({ 2048, 2048 });
		}
		return made;
	}
}

// ordinary parts, only many or detailed ones, that have to be scaled: that must not be too much work
TEST(packing_detailed_parts) {
	const auto packs = [](s_case made, uint32_t smallest, size_t every) {
		return made.run() && !made.unscaled() && made.m_result->m_width * made.m_result->m_height == largest_shared_pixels && made.shows_the_same(0., every) &&
			std::ranges::all_of(made.m_result->m_sources, [&](const s_pack_source& each) { return each.m_width >= smallest; });
	};
	CHECK(packs(grids(4, 4, 3, 50, .93f), 1024, 97)); // 60000 triangles each
	CHECK(packs(grids(6, 4, 3, 28, .93f), 1024, 97)); // 19000
	CHECK(packs(grids(16, 1, 1, 4, 1.f), 512, 1));    // 32
}

// very many islands in the part that stays are no work: only the others are moved
TEST(packing_many_kept_islands) {
	auto made = two({}, { { .1f, .1f, .4f, .4f } }, { 2048, 2048 }, { 1024, 1024 });
	std::vector<s_box> boxes;
	for (int i = 0; i < 40000; ++i)
		boxes.push_back({ static_cast<float>(i) / 40000.f * .9f, .02f, static_cast<float>(i) / 40000.f * .9f + .0005f, .98f });
	add_part(made.m_meshes[0], "Hair", boxes);
	auto& indices = made.m_meshes[0].m_sub_meshes[2].m_indices;
	for (size_t i = 0; i < boxes.size(); ++i) // one triangle of each
		std::copy_n(indices.begin() + static_cast<ptrdiff_t>(i * 6), 3, indices.begin() + static_cast<ptrdiff_t>(i * 3));
	indices.resize(boxes.size() * 3);
	made.m_parts[0].m_sub_mesh = 2;
	CHECK(made.run() && made.unscaled() && made.shows_the_same(0., 997));
}

// a picture larger than any that is made here stays as it is, and nothing is put on what it uses
TEST(packing_kept_larger_than_any) {
	auto made = two({ { 0.f, 0.f, 1.f, .7f } }, { { 0.f, 0.f, .5f, .5f } }, { 8192, 512 }, { 64, 64 });
	CHECK(made.run() && made.unscaled() && made.m_result->m_width == 8192 && made.shows_the_same());
}

// what cannot fit is known before anything is tried
TEST(packing_hopeless) {
	auto made = grids(256, 1, 1, 4, 1.f);
	CHECK(!made.run() && made.m_failed == pack_failure::no_room);
}

// a triangle over very many tiles is reserved in another way, but with a margin too
TEST(packing_kept_tall_triangle) {
	auto made = two({}, { { 0.f, 0.f, 1.f, .9f } }, { 256, 256 }, { 256, 256 });
	add_part(made.m_meshes[0], "Tall", { { .3f, 0.f, .31f, 100.f } });
	made.m_meshes[0].m_sub_meshes.erase(made.m_meshes[0].m_sub_meshes.begin());
	made.m_parts = { { 0, 1, 0 }, { 0, 0, 1 } };
	CHECK(made.run() && made.unscaled() && made.shows_the_same(3.5));
}

// two pieces of one picture hang together and are wider than any texture: that one has to get smaller, not the other
TEST(packing_scales_the_wide_one) {
	auto made = two({ { 0.f, 0.f, .5f, .4f } }, { { -.9f, .1f, .95f, .11f }, { 0.f, .1f, 1.95f, .11f } }, { 2048, 2048 }, { 2048, 2048 });
	made.m_fixed = s_pack_fixed{ 64, 64, { { 0.f, 0.f }, { .1f, 0.f }, { 0.f, .1f } } };
	CHECK(made.run() && made.m_result->m_sources[0] == made.m_sources[0] && made.m_result->m_sources[1].m_width < 2048 && made.shows_the_same(0.));
}

TEST(packing_too_much_work) {
	const auto start = std::chrono::steady_clock::now();
	// very many triangles that run over 15 pictures, in the part that stays and in the other one
	for (const size_t tall : { 0, 1 }) {
		auto made = two({}, {}, { 2048, 2048 }, { 2048, 2048 });
		for (size_t part = 0; part < 2; ++part) {
			std::vector<s_box> boxes;
			for (int i = 0; i < (part == tall ? 60000 : 1); ++i)
				boxes.push_back({ static_cast<float>(i % 1000) / 1000.f, 0.f, static_cast<float>(i % 1000 + 1) / 1000.f, part == tall ? 15.f : .5f });
			add_part(made.m_meshes[0], "Part", boxes);
		}
		made.m_meshes[0].m_sub_meshes.erase(made.m_meshes[0].m_sub_meshes.begin(), made.m_meshes[0].m_sub_meshes.begin() + 2);
		CHECK(!made.run() && made.m_failed == pack_failure::repeats && made.m_refused == tall);
	}
	// long but thin ones are little work
	auto slivers = two({ { 0.f, 0.f, 1.f, .5f } }, std::vector<s_box>(400, whole), { 2048, 2048 }, { 2048, 2048 });
	for (size_t i = 0; i < 400; ++i) {
		const float at = (static_cast<float>(i) - 200.f) / 250.f;
		const uv corners[]{ { -.45f + at, -.45f }, { -.449f + at, -.45f }, { 1.45f + at, 1.45f }, { 1.45f + at, 1.45f } };
		std::ranges::copy(corners, slivers.m_meshes[0].m_uvs.begin() + 4 + static_cast<ptrdiff_t>(i) * 4);
	}
	CHECK(slivers.run() && slivers.m_failed == pack_failure::none);
	// no picture repeats, but there are very many pieces
	std::vector<s_box> pieces(400000, { 0.f, 0.f, .5f, .5f });
	auto made = two({ { 0.f, 0.f, 1.f, .5f } }, pieces, { 2048, 2048 }, { 2048, 2048 });
	CHECK(!made.run() && made.m_failed == pack_failure::too_many_pieces);
	CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(60)); // a second or two, more in a debug build
}

// made cases of all kinds with fixed seeds: whatever the way they are packed, every triangle has to show what it showed before
TEST(packing_random) {
	int wrong = 0, same_size = 0, grown = 0;
	for (uint64_t seed = 1; seed <= 900; ++seed) {
		made::c_random random(seed);
		const auto real = [&](float low, float high) { return low + (high - low) * static_cast<float>(random.next(4096)) / 4096.f; };
		const auto side = [&] { return 64u << random.next(3); };
		const auto place = [&](float width, float height) {
			uv at{ real(.07f, .92f - width), real(.07f, .92f - height) };
			if (const uint32_t kind = random.next(4); kind == 0) // in another tile
				at = { at[0] + static_cast<float>(random.next(5)) - 2.f, at[1] + static_cast<float>(random.next(5)) - 2.f };
			else if (kind == 1) // over the edge
				at[random.next(2)] = real(-.9f, -.1f) * width;
			return at;
		};
		s_case made;
		const uint32_t sets = 1 + random.next(2), meshes = 1 + random.next(2), parts = 2 + random.next(3);
		made.m_meshes.resize(meshes, empty_mesh(sets));
		made.m_unit = random.next(3) ? 4 : 8;
		for (uint32_t p = 0; p < parts; ++p) {
			const uint32_t m = random.next(meshes);
			auto& mesh = made.m_meshes[m];
			const size_t first = mesh.m_positions.size();
			std::vector<s_box> boxes, second;
			for (uint32_t i = 1 + random.next(4); i-- > 0;) {
				const float width = real(.05f, .75f), height = real(.05f, .4f);
				const auto at = place(width, height), other = random.next(2) ? place(width, height) : at;
				boxes.push_back({ at[0], at[1], at[0] + width, at[1] + height });
				second.push_back({ other[0], other[1], other[0] + width, other[1] + height });
			}
			add_part(mesh, "Part", boxes);
			for (size_t i = 0; sets == 2 && i < second.size(); ++i)
				for (size_t corner = 0; corner < 4; ++corner)
					mesh.m_uvs[(first + i * 4 + corner) * 2 + 1] = { corner % 2 ? second[i].m_right : second[i].m_left, corner / 2 ? second[i].m_bottom : second[i].m_top };
			auto& indices = mesh.m_sub_meshes.back().m_indices;
			if (const size_t before = mesh.m_sub_meshes.size(); before > 1 && !random.next(3)) // a triangle in common with the part before
				std::copy_n(mesh.m_sub_meshes[before - 2].m_indices.begin(), 3, indices.begin());
			size_t source = made.m_sources.size();
			if (source && !random.next(3))
				source = random.next(static_cast<uint32_t>(source));
			else
				made.m_sources.push_back({ side(), side() });
			made.m_parts.push_back({ m, static_cast<uint32_t>(mesh.m_sub_meshes.size() - 1), source, sets == 2 && random.next(2) ? 3u : 1u });
		}
		if (!random.next(4)) {
			const float edge = real(.1f, .8f);
			made.m_fixed = s_pack_fixed{ side(), side(), { { 0.f, 0.f }, { edge, 0.f }, { 0.f, edge } } };
		}
		if (!made.run() || !made.shows_the_same(3.5)) {
			++wrong;
			std::printf("  seed %u is wrong\n", static_cast<uint32_t>(seed));
			continue;
		}
		const bool kept = std::ranges::any_of(made.m_sources, [&](const s_pack_source& each) { return each.m_width == made.m_result->m_width && each.m_height == made.m_result->m_height; });
		++(kept ? same_size : grown);
	}
	CHECK(!wrong && same_size > 100 && grown > 100); // both ways were taken
}

TEST(packing_common_vertices) {
	auto made = two({ { 0.f, 0.f, .5f, .5f } }, { { 0.f, 0.f, .5f, .5f } }, { 256, 256 }, { 256, 256 });
	made.m_meshes[0].m_sub_meshes[1].m_indices = made.m_meshes[0].m_sub_meshes[0].m_indices;
	add_part(made.m_meshes[0], "Hair", { whole }); // not in the group, but it uses two of the vertices
	made.m_meshes[0].m_sub_meshes[2].m_indices = { 0, 1, 8 };
	CHECK(!fits_below(made));
	const auto before = made.m_meshes[0];
	CHECK(made.run() && made.unscaled() && made.shows_the_same());
	if (!made.m_result)
		return;
	const auto& moved = made.m_moved[0];
	CHECK(moved.m_positions.size() > before.m_positions.size() && moved.m_blends.size() == moved.m_positions.size() && moved.m_colors.size() == moved.m_positions.size() && moved.m_uvs.size() == moved.m_positions.size());
	CHECK(moved.m_sub_meshes[2].m_indices == before.m_sub_meshes[2].m_indices && moved.m_uvs[0] == before.m_uvs[0] && moved.m_uvs[1] == before.m_uvs[1] && moved.m_uvs[8] == before.m_uvs[8]);
}

// the back of cloth is drawn with the second set
TEST(packing_second_set) {
	auto made = two({ { 0.f, 0.f, 1.f, .5f } }, { { 0.f, 0.f, .25f, .25f } }, { 256, 256 }, { 256, 256 }, 2);
	auto& uvs = made.m_meshes[0].m_uvs;
	for (size_t vertex = 4; vertex < 8; ++vertex) {
		uvs[vertex * 2 + 1][0] += .5f;
		uvs[vertex * 2 + 1][1] += .5f;
	}
	made.m_parts[1].m_sets = 3;
	CHECK(made.run() && made.unscaled() && made.shows_the_same());

	// not read by the game: it can hold anything, and it stays
	uvs[4 * 2 + 1] = { 700.f, -3.f };
	made.m_parts[1].m_sets = 1;
	CHECK(made.run() && made.unscaled() && made.shows_the_same() && made.m_moved[0].m_uvs[4 * 2 + 1] == uvs[4 * 2 + 1]);

	// a copy of the first goes with it
	for (size_t vertex = 4; vertex < 8; ++vertex)
		uvs[vertex * 2 + 1] = uvs[vertex * 2];
	CHECK(made.run() && made.m_moved[0].m_uvs[4 * 2] != uvs[4 * 2] && made.m_moved[0].m_uvs[4 * 2 + 1] == made.m_moved[0].m_uvs[4 * 2]);

	// the simple way below looks at the second set of the larger one too
	made = two({ { 0.f, 0.f, 1.f, .5f } }, { { 0.f, 0.f, .25f, .25f } }, { 256, 256 }, { 128, 128 }, 2);
	CHECK(fits_below(made));
	for (size_t vertex = 0; vertex < 4; ++vertex)
		made.m_meshes[0].m_uvs[vertex * 2 + 1][1] += .5f;
	CHECK(fits_below(made)); // the game does not read it
	made.m_parts[0].m_sets = 3;
	CHECK(!fits_below(made) && made.run() && made.unscaled() && made.shows_the_same());
}

TEST(packing_many_parts_and_meshes) {
	s_case made;
	for (size_t m = 0; m < 3; ++m) {
		made.m_meshes.push_back(empty_mesh());
		for (uint32_t i = 0; i < 2; ++i) {
			const float at = .1f * static_cast<float>(m * 2 + i);
			add_part(made.m_meshes[m], "Part", { { at, at, at + .4f, at + .3f }, { 0.f, .9f, .1f, 1.f } });
			made.m_parts.push_back({ m, i, m == 2 ? size_t{ 1 } : m * 2 + i }); // the last mesh uses a picture of the first
		}
	}
	made.m_sources = { { 256, 256 }, { 256, 128 }, { 64, 64 }, { 128, 512 } };
	CHECK(made.run() && made.unscaled() && made.shows_the_same());
}

// what the mod leaves alone keeps its coordinates, so its picture fills the new one
TEST(packing_fixed) {
	auto made = two({ { 0.f, 0.f, .5f, .5f } }, { { .5f, 0.f, 1.f, .5f } }, { 256, 256 }, { 256, 256 });
	made.m_fixed = s_pack_fixed{ 256, 256, { { 0.f, 0.f }, { 1.f, 0.f }, { 0.f, 1.f } } };
	CHECK(made.run() && made.unscaled() && made.m_result->m_width * made.m_result->m_height > 256 * 256 && made.shows_the_same());
	if (made.m_result) {
		const auto& packing = *made.m_result;
		const uint32_t across = packing.m_width / 4, down = packing.m_height / 4;
		bool kept = true;
		for (uint32_t y = 0; y < down; ++y)
			for (uint32_t x = 0; (x + 1.) / across + (y + 1.) / down < 1.; ++x)
				kept &= packing.m_cells[y * across + x].m_source == 2 && packing.m_cells[y * across + x].m_x == x && packing.m_cells[y * across + x].m_y == y;
		CHECK(kept);
	}
	made.m_fixed->m_corners = { { 0.f, 0.f }, { 1.f, 0.f }, { 0.f, 1.f }, { 1.f, 0.f }, { 0.f, 1.f }, { 1.f, 1.f } };
	CHECK(!made.run() && made.m_failed == pack_failure::no_room);
}

TEST(packing_broken_coordinates) {
	const float bad[]{ std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::max() };
	for (const float each : bad)
		for (const size_t vertex : { 0, 5 }) {
			auto made = two({ { 0.f, 0.f, 1.f, .5f } }, { { .1f, .1f, .25f, .25f } }, { 256, 256 }, { 256, 256 });
			made.m_meshes[0].m_uvs[vertex][1] = each;
			CHECK(made.run() && made.unscaled());
			for (const auto& at : made.m_moved[0].m_uvs)
				CHECK(std::isfinite(at[0]) && std::isfinite(at[1]));
		}
	std::stop_source stop;
	stop.request_stop();
	const auto made = two({ whole }, { whole }, { 256, 256 }, { 256, 256 });
	pack_failure failed = pack_failure::none;
	size_t refused = 0;
	const s_drawn_mesh* const mesh = &made.m_meshes[0];
	CHECK(!pack({ &mesh, 1 }, made.m_parts, made.m_sources, nullptr, 4, stop.get_token(), failed, refused) && failed == pack_failure::none);
}

namespace {
	s_texture flat(uint32_t width, uint32_t height, std::array<uint8_t, 4> color, bool srgb = true) {
		return { width, height, srgb, { encode_bc7({ width, height, std::vector<std::array<uint8_t, 4>>(size_t{ width } * height, color) }) } };
	}
}

TEST(packing_textures) {
	auto made = two({ { 0.f, 0.f, 1.f, .75f } }, { { .25f, .25f, .5f, .5f }, { .7f, .1f, .8f, .9f } }, { 256, 128 }, { 128, 128 });
	made.m_unit = 8; // the light maps are half as large
	CHECK(made.run() && made.unscaled() && made.shows_the_same());
	if (!made.m_result)
		return;
	const auto& packing = *made.m_result;
	const auto random = [](uint32_t width, uint32_t height, uint64_t seed) { return s_texture{ width, height, false, { made::bytes(static_cast<size_t>(bc7_size(width, height)), seed) } }; };
	const uint32_t across = packing.m_width / 8;
	for (const uint32_t shift : { 0u, 1u }) {
		const auto first = random(256 >> shift, 128 >> shift, 3), second = random(128 >> shift, 128 >> shift, 4);
		const s_texture* const pictures[]{ &first, &second };
		const auto texture = packed_texture(packing, pictures, shift, {});
		CHECK(texture && texture->m_width == packing.m_width >> shift && texture->m_height == packing.m_height >> shift && texture->m_levels.size() == 1 && !texture->m_srgb);
		if (!texture)
			continue;
		// every cell of the packing holds the blocks it names: no pixel was encoded again
		const size_t blocks = 2u >> shift, row = texture->m_width / 4;
		bool same = true;
		for (size_t i = 0; i < packing.m_cells.size(); ++i) {
			const auto& cell = packing.m_cells[i];
			if (cell.m_source == s_packing::nothing)
				continue;
			const auto& from = *pictures[cell.m_source];
			for (size_t k = 0; k < blocks * blocks; ++k)
				same &= !std::memcmp(&texture->m_levels[0][((i / across * blocks + k / blocks) * row + i % across * blocks + k % blocks) * 16], &from.m_levels[0][((cell.m_y * blocks + k / blocks) * (from.m_width / 4) + cell.m_x * blocks + k % blocks) * 16], 16);
		}
		CHECK(same);
	}

	// another size than the packing counts with, and nothing is left empty: the smaller levels would mix it in
	const auto small = flat(16, 16, { 200, 10, 10, 255 }), large = flat(128, 128, { 10, 200, 10, 255 });
	const s_texture* const pictures[]{ &small, &large };
	const auto texture = packed_texture(packing, pictures, 0, {});
	CHECK(texture);
	if (texture) {
		const auto image = decode_bc7(texture->m_levels[0], texture->m_width, texture->m_height);
		CHECK(std::ranges::all_of(image.m_pixels, [](const auto& pixel) { return (pixel[0] > 190 && pixel[1] < 20) || (pixel[0] < 20 && pixel[1] > 190); }));
	}
	// a texture that only one of them has
	const s_texture* const alone[]{ nullptr, &large };
	const auto one = packed_texture(packing, alone, 0, {});
	CHECK(one && std::ranges::all_of(decode_bc7(one->m_levels[0], one->m_width, one->m_height).m_pixels, [](const auto& pixel) { return pixel[1] > 190; }));
}

// halved again and again, a part takes nothing in from its neighbours
TEST(packing_margins) {
	auto made = two({ { 0.f, 0.f, 1.f, .4f } }, { { .3f, .3f, .7f, .6f }, { 0.f, .7f, .2f, 1.f } }, { 512, 512 }, { 512, 512 });
	CHECK(made.run() && made.unscaled() && made.m_result->m_width == 512 && made.m_result->m_height == 512);
	if (!made.m_result)
		return;
	const auto red = flat(512, 512, { 250, 0, 0, 255 }), blue = flat(512, 512, { 0, 0, 250, 255 });
	const s_texture* const pictures[]{ &red, &blue };
	auto texture = packed_texture(*made.m_result, pictures, 0, {});
	CHECK(texture && complete_levels(*texture, 0));
	if (!texture)
		return;
	for (size_t level = 0; level < 4; ++level) {
		const uint32_t side = 512u >> level;
		const auto image = decode_bc7(texture->m_levels[level], side, side);
		for (const auto& part : made.m_parts)
			for (const uint32_t index : made.m_moved[0].m_sub_meshes[part.m_sub_mesh].m_indices) {
				const auto& at = made.m_moved[0].m_uvs[index];
				for (int i = 0; i < 4; ++i) { // the four pixels that a graphics card reads there
					const auto x = (static_cast<int64_t>(std::floor(at[0] * side - .5f)) + i % 2 + side) % side, y = (static_cast<int64_t>(std::floor(at[1] * side - .5f)) + i / 2 + side) % side;
					const auto& pixel = image.m_pixels[static_cast<size_t>(y * side + x)];
					CHECK(pixel[part.m_source ? 0 : 2] < 12);
				}
			}
	}
}

// what the simple way refuses is packed now
TEST(packing_after_refusals) {
	const auto packs = [](const std::vector<s_box>& body, const std::vector<s_box>& dress) {
		auto made = two(body, dress, { 64, 64 }, { 32, 32 });
		return !fits_below(made) && made.run() && made.unscaled() && made.shows_the_same();
	};
	CHECK(packs({ { 0.f, 0.f, 1.f, .9f } }, { { 0.f, 0.f, .25f, .25f } }));
	CHECK(packs({ { 0.f, 0.f, 1.f, 1.5f } }, { { 0.f, 0.f, .25f, .25f } }));
	CHECK(packs({ { 0.f, 0.f, 1.f, .5f } }, { { 0.f, 0.f, 1.01f, 1.01f } }));
}
