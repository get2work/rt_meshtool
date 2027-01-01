// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <algorithm>
#include <fstream>

#include "core/build/preview_normals.h"
#include "core/build/saved_preview.h"

using namespace rt_meshtool;

namespace {
	using pixel = std::array<uint8_t, 4>;
	constexpr pixel across{ 204, 128, 230, 255 }, down{ 128, 204, 230, 255 };

	s_texture solid(pixel color) {
		rgba_block pixels;
		pixels.fill(color);
		const auto block = encode_bc7(pixels);
		s_texture texture{ 4, 4, false };
		texture.m_levels.assign(3, byte_buffer(block.begin(), block.end()));
		return texture;
	}

	s_game_texture original(const s_texture& texture) {
		s_game_texture result;
		result.m_content.m_files.resize(2);
		auto& stream = result.m_content.m_files[1].m_data;
		for (const auto& level : texture.m_levels)
			stream.insert(stream.end(), level.begin(), level.end());
		auto& object = result.m_object;
		object.m_format = texture_format_bc7;
		object.m_width = object.m_height = 4;
		object.m_levels = 3;
		object.m_stream_size = static_cast<uint32_t>(stream.size());
		object.m_image_size = static_cast<int32_t>(stream.size());
		object.m_color_space = texture.m_srgb ? 1 : 0;
		return result;
	}

	void write_map(const std::filesystem::path& file, const s_texture& texture) {
		const auto bytes = write_dds(texture);
		std::ofstream out(file, std::ios::binary);
		CHECK(out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())));
	}
}

TEST(gi_normals_slots_and_snapshot) {
	s_drawn_mesh drawn;
	drawn.m_positions = { { { -1.f, -1.f, 0.f } }, { { 1.f, -1.f, 0.f } }, { { 0.f, 1.f, 0.f } } };
	drawn.m_uv_sets = 1;
	drawn.m_uvs = { { 0.f, 0.f }, { 1.f, 0.f }, { 0.f, 1.f } };
	drawn.m_sub_meshes = { {}, { "Mod", { 0, 1, 2 } }, { "Game", { 0, 1, 2 } }, { "None", { 0, 1, 2 } }, { "Mask", { 0, 1, 2 } } };
	const s_material slots[]{ { "Hidden", 1, 2, 3 }, { "Mod", 4, 5, 6 }, { "Game", 7, 8, 9 }, { "None", 10, 11 }, { "Mask", 12, 13, 13 } };
	auto shape = mod_shape(drawn, slots);
	CHECK(shape.m_pieces.size() == 4);
	auto& mod = shape.m_pieces.at(0);
	auto& game = shape.m_pieces.at(1);
	CHECK(mod.m_bundle == 4 && mod.m_normal_bundle == 6 && game.m_bundle == 7 && game.m_normal_bundle == 9);
	CHECK(!shape.m_pieces.at(2).m_normal_bundle && !shape.m_pieces.at(3).m_normal_bundle);
	const s_image color{ 1, 1, { { 42, 60, 80, 0 } } };
	mod.m_picture = &color;
	const s_figure_shape* shapes[]{ &shape };
	const auto bytes = encode_preview(shapes, {});
	CHECK(!bytes.empty() && !mod.m_surface && !game.m_surface);
	const auto authored = solid(across);
	write_map(work / "normal.dds", authored);
	std::shared_ptr<const s_saved_figure> scene;
	{
		normal_cache cache;
		c_normal_bindings bindings(cache, work, [](uint32_t bundle) {
			CHECK(bundle == 9);
			return original(solid(down));
		});
		bindings.bind(mod, "normal.dds");
		bindings.bind(game, {});
		bindings.bind(shape.m_pieces.at(2), "normal.dds");
		CHECK(!shape.m_pieces.at(2).m_surface);
		CHECK(mod.m_surface && game.m_surface && mod.m_surface->m_blend == s_surface::blend::closed && !mod.m_surface->m_one_sided);
		scene = snapshot_figure(shapes, {});
	}
	CHECK(!mod.m_surface && !game.m_surface && encode_preview(shapes, {}) == bytes);
	CHECK(scene && scene->m_pictures.size() == 3);
	if (!scene || scene->m_pictures.size() != 3)
		return;
	const auto& pieces = scene->m_shapes.at(0).m_pieces;
	CHECK(pieces.at(0).m_surface && pieces[0].m_surface->m_normal == &scene->m_pictures[1]);
	CHECK(pieces.at(1).m_surface && pieces[1].m_surface->m_normal == &scene->m_pictures[2]);
	CHECK(scene->m_pictures[1].m_pixels == decode_bc7(authored.m_levels.front(), 4, 4).m_pixels);
	CHECK(scene->m_pictures[2].m_pixels == decode_bc7(solid(down).m_levels.front(), 4, 4).m_pixels);
	CHECK(scene->m_pictures[1].m_bc && scene->m_pictures[2].m_bc && valid_bc_chain(*scene->m_pictures[1].m_bc) && valid_bc_chain(*scene->m_pictures[2].m_bc));
}

