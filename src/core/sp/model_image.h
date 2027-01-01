// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>

#include "core/sp/cooked_package.h"
#include "core/unity/bytes.h"

namespace rt_meshtool::sp {
	inline constexpr uint32_t largest_source_side = 16384;

	/*
	* @param most_pixels - a larger picture is refused before it is unpacked.
	* @brief The picture of a PNG, JPEG or WebP file, read by windows' own decoders. Any other format throws c_data_error.
	*/
	s_source_image read_source_image(byte_view file, uint64_t most_pixels);
}
