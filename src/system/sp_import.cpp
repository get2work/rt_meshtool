// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/sp_import.h"

#include <Windows.h>
#include <algorithm>
#include <bcrypt.h>
#include <cstring>
#include <iterator>
#include <memory>

#include "core/build/guard.h"
#include "core/build/output.h"
#include "core/game/hash.h"
#include "core/manifest.h"
#include "core/mod/ini.h"
#include "core/sp/catalog.h"
#include "core/sp/sp.h"
#include "core/version.h"
#include "system/files.h"
#include "system/game_folder.h"
#include "system/scripts_folder.h"
#include "system/sp_install.h"
#include "system/sp_preview.h"
#include "system/wardrobe_store.h"

#pragma comment(lib, "bcrypt.lib")

namespace rt_meshtool::sp {
	namespace fs = std::filesystem;
	namespace {
		using file_handle = std::unique_ptr<void, decltype(&CloseHandle)>;
		constexpr auto choose = "Choose one .utoc with its matching .pak and .ucas files.";
		constexpr auto local = "Choose local files and folders without links or redirects.";
		constexpr auto destination = "Choose an empty work folder under rt_sp\\assets\\models, outside the game.";
		constexpr auto split = "This set has several .ucas partitions. Only single-part sets can be imported.";

		void require(bool ok, const char* text, problem_kind kind = problem_kind::not_supported) {
			if (!ok)
				throw s_refused{ { kind, {}, 0, text, true, text } };
		}

		void check_stop(std::stop_token cancel) {
			if (cancel.stop_requested())
				throw s_cancelled{};
		}

		constexpr DWORD unsafe = FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_OFFLINE |
			FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;

