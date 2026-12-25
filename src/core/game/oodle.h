// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <span>

#include "core/unity/bytes.h"

namespace rt_meshtool {
	/*
	* @param raw - exactly as large as the unpacked data.
	* @brief Unpacks Kraken, Mermaid and Leviathan. Throws c_data_error for everything it cannot unpack exactly.
	*/
	void unpack_oodle(byte_view packed, std::span<uint8_t> raw);
}
