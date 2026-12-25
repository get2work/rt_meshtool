// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>

#include "core/unity/bytes.h"

namespace rt_meshtool {
	std::string sha256(byte_view data); // 64 small hex digits. the hash of a vertex buffer is in core/mod/buffer_hash.h
}
