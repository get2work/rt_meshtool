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

	/*
	* @param toc - as in read_mod_meshes.
	* @brief Virtual paths of all its files, from the index alone. Throws and ends like read_mod_meshes.
	*/
	std::vector<std::string> list_mod_files(const std::filesystem::path& toc, std::stop_token cancel);

	/*
	* @param toc - local .utoc with matching .ucas and placeholder-only .pak, before linking.
	* @brief As list_mod_files, but requires a single uncompressed partition, a complete index of block-aligned
	* ASCII .uasset and optional .ubulk paths and matching v4 container package ids. Not a payload check.
	*/
	std::vector<std::string> list_install_files(const std::filesystem::path& toc, std::stop_token cancel);

	// the game has readable archives, but none has a requested package
	class c_missing_package final : public c_data_error {
	public:
		c_missing_package() : c_data_error(problem_kind::game_unreadable, "the game lacks a package that the conversion starts from") {}
	};

	/*
	* @param root - as in scan_game.
	* @param packages - like "/Game/Folder/Name".
	* @brief Whole packages of the game without their streamed data, in the order asked for. Throws c_data_error if one is missing or the newest copy
	* of it cannot be read, also while the game is updated: what its folder holds then belongs to no version. Cancellation returns an empty list.
	*/
	std::vector<byte_buffer> read_packages(const std::filesystem::path& root, std::span<const std::string> packages, std::stop_token cancel);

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
