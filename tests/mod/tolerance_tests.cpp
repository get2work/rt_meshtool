// SPDX-License-Identifier: GPL-3.0-or-later
// what the mod loader takes without a word is converted too, with a note where something changes
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "core/game/hash.h"
#include "core/image/atlas.h"
#include "core/image/srgb.h"
#include "core/image/texture.h"
#include "core/mod/mod.h"
#include "mod/made_mod.h"
#include "test.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

namespace {
	std::optional<s_mod> read(const fs::path& folder, std::vector<uint32_t> options, s_problem& problem) {
		problem = {};
		return read_mod(folder, options, {}, problem);
	}

	bool warns(const s_mod& mod, std::string_view part) {
		return std::ranges::any_of(mod.m_warnings, [&](const s_problem& each) { return each.m_detail.find(part) != std::string::npos && !each.m_blocks; });
	}

	s_image flat(uint32_t width, uint32_t height, std::array<uint8_t, 4> color) {
		return { width, height, std::vector<std::array<uint8_t, 4>>(size_t{ width } * height, color) };
	}

	std::vector<uint8_t> bc7_file(uint32_t width, uint32_t height, bool srgb, std::array<uint8_t, 4> color = { 128, 64, 200, 255 }) {
		return made::dds(width, height, srgb ? 99 : 98, encode_bc7(flat(width, height, color)));
	}
}

TEST(mod_draw_counts) {
	made::write_files(work);
	s_problem problem;
	// the importer's count of the vertices can be larger than the buffer
	made::write(work / "made.ini", made::replaced(made::ini(), "draw = 8, 0", "draw = 18, 0"));
	auto mod = read(work, {}, problem);
	CHECK(mod && mod->m_meshes[0].m_positions.size() == made::vertices && mod->m_warnings.empty());

	// a smaller one: the game skins only those. vertex 7 is drawn by the jacket only
	made::write(work / "made.ini", made::replaced(made::ini(), "draw = 8, 0", "draw = 7, 0"));
	CHECK(!read(work, {}, problem) && problem.m_kind == problem_kind::not_supported && problem.m_detail.find("vertex 7") != std::string::npos);
	mod = read(work, { 0 }, problem);
	CHECK(mod && mod->m_meshes[0].m_positions.size() == 7 && mod->m_meshes[0].m_uvs.size() == 14 && mod->m_meshes[0].m_blends.size() == 7);

	made::write(work / "made.ini", made::replaced(made::ini(), "draw = 8, 0", "draw = 8,0"));
	CHECK(read(work, {}, problem));
}

TEST(mod_tolerated) {
	made::write_files(work);
	s_problem problem;
	const auto with = [&](std::string_view from, std::string_view to) {
		made::write(work / "made.ini", made::replaced(made::ini(), from, to));
		return read(work, {}, problem);
	};
	auto mod = with("drawindexed = 6, 0, 0", "drawindexed = 7, 0, 0");
	CHECK(mod && mod->m_meshes[0].m_parts[0].m_indices.size() == 6 && warns(*mod, "more triangles"));
	mod = with("drawindexed = 6, 0, 0", "drawindexed = 6, 3, 0");
	CHECK(mod && mod->m_meshes[0].m_parts[0].m_indices.size() == 3 && warns(*mod, "more triangles"));
	mod = with("drawindexed = 6, 0, 0", "run = CommandList\\Other\\Glow\nps-cb2 = ResourceX\ndrawindexed = 6, 0, 0");
	CHECK(mod && mod->m_meshes[0].m_parts[0].m_indices.size() == 6 && warns(*mod, "'run = CommandList\\Other\\Glow' is left out") && warns(*mod, "ps-cb2"));

	// buffers with a rest, or of different lengths: what all have is used
	{
		std::vector<uint8_t> bytes(made::vertices * 40 + 7);
		const auto whole = made::view(std::vector<float>(made::vertices * 10, .5f));
		std::copy(whole.begin(), whole.end(), bytes.begin());
		made::write(work / "rest.buf", bytes);
	}
	mod = with("Position.buf", "rest.buf");
	CHECK(mod && mod->m_meshes[0].m_positions.size() == made::vertices);

	// vertices without a weight move with the nearest one of their triangles
	std::vector<s_blend_vertex> blends(made::vertices, { { .75f, .25f, 0.f, 0.f }, { 1, 2, 0, 0 } });
	blends[3] = { { 0.f, 0.f, 0.f, 0.f }, { 0, 0, 0, 0 } };
	blends[1] = { { 1.f, 0.f, 0.f, 0.f }, { 4, 0, 0, 0 } };
	made::write(work / "loose.buf", made::view(blends));
	mod = with("Blend.buf", "loose.buf");
	CHECK(mod && warns(*mod, "1 vertices hang on no bone"));
	if (mod) // 1 is nearer to 3 than 2 is: (1, 0) and (0, 1) from (1, 1)
		CHECK(mod->m_meshes[0].m_blends[3].m_bones[0] == 4 || mod->m_meshes[0].m_blends[3].m_bones[0] == 1);
	blends.assign(made::vertices, { { 0.f, 0.f, 0.f, 0.f }, { 0, 0, 0, 0 } });
	made::write(work / "loose.buf", made::view(blends));
	CHECK(!with("Blend.buf", "loose.buf") && problem.m_kind == problem_kind::file_damaged);
}

