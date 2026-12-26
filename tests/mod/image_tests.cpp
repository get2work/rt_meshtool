// SPDX-License-Identifier: GPL-3.0-or-later
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

#include "core/game/hash.h"
#include "core/image/atlas.h"
#include "core/image/card.h"
#include "core/image/texture.h"
#include "mod/made_mod.h"
#include "test.h"

using namespace rt_meshtool;

namespace {
	std::string hash_of(const s_image& image) { return sha256(made::view(image.m_pixels)); }

	// smooth colours with some noise and hard edges
	s_image made_picture(uint32_t width, uint32_t height, bool opaque) {
		s_image image{ width, height, {} };
		made::c_random random(21);
		for (uint32_t y = 0; y < height; ++y)
			for (uint32_t x = 0; x < width; ++x) {
				const bool inside = (x / 13 + y / 9) % 2;
				image.m_pixels.push_back({ static_cast<uint8_t>(x * 255 / width), static_cast<uint8_t>(inside ? y * 200 / height : 180), static_cast<uint8_t>(100 + random.next(12)), static_cast<uint8_t>(opaque ? 255 : inside ? 255 : x * 2 % 256) });
			}
		return image;
	}

	double decibels(const s_image& a, const s_image& b) {
		double sum = 0.;
		for (size_t i = 0; i < a.m_pixels.size(); ++i)
			for (size_t c = 0; c < 4; ++c)
				sum += std::pow(static_cast<double>(a.m_pixels[i][c]) - b.m_pixels[i][c], 2.);
		return sum > 0. ? 10. * std::log10(255. * 255. * 4. * static_cast<double>(a.m_pixels.size()) / sum) : 99.;
	}
}

// the wanted hash is from the decoder of Pillow, for the same made blocks
TEST(bc7_decodes_all_modes) {
	auto blocks = made::bytes(4096 * 16, 7);
	for (size_t i = 0; i < 4096; ++i) {
		const uint32_t mode = i % 8;
		blocks[16 * i] = static_cast<uint8_t>((blocks[16 * i] & ~((2u << mode) - 1)) | 1u << mode);
	}
	CHECK(hash_of(decode_bc7(blocks, 256, 256)) == "1d0ab45e1e054cff1efe7145b9596193b9d259df3bc9ea1e63e5488333a4c01f");
	blocks[5000] ^= 0x10;
	CHECK(hash_of(decode_bc7(blocks, 256, 256)) != "1d0ab45e1e054cff1efe7145b9596193b9d259df3bc9ea1e63e5488333a4c01f");

	bc7_block reserved{};
	reserved[5] = 0xff;
	CHECK(decode_bc7(reserved) == rgba_block{});
	CHECK(decode_bc7(std::span(blocks).first(100), 256, 256).m_pixels.empty() && decode_bc7({}, 0, 4).m_pixels.empty());
	CHECK(decode_bc7(std::span(blocks).first(16), 2, 1).m_pixels.size() == 2);
}

TEST(bc7_encodes) {
	for (const bool opaque : { true, false }) {
		const auto picture = made_picture(128, 64, opaque);
		const auto one = encode_bc7(picture, {}, 1);
		CHECK(one.size() == bc7_size(128, 64));
		for (const uint32_t threads : { 2u, 7u, 0u })
			CHECK(encode_bc7(picture, {}, threads) == one);
		CHECK(sha256(one) == (opaque ? "e95d80c16c7ff264c7c0428ea6c4c22ac2ec83df0f8a9fb7a052749fd933a5e9" : "3bbceb2dc9f581561a649bcc5b96e2a03f0858ff15dd2f9e1e597316017dee24")); // on every pc
		const double quality = decibels(picture, decode_bc7(one, 128, 64));
		CHECK(quality > 38.);
		if (opaque)
			CHECK(std::ranges::all_of(decode_bc7(one, 128, 64).m_pixels, [](const auto& pixel) { return pixel[3] == 255; }));
	}
	// one colour comes back as it is, or one step beside it
	for (int i = 0; i < 256; ++i) {
		rgba_block flat;
		flat.fill({ static_cast<uint8_t>(i), static_cast<uint8_t>(255 - i), 77, 255 });
		const auto back = decode_bc7(encode_bc7(flat));
		CHECK(std::abs(back[9][0] - i) <= 1 && std::abs(back[9][1] - (255 - i)) <= 1 && back[9][3] == 255);
	}
	CHECK(encode_bc7(s_image{ 3, 2, std::vector<std::array<uint8_t, 4>>(6) }).size() == 16);
	CHECK(encode_bc7(s_image{ 3, 2, {} }).empty());
	std::stop_source stop;
	stop.request_stop();
	CHECK(encode_bc7(made_picture(64, 64, true), stop.get_token()).empty());
}

