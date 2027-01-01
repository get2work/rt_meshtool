// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "core/unity/bytes.h"
#include "system/game_folder.h"

namespace rt_meshtool::sp {
	// add a missing 3D preview to a library model without changing its pack
	s_convert_result make_preview(const std::filesystem::path& scripts, const s_game& game, const std::filesystem::path& folder, std::stop_token cancel);

	// read the default outfit from one verified library pack
	byte_buffer preview_from_pack(const std::filesystem::path& toc, const std::filesystem::path& game, std::stop_token cancel);
}