TEST(mod_merged_names) {
	made::write_files(work);
	made::write(work / "TwoDiffuse.dds", made::dds(4, 4, 99, made::bytes(16, 9)));
	auto text = "; Merged Mod: .\\1 - Made\\made.ini, .\\2 - MadeTwoLong_Name\\made.ini\n\n" + made::ini();
	text = made::replaced(text, "[KeyJacket]", "[KeySwap]\nkey = 7\ntype = cycle\n$swapvar = 0,1\n\n[KeyJacket]");
	text = made::replaced(text, "global $active", "global $active\nglobal persist $swapvar = 0\nglobal persist $colour = 0\nglobal $spin = 0");
	text = made::replaced(text, "ps-t0 = ResourceMadeBodyDiffuse", "if $swapvar == 0\nps-t0 = ResourceMadeBodyDiffuse\nelse\nps-t0 = ResourceTwoDiffuse\nendif\nif $colour == 0\nps-t1 = ResourceMadeBodyLightMap\nelse\nps-t1 = ResourceMadeBodyLightMap\nendif\nif $spin > 3\nps-t2 = ResourceMadeBodyLightMap\nendif");
	text += "[ResourceTwoDiffuse]\nfilename = TwoDiffuse.dds\n[KeyColour]\nkey = 8\ntype = cycle\n$colour = 0,1\n[KeySpin]\nkey = 9\n$spin = 0,5\n[Present]\n$spin = $spin + 1\n";
	made::write(work / "made.ini", text);
	const auto info = inspect_mod(work);
	CHECK(info.m_problems.empty());
	std::vector<std::string> names;
	for (const auto& variant : info.m_variants)
		names.push_back(variant.m_name);
	// $colour changes nothing to see, $spin changes by itself
	CHECK((names == std::vector<std::string>{ "Version", "Jacket" }));
	CHECK(!info.m_variants.empty() && (info.m_variants[0].m_options == std::vector<std::string>{ "Made", "Made Two Long Name" }));

	// the options count only what is shown
	s_problem problem;
	const auto mod = read(work, { 1, 0 }, problem);
	CHECK(mod && mod->m_meshes[0].m_parts[1].m_textures[0] == L"TwoDiffuse.dds" && !mod->m_meshes[0].m_parts[2].m_drawn);
	CHECK(!read(work, { 1, 0, 0 }, problem));
}

