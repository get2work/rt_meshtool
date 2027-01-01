// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

#include "core/manifest.h"
#include "core/unity/bytes.h"

namespace rt_meshtool::sp {
	struct s_body_report;
	struct s_dressed_model;

	// shipped: original body followed by the samples in sample_packages order
	std::vector<s_package_dependency> conversion_dependencies(const std::filesystem::path& game, std::span<const byte_buffer> shipped,
		const s_body_report& made, const s_dressed_model& dressed, std::stop_token stop);

	enum class fit { unchecked, matches, changed, unavailable, finished };

	fit check_fit(const std::filesystem::path& game, const s_manifest& manifest, std::stop_token stop);
	std::vector<std::string> replaced_packages(const s_manifest& manifest);
}