		file_handle hold(const fs::path& path, bool directory, DWORD extra = 0, DWORD share = FILE_SHARE_READ, bool single_link = true) {
			const auto opened = CreateFileW(path.c_str(), (directory ? FILE_READ_ATTRIBUTES | FILE_LIST_DIRECTORY : GENERIC_READ) | extra, share, nullptr,
				OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_NO_RECALL, nullptr);
			require(opened != INVALID_HANDLE_VALUE, "A file or folder is missing or in use.", problem_kind::no_access);
			file_handle file(opened, &CloseHandle);
			BY_HANDLE_FILE_INFORMATION info{};
			require(GetFileType(opened) == FILE_TYPE_DISK && GetFileInformationByHandle(opened, &info) && !(info.dwFileAttributes & unsafe) &&
				((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == directory && (directory || !single_link || info.nNumberOfLinks == 1), local);
			return file;
		}

		// Keep each parent in place through the last write, also while calling back for progress.
		void hold_folders(const fs::path& path, std::vector<file_handle>& held, DWORD share = FILE_SHARE_READ) {
			wchar_t device[1024];
			constexpr std::wstring_view prefix = LR"(\Device\)";
			require(path.is_absolute() && path.root_name().native().size() == 2 && QueryDosDeviceW(path.root_name().c_str(), device, static_cast<DWORD>(std::size(device))) &&
				std::wstring_view(device).starts_with(prefix) && std::wstring_view(device).find(L'\\', prefix.size()) == prefix.npos && check_directory(path) == folder_state::good, local);
			auto folder = path.root_path();
			for (const auto& part : path.relative_path()) {
				folder /= part;
				held.push_back(hold(folder, true, 0, folder == path ? share : FILE_SHARE_READ));
			}
		}

		bool partition(std::string_view stem, std::string_view base) {
			if (!stem.starts_with(base))
				return false;
			stem.remove_prefix(base.size());
			return stem.starts_with("_s") && stem.size() > 2 && stem.find_first_not_of("01234" "56789", 2) == stem.npos;
		}

		struct s_set {
			fs::path m_toc, m_data, m_pak;
		};

		s_set select_set(const fs::path& mod, std::vector<file_handle>& held, std::stop_token cancel) {
			require(!mod.empty() && mod.native().find(L'\0') == std::wstring::npos && mod.relative_path().native().find(L':') == std::wstring::npos && !is_remote(mod), local);
			auto selected = fs::absolute(mod);
			if (!selected.has_filename())
				selected = selected.parent_path();
			const bool single = lower_case(to_text(selected.extension())) == ".utoc";
			const auto folder = single ? selected.parent_path() : selected;
			hold_folders(folder, held);
			const auto wanted = single ? lower_case(to_text(selected.stem())) : std::string();
			s_set result;
			size_t count = 0;
			for (fs::recursive_directory_iterator it(folder), end; it != end; ++it) {
				check_stop(cancel);
				require(++count <= 4096 && it.depth() <= 16, "Choose a smaller model folder.");
				const auto& path = it->path();
				const auto ext = lower_case(to_text(path.extension()));
				const auto stem = lower_case(to_text(path.stem()));
				if (single) {
					it.disable_recursion_pending();
					require(!(ext == ".ucas" && partition(stem, wanted)) && !(ext == ".utoc" && partition(wanted, stem)), split);
					if (stem != wanted)
						continue;
				}
				const auto attributes = GetFileAttributesW(path.c_str());
				require(attributes != INVALID_FILE_ATTRIBUTES && !(attributes & unsafe), local);
				if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
					if (!single) {
						require(check_directory(path) == folder_state::good, local);
						held.push_back(hold(path, true));
					}
					continue;
				}
				require(single || (ext != ".glb" && ext != ".fbx" && ext != ".uasset" && ext != ".zen"), "Choose the .utoc rather than a folder with loose meshes too.");
				if (ext != ".utoc" && ext != ".pak" && ext != ".ucas")
					continue;
				auto& file = ext == ".utoc" ? result.m_toc : ext == ".ucas" ? result.m_data : result.m_pak;
				require(file.empty(), choose);
				require(is_plain_name(to_text(path.filename())), "This file name cannot be kept in the library.");
				file = path;
			}
			require(!result.m_toc.empty() && !result.m_data.empty() && !result.m_pak.empty(), choose);
			require(!single || fs::equivalent(selected, result.m_toc), choose);
			for (const auto& path : { result.m_data, result.m_pak })
				require(path.parent_path() == result.m_toc.parent_path() && lower_case(to_text(path.stem())) == lower_case(to_text(result.m_toc.stem())), choose);
			return result;
		}

		void describe(s_manifest& manifest, const fs::path& toc, std::stop_token cancel) {
			const auto files = list_install_files(toc, cancel);
			check_stop(cancel);
			constexpr std::string_view content = "SilverPalace/Content/";
			for (const auto& file : files) {
				check_stop(cancel);
				if (!lower_case(file).ends_with(".uasset"))
					continue; // each .ubulk has a matching asset
				if (manifest.m_parts.empty() && file.size() <= 200)
					manifest.m_parts.push_back({ "finished", to_text(toc.filename()), file, {} });
				const auto package = "/Game/" + file.substr(content.size(), file.size() - content.size() - 7);
				require(manifest.m_packages.size() < 1024 && package.size() <= 256, "This package list is too large for the library.");
				manifest.m_packages.push_back({ package, {}, true });
			}
			require(!manifest.m_parts.empty(), "The set has no indexed Silver Palace asset that can be listed.");
			const auto info = sp::inspect(toc, {}, cancel);
			check_stop(cancel);
			for (const auto& problem : info.m_problems)
				if (problem.m_blocks && problem.m_kind != problem_kind::not_supported)
					throw s_refused{ problem };
			manifest.m_character_id = "finished";
			manifest.m_character = info.m_character.empty() ? "Finished mod" : info.m_character;
			manifest.m_outfit_id = info.m_outfit_id.empty() ? "finished" : info.m_outfit_id;
			manifest.m_outfit = info.m_outfit.empty() ? "Unknown" : info.m_outfit;
		}

		// A failed import must never remove a different file that has taken the same name.
		struct s_staging {
			std::vector<file_handle> m_files;
			~s_staging() {
				FILE_DISPOSITION_INFO remove{ TRUE };
				for (const auto& file : m_files)
					SetFileInformationByHandle(file.get(), FileDispositionInfo, &remove, sizeof(remove));
			}

			HANDLE create(const fs::path& path) {
				m_files.reserve(m_files.size() + 1);
				const auto file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
				require(file != INVALID_HANDLE_VALUE, "A file already exists or cannot be created in the library.", problem_kind::no_access);
				m_files.emplace_back(file, &CloseHandle);
				return file;
			}
		};

		void write(HANDLE file, byte_view bytes) {
			DWORD written = 0;
			require(WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) && written == bytes.size(), "Cannot write the model. Check free space in the library.", problem_kind::no_access);
		}