// the preview compares files where the converter compares what it made of them
TEST(texture_same) {
	const auto picture = [](uint32_t side, uint8_t last) {
		auto image = flat(side, side, { 128, 64, 200, 255 });
		for (size_t i = 0; i < image.m_pixels.size(); ++i)
			image.m_pixels[i][0] = static_cast<uint8_t>(i * 7);
		image.m_pixels.back()[1] = last;
		return image;
	};
	const auto raw = [](const s_image& image, uint32_t dxgi, bool swapped = false) {
		auto pixels = image.m_pixels;
		for (auto& pixel : pixels)
			if (swapped)
				std::swap(pixel[0], pixel[2]);
		return made::dds(image.m_width, image.m_height, dxgi, made::view(pixels));
	};
	const auto a = picture(128, 3), b = picture(128, 250);
	const auto blocks = encode_bc7(a);
	const std::vector files{ made::dds(128, 128, 99, blocks), made::dds(128, 128, 99, encode_bc7(b)), made::dds(128, 128, 98, blocks), raw(a, 29), raw(a, 91, true), raw(b, 29), raw(a, 28),
		write_dds([&] { s_texture all{ 128, 128, true, { blocks } }; complete_levels(all, 0); return all; }()), raw(picture(96, 3), 29), raw(picture(96, 3), 91, true), raw(picture(96, 250), 29) };
	s_problem problem;
	for (const bool srgb : { true, false })
		for (const auto& first : files)
			for (const auto& second : files) {
				const auto x = read_dds(first, "a.dds", srgb, problem), y = read_dds(second, "b.dds", srgb, problem);
				CHECK(x && y && is_same_texture(first, second, srgb) == (x->m_width == y->m_width && x->m_levels == y->m_levels));
			}
	CHECK(is_same_texture(files[0], files[3], true) && is_same_texture(files[3], files[4], true) && !is_same_texture(files[3], files[5], true));
	CHECK(!is_same_texture(files[0], files[7], true) && is_same_texture(files[0], files[7], true, true)); // the first level alone, as for the game's own
	CHECK(!is_same_texture(files[0], std::span(files[0]).first(200), true) && !is_same_texture({}, {}, true));
}

TEST(texture_same_native_bc7) {
	for (const bool srgb : { true, false }) {
		const auto a = made::dds(768, 4, srgb ? 99 : 98, made::bytes(6160, 7), 10);
		auto b = a;
		CHECK(is_same_texture(a, b, srgb));
		b[148 + bc7_size(768, 4)] ^= 1; // first byte of mip 1
		const auto x = read_native_bc7(a, srgb), y = read_native_bc7(b, srgb);
		CHECK(x && y && x->m_levels.front() == y->m_levels.front() && x->m_levels != y->m_levels);
		CHECK(!is_same_texture(a, b, srgb) && is_same_texture(a, b, srgb, true));
		CHECK(is_same_texture(a, b, !srgb)); // colour conversion uses only the top
		b.pop_back();
		CHECK(!is_same_texture(a, b, srgb) && !is_same_texture(b, a, srgb));
		CHECK(is_same_texture(std::span(a).first(b.size()), b, srgb)); // both fall back to scaling
	}
}

TEST(texture_scaled) {
	s_problem problem;
	const auto scales = [&](uint32_t width, uint32_t height, uint32_t want_width, uint32_t want_height, uint32_t most = 0) {
		const auto file = bc7_file(width, height, true);
		const auto header = read_dds(file, "made.dds", true, problem, true, {}, most);
		const auto texture = read_dds(file, "made.dds", true, problem, false, {}, most);
		const bool good = header && texture && header->m_width == want_width && header->m_height == want_height && texture->m_width == want_width && texture->m_height == want_height &&
			texture->m_file_width == width && texture->m_file_height == height && texture->m_levels.size() == 1 && texture->m_levels[0].size() == bc7_size(want_width, want_height);
		if (!good)
			std::printf("  %u x %u: %s\n", width, height, problem.m_detail.c_str());
		return good;
	};
	CHECK(scales(24, 24, 16, 16));        // 6 x 6 blocks
	CHECK(scales(48, 32, 32, 32));        // 3 : 2
	CHECK(scales(96, 32, 64, 32));
	CHECK(scales(24, 24, 8, 8, 8));       // a converter that keeps 2048 at most asks for less at once
	CHECK(scales(12288, 4, 8192, 2));     // above 8192 both sides shrink alike
	CHECK(scales(32, 32, 32, 32, 8));     // a power of two is left to the levels

	// a flat colour stays flat, in the right colour space
	const auto texture = read_dds(bc7_file(24, 24, true), "made.dds", true, problem);
	const auto picture = decode_bc7(texture->m_levels[0], 16, 16);
	CHECK(std::ranges::all_of(picture.m_pixels, [](const auto& pixel) { return std::abs(pixel[0] - 128) <= 1 && std::abs(pixel[2] - 200) <= 1 && pixel[3] >= 254; })); // the encoder gives this colour alpha 254 by itself
}

