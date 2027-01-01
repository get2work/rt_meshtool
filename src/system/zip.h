// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <stop_token>

namespace rt_meshtool {
	enum class unpack_status : uint8_t {
		done,
		cancelled,
		password,
		parts,         // one of several files that make up the archive
		damaged,       // or no zip at all
		not_supported, // another way of packing, or names windows does not take
		too_large,
		disk_full,
		no_access
	};

	struct s_unpacked {
		unpack_status m_status = unpack_status::damaged;
		std::filesystem::path m_folder; // what was in the archive, named like it
		std::shared_ptr<void> m_keep;   // the files are deleted when the last copy goes
	};

	struct s_unpack_limits {
		uint32_t m_files = 10000;
		uint64_t m_bytes = 4ull << 30; // unpacked, all together
		uint64_t m_free_bytes = 256ull << 20; // up to here nobody asks for the ratio
		uint64_t m_ratio = 100;
	};

	/*
	* @brief Checks an absolute Silver Palace input and its parents before any other file query.
	*/
	bool is_local_sp_source(const std::filesystem::path& path);

	/*
	* @param models - an existing folder. Written is only into a new folder in it.
	* @brief Unpacks everything or nothing. The zip is hostile: no name in it can lead out of the new folder.
	*/
	s_unpacked unpack_zip(const std::filesystem::path& zip, const std::filesystem::path& models, std::stop_token cancel, const s_unpack_limits& limits);

	s_unpacked unpack_zip(const std::filesystem::path& zip, const std::filesystem::path& models, std::stop_token cancel); // the usual limits

	/*
	* @brief Deletes what a program left that was ended in the middle. Folders another window is using stay.
	*/
	void tidy_unpacked(const std::filesystem::path& models);
}
