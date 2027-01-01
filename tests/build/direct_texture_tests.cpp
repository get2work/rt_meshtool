// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/build/new_texture.h"
#include "core/build/saved_preview.h"
#include "core/build/sharing.h"
#include "test.h"

#include <algorithm>
#include <utility>

using namespace rt_meshtool;

namespace {
	s_texture authored(uint32_t width, uint32_t height, bool srgb) {
		s_texture texture{ width, height, srgb };
		for (const auto bytes : bc7_level_sizes(width, height, full_level_count(width, height)))
			texture.m_levels.emplace_back(bytes, static_cast<uint8_t>(1 + 2 * texture.m_levels.size()));
		return texture;
	}
}

TEST(direct_texture_authored_levels) {
	for (const auto width : { 4096u, 6144u }) {
		for (const bool srgb : { false, true }) {
			const auto source = authored(width, 128, srgb);
			const auto file = write_dds(source);
			s_problem problem;
			size_t retained = 0;
			const auto texture = read_replacement(file, "made.dds", srgb, 32u << 20, retained, problem, {});
			CHECK(texture && texture->m_levels == source.m_levels && texture->m_width == width && texture->m_height == 128);
			if (!texture)
				continue;
			CHECK(retained == file.size() - 148 && texture->m_file_width == width && texture->m_file_height == 128 && !texture->m_space_changed);

			s_game_texture original;
			original.m_object.m_format = texture_format_bc7;
			original.m_object.m_color_space = srgb ? 1 : 0;
			original.m_content.m_files = { { "made", {}, true }, { "pixels", { 1, 2 }, false } };
			original.m_file.m_types.push_back({ class_id::texture, byte_buffer(23) });
			original.m_file.m_types[0].m_raw[0] = class_id::texture;
			original.m_id = 1;
			original.m_file.m_objects.push_back({ 1, 0, 0, {} });
			auto files = replace_pixels(original, *texture);
			const auto serialized = parse_serialized_file(files.at(0).m_data);
			const auto object = parse_texture(serialized.m_objects.at(0).m_data);
			CHECK(object.m_width == static_cast<int32_t>(width) && object.m_height == 128 && object.m_levels == 13);
			CHECK(object.m_stream_offset == 0 && object.m_stream_size == retained && object.m_image_size == static_cast<int32_t>(retained));
			CHECK(object.m_color_space == original.m_object.m_color_space && std::ranges::equal(files.at(1).m_data, byte_view(file).subspan(148)));
			if (!srgb)
				continue;
			const auto chain = std::make_shared<const s_bc_chain>(s_bc_chain{ 7, width, 128, std::move(files.at(1).m_data) });
			const auto picture = direct_texture_picture(chain);
			const uint32_t level = width == 6144 ? 4 : 3;
			CHECK(picture.m_detail == chain && picture.m_width == (width >> level) && picture.m_height == (128u >> level));
			CHECK(picture.m_pixels == decode_bc7(source.m_levels.at(level), width >> level, 128u >> level).m_pixels);
		}
	}
}

TEST(direct_texture_budget_duplicate) {
	s_problem problem;
	size_t retained = 0;
	auto file = write_dds(authored(6144, 12, true));
	const size_t bytes = file.size() - 148;
	auto first = read_replacement(file, "first.dds", true, bytes, retained, problem, {});
	CHECK(first && retained == bytes);
	if (!first)
		return;
	std::vector<s_texture> pictures;
	pictures.push_back(std::move(*first));
	for (const size_t remaining : { bytes - 1, size_t{ 0 } }) {
		const auto copy = read_replacement(file, "copy.dds", true, remaining, retained, problem, {}, pictures);
		CHECK(copy && !retained && copy->m_width == 6144 && matching_picture(pictures, *copy) == 1);
	}
	file.back() ^= 1;
	const auto different = read_replacement(file, "different.dds", true, 0, retained, problem, {}, pictures);
	CHECK(different && !retained && different->m_width == 2048 && !matching_picture(pictures, *different));
}

TEST(direct_texture_fallback) {
	s_problem problem;
	size_t retained = 0;
	auto file = write_dds(authored(3072, 12, true));
	const auto shared = read_replacement(file, "made.dds", true, 0, retained, problem, {});
	CHECK(shared && !retained && shared->m_width == 2048 && shared->m_height == 8 && shared->m_levels.size() == 1);
	const auto limited = read_replacement(file, "made.dds", true, file.size() - 149, retained, problem, {});
	CHECK(limited && !retained && shared && limited->m_levels == shared->m_levels);
	const auto linear = read_replacement(file, "made.dds", false, 32u << 20, retained, problem, {});
	CHECK(linear && !retained && linear->m_space_changed && !linear->m_srgb);
	file.pop_back();
	const auto incomplete = read_replacement(file, "made.dds", true, 32u << 20, retained, problem, {});
	CHECK(incomplete && !retained && shared && incomplete->m_levels == shared->m_levels);
	const auto small = read_replacement(write_dds(authored(24, 24, true)), "small.dds", true, 32u << 20, retained, problem, {});
	CHECK(small && !retained && small->m_width == 16 && small->m_height == 16);
}