TEST(texture_other_space) {
	s_problem problem;
	// saved as srgb, the game's light map is linear: the shader saw the decoded values
	const auto texture = read_dds(bc7_file(16, 16, true), "made.dds", false, problem);
	CHECK(texture && texture->m_space_changed && !texture->m_srgb && texture->m_levels.size() == 1);
	if (texture) {
		const auto pixel = decode_bc7(texture->m_levels[0], 16, 16).m_pixels[0];
		const int wanted = round_to_byte(srgb_curve().light(128));
		CHECK(std::abs(pixel[0] - wanted) <= 1 && pixel[3] >= 252); // encoded twice: the encoder gives up one step of alpha each time for this colour
	}
	const auto other = read_dds(bc7_file(16, 16, false, { 55, 55, 55, 255 }), "made.dds", true, problem);
	CHECK(other && other->m_space_changed && std::abs(decode_bc7(other->m_levels[0], 16, 16).m_pixels[0][0] - srgb_curve().to_byte(55 / 255.)) <= 1);
	CHECK(!read_dds(bc7_file(16, 16, true), "made.dds", true, problem)->m_space_changed);
}

TEST(texture_preview_bc_chain) {
	CHECK(!valid_bc_chain({}));
	for (uint32_t format : { 1u, 2u, 3u, 4u, 5u, 7u }) {
		// 12 x 4, 6 x 2, 3 x 1, 1 x 1: 3 + 2 + 1 + 1 blocks
		const size_t bytes = format == 1 || format == 4 ? 8 : 16;
		s_bc_chain chain{ format, 12, 4, made::bytes(7 * bytes, format) };
		CHECK(valid_bc_chain(chain));
		chain.m_blocks.pop_back();
		CHECK(!valid_bc_chain(chain));
		chain.m_blocks.resize(7 * bytes + 1);
		CHECK(!valid_bc_chain(chain));
	}
	for (uint32_t format : { 0u, 6u, 8u, 98u, ~0u })
		CHECK(!valid_bc_chain({ format, 4, 4, made::bytes(48, 1) }));
	CHECK(!valid_bc_chain({ 1, 4, 4, made::bytes(48, 1) }));
	CHECK(!valid_bc_chain({ 7, 4, 6, made::bytes(64, 1) }));
	CHECK(valid_bc_chain({ 7, 512, 4, made::bytes(257 * 16, 1) }));
	CHECK(!valid_bc_chain({ 7, 516, 4, made::bytes(260 * 16, 1) }));
}

TEST(texture_preview_bc_dds) {
	struct s_case { uint32_t m_dxgi, m_format; };
	for (const auto& [dxgi, format] : { s_case{ 71, 1 }, s_case{ 74, 2 }, s_case{ 77, 3 }, s_case{ 98, 7 } }) {
		const auto blocks = made::bytes(format == 1 ? 40 : 80, dxgi);
		const auto file = made::dds(8, 4, dxgi, blocks, 4);
		const auto picture = read_dds_picture(file, false, 8);
		CHECK(picture && picture->m_bc && valid_bc_chain(*picture->m_bc));
		if (!picture || !picture->m_bc)
			continue;
		CHECK(picture->m_bc->m_format == format && picture->m_bc->m_width == 8 && picture->m_bc->m_height == 4 && picture->m_bc->m_blocks == blocks);
		const auto top = read_dds_picture(made::dds(8, 4, dxgi, blocks), false, 8);
		CHECK(top && !top->m_bc && top->m_pixels == picture->m_pixels);
		const auto changed = read_dds_picture(file, true, 8);
		CHECK(changed && !changed->m_bc);
		CHECK(!halved(*picture, false).m_bc && !resized(*picture, 4, 4, false).m_bc);
		CHECK(!read_dds_picture(std::span(file).first(file.size() - 1), false, 8));
	}
	const auto blocks = made::bytes(13 * 16, 2);
	const auto file = made::dds(16, 8, 99, blocks, 5);
	const auto original = read_dds_picture(file, true, 16), half = read_dds_picture(file, true, 8);
	CHECK(original && original->m_bc && original->m_bc->m_blocks == blocks);
	CHECK(original && half && !half->m_bc && half->m_pixels == halved(*original, true).m_pixels);
	const auto partial = read_dds_picture(made::dds(16, 8, 99, blocks, 4), true, 16);
	CHECK(partial && !partial->m_bc);
	const auto plain = read_dds_picture(made::dds(8, 4, 28, made::bytes(172, 3), 4), false, 8);
	CHECK(plain && !plain->m_bc);
}

