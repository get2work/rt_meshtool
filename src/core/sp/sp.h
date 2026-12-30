// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>
#include <string_view>

#include "core/convert.h"

namespace rt_meshtool::sp {
	inspect_function inspect;
	convert_function convert;
	open_preview_function open_preview;

	// empty for an invalid PE timestamp_checksum pair
	std::string build_fingerprint(std::string_view pe_version);
}