TEST(texture_levels) {
	s_image picture{ 4, 2, { { 0, 0, 0, 0 }, { 255, 255, 255, 1 }, { 10, 10, 10, 2 }, { 10, 10, 10, 2 }, { 0, 0, 0, 0 }, { 255, 255, 255, 1 }, { 10, 10, 10, 3 }, { 10, 10, 10, 3 } } };
	const auto linear = smaller_levels(picture, false), srgb = smaller_levels(picture, true);
	CHECK(linear.size() == 2 && linear[0].m_width == 2 && linear[0].m_height == 1 && linear[1].m_width == 1 && linear[1].m_height == 1);
	CHECK((linear[0].m_pixels[0] == std::array<uint8_t, 4>{ 128, 128, 128, 0 }) && (linear[0].m_pixels[1] == std::array<uint8_t, 4>{ 10, 10, 10, 2 }));
	CHECK((srgb[0].m_pixels[0] == std::array<uint8_t, 4>{ 188, 188, 188, 0 }) && (srgb[0].m_pixels[1] == std::array<uint8_t, 4>{ 10, 10, 10, 2 }));
	const auto large = made_picture(256, 64, false);
	const auto one = smaller_levels(large, true, 1), many = smaller_levels(large, true, 9);
	CHECK(one.size() == 8 && std::ranges::equal(one, many, {}, hash_of, hash_of) && hash_of(one[0]) == "1669b7e916cf15aaee000b10e26a09657f6b23864fcb28a1372a4b1021818e67");
	CHECK(smaller_levels({ 3, 4, std::vector<std::array<uint8_t, 4>>(12) }, true).empty());
}

TEST(texture_complete) {
	const auto picture = made_picture(64, 32, true);
	const s_texture top{ 64, 32, true, { encode_bc7(picture) } };
	auto all = top, small = top, one_thread = top;
	CHECK(complete_levels(all, 0) && all.m_levels.size() == 7 && all.m_levels[0] == top.m_levels[0] && all.m_levels[6].size() == 16);
	CHECK(complete_levels(one_thread, 0, {}, 1) && one_thread.m_levels == all.m_levels);
	CHECK(complete_levels(small, 16) && small.m_width == 16 && small.m_height == 8 && small.m_levels.size() == 5 && small.m_levels[0] == all.m_levels[2]);

	s_problem problem;
	const auto file = write_dds(all);
	const auto back = read_dds(file, "made.dds", true, problem);
	CHECK(back && back->m_levels == all.m_levels);
	std::stop_source stop;
	stop.request_stop();
	auto cancelled = top;
	CHECK(!complete_levels(cancelled, 0, stop.get_token()) && cancelled.m_levels.size() == 1);
}

