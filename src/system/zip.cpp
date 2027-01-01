// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/zip.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <cwchar>
#include <string>
#include <string_view>
#include <vector>

#include <miniz.h>

#include "core/manifest.h"
#include "system/files.h"
#include "system/unpacking.h"

namespace fs = std::filesystem;

namespace rt_meshtool {
	static constexpr std::wstring_view unpacked_prefix = L"_zip-";
	static constexpr const wchar_t* lock_name = L"in_use";
	static constexpr size_t longest_path = 240; // of a file, so that everybody can open it
	static constexpr size_t longest_stem = 60;

	file_handle open_file(const fs::path& path, DWORD access, DWORD share, DWORD how, DWORD flags) {
		const HANDLE file = CreateFileW(path.c_str(), access, share, nullptr, how, flags, nullptr);
		return { file == INVALID_HANDLE_VALUE ? nullptr : file, &CloseHandle };
	}

	static bool is_real_folder(const fs::path& path) {
		const DWORD attributes = GetFileAttributesW(path.c_str());
		return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT);
	}

	// a link that somebody put in there goes itself, what it leads to stays
	static void delete_tree(const fs::path& folder) {
		if (!is_real_folder(folder))
			return;
		std::vector<fs::path> entries;
		std::error_code error;
		for (fs::directory_iterator entry(folder, error), end; !error && entry != end; entry.increment(error))
			entries.push_back(entry->path());
		for (const auto& entry : entries) {
			if (is_real_folder(entry))
				delete_tree(entry);
			else if (!DeleteFileW(entry.c_str()))
				RemoveDirectoryW(entry.c_str());
		}
		RemoveDirectoryW(folder.c_str());
	}

	namespace {
		// one folder for one zip. its lock file is open as long as it is needed, windows closes it also after a crash
		class c_place {
		public:
			explicit c_place(const fs::path& models) : m_lock(nullptr, &CloseHandle) {
				for (int i = 0; i < 10 && m_folder.empty(); ++i) {
					const auto folder = models / (std::wstring(unpacked_prefix) + from_utf8(random_name()));
					if (CreateDirectoryW(folder.c_str(), nullptr))
						m_folder = folder;
					else if (GetLastError() != ERROR_ALREADY_EXISTS)
						return;
				}
				if (!m_folder.empty())
					m_lock = open_file(m_folder / lock_name, GENERIC_WRITE | DELETE, 0, CREATE_NEW, FILE_FLAG_DELETE_ON_CLOSE);
			}
			~c_place() {
				m_lock.reset();
				if (!m_folder.empty())
					delete_tree(m_folder);
			}
			c_place(const c_place&) = delete;
			c_place& operator=(const c_place&) = delete;

			bool ready() const { return m_lock != nullptr; }
			const fs::path& folder() const { return m_folder; }

		private:
			fs::path m_folder;
			file_handle m_lock;
		};

		struct s_entry {
			mz_uint m_index = 0;
			bool m_folder = false;
			uint64_t m_bytes = 0;
			fs::path m_path; // below the folder of the zip
		};

		struct s_output {
			HANDLE m_file = nullptr;
			uint64_t m_left = 0;
			DWORD m_error = 0;
			std::stop_token m_cancel;
		};
	}

	static size_t read_zip(void* file, mz_uint64 offset, void* data, size_t size) {
		OVERLAPPED place{};
		place.Offset = static_cast<DWORD>(offset);
		place.OffsetHigh = static_cast<DWORD>(offset >> 32);
		DWORD read = 0;
		if (size > MAXDWORD || !ReadFile(file, data, static_cast<DWORD>(size), &read, &place))
			return 0;
		return read;
	}

	static size_t write_output(void* opaque, mz_uint64, const void* data, size_t size) {
		auto& output = *static_cast<s_output*>(opaque);
		DWORD written = 0;
		if (output.m_cancel.stop_requested() || size > output.m_left)
			return 0;
		if (!WriteFile(output.m_file, data, static_cast<DWORD>(size), &written, nullptr) || written != size) {
			output.m_error = GetLastError();
			return 0;
		}
		output.m_left -= size;
		return size;
	}

	static unpack_status status_of(mz_zip_error error) {
		switch (error) {
		case MZ_ZIP_UNSUPPORTED_ENCRYPTION: return unpack_status::password;
		case MZ_ZIP_UNSUPPORTED_METHOD:
		case MZ_ZIP_UNSUPPORTED_FEATURE:
		case MZ_ZIP_UNSUPPORTED_MULTIDISK:
		case MZ_ZIP_UNSUPPORTED_CDIR_SIZE: return unpack_status::not_supported;
		case MZ_ZIP_TOO_MANY_FILES:
		case MZ_ZIP_FILE_TOO_LARGE:
		case MZ_ZIP_ARCHIVE_TOO_LARGE: return unpack_status::too_large;
		default: return unpack_status::damaged;
		}
	}

	unpack_status status_of_windows(DWORD error) {
		return error == ERROR_DISK_FULL || error == ERROR_HANDLE_DISK_FULL ? unpack_status::disk_full : unpack_status::no_access;
	}

	static std::wstring decode(std::string_view name) {
		// zips from an old windows have no mark for utf-8 and names in the letters of that pc. nobody knows which, this is what the explorer takes
		const int length = static_cast<int>(name.size());
		const bool utf8 = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), length, nullptr, 0) > 0;
		const UINT page = utf8 ? CP_UTF8 : CP_OEMCP;
		std::wstring result(MultiByteToWideChar(page, 0, name.data(), length, nullptr, 0), L'\0');
		MultiByteToWideChar(page, 0, name.data(), length, result.data(), static_cast<int>(result.size()));
		return result;
	}

	static bool is_device(std::wstring_view part) {
		std::string stem;
		for (const wchar_t c : part.substr(0, part.find(L'.'))) {
			const auto raised = std::wstring_view(L"\u00b9\u00b2\u00b3").find(c); // windows takes COM with a small raised number too
			stem += raised != std::wstring_view::npos ? static_cast<char>('1' + raised) : c < 0x80 ? static_cast<char>(c) : '_';
		}
		while (stem.ends_with(' ')) // windows leaves them out
			stem.pop_back();
		return !stem.empty() && is_plain_name(stem + "_") && !is_plain_name(stem);
	}

	static bool local_drive(const fs::path& root) {
		// exclude mapped drives and aliases into other paths before asking the volume
		wchar_t target[MAX_PATH]{};
		if (!QueryDosDeviceW(root.root_name().c_str(), target, MAX_PATH))
			return false;
		constexpr std::wstring_view prefix = LR"(\Device\)";
		const std::wstring_view device(target);
		if (!device.starts_with(prefix) || device.find(L'\\', prefix.size()) != device.npos)
			return false;
		const auto type = GetDriveTypeW(root.c_str());
		return type == DRIVE_FIXED || type == DRIVE_REMOVABLE || type == DRIVE_RAMDISK;
	}

	bool is_local_sp_source(const fs::path& path) {
		auto absolute = path;
		const auto& text = absolute.make_preferred().native();
		const auto root = absolute.root_path();
		if (!absolute.is_absolute() || root.native().size() != 3 || text[1] != L':' || text.find(L"\\\\") != text.npos)
			return false;
		const auto relative = absolute.relative_path();
		for (const auto& part : relative) {
			const auto& name = part.native();
			if (name.empty()) // trailing separator
				continue;
			if (name.back() == L'.' || name.back() == L' ' || name.find_first_of(L":*?\"<>|") != name.npos ||
				std::ranges::any_of(name, [](wchar_t c) { return c < 0x20; }) || is_device(name))
				return false;
			auto stem = name.substr(0, name.find(L'.'));
			while (stem.ends_with(L' '))
				stem.pop_back();
			if (!_wcsicmp(stem.c_str(), L"CONIN$") || !_wcsicmp(stem.c_str(), L"CONOUT$"))
				return false;
		}
		if (!local_drive(root))
			return false;

		// keep parents open without delete sharing while walking down to the selection
		std::vector<file_handle> handles;
		auto current = root;
		auto next = relative.begin();
		for (;;) {
			auto file = open_file(current, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_EXISTING,
				FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL);
			BY_HANDLE_FILE_INFORMATION info{};
			if (!file || GetFileType(file.get()) != FILE_TYPE_DISK || !GetFileInformationByHandle(file.get(), &info) ||
				(info.dwFileAttributes & (FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE)))
				return false;
			if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
				return next == relative.end() && absolute.has_filename() && info.nNumberOfLinks == 1;
			if (next == relative.end() || next->empty())
				return true;
			if (handles.size() >= 128)
				return false;
			handles.push_back(std::move(file));
			current /= *next++;
		}
	}

	fs::path safe_path(std::wstring text) {
		std::replace(text.begin(), text.end(), L'\\', L'/');
		if (text.ends_with(L'/'))
			text.pop_back();
		fs::path result;
		for (size_t at = 0; at <= text.size();) {
			const size_t end = (std::min)(text.find(L'/', at), text.size());
			const std::wstring_view part = std::wstring_view(text).substr(at, end - at);
			at = end + 1;
			const bool letters = std::all_of(part.begin(), part.end(), [](wchar_t c) { return c >= 0x20 && std::wstring_view(L":*?\"<>|").find(c) == std::wstring_view::npos; });
			if (part.empty() || !letters || part.back() == L'.' || part.back() == L' ' || is_device(part)) // . and .. end with a dot
				return {};
			result /= part;
		}
		return result;
	}

	static unpack_status list_entries(mz_zip_archive& archive, const s_unpack_limits& limits, uint64_t& total, std::vector<s_entry>& entries) {
		const mz_uint count = mz_zip_reader_get_num_files(&archive);
		if (count > limits.m_files)
			return unpack_status::too_large;
		std::vector<char> name;
		for (mz_uint i = 0; i < count; ++i) {
			mz_zip_archive_file_stat entry{};
			if (!mz_zip_reader_file_stat(&archive, i, &entry))
				return unpack_status::damaged;
			if (entry.m_is_encrypted)
				return unpack_status::password;
			if (!entry.m_is_supported)
				return unpack_status::not_supported;
			// the name in the entry is cut when it is long
			name.resize(mz_zip_reader_get_filename(&archive, i, nullptr, 0));
			mz_zip_reader_get_filename(&archive, i, name.data(), static_cast<mz_uint>(name.size()));
			const std::string_view text(name.data(), name.empty() ? 0 : name.size() - 1);
			auto path = text.find('\0') == text.npos ? safe_path(decode(text)) : fs::path();
			if (path.empty())
				return unpack_status::not_supported;

			const bool folder = text.ends_with('/') || text.ends_with('\\');
			const uint64_t bytes = folder ? 0 : entry.m_uncomp_size;
			if (bytes > limits.m_bytes || total + bytes > limits.m_bytes)
				return unpack_status::too_large;
			total += bytes;
			entries.push_back({ i, folder, bytes, std::move(path) });
		}
		if (entries.empty())
			return unpack_status::damaged;
		return total > limits.m_free_bytes && total / limits.m_ratio > archive.m_archive_size ? unpack_status::too_large : unpack_status::done;
	}

	unpack_status make_place(const fs::path& archive, const fs::path& models, s_unpacked& result) {
		const auto place = std::make_shared<c_place>(models);
		if (!place->ready())
			return unpack_status::no_access;
		auto stem = archive.stem().native().substr(0, longest_stem);
		while (!stem.empty() && (stem.back() == L'.' || stem.back() == L' '))
			stem.pop_back();
		result.m_folder = place->folder() / (stem.empty() || stem == lock_name ? L"mod" : stem);
		result.m_keep = place;
		return CreateDirectoryW(result.m_folder.c_str(), nullptr) ? unpack_status::done : status_of_windows(GetLastError());
	}

	unpack_status make_entry(const fs::path& folder, const fs::path& relative, bool is_folder, file_handle& file) {
		const auto path = folder / relative;
		if (path.native().size() > longest_path)
			return unpack_status::not_supported;
		std::error_code error;
		fs::create_directories(is_folder ? path : path.parent_path(), error);
		if (error)
			return error.value() == ERROR_ALREADY_EXISTS || error.value() == ERROR_DIRECTORY ? unpack_status::damaged : status_of_windows(error.value());
		if (is_folder)
			return unpack_status::done;

		// new: two entries of one name would be a different mod for everybody who reads it
		file = open_file(path, GENERIC_WRITE, 0, CREATE_NEW);
		if (!file) {
			const DWORD reason = GetLastError();
			return reason == ERROR_FILE_EXISTS || reason == ERROR_ACCESS_DENIED ? unpack_status::damaged : status_of_windows(reason);
		}
		return unpack_status::done;
	}

	static unpack_status write_entry(mz_zip_archive& archive, const s_entry& entry, const fs::path& folder, const std::stop_token& cancel) {
		file_handle file(nullptr, &CloseHandle);
		if (const auto status = make_entry(folder, entry.m_path, entry.m_folder, file); status != unpack_status::done || entry.m_folder)
			return status;
		s_output output{ file.get(), entry.m_bytes, 0, cancel };
		if (mz_zip_reader_extract_to_callback(&archive, entry.m_index, write_output, &output, 0))
			return output.m_left ? unpack_status::damaged : unpack_status::done;
		if (cancel.stop_requested())
			return unpack_status::cancelled;
		return output.m_error ? status_of_windows(output.m_error) : status_of(mz_zip_get_last_error(&archive));
	}

	s_unpacked unpack_zip(const fs::path& zip, const fs::path& models, std::stop_token cancel, const s_unpack_limits& limits) {
		const auto file = open_file(zip, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, OPEN_EXISTING);
		LARGE_INTEGER size{};
		if (!file || !GetFileSizeEx(file.get(), &size))
			return { unpack_status::no_access };
		if (static_cast<uint64_t>(size.QuadPart) > largest_archive)
			return { unpack_status::too_large };

		const std::unique_ptr<mz_zip_archive, void (*)(mz_zip_archive*)> archive(new mz_zip_archive{}, [](mz_zip_archive* all) {
			mz_zip_end(all);
			delete all;
		});
		archive->m_pRead = read_zip;
		archive->m_pIO_opaque = file.get();
		if (!mz_zip_reader_init(archive.get(), static_cast<mz_uint64>(size.QuadPart), 0))
			return { status_of(mz_zip_get_last_error(archive.get())) };

		uint64_t total = 0;
		std::vector<s_entry> entries;
		if (const auto status = list_entries(*archive, limits, total, entries); status != unpack_status::done)
			return { status };
		ULARGE_INTEGER free{};
		if (GetDiskFreeSpaceExW(models.c_str(), &free, nullptr, nullptr) && free.QuadPart < total)
			return { unpack_status::disk_full };

		s_unpacked result;
		if (const auto status = make_place(zip, models, result); status != unpack_status::done)
			return { status };
		for (const auto& entry : entries) {
			if (cancel.stop_requested())
				return { unpack_status::cancelled };
			if (const auto status = write_entry(*archive, entry, result.m_folder, cancel); status != unpack_status::done)
				return { status };
		}
		result.m_status = unpack_status::done;
		return result;
	}

	s_unpacked unpack_zip(const fs::path& zip, const fs::path& models, std::stop_token cancel) {
		return unpack_zip(zip, models, std::move(cancel), {});
	}

	void tidy_unpacked(const fs::path& models) {
		std::vector<fs::path> folders;
		std::error_code error;
		for (fs::directory_iterator entry(models, error), end; !error && entry != end; entry.increment(error))
			if (entry->path().filename().native().starts_with(unpacked_prefix) && is_real_folder(entry->path()))
				folders.push_back(entry->path());
		for (const auto& folder : folders) {
			// whoever still uses it does not share the lock. a lock that can be opened was left by a power cut
			auto lock = open_file(folder / lock_name, DELETE, 0, OPEN_EXISTING);
			if (!lock && GetLastError() != ERROR_FILE_NOT_FOUND)
				continue;
			lock.reset();
			delete_tree(folder);
		}
	}
}
