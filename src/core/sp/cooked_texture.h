// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <functional>
#include <stop_token>

#include "core/image/bc7.h"
#include "core/unity/bytes.h"

namespace rt_meshtool::sp {
	// a part of the texture's .ubulk
	using streamed_reader = std::function<byte_buffer(uint64_t offset, uint64_t size)>;

	/*
	* @param package - a whole UE 5.4 texture package, of the game or of a mod.
	* @param srgb - the colour space that is wanted, true for colours. A texture in the other one is converted.
	* @param most_side - decode the largest level that fits. If none fits, the smallest one is scaled down.
	* @param keep_bc - retain compatible blocks down to 1 x 1 for the preview, with at most one extra streamed read.
	* @brief One level as pixels, for a picture of the model. A level that cannot be read is passed over for the next smaller one.
	* Throws c_data_error for a damaged file, an unknown pixel format, or if no level is left.
	*/
	s_image read_cooked_texture(byte_view package, const streamed_reader& streamed, bool srgb, uint32_t most_side, std::stop_token cancel, bool keep_bc = true);
}
