// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/game/input_file.h"

#include <Windows.h>
#include <algorithm>

namespace rt_meshtool {
	// only the name: the path can hold the name of a user
	static std::string name_of(const std::filesystem::path& path) {
		std::string name;
		const auto file = path.filename();
		for (const wchar_t each : file.native())
			name += each < 0x80 ? static_cast<char>(each) : '?';
		return name;
	}

	c_input_file::c_input_file(const std::filesystem::path& path) : m_name(name_of(path)) {
		m_handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (m_handle == INVALID_HANDLE_VALUE) {
			const DWORD error = GetLastError();
			refuse_data((m_name + " cannot be opened, Windows error " + std::to_string(error)).c_str(), error == ERROR_ACCESS_DENIED ? problem_kind::no_access : problem_kind::game_unreadable);
		}
		LARGE_INTEGER size{};
		if (GetFileType(m_handle) != FILE_TYPE_DISK) {
			CloseHandle(m_handle);
			refuse_data((m_name + " is not a disk file").c_str());
		}
		if (!GetFileSizeEx(m_handle, &size)) {
			const DWORD error = GetLastError();
			CloseHandle(m_handle);
			refuse_data(("cannot get the size of " + m_name + ", Windows error " + std::to_string(error)).c_str());
		}
		m_size = static_cast<uint64_t>(size.QuadPart);
	}

	c_input_file::~c_input_file() {
		CloseHandle(m_handle);
	}

	byte_buffer c_input_file::read(uint64_t offset, size_t size) const {
		if (offset > m_size || size > m_size - offset)
			refuse_data((m_name + " is shorter than expected (" + std::to_string(m_size) + " bytes, requested " + std::to_string(size) + " at offset " + std::to_string(offset) + ")").c_str());
		byte_buffer data(size);
		for (size_t done = 0; done < size;) {
			OVERLAPPED position{}; // a place of its own for each read
			position.Offset = static_cast<DWORD>(offset + done);
			position.OffsetHigh = static_cast<DWORD>((offset + done) >> 32);
			const auto wanted = static_cast<DWORD>((std::min)(size - done, size_t{ 1 } << 30));
			DWORD read = 0;
			if (!ReadFile(m_handle, data.data() + done, wanted, &read, &position)) {
				const DWORD error = GetLastError();
				refuse_data((m_name + " cannot be read at offset " + std::to_string(offset + done) + ", Windows error " + std::to_string(error)).c_str());
			}
			if (!read)
				refuse_data((m_name + " ended early at offset " + std::to_string(offset + done)).c_str());
			done += read;
		}
		return data;
	}
}