TEST(texture_native_bc7_dds) {
	const auto check_chain = [](uint32_t width, size_t file_size, const std::array<size_t, 13>& sizes) {
		auto file = made::dds(width, 2048, 99, {}, 13);
		file.reserve(file_size + 1);
		for (size_t i = 0; i < sizes.size(); ++i)
			file.resize(file.size() + sizes[i], static_cast<uint8_t>(0x41 + 2 * i));
		CHECK(file.size() == file_size);
		const size_t bytes = file_size - 148;
		s_problem problem;
		const auto legacy = read_dds(file, "made.dds", true, problem, true);
		CHECK(legacy && legacy->m_width == 4096 && legacy->m_file_width == width && legacy->m_height == 2048);
		{
			const auto detail = read_dds_detail(file, bytes);
			CHECK(detail && valid_preview_detail(*detail) && !valid_bc_chain(*detail));
			CHECK(detail && detail->m_width == width && detail->m_height == 2048 && detail->m_format == 7);
			CHECK(detail && std::ranges::equal(detail->m_blocks, std::span(file).subspan(148)));
		}
		{
			const auto texture = read_native_bc7(file, true);
			CHECK(texture && texture->m_srgb && !texture->m_space_changed && texture->m_width == width && texture->m_height == 2048);
			CHECK(texture && texture->m_file_width == width && texture->m_file_height == 2048 && texture->m_levels.size() == sizes.size());
			size_t at = 148;
			if (texture && texture->m_levels.size() == sizes.size())
				for (size_t i = 0; i < sizes.size(); ++i) {
					CHECK(std::ranges::equal(texture->m_levels[i], std::span(file).subspan(at, sizes[i])));
					at += sizes[i];
				}
		}
		CHECK(!read_native_bc7(file, false));
		const auto next = read_dds_detail(file, bytes - 1);
		CHECK(next && next->m_width == width / 2 && next->m_height == 1024 && std::ranges::equal(next->m_blocks, std::span(file).subspan(148 + sizes[0])));
		CHECK(!read_dds_detail(file, 0));
		file[28] = 12;
		CHECK(!read_dds_detail(file, bytes) && !read_native_bc7(file, true));
		file[28] = 13;
		file.push_back(0);
		CHECK(!read_dds_detail(file, bytes + 1) && !read_native_bc7(file, true));
		file.resize(file_size - 1);
		CHECK(!read_dds_detail(file, bytes - 1) && !read_native_bc7(file, true));
	};
	check_chain(6144, 16777412, { 12582912, 3145728, 786432, 196608, 49152, 12288, 3072, 768, 192, 48, 32, 16, 16 });
	check_chain(4096, 11184996, { 8388608, 2097152, 524288, 131072, 32768, 8192, 2048, 512, 128, 32, 16, 16, 16 });

	auto single = made::dds(1024, 1024, 99, {});
	single.resize(1048724, 0x40);
	CHECK(!read_dds_detail(single, single.size()) && !read_native_bc7(single, true));
	const auto picture = read_dds_picture(single, true, 512);
	CHECK(picture && !picture->m_detail && !picture->m_bc && picture->m_pixels.size() == 512 * 512);
}

TEST(texture_preview_detail_formats) {
	struct s_case { uint32_t m_dxgi, m_format; };
	for (const auto& [dxgi, format] : { s_case{ 72, 1 }, s_case{ 75, 2 }, s_case{ 78, 3 }, s_case{ 99, 7 } }) {
		const auto blocks = made::bytes(format == 1 ? 4104 : 8208, dxgi);
		auto file = made::dds(1024, 4, dxgi, blocks, 11);
		const auto detail = read_dds_detail(file, blocks.size());
		CHECK(detail && valid_preview_detail(*detail) && detail->m_format == format && detail->m_blocks == blocks);
		CHECK(!read_dds_detail(file, blocks.size() - 1)); // the next mip is only 512 wide
		CHECK(read_native_bc7(file, true).has_value() == (format == 7));
		--file[128]; // corresponding linear DXGI format
		CHECK(!read_dds_detail(file, blocks.size()) && !read_native_bc7(file, true));
		CHECK(read_native_bc7(file, false).has_value() == (format == 7));
	}
	CHECK(!valid_preview_detail({}));
	for (uint32_t format : { 0u, 4u, 5u, 6u, 8u, 99u })
		CHECK(!valid_preview_detail({ format, 1024, 4, made::bytes(format == 4 ? 4104 : 8208, 1) }));
	CHECK(!valid_preview_detail({ 7, 1024, 6, made::bytes(12304, 1) }));
	CHECK(!valid_preview_detail({ 7, 1024, 4, made::bytes(8207, 1) }));
	CHECK(!valid_preview_detail({ 7, 1024, 4, made::bytes(8209, 1) }));
}