// RGBA and BGRA against our own encoder, BC1 and BC3 with two plain colours. BC2 is not tested
TEST(dds_other_formats) {
	s_problem problem;
	const auto pixels = made::bytes(16 * 16 * 4, 13);
	s_image picture{ 16, 16, std::vector<std::array<uint8_t, 4>>(256) };
	std::memcpy(picture.m_pixels.data(), pixels.data(), pixels.size());
	const auto rgba = read_dds(made::dds(16, 16, 29, pixels), "made.dds", true, problem);
	CHECK(rgba && rgba->m_levels.size() == 1 && rgba->m_levels[0] == encode_bc7(picture));
	for (auto& each : picture.m_pixels)
		std::swap(each[0], each[2]);
	const auto bgra = read_dds(made::dds(16, 16, 87, pixels), "made.dds", false, problem);
	CHECK(bgra && bgra->m_levels[0] == encode_bc7(picture));

	// two colours and nothing else: every format holds them exactly
	std::vector<uint8_t> bc1, bc3;
	for (int i = 0; i < 16; ++i) {
		const uint8_t colors[]{ 0x00, 0xf8, 0x1f, 0x00, 0x00, 0x55, 0x00, 0x55 }; // red above blue, in rows
		const uint8_t alphas[]{ 255, 0, 0, 0, 0, 0, 0, 0 };
		bc1.insert(bc1.end(), colors, colors + 8);
		bc3.insert(bc3.end(), alphas, alphas + 8);
		bc3.insert(bc3.end(), colors, colors + 8);
	}
	for (const auto& [dxgi, blocks] : { std::pair(72u, &bc1), std::pair(78u, &bc3) }) {
		const auto texture = read_dds(made::dds(16, 16, dxgi, *blocks), "made.dds", true, problem);
		CHECK(texture);
		if (!texture)
			continue;
		const auto image = decode_bc7(texture->m_levels[0], 16, 16);
		CHECK(image.m_pixels[0][0] >= 254 && image.m_pixels[0][2] <= 1 && image.m_pixels[16][0] <= 1 && image.m_pixels[16][2] >= 254 && image.m_pixels[0][3] == 255);
	}

	// the old header, which has no word about the colour space
	auto old = made::dds(16, 16, 0, {});
	old.resize(128);
	std::memcpy(old.data() + 84, "DXT5", 4);
	old.insert(old.end(), bc3.begin(), bc3.end());
	CHECK(read_dds(old, "made.dds", true, problem) && read_dds(old, "made.dds", false, problem));
}

TEST(dds_refusals) {
	const auto pixels = made::bytes(16 * 16, 1);
	const auto whole = made::dds(16, 16, 99, pixels);
	s_problem problem;
	CHECK(read_dds(whole, "made.dds", true, problem));
	CHECK(read_dds(whole, "made.dds", true, problem, true)->m_levels.empty());
	const auto refused = [&](const std::vector<uint8_t>& file, bool srgb, problem_kind kind) {
		problem = {};
		const bool result = !read_dds(file, "made.dds", srgb, problem) && problem.m_kind == kind && problem.m_subject == "made.dds" && !problem.m_detail.empty();
		problem = {};
		return result && !read_dds(file, "made.dds", srgb, problem, true) && problem.m_kind == kind;
	};
	const auto with = [&](size_t at, uint32_t value) {
		auto file = whole;
		std::memcpy(file.data() + at, &value, 4);
		return file;
	};
	CHECK(refused({}, true, problem_kind::file_damaged));
	CHECK(refused(with(0, 0), true, problem_kind::file_damaged));
	CHECK(refused(with(128, 95), true, problem_kind::not_supported)); // BC6H
	CHECK(refused(with(132, 4), true, problem_kind::not_supported));  // volume
	CHECK(refused(with(136, 4), true, problem_kind::not_supported));  // cube
	CHECK(refused(with(140, 2), true, problem_kind::not_supported));  // list of pictures
	CHECK(refused(with(84, 0x31495441), true, problem_kind::not_supported)); // ATI1
	for (const uint32_t side : { 0u, 16384u, 0x80000000u, 0xffffffffu }) {
		CHECK(refused(with(12, side), true, problem_kind::file_damaged));
		CHECK(refused(with(16, side), true, problem_kind::file_damaged));
	}
	for (const uint32_t side : { 1u, 2u, 15u }) // scaled
		CHECK(read_dds(with(12, side), "made.dds", true, problem) && read_dds(with(16, side), "made.dds", true, problem));
	CHECK(refused(with(12, 32), true, problem_kind::file_damaged)); // too short for it
	CHECK(refused(with(28, 5), true, problem_kind::file_damaged));
	CHECK(read_dds(with(28, 3), "made.dds", true, problem)->m_levels.size() == 1); // not all levels: only the first counts
	for (size_t size = 0; size < whole.size(); ++size) {
		problem = {};
		CHECK(!read_dds(std::span(whole).first(size), "made.dds", true, problem) && problem.m_kind == problem_kind::file_damaged);
	}
	made::c_random random(3);
	for (int round = 0; round < 20'000; ++round) {
		auto file = whole;
		for (int i = 0; i < 3; ++i)
			file[random.next(148)] = random.byte();
		read_dds(file, "made.dds", true, problem);
	}
}