TEST(gi_normals_linear_mip_tail) {
	auto texture = solid(down);
	const auto top = solid(across).m_levels.front();
	byte_buffer blocks;
	for (size_t i = 0; i < 4; ++i)
		blocks.insert(blocks.end(), top.begin(), top.end());
	texture.m_levels.insert(texture.m_levels.begin(), blocks);
	texture.m_width = texture.m_height = 8;
	auto bytes = write_dds(texture);
	const auto image = read_dds_normal(bytes, 4);
	CHECK(image && image->m_bc && image->m_bc->m_format == 7 && valid_bc_chain(*image->m_bc));
	CHECK(image && image->m_pixels == decode_bc7(texture.m_levels[1], 4, 4).m_pixels);
	bytes.pop_back();
	CHECK(!read_dds_normal(bytes, 4));
}

TEST(gi_normals_reject_packing) {
	auto srgb = solid(across);
	srgb.m_srgb = true;
	write_map(work / "color.dds", srgb);
	write_map(work / "ag.dds", solid({ 255, 128, 255, 64 }));
	write_map(work / "mask.dds", solid({ 128, 128, 255, 0 }));
	write_map(work / "packed.dds", solid({ 128, 128, 12, 255 }));
	s_figure_shape::s_piece piece;
	piece.m_normal_bundle = 5;
	normal_cache cache;
	c_normal_bindings bindings(cache, work, [&](uint32_t bundle) {
		if (bundle == 7)
			refuse_data("missing texture");
		return original(bundle == 5 ? srgb : solid({ 255, 255, 255, 255 }));
	});
	for (const auto* file : { "color.dds", "ag.dds", "mask.dds", "packed.dds", "gone.dds" }) {
		bindings.bind(piece, file);
		CHECK(!piece.m_surface);
	}
	for (uint32_t bundle : { 5u, 6u, 7u }) {
		piece.m_normal_bundle = bundle;
		bindings.bind(piece, {});
		CHECK(!piece.m_surface);
	}
}

TEST(gi_normals_cache_fork) {
	const auto texture = original(solid(down));
	size_t loads = 0;
	const auto loader = [&](uint32_t) { ++loads; return texture; };
	normal_cache cache, fork;
	std::vector<s_figure_shape::s_piece> pieces(18);
	for (uint32_t i = 0; i < pieces.size(); ++i)
		pieces[i].m_normal_bundle = i + 1;
	pieces.back().m_normal_bundle = 1;
	std::weak_ptr<const s_image> first;
	{
		c_normal_bindings bindings(cache, work, loader);
		for (auto& piece : pieces)
			bindings.bind(piece, {});
		CHECK(cache.size() == 16 && loads == 16 && !pieces[16].m_surface);
		first = cache.at(0).m_image;
		CHECK(pieces.back().m_surface && pieces.back().m_surface->m_normal == first.lock().get());
		fork = cache;
	}
	CHECK(std::ranges::none_of(pieces, [](const auto& piece) { return piece.m_surface.has_value(); }));
	{
		c_normal_bindings bindings(fork, work, loader);
		bindings.bind(pieces[0], {});
		CHECK(loads == 16 && pieces[0].m_surface && pieces[0].m_surface->m_normal == first.lock().get());
		cache.clear();
		bindings.bind(pieces[16], {});
		CHECK(loads == 17 && fork.size() == 16 && !first.expired());
	}
	fork.clear();
	CHECK(first.expired());
}