TEST(direct_texture_shared_atlas) {
	s_drawn_mesh mesh;
	mesh.m_uv_sets = 1;
	mesh.m_positions.resize(6);
	mesh.m_blends.resize(6);
	mesh.m_colors.resize(6);
	mesh.m_uvs = { { .1f, .25f }, { .6f, .25f }, { .1f, .75f }, { .8f, .1f }, { .9f, .1f }, { .8f, .2f } };
	mesh.m_sub_meshes = { { "Head", { 0, 1, 2 }, {} }, { "Dress", { 3, 4, 5 }, {} } };
	const s_material material{ "Mat", 1, 2, {}, false };
	const s_sharing_part parts[]{ { 0, 0, &material, { 1, 2, 0 } }, { 0, 1, &material, { 3, 4, 0 } } };
	const auto groups = sharing_groups(parts);
	CHECK(groups.size() == 1 && want_different_pictures(parts, groups.front()));
	const auto size_of = [](uint32_t, size_t picture) { return picture <= 2 ? limited_size(4096, 256) : s_pack_source{ 64, 64 }; };
	s_problem problem;
	const s_drawn_mesh* const meshes[]{ &mesh };
	const auto layout = lay_out(parts, groups.at(0), meshes, {}, {}, size_of, {}, problem);
	CHECK(layout && layout->m_textures.size() == 2 && layout->m_notes.empty());
	if (!layout)
		return;
	const auto& packing = layout->m_packing;
	CHECK(packing.m_width == 2048 && packing.m_height == 128);
	const auto original_uvs = mesh.m_uvs;
	s_drawn_mesh* const drawn[]{ &mesh };
	apply_packing(packing, drawn, layout->m_parts);
	CHECK(mesh.m_uvs[0] == original_uvs[0] && mesh.m_uvs[3] != original_uvs[3]);
	for (const auto& plan : layout->m_textures) {
		const bool srgb = plan.m_kind == 0;
		const auto head = authored(4096, 256, srgb);
		const s_texture lower{ 2048, 128, srgb, { head.m_levels[1] } };
		const s_texture dress{ 64, 64, srgb, { byte_buffer(64 * 64, 0) } };
		const s_texture* const used[]{ &lower, &dress };
		const s_texture* const native[]{ &head, nullptr };
		size_t budget = 0;
		auto legacy = packed_replacement(packing, used, native, plan.m_shift, budget, {});
		CHECK(legacy && legacy->m_levels.size() == 1 && complete_levels(*legacy, largest_shared_side));
		budget = 32u << 20;
		const auto packed = packed_replacement(packing, used, native, plan.m_shift, budget, {});
		CHECK(packed && packed->m_width == 4096 && packed->m_height == 256 && packed->m_levels.size() == 13 && packed->m_srgb == srgb);
		if (!packed || !legacy || packed->m_levels.size() != 13)
			continue;
		CHECK(std::equal(legacy->m_levels.begin(), legacy->m_levels.end(), packed->m_levels.begin() + 1, packed->m_levels.end()));
		const auto block = [&](size_t vertex) {
			const auto& uv = mesh.m_uvs[vertex];
			const auto x = static_cast<size_t>(uv[0] * 1024.f), y = static_cast<size_t>(uv[1] * 64.f);
			return byte_view(packed->m_levels[0]).subspan((y * 1024 + x) * 16, 16);
		};
		CHECK(std::ranges::equal(block(0), byte_view(head.m_levels[0]).first(16)));
		CHECK(!std::ranges::equal(block(3), block(0)));
		if (!srgb)
			continue;
		auto chain = std::make_shared<s_bc_chain>(s_bc_chain{ 7, packed->m_width, packed->m_height, {} });
		for (const auto& level : packed->m_levels)
			chain->m_blocks.insert(chain->m_blocks.end(), level.begin(), level.end());
		CHECK(budget + chain->m_blocks.size() == (32u << 20));
		const auto picture = direct_texture_picture(chain);
		CHECK(picture.m_detail == chain && picture.m_width == 512 && picture.m_height == 32);
		s_figure_shape shape;
		shape.m_positions = { { -1.f, 0.f, 0.f }, { 0.f, 1.f, 0.f }, { 1.f, 0.f, 0.f }, { -1.f, 0.f, 0.f }, { 0.f, -1.f, 0.f }, { 1.f, 0.f, 0.f } };
		shape.m_uvs = mesh.m_uvs;
		shape.m_pieces = { { { 0, 1, 2 }, 1, &picture }, { { 3, 4, 5 }, 1, &picture } };
		const s_figure_shape* const shapes[]{ &shape };
		const auto saved = encode_preview(shapes, {});
		CHECK(preview_drawable(saved, {}) && saved.size() > chain->m_blocks.size() && std::equal(chain->m_blocks.rbegin(), chain->m_blocks.rend(), saved.rbegin()));
	}
}
