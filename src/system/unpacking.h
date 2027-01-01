// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <Windows.h>
#include <filesystem>
#include <memory>
#include <string>

#include "system/zip.h"

// what every kind of archive is unpacked with. only for zip.cpp and archive.cpp
namespace rt_meshtool {
	using file_handle = std::unique_ptr<void, decltype(&CloseHandle)>;

	file_handle open_file(const std::filesystem::path& path, DWORD access, DWORD share, DWORD how, DWORD flags = FILE_ATTRIBUTE_NORMAL);
	unpack_status status_of_windows(DWORD error);

	inline constexpr uint64_t largest_archive = 4ull << 30;

	/*
	* @return Empty: Windows would not take the name as it is, or it leads somewhere else.
	*/
	std::filesystem::path safe_path(std::wstring name);

	/*
	* @param models - as in unpack_zip.
	* @param result - m_keep is there already, so that whatever is unpacked goes again when it is dropped.
	* @brief The new folder for one archive, with a folder in it that is named like the archive.
	*/
	unpack_status make_place(const std::filesystem::path& archive, const std::filesystem::path& models, s_unpacked& result);

	/*
	* @param path - from safe_path.
	* @param file - of a new file, to be written. Empty for a folder.
	*/
	unpack_status make_entry(const std::filesystem::path& folder, const std::filesystem::path& path, bool is_folder, file_handle& file);
}
