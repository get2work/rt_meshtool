// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <stop_token>
#include <vector>

#include "core/image/bc7.h"

namespace rt_meshtool {
	/*
	* @param threads - 0: one for each processor. Their number does not change the bytes.
	* @brief Red and green of a picture, for normal maps. As large as BC7, a side that is no multiple of 4 is continued with its last pixel.
	* @return Empty after a cancel.
	*/
	std::vector<uint8_t> encode_bc5(const s_image& image, std::stop_token cancel = {}, uint32_t threads = 0);
}
