// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/build/output.h"

#include <Windows.h>
#include <algorithm>
#include <system_error>

namespace fs = std::filesystem;

namespace rt_meshtool {
	static constexpr size_t piece = 16 * 1024 * 1024;

	static s_problem disk_full(uint64_t bytes) {
		constexpr uint64_t megabyte = 1024 * 1024;
		return { problem_kind::disk_full, std::to_string(bytes / megabyte + 1) + " MB" };
	}

	static s_problem problem_of(DWORD error, const std::string& name, uint64_t bytes) {
		if (error == ERROR_DISK_FULL || error == ERROR_HANDLE_DISK_FULL)
			return disk_full(bytes);
		return { problem_kind::no_access, name, 0, "windows error " + std::to_string(error) };
	}

	c_output::~c_output() {
		for (const auto& file : m_written)
			DeleteFileW(file.c_str());
	}

	std::optional<s_problem> c_output::prepare(uint64_t bytes) const {
		std::error_code error;
		if (!fs::is_empty(m_folder, error) || error)
			return s_problem{ problem_kind::internal, {}, 0, "the folder for the model is missing or not empty" };
		ULARGE_INTEGER free{};
		if (GetDiskFreeSpaceExW(m_folder.c_str(), &free, nullptr, nullptr) && free.QuadPart < bytes)
			return disk_full(bytes);
		return std::nullopt;
	}

	std::optional<s_problem> c_output::write(const std::string& name, byte_view data) {
		const auto path = m_folder / name;
		m_written.reserve(m_written.size() + 1); // nothing may throw between the file and its place in the list
		const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (file == INVALID_HANDLE_VALUE)
			return problem_of(GetLastError(), name, data.size());
		m_written.push_back(path);

		DWORD error = 0;
		for (size_t done = 0; done < data.size() && !error;) {
			const auto count = static_cast<DWORD>((std::min)(piece, data.size() - done));
			DWORD written = 0;
			if (!WriteFile(file, data.data() + done, count, &written, nullptr))
				error = GetLastError();
			else if (written != count)
				error = ERROR_DISK_FULL;
			done += written;
		}
		if (!error && !FlushFileBuffers(file))
			error = GetLastError();
		if (!CloseHandle(file) && !error)
			error = GetLastError();
		return error ? std::optional(problem_of(error, name, data.size())) : std::nullopt;
	}
}
