// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/catalog.h"

#include <Windows.h>
#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string_view>
#include <utility>

#include "core/game/input_file.h"
#include "core/game/oodle.h"
#include "core/sp/archive_cipher.h"
#include "core/sp/pak.h"

namespace rt_meshtool::sp {
	namespace {
		namespace fs = std::filesystem;
		using rank = std::pair<bool, uint64_t>;
		using asset_map = std::map<std::string, std::pair<rank, s_asset>>;
		using stem_set = std::set<std::string, std::less<>>;
		constexpr uint32_t none = UINT32_MAX;
		constexpr size_t max_path_bytes = 2048;
		constexpr size_t max_rows = 2'000'000;
		constexpr size_t max_index = 128 << 20;
		constexpr size_t max_package = 256 << 20;
		constexpr std::string_view content = "SilverPalace/Content/";
		constexpr std::string_view hero = "SilverPalace/Content/ArtRes/CharRes/Hero/";

		std::string lower(std::string_view value) {
			std::string result(value);
			for (auto& c : result)
				if (c >= 'A' && c <= 'Z')
					c += 'a' - 'A';
			return result;
		}

		void plain_file(const fs::path& path) {
			const DWORD attributes = GetFileAttributesW(path.c_str());
			std::error_code error;
			require_data(attributes != INVALID_FILE_ATTRIBUTES && !(attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE)) &&
				fs::hard_link_count(path, error) == 1 && !error, "a package file is missing or is a link");
		}