TEST(texture_preview_detail_limits) {
	const auto over_limit = [](uint32_t width, uint32_t height, uint32_t levels, size_t bytes, size_t tail) {
		auto file = made::dds(width, height, 99, {}, levels);
		file.resize(148 + bytes, 0x40);
		CHECK(!read_native_bc7(file, true)); // conversion must not silently drop the top
		const auto detail = read_dds_detail(file, bytes);
		CHECK(detail && valid_preview_detail(*detail) && detail->m_width == width / 2 && detail->m_height == height / 2 && detail->m_blocks.size() == tail);
	};
	over_limit(16384, 8, 15, 196624, 65552);
	over_limit(8192, 3072, 14, 33554512, 8388688); // 80 bytes over 32 MiB
}

TEST(texture_resized) {
	s_image picture{ 30, 20, {} };
	for (uint32_t y = 0; y < 20; ++y)
		for (uint32_t x = 0; x < 30; ++x)
			picture.m_pixels.push_back({ static_cast<uint8_t>(x < 15 ? 0 : 255), static_cast<uint8_t>(y * 12), 90, static_cast<uint8_t>(x * 8) });
	const auto one = resized(picture, 16, 16, true, 1), many = resized(picture, 16, 16, true, 0);
	CHECK(one.m_width == 16 && one.m_height == 16 && one.m_pixels == many.m_pixels);
	CHECK(one.m_pixels[0][0] == 0 && one.m_pixels[15][0] == 255 && one.m_pixels[3][2] == 90); // no ringing beyond the ends
	CHECK(one.m_pixels[16 * 15][1] > one.m_pixels[0][1]);
	CHECK(resized(flat(7, 5, { 10, 20, 30, 40 }), 3, 9, false).m_pixels == flat(3, 9, { 10, 20, 30, 40 }).m_pixels);
	CHECK(resized(s_image{}, 4, 4, true).m_pixels.empty());
	const auto half = halved(flat(5, 1, { 1, 2, 3, 4 }), true);
	CHECK(half.m_width == 2 && half.m_height == 1 && half.m_pixels[1] == (std::array<uint8_t, 4>{ 1, 2, 3, 4 }));

	// a picture for the preview: one pixel for each block of a large one, then halved
	const auto small = read_dds_picture(bc7_file(64, 32, true), true, 8);
	CHECK(small && small->m_width == 8 && small->m_height == 4 && std::abs(small->m_pixels[5][0] - 128) <= 1);
	CHECK(!read_dds_picture(std::vector<uint8_t>(10), true, 8));
}

// a dress of 24 x 24 is put into a body of 48 x 48: both become powers of two first and still fit
TEST(atlas_after_scaling) {
	s_problem problem;
	const auto body = read_dds(bc7_file(48, 48, true), "body.dds", true, problem), body_light = read_dds(bc7_file(48, 48, false), "body.dds", false, problem);
	const auto dress = read_dds(bc7_file(24, 24, true, { 9, 9, 9, 255 }), "dress.dds", true, problem), dress_light = read_dds(bc7_file(24, 24, false), "dress.dds", false, problem);
	CHECK(body && dress && body->m_width == 32 && dress->m_width == 16);
	if (!body || !dress || !body_light || !dress_light)
		return;
	s_drawn_mesh mesh;
	mesh.m_positions.resize(8);
	mesh.m_blends.resize(8);
	mesh.m_colors.resize(8);
	mesh.m_uv_sets = 1;
	mesh.m_uvs = { { 0.f, 0.f }, { 1.f, 0.f }, { 0.f, .4f }, { 1.f, .4f }, { 0.f, 0.f }, { .5f, 0.f }, { 0.f, .5f }, { .5f, .5f } };
	mesh.m_sub_meshes = { { "Body", { 0, 1, 2, 1, 3, 2 }, {} }, { "Dress", { 4, 5, 6, 5, 7, 6 }, {} } };
	const auto shared = share_textures(mesh, { 0, 1 }, { s_part_textures{ *body, *body_light }, s_part_textures{ *dress, *dress_light } }, problem);
	CHECK(shared && shared->m_textures.m_diffuse.m_width == 32);
}