		// Finished containers can be gigabytes. Copy and hash a piece at a time, then read back the staged file.
		std::string digest(HANDLE source, uint64_t size, HANDLE copy, std::stop_token cancel,
			const std::function<void(uint64_t)>& remaining = {}) {
			constexpr auto error = "Cannot hash the model files.";
			BCRYPT_HASH_HANDLE hash = nullptr;
			require(BCRYPT_SUCCESS(BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash, nullptr, 0, nullptr, 0, 0)), error, problem_kind::internal);
			const std::unique_ptr<void, decltype(&BCryptDestroyHash)> cleanup(hash, &BCryptDestroyHash);
			byte_buffer block(static_cast<size_t>((std::min)(size, uint64_t{ 1 } << 20)));
			while (size) {
				check_stop(cancel);
				const auto count = static_cast<DWORD>((std::min)(size, static_cast<uint64_t>(block.size())));
				DWORD read = 0;
				require(ReadFile(source, block.data(), count, &read, nullptr) && read == count, "Cannot read a model file.", problem_kind::no_access);
				require(BCRYPT_SUCCESS(BCryptHashData(hash, block.data(), count, 0)), error, problem_kind::internal);
				if (copy)
					write(copy, byte_view(block).first(count));
				size -= count;
				if (size && remaining)
					remaining(size);
			}
			uint8_t bytes[32];
			require(BCRYPT_SUCCESS(BCryptFinishHash(hash, bytes, sizeof(bytes), 0)), error, problem_kind::internal);
			constexpr std::string_view digits = "01234" "56789abcdef";
			std::string result;
			for (const auto byte : bytes) {
				result += digits[byte >> 4];
				result += digits[byte & 15];
			}
			return result;
		}

		// Never replace a name acquired by another file, even during rollback.
		struct s_rename {
			byte_buffer m_buffer;

			explicit s_rename(fs::path path) : m_buffer(sizeof(FILE_RENAME_INFO) + path.native().size() * sizeof(wchar_t)) {
				auto& info = *reinterpret_cast<FILE_RENAME_INFO*>(m_buffer.data());
				info.FileNameLength = static_cast<DWORD>(path.native().size() * sizeof(wchar_t));
				std::memcpy(info.FileName, path.make_preferred().c_str(), info.FileNameLength);
			}

			bool apply(HANDLE file) noexcept {
				return SetFileInformationByHandle(file, FileRenameInfo, m_buffer.data(), static_cast<DWORD>(m_buffer.size())) != FALSE;
			}
		};