namespace {
	// two squares of two triangles: the first uses the upper half of its picture, the second a corner of its own
	s_drawn_mesh made_drawn(float big_bottom, float small_side) {
		s_drawn_mesh mesh;
		mesh.m_positions.resize(8);
		mesh.m_blends.resize(8);
		mesh.m_colors.resize(8);
		mesh.m_uv_sets = 1;
		mesh.m_uvs = { { 0.f, 0.f }, { 1.f, 0.f }, { 0.f, big_bottom }, { 1.f, big_bottom }, { 0.f, 0.f }, { small_side, 0.f }, { 0.f, small_side }, { small_side, small_side } };
		mesh.m_sub_meshes = { { "Body", { 0, 1, 2, 1, 3, 2 }, {} }, { "Dress", { 4, 5, 6, 5, 7, 6 }, {} } };
		return mesh;
	}

	s_part_textures made_textures(uint32_t side, uint64_t seed) {
		const size_t size = static_cast<size_t>(bc7_size(side, side));
		return { { side, side, true, { made::bytes(size, seed) } }, { side, side, false, { made::bytes(size, seed + 1) } } };
	}
}

TEST(atlas_moves) {
	const std::array textures{ made_textures(64, 1), made_textures(32, 5) };
	s_problem problem;
	auto mesh = made_drawn(.5f, .25f);
	const auto before = mesh.m_uvs;
	const auto shared = share_textures(mesh, { 0, 1 }, textures, problem);
	CHECK(shared);
	if (!shared)
		return;
	CHECK(shared->m_into == 0 && shared->m_moved == 1);
	// rows 0 to 34 are in use, so 36 to 63 are free. the piece has 10 rows with its margin, 12 as blocks
	CHECK((shared->m_bands == std::vector<s_band>{ { 0, 0, 12, 12, 0, 44 } }));
	CHECK(std::equal(before.begin(), before.begin() + 4, mesh.m_uvs.begin()));
	CHECK((mesh.m_uvs[4] == std::array{ 0.f, 44.f / 64.f }) && (mesh.m_uvs[7] == std::array{ 8.f / 64.f, 52.f / 64.f }));
	const auto& result = shared->m_textures.m_diffuse.m_levels[0];
	CHECK(std::equal(result.begin() + 11 * 16 * 16, result.begin() + 11 * 16 * 16 + 48, textures[1].m_diffuse.m_levels[0].begin()));
	CHECK(std::equal(result.begin(), result.begin() + 11 * 16 * 16, textures[0].m_diffuse.m_levels[0].begin()));
	CHECK(shared->m_textures.m_light_map.m_levels[0] != textures[0].m_light_map.m_levels[0]);

	auto turned = made_drawn(.5f, .25f);
	const auto other = share_textures(turned, { 1, 0 }, { textures[1], textures[0] }, problem);
	CHECK(other && other->m_into == 0 && turned.m_uvs == mesh.m_uvs);
}

// what does not fit below the other picture is refused here, and packed instead: see packing_after_refusals
TEST(atlas_refusals) {
	const std::array textures{ made_textures(64, 1), made_textures(32, 5) };
	const auto refused = [&](s_drawn_mesh mesh, const std::array<s_part_textures, 2>& used) {
		const auto before = mesh.m_uvs;
		s_problem problem;
		return !share_textures(mesh, { 0, 1 }, used, problem) && problem.m_kind == problem_kind::not_supported && problem.m_subject == "Dress" && std::ranges::equal(made::view(mesh.m_uvs), made::view(before)); // a nan is not equal to itself
	};
	CHECK(refused(made_drawn(.9f, .25f), textures));  // no free rows
	CHECK(refused(made_drawn(1.5f, .25f), textures)); // repeats
	CHECK(refused(made_drawn(.5f, 1.01f), textures));
	CHECK(refused(made_drawn(.5f, std::numeric_limits<float>::quiet_NaN()), textures));
	CHECK(refused(made_drawn(.5f, std::numeric_limits<float>::infinity()), textures));
	auto common = made_drawn(.5f, .25f);
	common.m_sub_meshes[1].m_indices[0] = 0;
	CHECK(refused(common, textures));
	auto flat = textures;
	flat[1].m_diffuse.m_height = 16;
	CHECK(refused(made_drawn(.5f, .25f), flat));
	auto cut = textures;
	cut[0].m_light_map.m_levels[0].pop_back();
	CHECK(refused(made_drawn(.5f, .25f), cut));
	auto mesh = made_drawn(.5f, .25f);
	s_problem problem;
	CHECK(!share_textures(mesh, { 0, 0 }, textures, problem) && !share_textures(mesh, { 0, 2 }, textures, problem));
}

