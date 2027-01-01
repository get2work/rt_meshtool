// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <string_view>

#include "core/unity/bytes.h"

// the hashes UE 5.4 puts into packages and containers
namespace rt_meshtool::sp {
	using chunk_digest = std::array<uint8_t, 20>;

	uint64_t city_hash(byte_view data); // CityHash64

	uint64_t name_hash(std::string_view name);  // as a package's name table has it. utf-8, the case does not count
	uint64_t package_id(std::string_view name); // of a package or a container by its name, and of an export by its own

	chunk_digest chunk_hash(byte_view data); // the first 20 bytes of BLAKE3
}
