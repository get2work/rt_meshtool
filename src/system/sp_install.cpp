// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/sp_install.h"

#include <Windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string_view>
#include <utility>

#include "core/game/hash.h"
#include "core/manifest.h"
#include "core/mod/ini.h"
#include "core/sp/catalog.h"
#include "system/files.h"
#include "system/scripts_folder.h"
#include "system/sp_target.h"
#include "system/wardrobe_store.h"

#pragma comment(lib, "bcrypt.lib")

namespace rt_meshtool::sp {
	namespace fs = std::filesystem;
	namespace {
		using handle = std::unique_ptr<void, decltype(&CloseHandle)>;
		constexpr auto title = game_id::silver_palace;
		constexpr auto unsafe = "Choose separate local game and scripts folders without redirects.";
		constexpr auto occupied = "An unrelated or unreadable file is in the way. Nothing was replaced.";
		constexpr auto damaged = "The model files or package list do not match. Convert again or add the finished mod again.";
		constexpr auto receipt_error = "The install record is unreadable or belongs to another installation.";
		constexpr auto busy = "Close Silver Palace before changing models.";
		constexpr auto io_error = "A file is missing, in use or cannot be read.";
		constexpr auto write_error = "Windows could not place the model files. Check access and free space.";
		constexpr DWORD read_delete = FILE_SHARE_READ | FILE_SHARE_DELETE;
		constexpr DWORD local_flags = FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL | FILE_FLAG_BACKUP_SEMANTICS;
		constexpr uint64_t max_bytes = uint64_t{ 4 } << 30;

		struct s_failure { std::string m_message; };

		void require(bool ok, const char* message) {
			if (!ok)
				throw s_failure{ message };
		}

		void check_stop(std::stop_token cancel) {
			require(!cancel.stop_requested(), "Cancelled.");
		}

		std::string digest(std::string_view text) {
			return sha256({ reinterpret_cast<const uint8_t*>(text.data()), text.size() });
		}

		// Never read a whole container into memory to establish ownership.
		std::string file_hash(HANDLE file, uint64_t size, std::stop_token cancel, HANDLE copy = nullptr) {
			BCRYPT_HASH_HANDLE hash = nullptr;
			require(size <= max_bytes && BCRYPT_SUCCESS(BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash, nullptr, 0, nullptr, 0, 0)), io_error);
			const std::unique_ptr<void, decltype(&BCryptDestroyHash)> held(hash, &BCryptDestroyHash);
			std::vector<uint8_t> buffer(1024 * 1024);
			require(SetFilePointerEx(file, {}, nullptr, FILE_BEGIN) != FALSE, io_error);
			while (size) {
				check_stop(cancel);
				const auto wanted = static_cast<DWORD>(std::min<uint64_t>(size, buffer.size()));
				DWORD read = 0, written = 0;
				require(ReadFile(file, buffer.data(), wanted, &read, nullptr) && read == wanted &&
					BCRYPT_SUCCESS(BCryptHashData(hash, buffer.data(), read, 0)), io_error);
				if (copy)
					require(WriteFile(copy, buffer.data(), read, &written, nullptr) && written == read, write_error);
				size -= read;
			}
			uint8_t bytes[32];
			require(BCRYPT_SUCCESS(BCryptFinishHash(hash, bytes, sizeof(bytes), 0)), io_error);
			constexpr std::string_view digits = "012345" "6789abcdef";
			std::string result;
			for (const auto byte : bytes) {
				result += digits[byte >> 4];
				result += digits[byte & 15];
			}
			return result;
		}

		std::wstring actual_path(HANDLE file) {
			std::wstring name(32768, L'\0');
			const DWORD length = GetFinalPathNameByHandleW(file, name.data(), static_cast<DWORD>(name.size()), VOLUME_NAME_NT);
			require(length && length < name.size(), unsafe);
			name.resize(length);
			return name;
		}

		bool same(const fs::path& left, const fs::path& right) {
			return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
		}

		bool below(const fs::path& path, const fs::path& root) {
			auto it = path.begin();
			for (const auto& part : root) {
				if (it == path.end() || !same(part, *it))
					return false;
				++it;
			}
			return true;
		}

		bool plain_stream(HANDLE file) {
			alignas(FILE_STREAM_INFO) uint8_t buffer[1024];
			if (!GetFileInformationByHandleEx(file, FileStreamInfo, buffer, sizeof(buffer))) {
				DWORD flags = 0;
				return GetVolumeInformationByHandleW(file, nullptr, 0, nullptr, nullptr, &flags, nullptr, 0) && !(flags & FILE_NAMED_STREAMS);
			}
			const auto& stream = *reinterpret_cast<const FILE_STREAM_INFO*>(buffer);
			constexpr std::wstring_view unnamed = L"::$DATA";
			return !stream.NextEntryOffset && stream.StreamNameLength == unnamed.size() * sizeof(wchar_t) &&
				std::wstring_view(stream.StreamName, unnamed.size()) == unnamed;
		}

		struct s_info {
			std::string m_id;
			uint64_t m_size = 0;
			DWORD m_links = 0;
		};

