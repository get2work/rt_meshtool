// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/model_store.h"

#include <Windows.h>
#include <algorithm>
#include <bcrypt.h>
#include <cstring>
#include <memory>
#include <optional>
#include <system_error>
#include <thread>
#include <tuple>

#include "system/files.h"
#include "system/scripts_folder.h"
#include "system/wardrobe_store.h"

#pragma comment(lib, "bcrypt.lib")

namespace fs = std::filesystem;

namespace rt_meshtool {
	static constexpr size_t largest_manifest = 16 * 1024 * 1024;
	static constexpr std::wstring_view work_prefix = L"_new-", old_prefix = L"_old-";
	static constexpr size_t random_length = 8;

	using file_handle = std::unique_ptr<void, decltype(&CloseHandle)>;

	// a link would lead somewhere else
	static bool is_real_folder(const fs::path& path) {
		const DWORD attributes = GetFileAttributesW(path.c_str());
		return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT);
	}

	static std::vector<fs::path> folders_in(const fs::path& parent) {
		std::vector<fs::path> folders;
		std::error_code error;
		for (fs::directory_iterator entry(parent, error), end; !error && entry != end; entry.increment(error))
			if (is_real_folder(entry->path()))
				folders.push_back(entry->path());
		return folders;
	}

	static bool is_ours(const fs::path& folder) {
		const auto name = folder.filename().native();
		return !name.empty() && name.front() != L'_' && name.back() != L'.' && name.back() != L' ' && name.find(L':') == name.npos && name.find(L'\0') == name.npos;
	}

	static std::optional<s_manifest> read_manifest(const fs::path& folder) {
		const auto path = folder / manifest_name;
		const DWORD attributes = GetFileAttributesW(path.c_str());
		if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
			return std::nullopt;
		const auto text = read_file(path, largest_manifest);
		return text ? parse_manifest(*text) : std::nullopt;
	}

	static bool belongs_to(const fs::path& folder, game_id id) {
		const auto manifest = read_manifest(folder);
		return manifest && manifest->m_game_id == id;
	}

	static store_result result_of(DWORD error) {
		switch (error) {
		case ERROR_SHARING_VIOLATION:
		case ERROR_LOCK_VIOLATION:
		case ERROR_USER_MAPPED_FILE:
			return store_result::in_use;
		default:
			return store_result::no_access;
		}
	}

	// again for a while, as long as somebody has it open
	template <typename fn>
	static store_result patiently(std::chrono::milliseconds patience, fn&& attempt) {
		const auto last = std::chrono::steady_clock::now() + patience;
		for (;;) {
			const auto result = attempt();
			if (result != store_result::in_use || std::chrono::steady_clock::now() >= last)
				return result;
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}
	}

	static bool mark_deleted(HANDLE file) {
		// at once, also while somebody who allows it has the file open. before windows 10 1809 only the second call exists
		FILE_DISPOSITION_INFO_EX now{ FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_POSIX_SEMANTICS | FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE };
		FILE_DISPOSITION_INFO later{ TRUE };
		return SetFileInformationByHandle(file, FileDispositionInfoEx, &now, sizeof(now)) || SetFileInformationByHandle(file, FileDispositionInfo, &later, sizeof(later));
	}

	namespace sp_store {
		static bool work_name(const fs::path& path) {
			const auto name = path.filename().native();
			return name.starts_with(work_prefix) && name.size() == work_prefix.size() + random_length &&
				name.find_first_not_of(L"abcdefghijklmnopqrstuvwxyz234567", work_prefix.size()) == name.npos;
		}

		static void require(bool ok) {
			if (!ok)
				throw store_result::refused;
		}

		static bool single_stream(HANDLE file) {
			alignas(FILE_STREAM_INFO) uint8_t buffer[1024]{};
			if (!GetFileInformationByHandleEx(file, FileStreamInfo, buffer, sizeof(buffer))) {
				DWORD flags = 0;
				return GetVolumeInformationByHandleW(file, nullptr, 0, nullptr, nullptr, &flags, nullptr, 0) && !(flags & FILE_NAMED_STREAMS);
			}
			const auto& stream = *reinterpret_cast<const FILE_STREAM_INFO*>(buffer);
			constexpr std::wstring_view unnamed = L"::$DATA";
			return !stream.NextEntryOffset && stream.StreamNameLength == unnamed.size() * sizeof(wchar_t) && std::wstring_view(stream.StreamName, unnamed.size()) == unnamed;
		}

		static BY_HANDLE_FILE_INFORMATION inspect(HANDLE file, bool directory) {
			BY_HANDLE_FILE_INFORMATION info{};
			constexpr DWORD unsafe = FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_OFFLINE |
				FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
			require(GetFileType(file) == FILE_TYPE_DISK && GetFileInformationByHandle(file, &info) && !(info.dwFileAttributes & unsafe) &&
				bool(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == directory &&
				(directory || (info.nNumberOfLinks == 1 && (info.nFileIndexHigh || info.nFileIndexLow) && single_stream(file))));
			return info;
		}

		// Windows reopens the destination parent for write access during a rename. Never share delete.
		static constexpr DWORD rename_share = FILE_SHARE_READ | FILE_SHARE_WRITE;

		static file_handle hold(const fs::path& path, bool directory, bool deleting, DWORD share = FILE_SHARE_READ) {
			const DWORD access = (directory ? FILE_READ_ATTRIBUTES | FILE_LIST_DIRECTORY : GENERIC_READ) | (deleting ? DELETE : 0);
			const auto file = CreateFileW(path.c_str(), access, share, nullptr, OPEN_EXISTING,
				FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL, nullptr);
			if (file == INVALID_HANDLE_VALUE) {
				const auto error = GetLastError();
				throw error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? store_result::refused : result_of(error);
			}
			file_handle pin(file, &CloseHandle);
			inspect(file, directory);
			return pin;
		}

		static std::vector<file_handle> pin_tree(const fs::path& path, DWORD share = FILE_SHARE_READ) {
			wchar_t device[1024];
			constexpr std::wstring_view prefix = LR"(\Device\)";
			require(check_directory(path) == folder_state::good && QueryDosDeviceW(path.root_name().c_str(), device, 1024) &&
				std::wstring_view(device).starts_with(prefix) && std::wstring_view(device).find(L'\\', prefix.size()) == prefix.npos);
			std::vector<file_handle> pins;
			auto parent = path.root_path();
			for (const auto& part : path.relative_path()) {
				parent /= part;
				pins.push_back(hold(parent, true, false, parent == path ? share : FILE_SHARE_READ));
			}
			return pins;
		}

		static void check_bytes(HANDLE file, const s_manifest_file& expected) {
			BCRYPT_HASH_HANDLE hash = nullptr;
			require(BCRYPT_SUCCESS(BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash, nullptr, 0, nullptr, 0, 0)));
			const std::unique_ptr<void, decltype(&BCryptDestroyHash)> cleanup(hash, &BCryptDestroyHash);
			std::vector<uint8_t> buffer(1 << 20);
			for (uint64_t left = expected.m_bytes; left;) {
				const auto count = static_cast<DWORD>((std::min)(left, static_cast<uint64_t>(buffer.size())));
				DWORD read = 0;
				require(ReadFile(file, buffer.data(), count, &read, nullptr) && read == count && BCRYPT_SUCCESS(BCryptHashData(hash, buffer.data(), count, 0)));
				left -= count;
			}
			uint8_t bytes[32];
			require(BCRYPT_SUCCESS(BCryptFinishHash(hash, bytes, sizeof(bytes), 0)));
			constexpr std::string_view digits = "01234" "56789abcdef";
			size_t i = 0;
			for (const auto byte : bytes) {
				require(expected.m_sha256[i++] == digits[byte >> 4]);
				require(expected.m_sha256[i++] == digits[byte & 15]);
			}
		}

		// Older manifests can describe loose parts. A container always needs its two companions.
		static bool complete(const s_manifest& model) {
			const fs::path toc(model.m_parts.front().m_file);
			const bool container = _wcsicmp(toc.extension().c_str(), L".utoc") == 0;
			if (container ? model.m_parts.size() != 1 : model.m_finished || toc.extension() != L".blk")
				return false;
			unsigned pieces = 0;
			for (const auto& file : model.m_files) {
				if (file.m_name == card_name || file.m_name == saved_preview_name)
					continue;
				const fs::path name(file.m_name);
				if (!container) {
					if (!file.m_bytes || (name.extension() != L".blk" && name.extension() != L".ucas"))
						return false;
					continue;
				}
				if (!file.m_bytes || _wcsicmp(name.stem().c_str(), toc.stem().c_str()) != 0)
					return false;
				const auto ext = name.extension();
				if (_wcsicmp(ext.c_str(), L".utoc") && _wcsicmp(ext.c_str(), L".pak") && _wcsicmp(ext.c_str(), L".ucas"))
					return false;
				++pieces;
			}
			return !container || pieces == 3;
		}

		struct s_set {
			file_handle m_folder;
			std::vector<file_handle> m_files;
			std::vector<BY_HANDLE_FILE_INFORMATION> m_ids;
			std::string m_text;
			s_manifest m_model;

			explicit s_set(const fs::path& path, bool moving = true) : m_folder(hold(path, true, moving)) {}

			// Windows needs the children closed for a directory rename. Keep the directory pinned,
			// compare every identity and byte again afterwards, and delete only by those handles.
			void verify(const fs::path& path, bool deleting, bool exclusive) {
				const bool again = !m_text.empty();
				const auto open = [&](const fs::path& name) {
					auto file = hold(path / name, false, deleting);
					const auto info = inspect(file.get(), false);
					if (again) {
						const auto& before = m_ids.at(m_files.size());
						require(info.dwVolumeSerialNumber == before.dwVolumeSerialNumber && info.nFileIndexHigh == before.nFileIndexHigh &&
							info.nFileIndexLow == before.nFileIndexLow && CompareFileTime(&info.ftCreationTime, &before.ftCreationTime) == 0);
					} else
						m_ids.push_back(info);
					m_files.push_back(std::move(file));
					return (uint64_t{ info.nFileSizeHigh } << 32) | info.nFileSizeLow;
				};
				const auto size = open(fs::path(manifest_name));
				require(size && size <= largest_manifest);
				std::string text(static_cast<size_t>(size), '\0');
				DWORD read = 0;
				require(ReadFile(m_files.front().get(), text.data(), static_cast<DWORD>(size), &read, nullptr) && read == size);
				if (again)
					require(text == m_text);
				else {
					auto model = parse_manifest(text);
					require(model && model->m_game_id == game_id::silver_palace && complete(*model));
					m_model = std::move(*model);
					m_text = std::move(text);
				}
				for (const auto& file : m_model.m_files) {
					require(open(file.m_name) == file.m_bytes);
					check_bytes(m_files.back().get(), file);
				}
				if (exclusive) {
					std::error_code error;
					size_t count = 0;
					for (fs::directory_iterator it(path, error), end; !error && it != end; it.increment(error))
						++count;
					require(!error && count == m_files.size());
				}
			}

			void move(const fs::path& to) {
				const auto name = fs::path(to).make_preferred().native();
				std::vector<uint8_t> buffer(sizeof(FILE_RENAME_INFO) + name.size() * sizeof(wchar_t));
				auto& info = *reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
				info.FileNameLength = static_cast<DWORD>(name.size() * sizeof(wchar_t));
				std::memcpy(info.FileName, name.data(), info.FileNameLength);
				m_files.clear();
				if (!SetFileInformationByHandle(m_folder.get(), FileRenameInfo, &info, static_cast<DWORD>(buffer.size()))) {
					const auto error = GetLastError();
					throw error == ERROR_ACCESS_DENIED ? store_result::in_use : result_of(error);
				}
			}

			void publish(const fs::path& source, const fs::path& target) {
				move(target);
				try {
					verify(target, false, true);
				} catch (...) {
					move(source);
					throw;
				}
			}

			void erase() {
				for (const auto& file : m_files)
					inspect(file.get(), false);
				while (!m_files.empty()) {
					if (!mark_deleted(m_files.back().get()))
						throw result_of(GetLastError());
					m_files.pop_back(); // manifest last
				}
				mark_deleted(m_folder.get()); // only if empty
			}
		};

		static fs::path absolute_path(const fs::path& path) {
			std::error_code error;
			require(!path.empty() && path.native().find(L'\0') == std::wstring::npos && !is_remote(path));
			auto result = fs::absolute(path, error);
			require(!error && result.has_filename());
			return result;
		}

		static void erase(const fs::path& folder, bool work) {
			const auto path = absolute_path(folder), parent = path.parent_path();
			auto pins = pin_tree(work ? parent : parent.parent_path());
			if (!work)
				pins.push_back(hold(parent, true, true));
			{
				s_set model(path);
				if (work && GetFileAttributesW((path / manifest_name).c_str()) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND) {
					mark_deleted(model.m_folder.get()); // an empty work folder, never its contents
					return;
				}
				model.verify(path, true, false);
				require(work || parent.filename() == model.m_model.m_character_id);
				model.erase();
			}
			if (!work)
				mark_deleted(pins.back().get());
		}

		static void recover(const fs::path& folder) {
			const auto path = absolute_path(folder), models = path.parent_path();
			const auto name = path.filename().native();
			const auto dash = old_prefix.size() + random_length;
			require(name[dash] == L'-' && name.substr(old_prefix.size(), random_length).find_first_not_of(L"abcdefghijklmnopqrstuvwxyz01234" L"56789") == name.npos);
			const auto parents = pin_tree(models, rename_share);
			s_set old(path);
			old.verify(path, true, true);
			const auto character = models / old.m_model.m_character_id, place = character / name.substr(dash + 1);
			require(is_ours(character) && is_ours(place) && is_plain_name(old.m_model.m_character_id) && is_plain_name(to_text(place.filename())));
			CreateDirectoryW(character.c_str(), nullptr);
			const auto parent = hold(character, true, false, rename_share);
			if (GetFileAttributesW(place.c_str()) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND) {
				old.publish(path, place);
				return;
			}
			s_set current(place, false);
			current.verify(place, false, false);
			require(current.m_model.m_character_id == old.m_model.m_character_id && current.m_model.m_name == old.m_model.m_name);
			old.erase();
		}

		static store_result place(const fs::path& work, const fs::path& destination, bool replace) {
			try {
				const auto source = absolute_path(work), target = absolute_path(destination), character = target.parent_path();
				require(work_name(source) && source.parent_path() == character.parent_path() && is_plain_name(to_text(target.filename())));
				const auto parents = pin_tree(source.parent_path(), rename_share);
				s_set staged(source);
				staged.verify(source, false, true);
				require(is_plain_name(staged.m_model.m_character_id) && character.filename() == staged.m_model.m_character_id);
				CreateDirectoryW(character.c_str(), nullptr);
				const auto parent = hold(character, true, false, rename_share);
				if (GetFileAttributesW(target.c_str()) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND) {
					staged.publish(source, target);
					return store_result::done;
				}
				require(replace);
				s_set old(target);
				old.verify(target, true, true);
				require(old.m_model.m_character_id == staged.m_model.m_character_id && old.m_model.m_name == staged.m_model.m_name);
				const auto backup = source.parent_path() / (std::wstring(old_prefix) + from_utf8(random_name()) + L"-" + target.filename().native());
				old.move(backup);
				try {
					old.verify(backup, true, true);
					staged.publish(source, target);
				} catch (...) {
					old.move(target);
					throw;
				}
				try {
					old.erase();
				} catch (store_result) {
					// Already published. Recovery may retry a complete backup, never a partial one.
				}
				return store_result::done;
			} catch (store_result result) {
				return result;
			}
		}
	}

	static store_result delete_listed(const fs::path& folder, game_id id) {
		if (id == game_id::silver_palace) {
			try {
				sp_store::erase(folder, false);
				return store_result::done;
			} catch (store_result result) {
				return result;
			}
		}
		if (!is_real_folder(folder))
			return store_result::refused;
		const auto manifest = read_manifest(folder);
		if (!manifest || manifest->m_game_id != id)
			return store_result::refused;

		// all of them are open before the first one goes. the manifest is the last, so what goes wrong stays in the list
		std::vector<file_handle> files;
		std::vector<fs::path> names;
		for (const auto& file : manifest->m_files)
			names.push_back(folder / file.m_name);
		names.push_back(folder / manifest_name);
		for (const auto& name : names) {
			const HANDLE file = CreateFileW(name.c_str(), DELETE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
				FILE_FLAG_OPEN_REPARSE_POINT, nullptr); // a link goes itself, not what it leads to
			if (file != INVALID_HANDLE_VALUE)
				files.emplace_back(file, &CloseHandle);
			else if (const DWORD error = GetLastError(); error != ERROR_FILE_NOT_FOUND)
				return result_of(error);
		}
		for (auto& file : files) {
			if (!mark_deleted(file.get()))
				return result_of(GetLastError());
			file.reset();
		}
		RemoveDirectoryW(folder.c_str()); // refused while anything else is in it
		return store_result::done;
	}

	std::vector<s_model> list_models(const fs::path& models) {
		std::vector<s_model> result;
		for (const auto& character : folders_in(models)) {
			if (!is_ours(character))
				continue;
			for (const auto& folder : folders_in(character)) {
				auto manifest = is_ours(folder) ? read_manifest(folder) : std::nullopt;
				if (!manifest)
					continue;
				s_model model{ folder, std::move(*manifest) };
				for (const auto& file : model.m_manifest.m_files) {
					std::error_code error;
					const uint64_t bytes = fs::file_size(folder / file.m_name, error);
					if (file.m_name != saved_preview_name)
						model.m_damaged |= error || bytes != file.m_bytes;
					model.m_bytes += error ? 0 : bytes;
				}
				result.push_back(std::move(model));
			}
		}
		const auto order = [](const s_model& model) { return std::tie(model.m_manifest.m_character, model.m_manifest.m_name, model.m_folder); };
		std::sort(result.begin(), result.end(), [&](const s_model& a, const s_model& b) { return order(a) < order(b); });
		return result;
	}

	store_result remove_model(const fs::path& models, const fs::path& folder, std::chrono::milliseconds patience, game_id id) {
		const auto character = folder.parent_path();
		if (!is_real_folder(models) || character.parent_path() != models || !is_ours(character) || !is_ours(folder) || !is_real_folder(character))
			return store_result::refused;
		std::optional<c_library_lock> writer;
		if (id == game_id::genshin && !writer.emplace(models))
			return store_result::in_use;
		const auto result = patiently(patience, [&] { return delete_listed(folder, id); });
		if (result == store_result::done && id == game_id::genshin)
			RemoveDirectoryW(character.c_str()); // only if that was its last model
		return result;
	}

	static std::string folder_name(std::string_view name) {
		std::string result;
		for (const char c : name.substr(0, 60)) {
			const char letter = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 'a' - 'A') : c;
			if ((letter >= 'a' && letter <= 'z') || (letter >= '0' && letter <= '9'))
				result += letter;
			else if (!result.empty() && result.back() != '_')
				result += '_';
		}
		while (!result.empty() && result.back() == '_')
			result.pop_back();
		return is_plain_name(result) ? result : "model" + (result.empty() ? "" : "_" + result);
	}

	bool wardrobe_destination(const fs::path& folder, const s_wardrobe_catalog& catalog) {
		const auto model = to_text(folder.filename());
		constexpr std::string_view prefix = "wardrobe_";
		if (model.size() == prefix.size() + 64 && _strnicmp(model.c_str(), prefix.data(), prefix.size()) == 0 &&
			model.find_first_not_of("0123456" "789abcdefABCDEF", prefix.size()) == model.npos)
			return true;
		const auto character = to_text(folder.parent_path().filename());
		for (const auto& entry : catalog.m_wardrobes)
			if (_stricmp(character.c_str(), entry.m_character_id.c_str()) == 0)
				for (const auto& preset : entry.m_presets)
					if (_stricmp(model.c_str(), preset.m_model.c_str()) == 0)
						return true;
		return false;
	}

	s_model_place find_place(const fs::path& models, std::string_view character_id, std::string_view name, game_id id) {
		if (!is_id(character_id))
			return {};
		const auto character = models / character_id;
		const auto catalog = id == game_id::genshin ? model_wardrobes(models) : std::nullopt;
		if (id == game_id::genshin && !catalog)
			return {};
		const auto reserved = [&](const fs::path& folder) { return catalog && wardrobe_destination(folder, *catalog); };
		for (const auto& folder : folders_in(character)) {
			const auto manifest = is_ours(folder) ? read_manifest(folder) : std::nullopt;
			if (manifest && manifest->m_game_id == id && manifest->m_name == name && !reserved(folder))
				return { folder, true };
		}

		const auto wanted = folder_name(name);
		auto folder = character / wanted;
		std::error_code ignored;
		for (int number = 2; fs::exists(fs::symlink_status(folder, ignored)) || reserved(folder); ++number)
			folder = character / (wanted + "_" + std::to_string(number));
		return { folder, false };
	}

	fs::path make_work_folder(const fs::path& models) {
		for (int i = 0; i < 10; ++i) {
			const auto work = models / (std::wstring(work_prefix) + from_utf8(random_name()));
			if (CreateDirectoryW(work.c_str(), nullptr))
				return work;
			if (GetLastError() != ERROR_ALREADY_EXISTS)
				break;
		}
		return {};
	}

	void drop_work_folder(const fs::path& work) {
		if (!work.filename().native().starts_with(work_prefix) || !is_real_folder(work))
			return;
		std::error_code error;
		std::vector<fs::path> files;
		for (fs::directory_iterator entry(work, error), end; !error && entry != end; entry.increment(error))
			files.push_back(entry->path());
		for (const auto& file : files)
			DeleteFileW(file.c_str()); // refuses folders
		RemoveDirectoryW(work.c_str());
	}

	void drop_sp_work_folder(const fs::path& work) {
		if (!sp_store::work_name(work))
			return;
		try {
			sp_store::erase(work, true);
		} catch (store_result) {
			// Unverified or busy: keep everything.
		}
	}

	static store_result move_folder(const fs::path& from, const fs::path& to, game_id id) {
		if (!is_real_folder(from) || !belongs_to(from, id))
			return store_result::refused;
		if (MoveFileExW(from.c_str(), to.c_str(), 0))
			return store_result::done;
		// windows also calls it "access denied" when a file in the folder is open
		const DWORD error = GetLastError();
		return error == ERROR_ACCESS_DENIED ? store_result::in_use : result_of(error);
	}

	store_result place_model(const fs::path& models, const fs::path& work, const fs::path& place, std::chrono::milliseconds patience, game_id id, bool replace) {
		const auto character = place.parent_path();
		if (!is_real_folder(models) || character.parent_path() != models || !is_ours(character) || !is_ours(place) ||
			work.parent_path() != models || !work.filename().native().starts_with(work_prefix) || !is_real_folder(work))
			return store_result::refused;
		if (id == game_id::silver_palace)
			return patiently(patience, [&] { return sp_store::place(work, place, replace); });
		if (!belongs_to(work, id))
			return store_result::refused;
		std::optional<c_library_lock> writer;
		if (id == game_id::genshin) {
			if (!writer.emplace(models))
				return store_result::in_use;
			// the catalog can change between the name lookup and the end of conversion
			const auto catalog = model_wardrobes(models);
			if (!catalog || wardrobe_destination(place, *catalog))
				return store_result::refused;
		}
		CreateDirectoryW(character.c_str(), nullptr);
		if (!is_real_folder(character))
			return store_result::no_access;

		if (!replace || !is_real_folder(place))
			return patiently(patience, [&] { return move_folder(work, place, id); });

		const auto old = models / (std::wstring(old_prefix) + from_utf8(random_name()) + L"-" + place.filename().native());
		if (const auto result = patiently(patience, [&] { return move_folder(place, old, id); }); result != store_result::done)
			return result;
		if (const auto result = patiently(patience, [&] { return move_folder(work, place, id); }); result != store_result::done) {
			patiently(patience, [&] { return move_folder(old, place, id); });
			return result;
		}
		delete_listed(old, id); // what is left of it goes at the next start
		return store_result::done;
	}

	// of a conversion that was ended while it wrote: the manifest is the last file, so it has none
	static bool is_leftover(const fs::path& folder, fs::file_time_type::duration age) {
		const fs::file_time_type::duration quiet = std::chrono::hours(24);
		if (age < quiet || folder.filename().native().size() != work_prefix.size() + random_length || GetFileAttributesW((folder / manifest_name).c_str()) != INVALID_FILE_ATTRIBUTES)
			return false;
		std::error_code error;
		for (fs::directory_iterator entry(folder, error), end; !error && entry != end; entry.increment(error)) {
			const auto name = to_text(entry->path().filename());
			const bool ours = name == card_name || name == saved_preview_name || name.ends_with(".blk");
			if (!ours || entry->symlink_status(error).type() != fs::file_type::regular || error || fs::file_time_type::clock::now() - entry->last_write_time(error) < quiet)
				return false;
		}
		return !error;
	}

	void tidy_models(const fs::path& models, game_id id) {
		if (!is_real_folder(models))
			return;
		const c_library_lock writer(models);
		if (!writer)
			return;
		for (const auto& folder : folders_in(models)) {
			const auto name = folder.filename().native();
			if (name.starts_with(old_prefix) && name.size() > old_prefix.size() + random_length + 1) {
				if (id == game_id::silver_palace) {
					try {
						sp_store::recover(folder);
					} catch (store_result) {
						// Keep both when either cannot be verified.
					}
					continue;
				}
				const auto manifest = read_manifest(folder);
				if (!manifest || manifest->m_game_id != id)
					continue;
				const auto character = models / manifest->m_character_id;
				const auto place = character / name.substr(old_prefix.size() + random_length + 1);
				if (!is_ours(character) || !is_ours(place))
					continue;
				CreateDirectoryW(character.c_str(), nullptr);
				if (!is_real_folder(character))
					continue;
				if (!is_real_folder(place))
					move_folder(folder, place, id);
				else if (belongs_to(place, id))
					delete_listed(folder, id);
			} else if (name.starts_with(work_prefix)) {
				std::error_code error;
				const auto changed = fs::last_write_time(folder, error);
				if (error)
					continue;
				const auto age = fs::file_time_type::clock::now() - changed;
				if (id == game_id::silver_palace) {
					if (age > std::chrono::hours(24))
						drop_sp_work_folder(folder);
				} else if (age > std::chrono::hours(24) && belongs_to(folder, id))
					drop_work_folder(folder); // a younger one can belong to a second window
				else if (is_leftover(folder, age))
					drop_work_folder(folder);
			}
		}
	}

	// nothing but what the manifest names
	static bool is_whole(const s_model& model) {
		if (model.m_damaged)
			return false;
		std::error_code error;
		for (fs::directory_iterator entry(model.m_folder, error), end; !error && entry != end; entry.increment(error)) {
			const auto name = to_text(entry->path().filename());
			const auto& files = model.m_manifest.m_files;
			if (entry->symlink_status(error).type() != fs::file_type::regular || error ||
				(name != manifest_name && std::ranges::find(files, name, &s_manifest_file::m_name) == files.end()))
				return false;
		}
		return !error;
	}

	size_t move_models(const fs::path& old, const fs::path& models, game_id id) {
		if (!is_real_folder(old) || !is_real_folder(models))
			return 0;
		size_t left = 0;
		{
			const c_library_lock reader(old), writer(models);
			for (const auto& model : list_models(old)) {
				if (model.m_manifest.m_game_id != id)
					continue;
				++left;
				const auto character = models / model.m_folder.parent_path().filename(), place = character / model.m_folder.filename();
				if (!reader || !writer || !is_whole(model))
					continue;
				CreateDirectoryW(character.c_str(), nullptr);
				if (is_real_folder(character) && move_folder(model.m_folder, place, id) == store_result::done) // refused if the place is taken
					--left;
				else
					RemoveDirectoryW(character.c_str()); // only if it is empty
				RemoveDirectoryW(model.m_folder.parent_path().c_str());
			}
		}
		RemoveDirectoryW(old.c_str());
		return left;
	}
}
