// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/build/new_texture.h"
#include "test.h"

using namespace rt_meshtool;

TEST(game_preview_bc_tail) {
	s_game_texture texture;
	auto& object = texture.m_object;
	object.m_format = texture_format_bc7;
	object.m_width = 16;
	object.m_height = 8;
	object.m_levels = 5;
	object.m_stream_offset = 7;
	object.m_stream_size = 13 * 16;
	object.m_image_size = 13 * 16;
	texture.m_content.m_files.resize(2);
	auto& bytes = texture.m_content.m_files[1].m_data;
	bytes.resize(object.m_stream_offset + object.m_stream_size + 3);
	for (size_t i = 0; i < bytes.size(); ++i)
		bytes[i] = static_cast<uint8_t>(i);

	const auto picture = game_texture_picture(texture, 8);
	CHECK(picture.m_width == 8 && picture.m_height == 4 && picture.m_pixels == decode_bc7(texture.level(1), 8, 4).m_pixels);
	CHECK(picture.m_bc && valid_bc_chain(*picture.m_bc) && picture.m_bc->m_format == 7 && picture.m_bc->m_width == 8 && picture.m_bc->m_height == 4);
	const byte_buffer expected(bytes.begin() + 7 + 8 * 16, bytes.end() - 3);
	CHECK(!game_texture_picture(texture, 4).m_bc); // 4 x 2 cannot be the top of a compressed texture

	object.m_stream_size -= 16;
	CHECK(!game_texture_picture(texture, 8).m_bc);
	object.m_image_size -= 16;
	--object.m_levels;
	const auto partial = game_texture_picture(texture, 8);
	CHECK(!partial.m_bc && partial.m_pixels == picture.m_pixels);
	bytes.clear();
	CHECK(picture.m_bc && picture.m_bc->m_blocks == expected);
}