		bool add_preview(const fs::path& scripts, const s_game& game, const fs::path& folder, std::stop_token cancel) {
			check_stop(cancel);
			constexpr auto title = game_id::silver_palace;
			constexpr auto changed = "Choose an unchanged Silver Palace model in this library.";
			constexpr auto unsaved = "Cannot save the 3D preview. Check access and free space.";
			constexpr auto backup = "Check the _preview- backup in the model folder before trying again.";
			const auto models = models_folder(scripts, title);
			const auto character = folder.parent_path();
			require(game.m_id == title && !game.m_folder.empty() && character.parent_path() == models &&
				is_plain_name(to_text(folder.filename())) && !folder.filename().native().starts_with(L"_") &&
				!character.filename().native().starts_with(L"_") && is_sp_output(folder, game.m_folder), changed);
			std::vector<file_handle> held;
			// Renaming the manifest needs write sharing on its parent, not delete sharing.
			hold_folders(folder, held, FILE_SHARE_READ | FILE_SHARE_WRITE);
			const c_library_lock library(models), installation(game.m_folder);
			require(library && installation, "The library or game folder is busy. Try again later.", problem_kind::no_access);

			const auto description = folder / manifest_name, preview = folder / saved_preview_name;
			require(GetFileAttributesW(preview.c_str()) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND,
				"A preview file is already here or cannot be checked.");
			auto original = hold(description, false);
			constexpr size_t limit = 1 << 20; // saved preview reader
			const auto text = read_file(description, limit);
			auto manifest = text ? parse_manifest(*text) : std::nullopt;
			require(manifest && manifest->m_game_id == title && manifest->m_parts.size() == 1 && character.filename() == manifest->m_character_id &&
				manifest_text(*manifest) == *text, changed); // never discard unknown fields
			for (const auto& file : manifest->m_files)
				if (file.m_name != saved_preview_name)
					held.push_back(hold(folder / file.m_name, false));

			// Receipts bind the whole manifest. Check the pinned triple and all records under the same locks.
			const auto status = manage(install_action::status, scripts, game, folder, cancel);
			check_stop(cancel);
			const auto row = std::ranges::find(status.m_rows, folder, &s_install_row::m_folder);
			require(status.m_ok && row != status.m_rows.end() && row->m_presence == presence::absent && row->m_can_replace,
				"Cannot update this preview while the model is linked, copied or could not be verified.");
			const auto data = preview_from_pack(folder / manifest->m_parts.front().m_file, game.m_folder, cancel);
			const s_manifest_file file{ std::string(saved_preview_name), data.size(), sha256(data) };
			auto& files = manifest->m_files;
			if (const auto old = std::ranges::find(files, saved_preview_name, &s_manifest_file::m_name); old != files.end())
				*old = file;
			else
				files.push_back(file);
			const auto updated = manifest_text(*manifest);
			require(updated.size() <= limit && parse_manifest(updated).has_value(), unsaved);
			check_stop(cancel);

			// Status opens the manifest for reading only. Recheck identity when taking delete access.
			BY_HANDLE_FILE_INFORMATION before{}, after{};
			require(GetFileInformationByHandle(original.get(), &before) && (before.nFileIndexHigh || before.nFileIndexLow), changed);
			original.reset();
			original = hold(description, false, DELETE);
			require(GetFileInformationByHandle(original.get(), &after) && before.dwVolumeSerialNumber == after.dwVolumeSerialNumber &&
				before.nFileIndexHigh == after.nFileIndexHigh && before.nFileIndexLow == after.nFileIndexLow &&
				CompareFileTime(&before.ftCreationTime, &after.ftCreationTime) == 0 && read_file(description, limit) == text, changed);
			s_staging staging;
			const auto save = [&](const fs::path& path, byte_view bytes, const std::string& hash) {
				const auto target = staging.create(path);
				write(target, bytes);
				require(FlushFileBuffers(target) && SetFilePointerEx(target, {}, nullptr, FILE_BEGIN) && digest(target, bytes.size(), nullptr, cancel) == hash,
					unsaved, problem_kind::no_access);
				return target;
			};
			const auto temporary = folder / ("_preview-" + random_name());
			const byte_view bytes(reinterpret_cast<const uint8_t*>(updated.data()), updated.size());
			const auto replacement = save(fs::path(temporary).replace_extension(L".tmp"), bytes, sha256(bytes));
			save(preview, data, file.m_sha256);
			s_rename publish(description), retire(fs::path(temporary).replace_extension(L".bak"));
			check_stop(cancel);
			require(retire.apply(original.get()), unsaved, problem_kind::no_access);
			if (!publish.apply(replacement)) {
				const bool restored = publish.apply(original.get());
				require(false, restored ? unsaved : backup, problem_kind::no_access);
			}
			staging.m_files.clear();
			FILE_DISPOSITION_INFO remove{ TRUE };
			return SetFileInformationByHandle(original.get(), FileDispositionInfo, &remove, sizeof(remove)) != FALSE;
		}

