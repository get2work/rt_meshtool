// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <filesystem>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

#include "core/sp/zen.h"

namespace rt_meshtool::sp {
	struct s_mod_mesh {
		std::string m_path;
		byte_buffer m_bytes;
	};

	/*
	* @param toc - local unencrypted .utoc with sibling .ucas data.
	* @param partition_count - number of .ucas files including the main file.
	* @brief Returns slot candidates as virtual .uasset paths and Zen bytes, at most 64 meshes and 256 MiB.
	* Throws c_data_error on invalid or unsupported containers. Cancellation returns an empty list.
	*/
	std::vector<s_mod_mesh> read_mod_meshes(const std::filesystem::path& toc, std::stop_token cancel, uint32_t partition_count = 1);

	struct s_asset {
		std::string m_path;
		s_zen_package m_package;
	};

	/*
	* @param root - project folder containing Content and/or Saved.
	* @param stems - exact filenames without extensions, ASCII case insensitive. Empty: index only, no Zen reads.
	* @param warnings - optional details about skipped containers, without local paths.
	* @brief Lists hero packages in virtual path order. Index only fills m_path and m_package.m_package from the index.
	* References may point outside this catalog. Cancellation returns an empty list.
	*/
	std::vector<s_asset> scan_game(const std::filesystem::path& root, std::stop_token cancel,
		std::span<const std::string> stems = {}, std::vector<std::string>* warnings = nullptr);
}
