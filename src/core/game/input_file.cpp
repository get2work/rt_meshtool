// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/game/input_file.h"

#include <Windows.h>
#include <algorithm>

namespace rt_meshtool {
	// only the name: the path can hold the name of a user
	static std::string name_of(const std::filesystem::path& path) {
		std::string name;
		for (const wchar_t each : path.filename().native())
			name += each < 0x80 ? static_cast<char>(each) : '?';
		return name;
	}

	c_input_file::c_input_file(const std::filesystem::path& path) {
		m_handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (m_handle == INVALID_HANDLE_VALUE) {
			const DWORD error = GetLastError();
			refuse_data((name_of(path) + " cannot be opened, error " + std::to_string(error)).c_str(), error == ERROR_ACCESS_DENIED ? problem_kind::no_access : problem_kind::game_unreadable);
		}
		LARGE_INTEGER size{};
		if (GetFileType(m_handle) != FILE_TYPE_DISK || !GetFileSizeEx(m_handle, &size)) {
			CloseHandle(m_handle);
			refuse_data((name_of(path) + " is not a file").c_str());
		}
		m_size = static_cast<uint64_t>(size.QuadPart);
	}

	c_input_file::~c_input_file() {
		CloseHandle(m_handle);
	}

	byte_buffer c_input_file::read(uint64_t offset, size_t size) const {
		require_data(offset <= m_size && size <= m_size - offset, "a file of the game is shorter than expected");
		byte_buffer data(size);
		for (size_t done = 0; done < size;) {
			OVERLAPPED position{}; // a place of its own for each read
			position.Offset = static_cast<DWORD>(offset + done);
			position.OffsetHigh = static_cast<DWORD>((offset + done) >> 32);
			const auto wanted = static_cast<DWORD>((std::min)(size - done, size_t{ 1 } << 30));
			DWORD read = 0;
			if (!ReadFile(m_handle, data.data() + done, wanted, &read, &position) || !read)
				refuse_data("a file of the game cannot be read");
			done += read;
		}
		return data;
	}
}