		s_info inspect(HANDLE file, bool directory = false) {
			BY_HANDLE_FILE_INFORMATION info{};
			constexpr DWORD forbidden = FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_OFFLINE |
				FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
			require(GetFileType(file) == FILE_TYPE_DISK && GetFileInformationByHandle(file, &info) && !(info.dwFileAttributes & forbidden) &&
				bool(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == directory && (directory || plain_stream(file)), occupied);
			const auto number = [](DWORD high, DWORD low) { return (uint64_t{ high } << 32) | low; };
			const auto index = number(info.nFileIndexHigh, info.nFileIndexLow);
			require(index || directory, io_error);
			const auto id = std::to_string(info.dwVolumeSerialNumber) + ":" + std::to_string(index) + ":" +
				std::to_string(number(info.ftCreationTime.dwHighDateTime, info.ftCreationTime.dwLowDateTime));
			return { id, number(info.nFileSizeHigh, info.nFileSizeLow), info.nNumberOfLinks };
		}

		handle open_file(const fs::path& path, DWORD extra = 0, DWORD share = FILE_SHARE_READ, bool directory = false) {
			const auto file = CreateFileW(path.c_str(), (directory ? FILE_READ_ATTRIBUTES | FILE_LIST_DIRECTORY : GENERIC_READ) | extra, share,
				nullptr, OPEN_EXISTING, local_flags, nullptr);
			if (file == INVALID_HANDLE_VALUE) {
				require(GetLastError() == ERROR_FILE_NOT_FOUND, io_error);
				return { nullptr, &CloseHandle };
			}
			handle held(file, &CloseHandle);
			inspect(file, directory);
			require(same(fs::path(actual_path(file)).filename(), path.filename()), occupied);
			return held;
		}

		handle directory_at(const fs::path& path) {
			return open_file(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, true);
		}

		// Hold each ancestor without delete sharing before opening the next one.
		fs::path pin_tree(const fs::path& path, std::vector<handle>& pins) {
			require(path.is_absolute() && path.has_filename() && path.root_name().native().size() == 2 &&
				path.native().find(L'\0') == std::wstring::npos, unsafe);
			wchar_t device[1024];
			require(QueryDosDeviceW(path.root_name().c_str(), device, static_cast<DWORD>(std::size(device))) != 0, unsafe);
			constexpr std::wstring_view prefix = LR"(\Device\)";
			const std::wstring_view volume(device);
			require(volume.starts_with(prefix) && volume.find(L'\\', prefix.size()) == volume.npos && check_directory(path) == folder_state::good, unsafe);
			auto parent = path.root_path();
			bool content = false;
			for (const auto& part : path.relative_path()) {
				if (part.empty())
					continue;
				require(!same(part, L"BaseResource") && !(content && same(part, L"Paks")), unsafe);
				content = same(part, L"Content");
				parent /= part;
				pins.push_back(directory_at(parent));
				require(bool(pins.back()), unsafe);
			}
			return actual_path(pins.back().get());
		}

		bool can_link(const fs::path& source, const fs::path& target) {
			wchar_t from[MAX_PATH], to[MAX_PATH], format[32];
			require(GetVolumeNameForVolumeMountPointW(source.root_path().c_str(), from, MAX_PATH) &&
				GetVolumeNameForVolumeMountPointW(target.root_path().c_str(), to, MAX_PATH) &&
				GetVolumeInformationW(target.root_path().c_str(), nullptr, 0, nullptr, nullptr, nullptr, format, static_cast<DWORD>(std::size(format))), unsafe);
			return _wcsicmp(from, to) == 0 && _wcsicmp(format, L"NTFS") == 0;
		}

		struct s_piece {
			s_manifest_file m_file;
			fs::path m_source, m_target;
			std::string m_source_id, m_target_id;
			bool m_link = false;
		};

		struct s_entry {
			s_install_row m_row;
			std::array<s_piece, 3> m_pieces; // placement order: .ucas, .utoc, .pak
			std::vector<std::string> m_packages;
			std::set<std::string> m_indexed;
			std::map<std::string, std::string> m_extras;
			bool m_checked = false;
			fs::path m_receipt;
			std::string m_description, m_receipt_id, m_receipt_hash;
			bool m_valid = true, m_unknown_record = false;
			handle m_parent{ nullptr, &CloseHandle }, m_folder{ nullptr, &CloseHandle }, m_manifest{ nullptr, &CloseHandle };
			s_manifest m_data;
		};

		struct s_roots {
			fs::path m_models, m_game, m_paks, m_records;
			std::vector<handle> m_parents;
			handle m_saved{ nullptr, &CloseHandle }, m_target{ nullptr, &CloseHandle }, m_ledger{ nullptr, &CloseHandle };
			bool m_ntfs = false;

			s_roots(const fs::path& scripts, const s_game& game) : m_models(models_folder(scripts, title)), m_game(game.m_folder),
				m_paks(target_folder(m_game)), m_records(scripts / "rt_sp" / "installed") {
				require(game.m_id == title, unsafe);
				const auto library = pin_tree(scripts, m_parents), root = pin_tree(m_game, m_parents);
				require(!below(root, library) && !below(library, root), unsafe);
				const auto actual = read_game(m_game);
				require(actual && actual->m_id == title && actual->m_folder == m_game, "Choose the Silver Palace installation folder.");
				pin_tree(m_models, m_parents);
				require(is_sp_output(m_models, m_game), unsafe);
				m_ntfs = can_link(m_models, m_game);
			}

			void open() {
				m_saved = directory_at(m_paks.parent_path());
				if (m_saved)
					m_target = directory_at(m_paks);
				m_ledger = directory_at(m_records);
			}
		};

		std::string small_file(HANDLE file, size_t limit) {
			const auto info = inspect(file);
			require(info.m_links == 1 && info.m_size <= limit, io_error);
			std::string text(static_cast<size_t>(info.m_size), '\0');
			DWORD read = 0;
			require(ReadFile(file, text.data(), static_cast<DWORD>(text.size()), &read, nullptr) && read == text.size(), io_error);
			return text;
		}

		bool describe(s_entry& entry, const s_roots& roots) {
			const auto& manifest = entry.m_data;
			if (manifest.m_parts.size() != 1)
				return false;
			const fs::path toc(manifest.m_parts.front().m_file);
			if (!same(toc.extension(), L".utoc"))
				return false;
			constexpr std::wstring_view extensions[]{ L".ucas", L".utoc", L".pak" };
			for (const auto& file : manifest.m_files) {
				if (file.m_name == saved_preview_name || file.m_name == card_name)
					continue;
				const fs::path name(file.m_name);
				if (!same(name.stem(), toc.stem()) || !file.m_bytes || file.m_bytes > max_bytes)
					return false;
				size_t i = 0;
				while (i < std::size(extensions) && !same(name.extension(), extensions[i]))
					++i;
				if (i == std::size(extensions) || !entry.m_pieces[i].m_source.empty())
					return false;
				entry.m_pieces[i] = { file, entry.m_row.m_folder / name, roots.m_paks / name };
			}
			entry.m_row.m_target = entry.m_pieces.back().m_target;
			return std::ranges::all_of(entry.m_pieces, [](const auto& piece) { return !piece.m_source.empty(); });
		}

		// No paths from a receipt are used to open files. Bind even a byte-identical copy
		// to its original installation, directory, manifest and file identities.
		std::string header(const s_roots& roots, const s_entry& entry, const std::string& id, bool link) {
			std::string text = link ? "rt_sp link 1\n" : "rt_sp copy 1\n";
			text += digest(id + "\n" + inspect(roots.m_target.get(), true).m_id + "\n" + to_utf8(actual_path(roots.m_target.get())) +
				"\n" + entry.m_description + "\n" + to_text(entry.m_receipt.filename())) + "\n";
			for (const auto& part : entry.m_pieces)
				text += part.m_file.m_name + " " + std::to_string(part.m_file.m_bytes) + " " + part.m_file.m_sha256 + "\n";
			return text;
		}

		std::string receipt(const s_roots& roots, const s_entry& entry, const std::string& id, bool link) {
			auto text = header(roots, entry, id, link);
			for (const auto& part : entry.m_pieces)
				text += digest(part.m_target_id) + "\n";
			return text + digest(text) + "\n";
		}

		bool recorded_copy(const s_roots& roots, s_entry& entry) {
			if (!roots.m_ledger)
				return false;
			const auto file = open_file(entry.m_receipt);
			if (!file)
				return false;
			require(bool(roots.m_target), receipt_error);
			const auto id = inspect(file.get()).m_id;
			const auto text = small_file(file.get(), 4096);
			const bool link = text.starts_with("rt_sp link ");
			const auto start = header(roots, entry, id, link);
			require(text.starts_with(start) && text.size() == start.size() + 4 * 65 &&
				text.ends_with(digest(text.substr(0, text.size() - 65)) + "\n"), receipt_error);
			size_t at = start.size();
			for (const auto& part : entry.m_pieces) {
				if (!part.m_target_id.empty())
					require(text.compare(at, 65, digest(part.m_target_id) + "\n") == 0 && link == part.m_link, receipt_error);
				at += 65;
			}
			entry.m_receipt_id = id;
			entry.m_receipt_hash = digest(text);
			return !link;
		}

		std::set<std::string> indexed_packages(const fs::path& toc, std::stop_token cancel, const s_entry* entry = nullptr) {
			constexpr std::string_view prefix = "silverpalace/content/";
			std::set<std::string> indexed;
			const auto files = list_install_files(toc, cancel);
			check_stop(cancel);
			bool found_part = false;
			const auto part = entry ? lower_case(entry->m_data.m_parts.front().m_asset_path) : std::string{};
			for (const auto& file : files) {
				check_stop(cancel);
				const auto name = lower_case(file);
				found_part |= (!entry || name == part) && name.ends_with(".uasset");
				const auto dot = name.rfind('.');
				require(name.starts_with(prefix) && dot != name.npos && dot > name.rfind('/') + 1, damaged);
				indexed.insert("/game/" + name.substr(prefix.size(), dot - prefix.size()));
			}
			require(found_part && !indexed.empty(), damaged);
			return indexed;
		}

		void check_contents(s_entry& entry, std::stop_token cancel) {
			entry.m_indexed = indexed_packages(entry.m_pieces[1].m_source, cancel, &entry);
			if (!entry.m_data.m_packages.empty()) {
				auto replaced = entry.m_indexed;
				if (!entry.m_data.m_finished)
					std::erase_if(replaced, [](const auto& name) { return name.starts_with("/game/modelchanger/"); });
				require(replaced == std::set<std::string>(entry.m_packages.begin(), entry.m_packages.end()), damaged);
			}
		}

		void check_extras(s_entry& entry, std::stop_token cancel) {
			for (const auto& file : entry.m_data.m_files) {
				if (file.m_name != saved_preview_name && file.m_name != card_name)
					continue;
				const auto pin = open_file(entry.m_row.m_folder / file.m_name);
				if (!pin && file.m_name == saved_preview_name)
					continue;
				require(bool(pin), damaged);
				const auto info = inspect(pin.get());
				require(info.m_links == 1 && info.m_size == file.m_bytes && file_hash(pin.get(), info.m_size, cancel) == file.m_sha256, damaged);
				entry.m_extras.emplace(file.m_name, info.m_id);
			}
		}

		void classify(const s_roots& roots, s_entry& entry, std::stop_token cancel) {
			auto& row = entry.m_row;
			entry.m_packages = replaced_packages(entry.m_data);
			row.m_fit = check_fit(roots.m_game, entry.m_data, cancel);
			check_stop(cancel);
			if (!describe(entry, roots)) {
				row.m_presence = presence::foreign;
				entry.m_valid = false;
				return;
			}
			size_t links = 0, present = 0;
			// Keep all three hashed sources pinned through the companion and index checks.
			std::vector<handle> sources;
			std::array<handle, 3> targets{ handle(nullptr, &CloseHandle), handle(nullptr, &CloseHandle), handle(nullptr, &CloseHandle) };
			for (size_t i = 0; i < targets.size(); ++i) {
				auto& part = entry.m_pieces[i];
				if (roots.m_target)
					targets[i] = open_file(part.m_target);
				if (targets[i]) {
					part.m_target_id = inspect(targets[i].get()).m_id;
					++present;
				}
				const auto& source = sources.emplace_back(open_file(part.m_source));
				if (!source) {
					entry.m_valid = false;
					continue;
				}
				const auto info = inspect(source.get());
				part.m_source_id = info.m_id;
				part.m_link = roots.m_ntfs && info.m_links >= 2 && part.m_source_id == part.m_target_id;
				links += part.m_link;
				require(info.m_links == 1 || part.m_link, occupied);
				if (info.m_links != (part.m_link ? 2u : 1u) || info.m_size != part.m_file.m_bytes ||
					file_hash(source.get(), info.m_size, cancel) != part.m_file.m_sha256)
					entry.m_valid = false;
			}
			bool copy = false;
			try {
				copy = recorded_copy(roots, entry);
			} catch (const s_failure&) {
				entry.m_unknown_record = true;
			}
			if (!present && entry.m_unknown_record)
				throw s_failure{ receipt_error };
			if (present != links) {
				require(copy && !links, occupied);
				for (size_t i = 0; i < targets.size(); ++i) {
					if (!targets[i])
						continue;
					const auto info = inspect(targets[i].get());
					const auto& file = entry.m_pieces[i].m_file;
					require(info.m_links == 1 && info.m_size == file.m_bytes && file_hash(targets[i].get(), info.m_size, cancel) == file.m_sha256, occupied);
				}
			}
			// A receipt left after external removal must be retired before reconversion.
			if (!present && entry.m_receipt_id.empty())
				row.m_presence = presence::absent;
			else if (present != 3)
				row.m_presence = presence::partial;
			else
				row.m_presence = links ? presence::linked : presence::copied;
			if (entry.m_valid) {
				try {
					check_extras(entry, cancel);
					if (row.m_presence == presence::absent) {
						check_contents(entry, cancel);
						entry.m_checked = true;
						for (const auto& item : fs::directory_iterator(row.m_folder)) {
							const auto file = to_text(item.path().filename());
							if (file != manifest_name && std::ranges::find(entry.m_data.m_files, file, &s_manifest_file::m_name) == entry.m_data.m_files.end())
								entry.m_checked = false;
						}
					}
				} catch (const c_data_error&) {
					entry.m_valid = false;
				} catch (const s_failure&) {
					entry.m_valid = false;
				}
			}
		}

		bool conflicts(const s_entry& candidate, const s_entry& existing) {
			return &candidate != &existing && existing.m_row.m_presence != presence::absent &&
				(existing.m_packages.empty() || std::ranges::any_of(candidate.m_packages, [&](const auto& name) {
					return std::ranges::find(existing.m_packages, name) != existing.m_packages.end();
				}));
		}

		struct s_path_less {
			bool operator()(const fs::path& left, const fs::path& right) const {
				return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_LESS_THAN;
			}
		};

		using paths = std::set<fs::path, s_path_less>;

		struct s_inventory {
			paths m_names;
			std::vector<handle> m_pins;
			std::set<std::string> m_packages;
			bool m_unknown = false, m_orphan = false;

			const char* warning() const {
				if (m_orphan)
					return m_unknown || !m_packages.empty() ? "Unmatched install records and unmanaged packs remain. Check rt_sp/installed and the game folder." :
						"Unmatched install records remain. Check rt_sp/installed and the game folder manually.";
				if (m_unknown)
					return "An unmanaged pack is incomplete or cannot be checked.";
				if (!m_packages.empty())
					return "Unmanaged packs in the game folder are not changed by this library.";
				return nullptr;
			}
		};

		bool pack_file(const fs::path& path) {
			const auto ext = path.extension();
			return same(ext, L".pak") || same(ext, L".utoc") || same(ext, L".ucas");
		}

		s_inventory inventory(const s_roots& roots, const std::vector<s_entry>& entries, std::stop_token cancel) {
			s_inventory result;
			paths managed, records;
			for (const auto& entry : entries) {
				if (entry.m_row.m_presence == presence::foreign)
					continue;
				if (!entry.m_receipt_id.empty())
					records.insert(entry.m_receipt);
				for (const auto& part : entry.m_pieces)
					if (!part.m_target_id.empty())
						managed.insert(part.m_target);
			}
			if (roots.m_ledger) {
				for (const auto& item : fs::directory_iterator(roots.m_records)) {
					check_stop(cancel);
					if (!records.contains(item.path()))
						result.m_orphan = true;
				}
			}
			if (!roots.m_target)
				return result;

			// Never descend into game subfolders. A shared stem is not proof of ownership.
			std::map<fs::path, std::vector<fs::path>, s_path_less> sets;
			for (const auto& item : fs::directory_iterator(roots.m_paks)) {
				check_stop(cancel);
				const auto& path = item.path();
				if (!pack_file(path))
					continue;
				if (!result.m_names.insert(path).second)
					result.m_unknown = true;
				if (!managed.contains(path))
					sets[path.stem()].push_back(path);
			}
			for (const auto& pair : sets) {
				check_stop(cancel);
				try {
					require(pair.second.size() == 3, damaged);
					fs::path toc;
					for (const auto& path : pair.second) {
						const auto file = result.m_pins.emplace_back(open_file(path)).get();
						require(file != nullptr, damaged);
						const auto info = inspect(file);
						require(info.m_links == 1 && info.m_size, damaged);
						if (same(path.extension(), L".utoc"))
							toc = path;
					}
					require(!toc.empty(), damaged);
					auto packages = indexed_packages(toc, cancel);
					result.m_packages.merge(packages);
				} catch (const c_data_error&) {
					result.m_unknown = true;
				} catch (const s_failure&) {
					result.m_unknown = true;
				}
				check_stop(cancel);
			}
			return result;
		}

		void options(std::vector<s_entry>& entries, const s_inventory& other_files) {
			for (auto& entry : entries) {
				auto& row = entry.m_row;
				const bool absent = row.m_presence == presence::absent;
				row.m_can_install = row.m_switch = false;
				row.m_can_replace = absent && entry.m_valid && entry.m_checked && !entry.m_unknown_record && !other_files.m_orphan;
				row.m_can_remove = !absent && row.m_presence != presence::foreign &&
					std::ranges::any_of(entry.m_pieces, [](const auto& part) { return !part.m_target_id.empty(); });
				row.m_reason.clear();
				if (row.m_presence == presence::foreign)
					row.m_reason = occupied;
				else if (entry.m_unknown_record)
					row.m_reason = receipt_error;
				else if (row.m_presence == presence::partial)
					row.m_reason = row.m_can_remove ? "Some model files are missing from the game folder." : "Only the install record remains.";
				else if (!entry.m_valid)
					row.m_reason = damaged;
				else if (row.m_fit == fit::unchecked)
					row.m_reason = "Not checked";
				else if (row.m_fit == fit::changed)
					row.m_reason = "Convert again";
				else if (row.m_fit == fit::unavailable)
					row.m_reason = "Cannot check the game files.";
				else if (absent && (other_files.m_orphan || other_files.m_unknown))
					row.m_reason = other_files.warning();
				else if (absent && std::ranges::any_of(entries, [](const auto& other) {
					const auto state = other.m_row.m_presence;
					return state == presence::partial || ((state == presence::linked || state == presence::copied) && !other.m_valid);
				}))
					row.m_reason = "Some model files in the game folder are incomplete or damaged.";
				else if (absent && !other_files.m_packages.empty() && (entry.m_indexed.empty() ||
					std::ranges::any_of(entry.m_indexed, [&](const auto& name) { return other_files.m_packages.contains(name); })))
					row.m_reason = "An unmanaged pack replaces the same package.";
				else if (std::ranges::any_of(entries, [&](const auto& other) {
					return &entry != &other && same(other.m_row.m_target, row.m_target);
				}))
					row.m_reason = "Another model uses the same file names.";
				else {
					if (row.m_fit == fit::finished)
						row.m_reason = "We cannot tell which game version this finished mod was made for.";
					if (!absent)
						continue;
					row.m_can_install = true;
					for (const auto& other : entries) {
						if (!conflicts(entry, other))
							continue;
						row.m_can_install = false;
						if (other.m_row.m_presence == presence::foreign || other.m_packages.empty() || !other.m_valid || other.m_unknown_record) {
							row.m_switch = false;
							row.m_reason = "Another model may replace the same packages. Check its files first.";
							break;
						}
						row.m_switch = true;
					}
				}
			}
		}

		bool model_directory(const fs::path& path) {
			if (path.filename().native().starts_with(L"_"))
				return false;
			const DWORD flags = GetFileAttributesW(path.c_str());
			require(flags != INVALID_FILE_ATTRIBUTES && !(flags & FILE_ATTRIBUTE_REPARSE_POINT), unsafe);
			if (!(flags & FILE_ATTRIBUTE_DIRECTORY))
				return false;
			require(check_directory(path) == folder_state::good, unsafe);
			return true;
		}

		std::vector<s_entry> scan(const s_roots& roots, const fs::path& erase, std::stop_token cancel) {
			std::vector<s_entry> entries;
			for (const auto& character : fs::directory_iterator(roots.m_models)) {
				check_stop(cancel);
				if (!model_directory(character.path()))
					continue;
				const auto parent = directory_at(character.path());
				require(bool(parent), unsafe);
				for (const auto& item : fs::directory_iterator(character.path())) {
					check_stop(cancel);
					if (!model_directory(item.path()))
						continue;
					s_entry entry;
					entry.m_parent = directory_at(character.path());
					require(bool(entry.m_parent), unsafe);
					entry.m_folder = open_file(item.path(), item.path() == erase ? DELETE : 0, FILE_SHARE_READ | FILE_SHARE_WRITE, true);
					require(bool(entry.m_folder), unsafe);
					entry.m_manifest = open_file(item.path() / manifest_name, item.path() == erase ? DELETE : 0);
					if (!entry.m_manifest)
						continue;
					const auto text = small_file(entry.m_manifest.get(), 16 * 1024 * 1024);
					auto data = parse_manifest(text);
					require(data.has_value(), "A model description is damaged. Check the Silver Palace library.");
					if (data->m_game_id != title)
						continue;
					entry.m_data = std::move(*data);
					entry.m_row.m_folder = item.path();
					entry.m_description = digest(text);
					const auto key = lower_case(to_text(character.path().filename()) + "/" + to_text(item.path().filename()));
					entry.m_receipt = roots.m_records / (digest(key) + ".receipt");
					try {
						classify(roots, entry, cancel);
					} catch (const s_failure&) {
						entry.m_row.m_presence = presence::foreign;
					}
					check_stop(cancel);
					entries.push_back(std::move(entry));
				}
			}
			return entries;
		}

		// Neither retirement nor rollback may replace a name taken in the meantime.
		struct s_name {
			std::vector<uint8_t> m_bytes;

			explicit s_name(const fs::path& path) : m_bytes(sizeof(FILE_RENAME_INFO) + path.native().size() * sizeof(wchar_t)) {
				auto& info = *reinterpret_cast<FILE_RENAME_INFO*>(m_bytes.data());
				info.FileNameLength = static_cast<DWORD>(path.native().size() * sizeof(wchar_t));
				std::memcpy(info.FileName, path.c_str(), info.FileNameLength);
			}

			bool apply(HANDLE file) noexcept {
				return SetFileInformationByHandle(file, FileRenameInfo, m_bytes.data(), static_cast<DWORD>(m_bytes.size())) != FALSE;
			}
		};

		bool discard(HANDLE file) noexcept {
			FILE_DISPOSITION_INFO_EX now{ FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_POSIX_SEMANTICS | FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE };
			FILE_DISPOSITION_INFO later{ TRUE };
			return SetFileInformationByHandle(file, FileDispositionInfoEx, &now, sizeof(now)) ||
				SetFileInformationByHandle(file, FileDispositionInfo, &later, sizeof(later));
		}

		struct s_change {
			fs::path m_path, m_temporary;
			s_name m_original;
			handle m_file{ nullptr, &CloseHandle };
			bool m_new = false, m_retired = false;
			DWORD m_expected_links = 1;

			explicit s_change(const fs::path& path) : m_path(path),
				m_temporary(path.parent_path() / ("_rt_sp-" + random_name() + random_name() + ".tmp")), m_original(fs::path(path).make_preferred()) {}

			void create() {
				const auto file = CreateFileW(m_temporary.c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
				require(file != INVALID_HANDLE_VALUE, write_error);
				m_file.reset(file);
				m_new = true;
			}

			void retire() {
				require(s_name(m_temporary.make_preferred()).apply(m_file.get()), write_error);
				m_retired = true;
			}
		};

		struct s_transaction {
			const testing::s_install_hooks& m_hooks;
			std::stop_token m_cancel;
			bool& m_rollback_failed;
			std::vector<s_change> m_changes;
			std::vector<HANDLE> m_created;
			size_t m_count = 0;
			bool m_committed = false;
			HANDLE m_empty_folder = nullptr;

			void closed() const {
				check_stop(m_cancel);
				require(!(m_hooks.m_running ? m_hooks.m_running() : game_running(title)), busy);
				check_stop(m_cancel);
			}

			void changed(const fs::path& path) {
				if (m_hooks.m_after_file)
					m_hooks.m_after_file(path);
				require(++m_count != m_hooks.m_fail_after, "Interrupted file operation.");
				check_stop(m_cancel);
			}

			~s_transaction() {
				for (auto it = m_changes.rbegin(); it != m_changes.rend(); ++it) {
					if ((m_committed && it->m_retired) || (!m_committed && it->m_new)) {
						if (!discard(it->m_file.get()))
							m_rollback_failed = true;
					} else if (!m_committed && it->m_retired && !it->m_original.apply(it->m_file.get())) {
						m_rollback_failed = true;
					}
					it->m_file.reset();
				}
				FILE_DISPOSITION_INFO remove{ TRUE };
				if (m_committed && m_empty_folder) {
					// Windows leaves the pinned folder alone if it still contains unrelated files.
					SetFileInformationByHandle(m_empty_folder, FileDispositionInfo, &remove, sizeof(remove));
				} else if (!m_committed) {
					for (auto it = m_created.rbegin(); it != m_created.rend(); ++it)
						SetFileInformationByHandle(*it, FileDispositionInfo, &remove, sizeof(remove));
				}
			}
		};

		void prepare_removal(s_transaction& transaction, const s_entry& entry, bool erase) {
			require(entry.m_row.m_presence != presence::foreign, occupied);
			for (auto it = entry.m_pieces.rbegin(); it != entry.m_pieces.rend(); ++it) {
				if (it->m_target_id.empty())
					continue;
				auto& change = transaction.m_changes.emplace_back(it->m_target);
				change.m_file = open_file(it->m_target, DELETE, erase && it->m_link ? read_delete : FILE_SHARE_READ);
				require(bool(change.m_file), occupied);
				const auto target = inspect(change.m_file.get());
				require(target.m_id == it->m_target_id, occupied);
				if (it->m_link) {
					change.m_expected_links = 2;
					const auto source = open_file(it->m_source, 0, read_delete);
					require(source && inspect(source.get()).m_id == target.m_id && target.m_links >= 2, occupied);
				} else {
					require(!entry.m_receipt_id.empty() && target.m_links == 1 && target.m_size == it->m_file.m_bytes &&
						file_hash(change.m_file.get(), target.m_size, transaction.m_cancel) == it->m_file.m_sha256, occupied);
				}
			}
			if (!entry.m_receipt_id.empty()) {
				auto& change = transaction.m_changes.emplace_back(entry.m_receipt);
				change.m_file = open_file(entry.m_receipt, DELETE);
				require(change.m_file && inspect(change.m_file.get()).m_id == entry.m_receipt_id &&
					digest(small_file(change.m_file.get(), 4096)) == entry.m_receipt_hash, receipt_error);
			}
		}

		void ensure_directory(s_transaction& transaction, const fs::path& path, handle& pin) {
			if (!pin) {
				require(CreateDirectoryW(path.c_str(), nullptr) != FALSE, write_error);
				pin = open_file(path, DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE, true);
				require(bool(pin), unsafe);
				transaction.m_created.push_back(pin.get());
			}
		}

		void stage(s_transaction& transaction, s_roots& roots, s_entry& entry, bool link) {
			ensure_directory(transaction, roots.m_paks.parent_path(), roots.m_saved);
			ensure_directory(transaction, roots.m_paks, roots.m_target);
			ensure_directory(transaction, roots.m_records, roots.m_ledger);
			for (auto& part : entry.m_pieces) {
				check_stop(transaction.m_cancel);
				const auto source = open_file(part.m_source, 0, link ? read_delete : FILE_SHARE_READ);
				require(bool(source), damaged);
				const auto original = inspect(source.get());
				require(original.m_id == part.m_source_id && original.m_links == 1 && original.m_size == part.m_file.m_bytes, damaged);
				auto& change = transaction.m_changes.emplace_back(part.m_target);
				if (link) {
					require(CreateHardLinkW(change.m_temporary.c_str(), part.m_source.c_str(), nullptr) != FALSE, write_error);
					// Never unlink an unverified name even if another program races the new link.
					try {
						change.m_file = open_file(change.m_temporary, DELETE);
						require(change.m_file && inspect(change.m_file.get()).m_id == original.m_id, occupied);
						change.m_new = true;
					} catch (...) {
						transaction.m_rollback_failed = true;
						throw;
					}
					require(inspect(change.m_file.get()).m_links == 2, occupied);
				} else {
					change.create();
					require(file_hash(source.get(), original.m_size, transaction.m_cancel, change.m_file.get()) == part.m_file.m_sha256 &&
						FlushFileBuffers(change.m_file.get()), write_error);
				}
				const auto placed = inspect(change.m_file.get());
				require(placed.m_size == original.m_size && file_hash(change.m_file.get(), placed.m_size, transaction.m_cancel) == part.m_file.m_sha256, damaged);
			}
			transaction.m_changes.emplace_back(entry.m_receipt).create();
		}

		void prepare_library(s_transaction& transaction, s_entry& entry) {
			const auto& folder = entry.m_row.m_folder;
			for (const auto& file : entry.m_data.m_files) {
				const auto piece = std::ranges::find_if(entry.m_pieces, [&](const auto& part) { return part.m_file.m_name == file.m_name; });
				const auto extra = entry.m_extras.find(file.m_name);
				if (piece == entry.m_pieces.end() && extra == entry.m_extras.end()) {
					require(file.m_name == saved_preview_name, damaged);
					continue;
				}
				const auto& id = piece == entry.m_pieces.end() ? extra->second : piece->m_source_id;
				const bool linked = piece != entry.m_pieces.end() && piece->m_link;
				auto& change = transaction.m_changes.emplace_back(folder / file.m_name);
				// Only the two names of a hard link need simultaneous DELETE access.
				change.m_expected_links = linked ? 2u : 1u;
				change.m_file = open_file(change.m_path, DELETE, linked ? read_delete : FILE_SHARE_READ);
				require(bool(change.m_file), damaged);
				const auto info = inspect(change.m_file.get());
				require(info.m_id == id && info.m_links == change.m_expected_links && info.m_size == file.m_bytes &&
					file_hash(change.m_file.get(), info.m_size, transaction.m_cancel) == file.m_sha256, damaged);
			}
			auto& manifest = transaction.m_changes.emplace_back(folder / manifest_name);
			manifest.m_file = std::move(entry.m_manifest);
			require(SetFilePointerEx(manifest.m_file.get(), {}, nullptr, FILE_BEGIN) &&
				digest(small_file(manifest.m_file.get(), 16 * 1024 * 1024)) == entry.m_description, damaged);
			transaction.m_empty_folder = entry.m_folder.get();
		}

		void require_missing(const fs::path& path) {
			require(GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND, occupied);
		}

		void check_names(const fs::path& folder, const paths& expected) {
			size_t count = 0;
			for (const auto& item : fs::directory_iterator(folder)) {
				if (pack_file(item.path())) {
					require(expected.contains(item.path()), occupied);
					++count;
				}
			}
			require(count == expected.size(), occupied);
		}

		const char* change_files(install_action action, s_roots& roots, std::vector<s_entry>& entries, s_entry* selected, s_inventory& other_files,
			const testing::s_install_hooks& hooks, std::stop_token cancel, bool& cleanup_failed) {
			s_transaction transaction{ hooks, cancel, cleanup_failed };
			const bool erase = action == install_action::erase;
			const bool adding = action == install_action::install || action == install_action::switch_model;
			const bool link = roots.m_ntfs && !hooks.m_force_copy;
			std::vector<s_entry*> removing;
			if (adding) {
				const auto& row = selected->m_row;
				if ((row.m_presence == presence::linked || row.m_presence == presence::copied) && selected->m_valid && !selected->m_unknown_record &&
					(row.m_fit == fit::matches || row.m_fit == fit::finished))
					return "No changes needed.";
				if (row.m_switch && action != install_action::switch_model)
					throw s_failure{ "Another model replaces the same package. Choose Switch." };
				if (!row.m_can_install && !row.m_switch)
					throw s_failure{ row.m_reason.empty() ? std::string(damaged) : row.m_reason };
				for (auto& entry : entries) {
					if (conflicts(*selected, entry)) {
						removing.push_back(&entry);
						continue;
					}
					// Hold unchanged managed targets too, so a same-name swap cannot change the package set.
					if (entry.m_row.m_presence == presence::foreign)
						continue;
					for (const auto& part : entry.m_pieces) {
						if (part.m_target_id.empty())
							continue;
						const auto file = other_files.m_pins.emplace_back(open_file(part.m_target)).get();
						require(file && inspect(file).m_id == part.m_target_id, occupied);
					}
				}
			} else if (action == install_action::remove_all) {
				if (const auto warning = other_files.warning())
					require(std::ranges::none_of(entries, [](const auto& entry) { return entry.m_row.m_presence == presence::foreign; }), warning);
				for (auto& entry : entries)
					if (entry.m_row.m_presence != presence::absent)
						removing.push_back(&entry);
			} else {
				require(action == install_action::remove || erase, "Unknown model action.");
				if (erase) {
					require(selected->m_valid && !selected->m_unknown_record, damaged);
					for (const auto& entry : entries)
						if (&entry != selected && same(entry.m_row.m_target, selected->m_row.m_target))
							require(entry.m_row.m_presence == presence::absent && selected->m_row.m_presence == presence::absent, occupied);
				}
				removing.push_back(selected);
			}
			for (const auto* entry : removing)
				prepare_removal(transaction, *entry, erase);
			const auto game_end = transaction.m_changes.size();
			if (erase)
				prepare_library(transaction, *selected);
			const auto retiring = transaction.m_changes.size();
			const auto actual = read_game(roots.m_game);
			require(actual && actual->m_id == title && actual->m_folder == roots.m_game, unsafe);
			transaction.closed();
			if (adding) {
				stage(transaction, roots, *selected, link);
				const auto current = check_fit(roots.m_game, selected->m_data, cancel);
				check_stop(cancel);
				require(current == fit::matches || current == fit::finished, "Convert again");
				transaction.closed();
			}
			for (size_t i = 0; i < retiring; ++i) {
				auto& change = transaction.m_changes[i];
				if (erase && i == game_end)
					transaction.closed();
				change.retire();
				if (adding && change.m_path.parent_path() == roots.m_paks)
					other_files.m_names.erase(change.m_path);
				if (i >= game_end || change.m_path.parent_path() == roots.m_paks)
					transaction.changed(change.m_path);
			}
			if (adding) {
				auto& record = transaction.m_changes.back();
				require(record.m_original.apply(record.m_file.get()), receipt_error);
				for (size_t i = retiring; i + 1 < transaction.m_changes.size(); ++i) {
					auto& change = transaction.m_changes[i];
					if (i + 2 == transaction.m_changes.size())
						check_names(roots.m_paks, other_files.m_names);
					require(change.m_original.apply(change.m_file.get()), occupied);
					selected->m_pieces[i - retiring].m_target_id = inspect(change.m_file.get()).m_id;
					other_files.m_names.insert(change.m_path);
					transaction.changed(change.m_path);
				}
				check_names(roots.m_paks, other_files.m_names);
				// NTFS can restore a previous creation time on rename. Bind only final identities.
				const auto text = receipt(roots, *selected, inspect(record.m_file.get()).m_id, link);
				DWORD written = 0;
				require(WriteFile(record.m_file.get(), text.data(), static_cast<DWORD>(text.size()), &written, nullptr) && written == text.size() &&
					FlushFileBuffers(record.m_file.get()) && SetFilePointerEx(record.m_file.get(), {}, nullptr, FILE_BEGIN) &&
					small_file(record.m_file.get(), 4096) == text, write_error);
			}
			if (erase) {
				transaction.closed();
				if (roots.m_target)
					for (const auto& part : selected->m_pieces)
						require_missing(part.m_target);
				for (const auto& change : transaction.m_changes) {
					require_missing(change.m_path);
					require(inspect(change.m_file.get()).m_links == change.m_expected_links, occupied);
				}
				selected->m_row.m_target.clear();
			}
			transaction.m_committed = true;
			for (auto* entry : removing)
				entry->m_row.m_presence = entry->m_unknown_record ? presence::foreign : presence::absent;
			if (adding) {
				selected->m_row.m_presence = link ? presence::linked : presence::copied;
				return link ? "Linked in the game folder" : "Copied to the game folder";
			}
			if (erase)
				return "Deleted from the library.";
			return game_end ? "Removed from the game folder." : "No changes needed.";
		}

		s_install_result run(install_action action, const fs::path& scripts, const s_game& game, const fs::path& folder,
			const testing::s_install_hooks& hooks, std::stop_token cancel) {
			s_install_result result;
			bool cleanup_failed = false;
			try {
				check_stop(cancel);
				if (action != install_action::status)
					require(!(hooks.m_running ? hooks.m_running() : game_running(title)), busy);
				s_roots roots(scripts, game);
				const c_library_lock library(roots.m_models), installation(roots.m_game);
				require(library && installation, "Another operation is using these folders. Try again later.");
				roots.open();
				auto entries = scan(roots, action == install_action::erase ? folder : fs::path{}, cancel);
				auto other_files = inventory(roots, entries, cancel);
				options(entries, other_files);
				s_entry* selected = nullptr;
				if (action != install_action::remove_all && (action != install_action::status || !folder.empty())) {
					for (auto& entry : entries)
						if (entry.m_row.m_folder == folder)
							selected = &entry;
					require(selected != nullptr, "Choose a Silver Palace model in this library.");
				}
				check_stop(cancel);
				if (action != install_action::status) {
					result.m_message = change_files(action, roots, entries, selected, other_files, hooks, cancel, cleanup_failed);
					options(entries, other_files);
				}
				if (action == install_action::status || action == install_action::remove_all) {
					if (const auto warning = other_files.warning())
						result.m_message = warning;
				}
				for (auto& entry : entries)
					if (!(action == install_action::erase && &entry == selected))
						result.m_rows.push_back(std::move(entry.m_row));
				result.m_ok = true;
			} catch (const s_failure& failure) {
				result.m_message = failure.m_message;
			} catch (...) {
				result.m_message = "Cannot inspect or change these local files.";
			}
			if (cleanup_failed) {
				result.m_ok = false;
				result.m_message = "Windows blocked cleanup. Check the library, game folder and rt_sp/installed for _rt_sp- backups before retrying.";
			}
			return result;
		}
	}

	s_install_result manage(install_action action, const fs::path& scripts, const s_game& game, const fs::path& folder, std::stop_token cancel) {
		if (!install_available && (action == install_action::install || action == install_action::switch_model))
			return { false, "The game does not load added models yet.", {} };
		auto result = run(action, scripts, game, folder, {}, cancel);
		if constexpr (!install_available) {
			for (auto& row : result.m_rows)
				row.m_can_install = row.m_switch = false;
		}
		return result;
	}

	s_install_result testing::manage_with_hooks(install_action action, const fs::path& scripts, const s_game& game,
		const fs::path& folder, const s_install_hooks& hooks, std::stop_token cancel) {
		try {
			const auto work = scripts.parent_path(), target = game.m_folder.parent_path();
			const bool other_volume = target.parent_path().filename() == "rt_meshtool_sp_test_temp" &&
				target.filename().native().starts_with(L"case_") && target.root_name() != work.root_name();
			require((work.filename().native().starts_with(L"sp_install_") || work.parent_path().filename().native().starts_with(L"sp_install_")) &&
				(scripts.filename() == "scripts" || scripts.filename() == "second") && game.m_folder.filename() == "SilverPalace" &&
				(target == work || other_volume), unsafe);
			// Pin the exact sp_fixture::fake_pe image for the duration of the test operation.
			std::vector<handle> pins;
			const auto binaries = game.m_folder / "Binaries" / "Win64";
			pin_tree(binaries, pins);
			const auto exe = open_file(binaries / "SilverPalaceClient-Win64-Shipping.exe");
			require(exe && digest(small_file(exe.get(), 512)) == "ac717bd40bc09c84e163ab9ac2f0aeea9eb78b7c2168e8d3e5128e7690b86d4c", unsafe);
			return run(action, scripts, game, folder, hooks, cancel);
		} catch (...) {
			return { false, "Expected a synthetic test folder.", {} };
		}
	}
}
