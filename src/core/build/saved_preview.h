// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <span>
#include <stop_token>

#include "core/build/figure.h"
#include "core/manifest.h"
#include "core/unity/bytes.h"

namespace rt_meshtool {
	/*
	* @brief Saves the card's geometry and small diffuse pictures. Empty if only the static card can be kept.
	*/
	byte_buffer encode_preview(std::span<const s_figure_shape* const> shapes, std::stop_token cancel);
}