		void stage(s_convert_request request, const progress_callback& progress, std::stop_token cancel) {
			check_stop(cancel);
			require(request.m_options.empty(), "A finished set has no conversion options.");
			require(!request.m_game.empty() && request.m_game.native().find(L'\0') == std::wstring::npos && !is_remote(request.m_game), "Choose the Silver Palace folder first.", problem_kind::game_unknown);
			const auto game = read_game(fs::absolute(request.m_game));
			require(game && game->m_id == game_id::silver_palace, "The selected folder is not a Silver Palace installation.", problem_kind::game_unknown);
			s_manifest manifest;
			manifest.m_app = version();
			manifest.m_game_id = game_id::silver_palace;
			manifest.m_name = request.m_name;
			manifest.m_finished = true;
			manifest.m_version = game->m_version;
			manifest.m_build_fingerprint = build_fingerprint(game->m_version);
			require(!manifest.m_build_fingerprint.empty() && manifest.m_version == request.m_game_version, "The game was updated. Choose its folder again.", problem_kind::game_unreadable);

			const auto& output = request.m_output;
			const auto models = output.parent_path();
			const auto work = to_text(output.filename());
			require(work.starts_with("_new-") && work.size() > 5 && is_plain_name(work) &&
				models == models_folder(models.parent_path().parent_path().parent_path(), game_id::silver_palace) && is_sp_output(output, game->m_folder), destination, problem_kind::no_access);
			std::vector<file_handle> held, sources;
			hold_folders(output, held);
			const auto set = select_set(request.m_mod, held, cancel);
			uint64_t total = 0;
			for (const auto& path : { set.m_toc, set.m_data, set.m_pak }) {
				sources.push_back(hold(path, false));
				LARGE_INTEGER length{};
				require(GetFileSizeEx(sources.back().get(), &length) != FALSE, "Cannot read the model file size.", problem_kind::no_access);
				const auto size = static_cast<uint64_t>(length.QuadPart);
				require(size && size <= (uint64_t{ 4 } << 30) - total, "Packed mods must be nonempty and total at most 4 GB.");
				total += size;
				manifest.m_files.push_back({ to_text(path.filename()), size, {} });
			}
			require(is_sp_output(output, game->m_folder), destination, problem_kind::no_access);
			if (const auto error = c_output(output).prepare(total))
				throw s_refused{ *error };
			const auto report = [&](float fraction) {
				if (progress)
					progress({ fraction > 0.f ? convert_stage::saving : convert_stage::reading_game, fraction });
				check_stop(cancel);
			};
			report(0.f);
			describe(manifest, set.m_toc, cancel);
			s_staging staging;
			for (size_t i = 0; i < sources.size(); ++i) {
				check_stop(cancel);
				auto& file = manifest.m_files[i];
				const auto target = staging.create(output / file.m_name);
				file.m_sha256 = digest(sources[i].get(), file.m_bytes, target, cancel);
				require(FlushFileBuffers(target) && SetFilePointerEx(target, {}, nullptr, FILE_BEGIN) && digest(target, file.m_bytes, nullptr, cancel) == file.m_sha256,
					"The saved file differs from the original.", problem_kind::no_access);
				report(0.3f * static_cast<float>(i + 1));
			}
			check_stop(cancel);
			const auto text = manifest_text(manifest);
			require(text.size() <= 16 * 1024 * 1024 && parse_manifest(text).has_value(), "The model name or package list cannot be saved in the library.");
			const auto description = staging.create(output / manifest_name);
			write(description, { reinterpret_cast<const uint8_t*>(text.data()), text.size() });
			require(FlushFileBuffers(description) != FALSE, "Cannot save the model description.", problem_kind::no_access);
			report(1.f);
			require(is_sp_output(output, game->m_folder) && std::distance(fs::directory_iterator(output), fs::directory_iterator{}) == 4, destination, problem_kind::no_access);
			check_stop(cancel);
			staging.m_files.clear();
		}
	}

	bool matches_model_file(const fs::path& folder, const s_manifest_file& file,
		const std::function<void(uint64_t)>& remaining, std::stop_token cancel) {
		// Existing library files can have hard links. Keep the same read-only handle through the last block.
		const auto source = hold(folder / file.m_name, false, 0, FILE_SHARE_READ, false);
		LARGE_INTEGER length{};
		return GetFileSizeEx(source.get(), &length) && static_cast<uint64_t>(length.QuadPart) == file.m_bytes &&
			digest(source.get(), file.m_bytes, nullptr, cancel, remaining) == file.m_sha256;
	}

	s_convert_result make_preview(const fs::path& scripts, const s_game& game, const fs::path& folder, std::stop_token cancel) {
		try {
			bool clean = false;
			if (auto error = guarded([&] { clean = add_preview(scripts, game, folder, cancel); })) {
				if (error->m_text.empty())
					error->m_text = "Cannot make this 3D preview: " + error->m_detail;
				return { convert_status::failed, { std::move(*error) } };
			}
			if (!clean) {
				constexpr auto note = "The preview was saved but Windows kept a _preview- backup in the model folder.";
				return { convert_status::done, { { problem_kind::no_access, {}, 0, note, false, note } } };
			}
			return { convert_status::done };
		} catch (const s_cancelled&) {
			return { convert_status::cancelled };
		}
	}

	s_convert_result import_finished(const s_convert_request& request, const progress_callback& progress, std::stop_token cancel) {
		try {
			if (auto error = guarded([&] { stage(request, progress, cancel); })) {
				if (error->m_kind == problem_kind::disk_full)
					explain(*error);
				else if (error->m_text.empty())
					error->m_text = "Cannot import this Silver Palace set: " + error->m_detail;
				return { convert_status::failed, { std::move(*error) } };
			}
			constexpr auto warning = "We cannot tell which Silver Palace version this finished mod was made for.";
			return { convert_status::done, { { problem_kind::not_supported, {}, 0, warning, false, warning } } };
		} catch (const s_cancelled&) {
			return { convert_status::cancelled };
		}
	}
}
