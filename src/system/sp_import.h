// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "core/manifest.h"

namespace rt_meshtool::sp {
	/*
	* @param request - one .utoc or a folder with just one set, and an empty Silver Palace work folder.
	* @brief Stages the original three files and their manifest. The caller places the model under "finished".
	*/
	convert_function import_finished;

	// Reports bytes still to read between blocks. Call under guarded, as for import.
	bool matches_model_file(const std::filesystem::path& folder, const s_manifest_file& file,
		const std::function<void(uint64_t)>& remaining, std::stop_token cancel);
}
