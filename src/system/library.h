// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "core/convert.h"
#include "core/unity/bytes.h"
#include "system/wardrobe_catalog.h"

// the one library the script opens: <scripts>\rt_genshin\models\_live\<first 8 of its sha256>.blk and library.json beside it.
// the game's own host block comes first, then every model.blk whole. it is written after a conversion and after a removal
namespace rt_meshtool {
	inline constexpr uint32_t library_host_block = 16242075; // the game's block whose place our library takes
	inline constexpr size_t library_host_bytes = 808;        // its size as the game ships it
	inline constexpr uint64_t library_max_bytes = uint64_t{ 1 } << 30; // 1 GB

	struct s_library_request {
		std::filesystem::path m_scripts; // the scripts folder, "root" in library.json. the models lie in <scripts>\rt_genshin\models
		std::filesystem::path m_game;    // the game's folder, only read. empty: m_host and m_bundle_of stand in for it
		byte_buffer m_host;              // the host block's own bytes. empty: read from the game's block file
		std::function<std::optional<uint32_t>(uint64_t)> m_bundle_of; // a prefab's path hash -> its bundle. empty: from the game's index
		bool m_game_running = false;     // old libraries are deleted only while the game is not running
		uint64_t m_max_bytes = library_max_bytes; // refuse above this. tests use a smaller one
		std::optional<s_wardrobe_entry> m_wardrobe; // replace only this wardrobe's selection
		std::optional<uint64_t> m_reviewed_bytes; // upper bound for the whole library, including the host
	};

	struct s_library_result {
		convert_status m_status = convert_status::failed;
		bool m_changed = false;  // a new library file was written
		bool m_restart = false;  // the game was running: the new library is used after the next start
		std::string m_file;      // <first 8 of sha256>.blk, empty if none was written
		uint64_t m_bytes = 0;    // of the whole library
		std::vector<s_problem> m_problems; // warnings: models left out. failed: at least one that blocks
		std::string m_sha256; // full lowercase digest of the published block
	};

	/*
	* @param cancel - asked between two models and before writing.
	* @brief Runs until it is done, call it on a worker. Failures come back in the result, only std::bad_alloc is thrown.
	* The optional wardrobe catalog follows library.json by rename; a model whose model.blk does not match its manifest is left out with a note.
	*/
	using library_function = s_library_result(const s_library_request& request, const progress_callback& progress, std::stop_token cancel);

	library_function rebuild_library;
}