TEST(card_draws) {
	const std::vector<std::array<float, 3>> positions{ { -1.f, 0.f, 0.f }, { 1.f, 0.f, 0.f }, { 1.f, 2.f, 0.f }, { -1.f, 2.f, 0.f }, { -.5f, .5f, 1.f }, { .5f, .5f, 1.f }, { 0.f, 1.5f, 1.f } };
	const std::vector<std::array<float, 3>> normals(positions.size(), { 0.f, 0.f, 1.f });
	const std::vector<std::array<float, 2>> uvs(positions.size(), { .5f, .5f });
	const std::vector<uint32_t> back{ 0, 1, 2, 0, 2, 3 }, front{ 4, 5, 6 };
	const s_image red{ 4, 4, std::vector<std::array<uint8_t, 4>>(16, { 200, 0, 0, 255 }) }, blue{ 4, 4, std::vector<std::array<uint8_t, 4>>(16, { 0, 0, 200, 255 }) };
	const std::vector<s_card_part> parts{ { positions, normals, uvs, back, &red }, { positions, normals, uvs, front, &blue } };
	const auto card = draw_card(parts);
	CHECK(card.m_width == card_side && card.m_height == card_side && card.m_pixels.size() == size_t{ card_side } * card_side);
	const auto at = [&](uint32_t x, uint32_t y) { return card.m_pixels[size_t{ y } * card_side + x]; };
	CHECK(at(2, 2)[3] == 0 && at(256, 5)[3] == 0);
	CHECK(at(60, 60)[3] == 255 && at(60, 60)[0] > 100 && at(60, 60)[2] == 0);
	CHECK(at(256, 260)[3] == 255 && at(256, 260)[2] > 100 && at(256, 260)[0] == 0); // the nearer one
	CHECK(hash_of(draw_card(parts)) == hash_of(card) && sha256(write_png(card)) == "b5e0b0b43889e8aa74f41433b3a3f5f8ea229bbc26c99e28bcd6e24052807ef3"); // on every pc
	const std::vector<s_card_part> turned{ parts[1], parts[0] };
	CHECK(hash_of(draw_card(turned)) == hash_of(card));

	// what cannot be drawn is left out
	auto broken = positions;
	broken[6][1] = std::numeric_limits<float>::quiet_NaN();
	broken[5][0] = std::numeric_limits<float>::infinity();
	const std::vector<uint32_t> bad{ 4, 5, 6, 0, 1, 7, 0, 1 };
	const s_image no_picture;
	const std::vector<s_card_part> rest{ { broken, {}, {}, bad, &no_picture } };
	CHECK(std::ranges::all_of(draw_card(rest).m_pixels, [](const auto& pixel) { return pixel[3] == 0; }));
	CHECK(draw_card({}).m_pixels.size() == size_t{ card_side } * card_side);
}

namespace {
	uint32_t big_number(std::span<const uint8_t> bytes, size_t at) {
		return static_cast<uint32_t>(bytes[at] << 24 | bytes[at + 1] << 16 | bytes[at + 2] << 8 | bytes[at + 3]);
	}