		std::string read_string(c_reader& in) {
			const auto count = in.read<int32_t>();
			require_data(count >= -2049 && count <= 2049, "invalid IoStore string length");
			if (!count)
				return {};
			if (count > 0) {
				const auto bytes = in.view(count);
				require_data(!bytes.back() && std::find(bytes.begin(), bytes.end() - 1, 0) == bytes.end() - 1, "invalid IoStore string");
				return std::string(bytes.begin(), bytes.end() - 1);
			}
			const auto words = in.list<wchar_t>(-count);
			require_data(!words.back() && std::find(words.begin(), words.end() - 1, 0) == words.end() - 1, "invalid IoStore wide string");
			std::string text(words.size() * 3, '\0');
			const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, words.data(), -count, text.data(), static_cast<int>(text.size()), nullptr, nullptr);
			require_data(size > 0, "invalid IoStore UTF-16");
			text.resize(size - 1);
			return text;
		}

		void check_part(std::string_view part) {
			require_data(!part.empty() && part.size() <= max_path_bytes && part.back() != '.' && part.back() != ' ' &&
				part.find_first_of("/\\:<>\"|?*") == part.npos && std::none_of(part.begin(), part.end(), [](unsigned char c) { return c < 32; }),
				"invalid IoStore path component");
		}

		std::string mount_path(std::string path) {
			std::replace(path.begin(), path.end(), '\\', '/');
			if (path.starts_with("../../../")) // UE's virtual mount prefix, never a local path
				path.erase(0, 9);
			if (!path.empty() && path.back() != '/')
				path += '/';
			for (size_t pos = 0; pos < path.size();) {
				const auto slash = path.find('/', pos);
				check_part(std::string_view(path).substr(pos, slash - pos));
				pos = slash + 1;
			}
			return path;
		}

		bool wanted(std::string_view path, const stem_set& stems) {
			static const auto prefix = lower(hero);
			if (!path.starts_with(prefix) || !path.ends_with(".uasset"))
				return false;
			path.remove_suffix(7);
			const auto name = path.substr(path.rfind('/') + 1);
			if (!stems.empty() && !stems.contains(name))
				return false;
			return hero_asset_stem(name);
		}

		struct s_directory {
			uint32_t m_name, m_child, m_next, m_file;
		};
		struct s_file {
			uint32_t m_name, m_next, m_chunk;
		};
		static_assert(sizeof(s_directory) == 16 && sizeof(s_file) == 12);

		struct s_entry {
			std::string m_path;
			uint32_t m_chunk;
		};

		std::vector<s_entry> read_index(byte_view bytes, uint32_t chunks, bool encrypted, const stem_set& stems, std::stop_token cancel) {
			c_reader in(bytes);
			const auto mount = mount_path(read_string(in));
			const auto directory_count = in.read<uint32_t>();
			require_data(directory_count && directory_count <= max_rows, "invalid IoStore directory count");
			const auto dirs = in.list<s_directory>(directory_count);
			const auto file_count = in.read<uint32_t>();
			require_data(file_count <= chunks && file_count <= max_rows, "invalid IoStore file count");
			const auto files = in.list<s_file>(file_count);
			const auto name_count = in.read<uint32_t>();
			require_data(name_count <= max_rows && name_count <= in.left() / 4, "invalid IoStore name count");
			std::vector<std::string> names;
			names.reserve(name_count);
			for (uint32_t i = 0; i < name_count; ++i) {
				if (cancel.stop_requested())
					return {};
				names.push_back(read_string(in));
				check_part(names.back());
			}
			require_data(in.left() == 0 || (encrypted && in.left() < 16), "invalid IoStore directory size");
			require_data(dirs[0].m_next == none, "invalid IoStore directory root");
			std::vector<bool> seen_dirs(dirs.size()), seen_files(files.size());
			std::vector<s_entry> result;
			size_t budget = max_index;
			const auto visit = [&](auto&& self, uint32_t index, const std::string& prefix, unsigned depth) -> void {
				require_data(depth <= 64, "IoStore directory too deep");
				while (index != none && !cancel.stop_requested()) {
					require_data(index < dirs.size() && !seen_dirs[index], "invalid IoStore directory link");
					seen_dirs[index] = true;
					const auto& dir = dirs[index];
					std::string folder = prefix;
					if (index != 0) {
						require_data(dir.m_name < names.size(), "invalid IoStore folder name");
						folder += names[dir.m_name] + '/';
					}
					require_data(folder.size() <= max_path_bytes, "IoStore path too long");
					for (auto row = dir.m_file; row != none && !cancel.stop_requested();) {
						require_data(row < files.size() && !seen_files[row], "invalid IoStore file link");
						seen_files[row] = true;
						const auto& file = files[row];
						require_data(file.m_name < names.size() && file.m_chunk < chunks, "invalid IoStore file entry");
						const auto& name = names[file.m_name];
						require_data(folder.size() + name.size() <= max_path_bytes, "IoStore filename too long");
						if (name.size() > 7 && lower(std::string_view(name).substr(name.size() - 7)) == ".uasset") {
							auto path = folder + name;
							if (wanted(lower(path), stems)) {
								require_data(path.size() <= budget && result.size() < 100'000, "too many IoStore hero packages");
								budget -= path.size();
								path.replace(0, hero.size(), hero);
								result.push_back({ std::move(path), file.m_chunk });
							}
						}
						row = file.m_next;
					}
					if (dir.m_child != none)
						self(self, dir.m_child, folder, depth + 1);
					index = dir.m_next;
				}
			};
			visit(visit, 0, mount, 0);
			if (cancel.stop_requested())
				return {};
			require_data(std::find(seen_dirs.begin(), seen_dirs.end(), false) == seen_dirs.end() &&
				std::find(seen_files.begin(), seen_files.end(), false) == seen_files.end(), "unreachable IoStore index entries");
			return result;
		}

		uint64_t big40(c_reader& in) {
			uint64_t value = 0;
			for (const auto byte : in.view(5))
				value = (value << 8) | byte;
			return value;
		}

		struct s_toc {
			uint32_t m_chunks, m_blocks, m_block_size, m_partitions;
			uint64_t m_partition_size, m_block_table, m_index;
			uint32_t m_index_size;
			bool m_compressed;
			std::vector<std::string> m_methods{ "none" };
		};

		s_toc read_header(const fs::path& path, const c_input_file& file, std::optional<c_archive_cipher>* cipher) {
			const auto bytes = file.read(0, 144);
			c_reader in(bytes);
			const auto magic = in.view(16);
			require_data(std::string_view(reinterpret_cast<const char*>(magic.data()), magic.size()) == "-==--==--==--==-", "invalid IoStore magic");
			if (in.read<uint8_t>() != 7)
				refuse_data("only UE5.4 IoStore version 7 is supported", problem_kind::not_supported);
			in.skip(3);
			require_data(in.read<uint32_t>() == 144, "invalid IoStore header size");
			s_toc toc{};
			toc.m_chunks = in.read<uint32_t>();
			toc.m_blocks = in.read<uint32_t>();
			require_data(in.read<uint32_t>() == 12, "invalid IoStore block entry size");
			const auto methods = in.read<uint32_t>();
			const auto width = in.read<uint32_t>();
			toc.m_block_size = in.read<uint32_t>();
			toc.m_index_size = in.read<uint32_t>();
			toc.m_partitions = in.read<uint32_t>();
			in.skip(8);
			const auto guid = in.view(16);
			const auto flags = in.read<uint32_t>();
			toc.m_compressed = (flags & 1) != 0;
			if ((flags & 2) && !cipher)
				refuse_data("encrypted IoStore mods are not supported", problem_kind::not_supported);
			if (flags & 4)
				refuse_data("signed IoStore containers are not supported", problem_kind::not_supported);
			if (!(flags & 8) || (flags & ~11u))
				refuse_data("expected an indexed local IoStore container", problem_kind::not_supported);
			const auto seeds = in.read<uint32_t>();
			toc.m_partition_size = in.read<uint64_t>();
			const auto overflow = in.read<uint32_t>();
			require_data(toc.m_partition_size && toc.m_partitions && toc.m_partitions <= 4096 && toc.m_block_size && toc.m_block_size <= 0xffffff,
				"invalid IoStore partition or block size");
			require_data(toc.m_chunks <= max_rows && seeds <= max_rows && overflow <= toc.m_chunks &&
				toc.m_index_size && toc.m_index_size <= max_index && methods <= 255 && (width == 32 || (!methods && !width)), "invalid IoStore table size");

			// Chunk ids and big-endian ranges are separate arrays. The perfect hash is not needed for directory lookups.
			toc.m_block_table = 144 + 22ull * toc.m_chunks + 4ull * seeds + 4ull * overflow;
			const auto method_table = toc.m_block_table + 12ull * toc.m_blocks;
			toc.m_index = method_table + methods * width;
			require_data(toc.m_index + toc.m_index_size + 33ull * toc.m_chunks == file.size(), "invalid IoStore table or metadata extent");
			const auto table = file.read(method_table, methods * width);
			c_reader names(table);
			for (uint32_t i = 0; i < methods; ++i) {
				c_reader name(names.view(width));
				toc.m_methods.push_back(lower(name.text_to_zero()));
			}
			if (flags & 2) {
				require_data(toc.m_index_size % 16 == 0, "unaligned encrypted IoStore index");
				cipher->emplace(path, guid);
			}
			return toc;
		}

		fs::path partition_path(const fs::path& path, uint64_t partition) {
			auto part = path.stem();
			if (partition)
				part += L"_s" + std::to_wstring(partition);
			part += L".ucas";
			return path.parent_path() / part;
		}

		byte_buffer read_chunk(const fs::path& path, const c_input_file& file, const s_toc& toc, const std::optional<c_archive_cipher>& cipher,
			uint32_t chunk, size_t& budget, std::stop_token cancel) {
			const auto id = file.read(144 + 12ull * chunk, 12);
			require_data(id.back() == 1, "the IoStore asset is not an export bundle");
			const auto range = file.read(144 + 12ull * toc.m_chunks + 10ull * chunk, 10);
			c_reader in(range);
			const auto offset = big40(in);
			const auto size = big40(in);
			require_data(size && size <= max_package && size <= budget, "invalid or excessive IoStore package size");

			const auto first = offset / toc.m_block_size;
			const auto last = (offset + size - 1) / toc.m_block_size;
			require_data(last < toc.m_blocks && last - first < 65536, "invalid IoStore block range");
			const auto table = file.read(toc.m_block_table + 12 * first, 12 * (last - first + 1));
			c_reader blocks(table);
			byte_buffer bytes;
			bytes.reserve(size);
			std::optional<c_input_file> data;
			uint64_t current = UINT64_MAX;
			for (auto row = first; row <= last; ++row) {
				if (cancel.stop_requested())
					return {};
				const auto stored = blocks.read<uint64_t>();
				const auto decoded = blocks.read<uint32_t>();
				const auto physical = stored & 0xffffffffffull;
				const auto partition = physical / toc.m_partition_size;
				const auto at = physical % toc.m_partition_size;
				const auto packed = stored >> 40;
				const auto count = cipher ? (packed + 15) & ~15ull : packed;
				const auto raw = decoded & 0xffffff;
				const auto method = decoded >> 24;
				require_data(partition < toc.m_partitions && packed && count <= toc.m_partition_size - at && raw && raw <= toc.m_block_size &&
					method < toc.m_methods.size() && (method ? toc.m_compressed : raw == packed), "invalid IoStore compression block");
				const auto cost = std::max<uint64_t>(count, raw);
				require_data(cost <= budget, "too much IoStore block data");
				budget -= cost;
				const auto skip = row == first ? offset % toc.m_block_size : 0;
				const auto take = std::min<uint64_t>(size - bytes.size(), toc.m_block_size - skip);
				require_data(skip + take <= raw, "a short IoStore block does not cover the package");
				if (method && toc.m_methods[method] != "oodle")
					refuse_data("unsupported IoStore compression method", problem_kind::not_supported);
				if (partition != current) {
					const auto source = partition_path(path, partition);
					plain_file(source);
					data.emplace(source);
					current = partition;
				}
				auto block = data->read(at, count);
				if (cipher) {
					cipher->decrypt(block);
					block.resize(packed);
				}
				if (method) {
					byte_buffer output(raw);
					unpack_oodle(block, output);
					block = std::move(output);
				}
				bytes.insert(bytes.end(), block.begin() + skip, block.begin() + skip + take);
			}
			return bytes;
		}

		size_t asset_size(const s_asset& asset) {
			return sizeof(asset) + asset.m_path.capacity() + zen_metadata_size(asset.m_package);
		}

		std::vector<s_asset> read_store(const fs::path& path, std::stop_token cancel, const stem_set& stems,
			const asset_map& matches, rank priority) {
			c_input_file file(path);
			std::optional<c_archive_cipher> cipher;
			const auto toc = read_header(path, file, &cipher);
			auto directory = file.read(toc.m_index, toc.m_index_size);
			if (cipher)
				cipher->decrypt(directory);
			auto entries = read_index(directory, toc.m_chunks, cipher.has_value(), stems, cancel);
			std::vector<s_asset> result;
			size_t budget = size_t{ 2 } << 30;
			size_t metadata = 0;
			for (auto& entry : entries) {
				if (cancel.stop_requested())
					return {};
				if (const auto previous = matches.find(lower(entry.m_path)); previous != matches.end() && previous->second.first > priority)
					continue;
				s_asset asset;
				asset.m_path = std::move(entry.m_path);
				auto expected = "/Game/" + asset.m_path.substr(content.size(), asset.m_path.size() - content.size() - 7);
				if (stems.empty()) {
					asset.m_package.m_package = std::move(expected);
				} else {
					const auto bytes = read_chunk(path, file, toc, cipher, entry.m_chunk, budget, cancel);
					if (cancel.stop_requested())
						return {};
					asset.m_package = read_zen(bytes);
					require_data(lower(asset.m_package.m_package) == lower(expected), "IoStore Zen package name differs from its path");
				}
				metadata += asset_size(asset);
				require_data(metadata <= max_index, "too much IoStore hero metadata");
				result.push_back(std::move(asset));
			}
			return result;
		}

		struct s_archive {
			fs::path m_path;
			std::wstring m_family;
			rank m_rank;
			bool m_pak;
		};

		std::wstring folded(std::wstring name) {
			for (auto& c : name)
				if (c >= L'A' && c <= L'Z')
					c += L'a' - L'A';
			return name;
		}

		s_archive archive(const fs::path& path, bool saved, const std::wstring& extension) {
			auto family = folded(path.stem().native());
			uint64_t priority = 0;
			if (family.ends_with(L"_p")) {
				family.resize(family.size() - 2);
				priority = 1;
				const auto split = family.rfind('_');
				if (split != family.npos && split + 1 < family.size() &&
					std::ranges::all_of(std::wstring_view(family).substr(split + 1), [](wchar_t c) { return c >= L'0' && c <= L'9'; })) {
					uint64_t version = 0;
					for (size_t i = split + 1; i < family.size(); ++i) {
						version = version * 10 + (family[i] - L'0');
						require_data(version <= UINT32_MAX, "invalid package patch version");
					}
					priority = version + 2;
					family.resize(split);
				}
			}
			return { path, family + extension, { saved, priority }, extension == L".pak" };
		}

		bool directory(const fs::path& path) {
			const auto flags = GetFileAttributesW(path.c_str());
			if (flags == INVALID_FILE_ATTRIBUTES) {
				const auto error = GetLastError();
				if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
					return false;
				refuse_data("cannot access a package directory", problem_kind::no_access);
			}
			require_data(!(flags & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE)), "linked or offline package paths are not supported");
			return (flags & FILE_ATTRIBUTE_DIRECTORY) != 0;
		}

		std::vector<s_archive> archives(const fs::path& root, std::stop_token cancel) {
			require_data(!root.empty(), "missing package root");
			const auto absolute = fs::absolute(root);
			const auto drive = absolute.root_path();
			require_data(drive.native().size() == 3 && drive.native()[1] == L':', "expected a local package directory");
			const auto type = GetDriveTypeW(drive.c_str());
			require_data(type == DRIVE_FIXED || type == DRIVE_REMOVABLE || type == DRIVE_RAMDISK, "expected a local package directory");
			auto folder = drive;
			for (const auto& part : absolute.relative_path()) {
				require_data(part != L".." && part.native().find(':') == std::wstring::npos, "invalid package root");
				folder /= part;
				require_data(directory(folder), "missing package root");
			}
			std::vector<s_archive> files;
			size_t visited = 0;
			for (const bool saved : { false, true }) {
				auto base = folder;
				const fs::path suffix = saved ? L"Saved/PersistentDownloadDir/Paks" : L"Content/Paks";
				bool present = true;
				for (const auto& part : suffix) {
					base /= part;
					if (!directory(base)) {
						present = false;
						break;
					}
				}
				if (!present)
					continue;
				for (fs::recursive_directory_iterator it(base), end; it != end; ++it) {
					if (cancel.stop_requested())
						return {};
					require_data(++visited <= max_rows && it.depth() < 32, "package file tree is too large");
					const auto& path = it->path();
					if (directory(path))
						continue;
					const auto ext = folded(path.extension().native());
					if ((ext != L".utoc" && ext != L".pak") || folded(path.filename().native()) == L"global.utoc")
						continue;
					require_data(files.size() < 65536, "too many package archives");
					files.push_back(archive(path, saved, ext));
				}
			}
			std::sort(files.begin(), files.end(), [](const s_archive& a, const s_archive& b) {
				return a.m_rank != b.m_rank ? a.m_rank > b.m_rank : a.m_path < b.m_path;
			});
			return files;
		}

		bool mod_slot(std::string_view path) {
			auto name = path.substr(path.rfind('/') + 1);
			name.remove_suffix(7); // read_index selects .uasset paths
			const auto sep = name.find('_', 3);
			if (!name.starts_with("sk_") || sep == name.npos || sep <= 3 || sep - 3 > 64)
				return false;
			constexpr std::string_view letters = "abcdefghijklmnopqrstuvwxyz";
			const auto identity = name.substr(3, sep - 3);
			if (letters.find(identity.front()) == letters.npos ||
				!std::ranges::all_of(identity, [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); }))
				return false;
			if (name.substr(sep, 3) != "_c_" && name.substr(sep, 3) != "_u_")
				return false;
			const auto piece = name.substr(sep + 3);
			return piece == "weapon" || (piece.size() >= 3 && piece.size() <= 64 && piece.find_first_not_of(letters) == piece.size() - 2 &&
				std::ranges::all_of(piece.substr(piece.size() - 2), [](char c) { return c >= '0' && c <= '9'; }));
		}

		using mod_handle = std::unique_ptr<void, decltype(&CloseHandle)>;

		mod_handle pin_mod_path(const fs::path& path, bool parent, const char* missing) {
			const HANDLE opened = CreateFileW(path.c_str(), parent ? FILE_READ_ATTRIBUTES : GENERIC_READ,
				parent ? FILE_SHARE_READ | FILE_SHARE_WRITE : FILE_SHARE_READ, nullptr, OPEN_EXISTING,
				FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
			if (opened == INVALID_HANDLE_VALUE) {
				const auto error = GetLastError();
				if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
					refuse_data(missing, problem_kind::file_missing);
				refuse_data("cannot open the IoStore mod path", problem_kind::no_access);
			}
			mod_handle file(opened, &CloseHandle);
			BY_HANDLE_FILE_INFORMATION info{};
			if (GetFileType(opened) != FILE_TYPE_DISK || !GetFileInformationByHandle(opened, &info) ||
				(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_DEVICE)) ||
				((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != parent || (!parent && info.nNumberOfLinks != 1))
				refuse_data("expected local IoStore mod files without links or redirects", problem_kind::not_supported);
			return file;
		}

		fs::path local_mod_toc(const fs::path& path) {
			const auto name = path.root_name().native();
			if ((!name.empty() && (name.size() != 2 || name[1] != L':' || !path.is_absolute())) ||
				path.native().find(L'\0') != std::wstring::npos || path.relative_path().native().find(L':') != std::wstring::npos ||
				folded(path.extension().native()) != L".utoc")
				refuse_data("expected a local .utoc mod file", problem_kind::not_supported);
			const auto absolute = fs::absolute(path).lexically_normal();
			const auto root = absolute.root_path();
			if (root.native().size() != 3 || root.native()[1] != L':')
				refuse_data("expected a local IoStore mod path", problem_kind::not_supported);
			const auto drive = GetDriveTypeW(root.c_str());
			if (drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE && drive != DRIVE_RAMDISK)
				refuse_data("IoStore mods must be on a local drive", problem_kind::not_supported);
			return absolute;
		}
	}

	std::vector<s_mod_mesh> read_mod_meshes(const fs::path& toc, std::stop_token cancel, uint32_t partition_count) try {
		if (cancel.stop_requested())
			return {};
		const auto path = local_mod_toc(toc);
		// Keep parents and files pinned against replacement until the last chunk has been read.
		std::vector<mod_handle> pinned;
		auto parent = path.root_path();
		for (const auto& part : path.parent_path().relative_path()) {
			if (cancel.stop_requested())
				return {};
			if (pinned.size() >= 128 || part.native().find_last_of(L". ") == part.native().size() - 1)
				refuse_data("invalid IoStore mod folder", problem_kind::not_supported);
			parent /= part;
			pinned.push_back(pin_mod_path(parent, true, "missing IoStore mod folder"));
		}
		pinned.push_back(pin_mod_path(path, false, "missing IoStore mod .utoc file"));
		c_input_file file(path);
		const auto header = read_header(path, file, nullptr);
		if (partition_count < header.m_partitions)
			refuse_data("missing IoStore mod .ucas partition", problem_kind::file_missing);
		if (partition_count != header.m_partitions)
			refuse_data("the number of .ucas files differs from the .utoc partition count", problem_kind::file_damaged);
		for (uint32_t i = 0; i < partition_count; ++i) {
			if (cancel.stop_requested())
				return {};
			pinned.push_back(pin_mod_path(partition_path(path, i), false, "missing IoStore mod .ucas file"));
		}
		if (cancel.stop_requested())
			return {};
		auto entries = read_index(file.read(header.m_index, header.m_index_size), header.m_chunks, false, {}, cancel);
		std::map<std::string, s_entry> meshes;
		for (auto& entry : entries) {
			if (cancel.stop_requested())
				return {};
			auto key = lower(entry.m_path);
			if (!mod_slot(key))
				continue;
			if (meshes.size() >= 64)
				refuse_data("an IoStore mod can contain at most 64 mesh parts", problem_kind::not_supported);
			require_data(meshes.emplace(std::move(key), std::move(entry)).second, "duplicate IoStore mod mesh path");
		}
		std::vector<s_mod_mesh> result;
		result.reserve(meshes.size());
		size_t budget = max_package;
		for (auto& [key, entry] : meshes) {
			if (cancel.stop_requested())
				return {};
			auto bytes = read_chunk(path, file, header, {}, entry.m_chunk, budget, cancel);
			if (cancel.stop_requested())
				return {};
			result.push_back({ std::move(entry.m_path), std::move(bytes) });
		}
		return result;
	} catch (const fs::filesystem_error&) {
		refuse_data("cannot access IoStore mod files", problem_kind::no_access);
	} catch (const c_data_error& error) {
		if (error.kind() == problem_kind::game_unreadable)
			refuse_data(error.what(), problem_kind::file_damaged);
		throw;
	}

	std::vector<s_asset> scan_game(const std::filesystem::path& root, std::stop_token cancel,
		std::span<const std::string> stems, std::vector<std::string>* warnings) try {
		if (cancel.stop_requested())
			return {};
		stem_set selected;
		for (const auto& stem : stems)
			selected.insert(lower(stem));
		asset_map matches;
		std::map<std::wstring, rank> blocked;
		std::optional<c_data_error> failure;
		size_t metadata = 0;
		for (const auto& source : archives(root, cancel)) {
			if (cancel.stop_requested())
				return {};
			if (const auto old = blocked.find(source.m_family); old != blocked.end() && old->second > source.m_rank)
				continue;
			std::vector<s_asset> assets;
			try {
				plain_file(source.m_path);
				assets = source.m_pak ? read_pak(source.m_path, cancel, stems) : read_store(source.m_path, cancel, selected, matches, source.m_rank);
			} catch (const c_data_error& error) {
				// An unreadable patch cannot establish which older entries are still current.
				blocked.emplace(source.m_family, source.m_rank);
				if (!failure)
					failure = error;
				if (warnings && warnings->size() < 64)
					warnings->push_back(std::string("Skipped archive and older versions in its family: ") + error.what());
				continue;
			}
			for (auto& asset : assets) {
				if (cancel.stop_requested())
					return {};
				auto key = lower(asset.m_path);
				const auto [where, fresh] = matches.try_emplace(std::move(key), source.m_rank, std::move(asset));
				if (!fresh) {
					require_data(where->second.first != source.m_rank, "ambiguous package path at the same patch priority");
					continue;
				}
				metadata += asset_size(where->second.second) + where->first.capacity();
				require_data(metadata <= max_index, "too much hero catalog metadata");
			}
		}
		if (cancel.stop_requested())
			return {};
		if (matches.empty() && failure)
			throw *failure;
		std::vector<s_asset> result;
		result.reserve(matches.size());
		for (auto& entry : matches)
			result.push_back(std::move(entry.second.second));
		return result;
	} catch (const std::filesystem::filesystem_error&) {
		refuse_data("cannot enumerate package files", problem_kind::no_access);
	}
}
