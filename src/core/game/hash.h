// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <string>

#include "core/unity/bytes.h"

namespace rt_meshtool {
	std::string sha256(byte_view data); // 64 small hex digits. the hash of a vertex buffer is in core/mod/buffer_hash.h
	std::array<uint8_t, 20> sha1(byte_view data); // only where a file format asks for it
}