	// only what our own writer makes: one block with fixed codes
	std::vector<uint8_t> unpacked(std::span<const uint8_t> data) {
		size_t at = 0;
		const auto take = [&](uint32_t count) {
			uint32_t value = 0;
			for (uint32_t i = 0; i < count; ++i, ++at)
				value |= (at / 8 < data.size() ? data[at / 8] >> (at % 8) & 1u : 0u) << i;
			return value;
		};
		const auto code = [&](uint32_t value, uint32_t count) {
			for (uint32_t i = 0; i < count; ++i)
				value = value << 1 | take(1);
			return value;
		};
		std::vector<uint8_t> result;
		if (take(3) != 3)
			return result;
		while (at / 8 < data.size()) {
			uint32_t value = code(0, 7), symbol = 0;
			if (value < 24) {
				symbol = 256 + value;
			} else {
				value = code(value, 1);
				if (value >= 0x30 && value < 0xc0)
					symbol = value - 0x30;
				else if (value >= 0xc0 && value < 0xc8)
					symbol = 280 + value - 0xc0;
				else
					symbol = 144 + code(value, 1) - 0x190;
			}
			if (symbol == 256)
				return result;
			if (symbol < 256) {
				result.push_back(static_cast<uint8_t>(symbol));
				continue;
			}
			const uint32_t a = symbol - 257, more = a < 8 || a == 28 ? 0 : (a - 4) / 4;
			const uint32_t length = a == 28 ? 258 : a < 8 ? 3 + a : 3 + ((4 + a % 4) << more) + take(more);
			const uint32_t b = code(0, 5), further = b < 4 ? 0 : (b - 2) / 2;
			const uint32_t distance = b < 4 ? 1 + b : 1 + ((2 + b % 2) << further) + take(further);
			if (distance > result.size())
				return {};
			for (uint32_t i = 0; i < length; ++i)
				result.push_back(result[result.size() - distance]);
		}
		return {};
	}
}

TEST(card_png) {
	const auto picture = made_picture(70, 40, false);
	const auto file = write_png(picture);
	CHECK(file.size() > 100 && file[1] == 'P' && big_number(file, 16) == 70 && big_number(file, 20) == 40);
	CHECK(big_number(file, 29) != 0);
	const size_t start = 8 + 25 + 13; // after the signature, IHDR and sRGB
	const uint32_t size = big_number(file, start);
	CHECK(std::memcmp(file.data() + start + 4, "IDAT", 4) == 0);
	const auto rows = unpacked(std::span(file).subspan(start + 10, size - 6));
	CHECK(rows.size() == 40 * (70 * 4 + 1));
	if (rows.size() != 40 * (70 * 4 + 1))
		return;
	std::vector<uint8_t> pixels;
	for (size_t y = 0; y < 40; ++y)
		for (size_t i = 0; i < 280; ++i) {
			const int left = i >= 4 ? pixels[y * 280 + i - 4] : 0, up = y ? pixels[(y - 1) * 280 + i] : 0, corner = y && i >= 4 ? pixels[(y - 1) * 280 + i - 4] : 0;
			const int p = left + up - corner, a = std::abs(p - left), b = std::abs(p - up), c = std::abs(p - corner);
			const int guesses[]{ 0, left, up, (left + up) / 2, a <= b && a <= c ? left : b <= c ? up : corner };
			pixels.push_back(static_cast<uint8_t>(rows[y * 281 + 1 + i] + guesses[rows[y * 281]]));
		}
	CHECK(std::ranges::equal(pixels, made::view(picture.m_pixels)));
	CHECK(write_png(s_image{ 4, 4, {} }).empty() && write_png({}).empty());
}

TEST(card_turn) {
	// a fin that stands out in z, so a turn changes the silhouette
	const std::vector<std::array<float, 3>> positions{ { -0.3f, 0.f, 0.f }, { 0.3f, 0.f, 0.f }, { 0.3f, 1.f, 0.f }, { -0.3f, 1.f, 0.f }, { 0.f, 0.5f, 0.4f } };
	const std::vector<uint32_t> indices{ 0, 1, 2, 0, 2, 3, 1, 4, 2 };
	const std::array<s_card_part, 1> parts{ s_card_part{ positions, {}, {}, indices, nullptr } };
	const auto front = draw_card(parts, 64);
	CHECK(front.m_pixels == draw_card(parts, 64).m_pixels);
	CHECK(front.m_pixels == draw_card(parts, 64, 0.f, 0.f).m_pixels); // the straight view is the same bytes
	const auto side = draw_card(parts, 64, 90.f, 0.f);
	CHECK(side.m_pixels != front.m_pixels);
	CHECK(side.m_pixels == draw_card(parts, 64, 90.f, 0.f).m_pixels); // the same angle, the same pixels
	CHECK(draw_card(parts, 64, 0.f, 30.f).m_pixels != front.m_pixels);
	CHECK(side.m_pixels != draw_card(parts, 64, -90.f, 0.f).m_pixels);
	bool any = false;
	for (const auto& pixel : side.m_pixels)
		any |= pixel[3] != 0;
	CHECK(any);
}
