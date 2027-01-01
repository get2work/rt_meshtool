// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/catalog.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string_view>
#include <tuple>
#include <utility>

#include "core/game/input_file.h"
#include "core/game/oodle.h"
#include "core/image/parallel.h"
#include "core/sp/archive_cipher.h"
#include "core/sp/pack_container.h"
#include "core/sp/pack_hash.h"
#include "core/sp/packages.h"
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

		std::vector<s_entry> read_index(byte_view bytes, uint32_t chunks, bool encrypted, const stem_set& stems, std::stop_token cancel, bool all = false) {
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
						if (all) {
							require_data(folder.size() + name.size() <= budget && result.size() < 100'000, "too many files in the IoStore mod");
							budget -= folder.size() + name.size();
							result.push_back({ folder + name, file.m_chunk });
							row = file.m_next;
							continue;
						}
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
			uint32_t m_index_size, m_deleted;
			uint64_t m_container;
			bool m_compressed, m_encrypted;
			std::array<uint8_t, 16> m_guid; // of the key
			std::vector<std::string> m_methods{ "none" };
		};

		s_toc read_header(const c_input_file& file, bool encrypted_too) {
			const auto bytes = file.read(0, 144);
			c_reader in(bytes);
			const auto magic = in.view(16);
			require_data(std::string_view(reinterpret_cast<const char*>(magic.data()), magic.size()) == "-==--==--==--==-", "invalid IoStore magic");
			// what other tools write for the same engine. the two differ only with the flag for data on demand, which is refused below
			if (const auto version = in.read<uint8_t>(); version != 6 && version != 7)
				refuse_data("only UE5.4 IoStore versions 6 and 7 are supported", problem_kind::not_supported);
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
			toc.m_container = in.read<uint64_t>();
			toc.m_guid = in.read<std::array<uint8_t, 16>>();
			const auto flags = in.read<uint32_t>();
			toc.m_compressed = (flags & 1) != 0;
			toc.m_encrypted = (flags & 2) != 0;
			if (toc.m_encrypted && !encrypted_too)
				refuse_data("encrypted IoStore mods are not supported", problem_kind::not_supported);
			if (flags & 4)
				refuse_data("signed IoStore containers are not supported", problem_kind::not_supported);
			if (!(flags & 8) || (flags & ~11u))
				refuse_data("expected an indexed local IoStore container", problem_kind::not_supported);
			const auto seeds = in.read<uint32_t>();
			toc.m_partition_size = in.read<uint64_t>();
			const auto overflow = in.read<uint32_t>();
			toc.m_deleted = in.read<uint32_t>();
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
			require_data(!toc.m_encrypted || toc.m_index_size % 16 == 0, "unaligned encrypted IoStore index");
			return toc;
		}

		fs::path partition_path(const fs::path& path, uint64_t partition) {
			auto part = path.stem();
			if (partition)
				part += L"_s" + std::to_wstring(partition);
			part += L".ucas";
			return path.parent_path() / part;
		}

		enum class chunk_kind : uint8_t { package = 1, streamed = 2, container = 6 };

		// of a chunk, in bytes
		struct s_range {
			uint64_t m_offset = 0, m_size = UINT64_MAX;
		};

		byte_buffer read_chunk(const fs::path& path, const c_input_file& file, const s_toc& toc, const std::optional<c_archive_cipher>& cipher,
			uint32_t chunk, size_t& budget, std::stop_token cancel, chunk_kind kind = chunk_kind::package, s_range part = {}) {
			const auto id = file.read(144 + 12ull * chunk, 12);
			require_data(id.back() == static_cast<uint8_t>(kind), "the IoStore asset is not an export bundle");
			const auto range = file.read(144 + 12ull * toc.m_chunks + 10ull * chunk, 10);
			c_reader in(range);
			auto offset = big40(in);
			auto size = big40(in);
			require_data(part.m_offset < size || !part.m_offset, "a range goes past its IoStore chunk");
			offset += part.m_offset;
			size = std::min(size - part.m_offset, part.m_size);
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

		// what a wrong key gives is noise, and nobody can tell that from damage
		template <typename fn>
		auto unlocked(bool encrypted, const fn& work) {
			try {
				return work();
			} catch (const c_data_error& error) {
				if (!encrypted || error.kind() != problem_kind::game_unreadable)
					throw;
				refuse_data("the archive keys do not fit this version of the game, or one of its archives is damaged");
			}
		}

		size_t asset_size(const s_asset& asset) {
			return sizeof(asset) + asset.m_path.capacity() + zen_metadata_size(asset.m_package);
		}

		std::vector<s_asset> read_store(const fs::path& path, std::stop_token cancel, const stem_set& stems,
			const asset_map& matches, rank priority) {
			c_input_file file(path);
			const auto toc = read_header(file, true);
			std::optional<c_archive_cipher> cipher;
			if (toc.m_encrypted)
				cipher.emplace(path, toc.m_guid);
			auto directory = file.read(toc.m_index, toc.m_index_size);
			if (cipher)
				cipher->decrypt(directory);
			auto entries = unlocked(toc.m_encrypted, [&] { return read_index(directory, toc.m_chunks, toc.m_encrypted, stems, cancel); });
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
					asset.m_package = unlocked(toc.m_encrypted, [&] {
						const auto bytes = read_chunk(path, file, toc, cipher, entry.m_chunk, budget, cancel);
						return cancel.stop_requested() ? s_zen_package{} : read_zen(bytes);
					});
					if (cancel.stop_requested())
						return {};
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

		// what an update changes: it deletes and makes archives and their folders for a minute and more
		struct s_changes {
			std::vector<std::pair<fs::path, fs::file_time_type>> m_times;

			void add(const fs::directory_entry& entry) { m_times.emplace_back(entry.path(), entry.last_write_time()); }

			bool recent() const {
				constexpr auto quiet = std::chrono::seconds(60);
				const auto now = fs::file_time_type::clock::now();
				return std::ranges::any_of(m_times, [&](const auto& each) { return each.second <= now && now - each.second < quiet; });
			}

			bool operator==(const s_changes&) const = default;
		};

		std::vector<s_archive> archives(const fs::path& root, std::stop_token cancel, s_changes* changes = nullptr) {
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
				if (changes)
					changes->add(fs::directory_entry(base));
				for (fs::recursive_directory_iterator it(base), end; it != end; ++it) {
					if (cancel.stop_requested())
						return {};
					if (changes)
						changes->add(*it);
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

	// The parents and the .utoc, held against replacement until all is read.
	static std::vector<mod_handle> pin_mod(const fs::path& path) {
		std::vector<mod_handle> pinned;
		auto parent = path.root_path();
		for (const auto& part : path.parent_path().relative_path()) {
			if (pinned.size() >= 128 || part.native().find_last_of(L". ") == part.native().size() - 1)
				refuse_data("invalid IoStore mod folder", problem_kind::not_supported);
			parent /= part;
			pinned.push_back(pin_mod_path(parent, true, "missing IoStore mod folder"));
		}
		pinned.push_back(pin_mod_path(path, false, "missing IoStore mod .utoc file"));
		return pinned;
	}

	// The package store can also redirect or delete packages without directory entries.
	static void check_store(byte_view bytes, uint64_t container, std::set<uint64_t> packages) {
		c_reader in(bytes);
		if (!std::ranges::equal(in.view(4), std::string_view("nCoI")) || in.read<uint32_t>() != 4)
			refuse_data("unsupported IoStore container header", problem_kind::not_supported);
		const auto count = packages.size();
		require_data(in.read<uint64_t>() == container && in.read<uint32_t>() == count, "inconsistent IoStore package store");
		while (!packages.empty())
			require_data(packages.erase(in.read<uint64_t>()) == 1, "the IoStore package store differs from its index");
		const auto size = in.read<uint32_t>();
		require_data(size >= 16 * count, "incomplete IoStore package store");
		in.skip(size); // entries and imports, not additional replacements
		const auto extra = "additional IoStore package tables are not supported";
		if (in.left() != 32 || std::ranges::any_of(in.view(20), [](uint8_t value) { return value != 0; }))
			refuse_data(extra, problem_kind::not_supported);
		in.skip(4); // pakchunk number
		if (in.read<uint64_t>() != 0)
			refuse_data(extra, problem_kind::not_supported);
	}

	// Check the ranges without reading gigabytes of package payloads. The writer starts each chunk on a new block.
	static void check_ranges(const c_input_file& file, const s_toc& toc, uint64_t data_size, std::stop_token cancel) {
		require_data(toc.m_blocks && toc.m_blocks <= max_rows && data_size <= toc.m_partition_size, "invalid IoStore mod extent");
		const auto ranges = file.read(144 + 12ull * toc.m_chunks, 10ull * toc.m_chunks);
		const auto table = file.read(toc.m_block_table, 12ull * toc.m_blocks);
		c_reader in(ranges);
		std::vector<bool> seen(toc.m_blocks);
		while (in.left()) {
			const auto offset = big40(in);
			auto size = big40(in);
			if (offset % toc.m_block_size)
				refuse_data("only block-aligned IoStore chunks are supported", problem_kind::not_supported);
			require_data(size != 0, "empty IoStore mod chunk");
			for (auto row = offset / toc.m_block_size; size; ++row) {
				if (cancel.stop_requested())
					return;
				require_data(row < toc.m_blocks && !seen[row], "invalid or overlapping IoStore mod chunks");
				seen[row] = true;
				c_reader block(table, 12 * row);
				const auto stored = block.read<uint64_t>();
				const auto count = std::min<uint64_t>(size, toc.m_block_size);
				require_data((stored >> 40) == count && block.read<uint32_t>() == count && (stored & 0xffffffffffull) + count <= data_size,
					"invalid or incomplete IoStore mod block");
				size -= count;
			}
		}
		require_data(std::find(seen.begin(), seen.end(), false) == seen.end(), "unclaimed IoStore mod blocks");
	}

	static void check_install_files(const fs::path& path, const c_input_file& file, const s_toc& toc,
		std::span<const s_entry> entries, std::stop_token cancel) {
		if (toc.m_partitions != 1 || toc.m_compressed || toc.m_deleted)
			refuse_data("only single-part, uncompressed IoStore sets without deletions can be installed", problem_kind::not_supported);
		const auto pak_path = fs::path(path).replace_extension(L".pak");
		const auto pinned_pak = pin_mod_path(pak_path, false, "missing IoStore mod .pak file");
		const c_input_file pak(pak_path);
		const auto expected = empty_companion_pak();
		if (pak.size() != expected.size() || !std::ranges::equal(pak.read(0, expected.size()), expected))
			refuse_data("only the standard placeholder companion .pak is supported", problem_kind::not_supported);

		require_data(!entries.empty() && entries.size() + 1 == toc.m_chunks, "incomplete IoStore mod index");
		const auto ids = file.read(144, 12ull * toc.m_chunks);
		std::vector<bool> seen(toc.m_chunks);
		std::set<uint64_t> packages, streamed;
		for (const auto& entry : entries) {
			if (cancel.stop_requested())
				return;
			require_data(!seen[entry.m_chunk], "two IoStore files use one chunk");
			seen[entry.m_chunk] = true;
			const auto name = lower(entry.m_path);
			const auto dot = name.rfind('.');
			if (!name.starts_with("silverpalace/content/") || (!name.ends_with(".uasset") && !name.ends_with(".ubulk")) ||
				dot <= name.rfind('/') + 1 || name.find_first_of(". ") != dot || std::ranges::any_of(name, [](unsigned char c) { return c >= 127; }))
				refuse_data("expected a Silver Palace .uasset or .ubulk with a valid Zen package name", problem_kind::not_supported);
			const auto id = package_id("/Game/" + name.substr(content.size(), dot - content.size()));
			const bool bulk = name.ends_with(".ubulk");
			const auto kind = bulk ? chunk_kind::streamed : chunk_kind::package;
			c_reader chunk(ids, 12ull * entry.m_chunk);
			require_data(chunk.read<uint64_t>() == id && chunk.read<uint32_t>() == (static_cast<uint32_t>(kind) << 24),
				"an IoStore chunk id differs from its path");
			require_data((bulk ? streamed : packages).insert(id).second, "duplicate IoStore mod chunk id");
		}
		require_data(std::ranges::includes(packages, streamed), "IoStore bulk data has no package");
		const auto header = static_cast<uint32_t>(std::find(seen.begin(), seen.end(), false) - seen.begin());
		c_reader chunk(ids, 12ull * header);
		require_data(chunk.read<uint64_t>() == toc.m_container && chunk.read<uint32_t>() == (static_cast<uint32_t>(chunk_kind::container) << 24),
			"expected only the IoStore container header outside the directory");
		const auto data = partition_path(path, 0);
		const auto pinned_data = pin_mod_path(data, false, "missing IoStore mod .ucas file");
		check_ranges(file, toc, c_input_file(data).size(), cancel);
		if (cancel.stop_requested())
			return;
		size_t budget = 4 << 20;
		const auto bytes = read_chunk(path, file, toc, {}, header, budget, cancel, chunk_kind::container);
		if (!cancel.stop_requested())
			check_store(bytes, toc.m_container, std::move(packages));
	}

	static std::vector<std::string> mod_files(const fs::path& toc, std::stop_token cancel, bool install) try {
		if (cancel.stop_requested())
			return {};
		const auto path = local_mod_toc(toc);
		const auto pinned = pin_mod(path);
		const c_input_file file(path);
		const auto header = read_header(file, false);
		auto entries = read_index(file.read(header.m_index, header.m_index_size), header.m_chunks, false, {}, cancel, true);
		if (install && !cancel.stop_requested())
			check_install_files(path, file, header, entries, cancel);
		std::vector<std::string> files;
		files.reserve(entries.size());
		for (auto& entry : entries)
			files.push_back(std::move(entry.m_path));
		return cancel.stop_requested() ? std::vector<std::string>{} : files;
	} catch (const fs::filesystem_error&) {
		refuse_data("cannot access IoStore mod files", problem_kind::no_access);
	} catch (const c_data_error& error) {
		if (error.kind() == problem_kind::game_unreadable)
			refuse_data(error.what(), problem_kind::file_damaged);
		throw;
	}

	std::vector<std::string> list_mod_files(const fs::path& toc, std::stop_token cancel) {
		return mod_files(toc, cancel, false);
	}

	std::vector<std::string> list_install_files(const fs::path& toc, std::stop_token cancel) {
		return mod_files(toc, cancel, true);
	}

	std::vector<s_mod_mesh> read_mod_meshes(const fs::path& toc, std::stop_token cancel, uint32_t partition_count) try {
		if (cancel.stop_requested())
			return {};
		const auto path = local_mod_toc(toc);
		auto pinned = pin_mod(path);
		c_input_file file(path);
		const auto header = read_header(file, false);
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

	static std::vector<byte_buffer> read_packages(const std::vector<s_archive>& sources, std::span<const std::string> packages, std::stop_token cancel) {
		using chunk_id = std::array<uint8_t, 12>;
		struct s_found {
			byte_buffer m_bytes;
			rank m_rank;
			bool m_read = false;
		};
		std::map<chunk_id, s_found> wanted;
		const auto id_of = [](const std::string& package) {
			chunk_id id{};
			const uint64_t hash = package_id(package);
			std::memcpy(id.data(), &hash, sizeof(hash));
			id.back() = 1;
			return id;
		};
		for (const auto& package : packages)
			wanted[id_of(package)];

		// the newest first. the ids are not encrypted, so a newer copy that no key opens is seen and not passed over
		size_t left = wanted.size(), budget = size_t{ 1 } << 30;
		for (const auto& source : sources) {
			if (cancel.stop_requested())
				return {};
			if (source.m_pak)
				continue;
			if (!left && std::ranges::all_of(wanted, [&](const auto& each) { return each.second.m_rank > source.m_rank; }))
				break;
			plain_file(source.m_path);
			c_input_file file(source.m_path);
			const auto toc = read_header(file, true);
			const auto ids = file.read(144, sizeof(chunk_id) * toc.m_chunks);
			c_reader in(ids);
			for (uint32_t i = 0; i < toc.m_chunks; ++i) {
				const auto place = wanted.find(in.read<chunk_id>());
				if (place == wanted.end())
					continue;
				auto& found = place->second;
				if (found.m_read) {
					require_data(found.m_rank != source.m_rank, "a package of the game is there twice with the same priority");
					continue;
				}
				std::optional<c_archive_cipher> cipher;
				if (toc.m_encrypted)
					cipher.emplace(source.m_path, toc.m_guid);
				auto bytes = unlocked(toc.m_encrypted, [&] {
					auto read = read_chunk(source.m_path, file, toc, cipher, i, budget, cancel);
					if (!cancel.stop_requested())
						read_zen(read);
					return read;
				});
				found = { std::move(bytes), source.m_rank, true };
				if (cancel.stop_requested())
					return {};
				--left;
			}
		}
		if (cancel.stop_requested())
			return {};
		if (left && std::ranges::any_of(sources, [](const s_archive& source) { return !source.m_pak; }))
			throw c_missing_package{};
		require_data(!left, "the game has no package archives");
		std::vector<byte_buffer> result;
		for (const auto& package : packages) {
			result.push_back(wanted.at(id_of(package)).m_bytes);
			require_data(read_zen(result.back()).m_package == package, "a package of the game has another name than its id says");
		}
		return result;
	}

	std::vector<byte_buffer> read_packages(const fs::path& root, std::span<const std::string> packages, std::stop_token cancel) {
		constexpr auto updating = "the game is being updated or was a minute ago, try again when that is finished";
		s_changes before;
		const auto changed = [&] {
			s_changes now;
			archives(root, cancel, &now);
			return !cancel.stop_requested() && now != before;
		};
		try {
			const auto sources = archives(root, cancel, &before);
			require_data(!before.recent(), updating);
			std::vector<byte_buffer> result;
			try {
				result = read_packages(sources, packages, cancel);
			} catch (const c_data_error&) { // a file that was there a moment ago
				require_data(!changed(), updating);
				throw;
			}
			require_data(!changed(), updating); // else a part could be older than the rest
			return cancel.stop_requested() ? std::vector<byte_buffer>{} : result;
		} catch (const fs::filesystem_error&) {
			refuse_data("the game's archives cannot be listed. If it is being updated, try again when that is finished");
		}
	}

	struct c_packages::s_index {
		struct s_store {
			fs::path m_path;
			s_toc m_toc;
		};
		struct s_row {
			uint64_t m_id;
			uint32_t m_chunk;
			uint16_t m_store; // the first one wins
			chunk_kind m_kind;

			bool operator<(const s_row& other) const { return std::tie(m_id, m_kind, m_store) < std::tie(other.m_id, other.m_kind, other.m_store); }
		};
		std::vector<s_store> m_stores;
		std::vector<s_row> m_rows; // sorted

		const s_row* find(std::string_view package, chunk_kind kind) const {
			const auto id = package_id(package);
			const auto row = std::lower_bound(m_rows.begin(), m_rows.end(), s_row{ id, 0, 0, kind });
			return row != m_rows.end() && row->m_id == id && row->m_kind == kind ? &*row : nullptr;
		}
	};

	c_packages::c_packages(std::span<const fs::path> mods, const fs::path& game, std::stop_token cancel) : m_index(std::make_unique<s_index>()) {
		auto& stores = m_index->m_stores;
		for (const auto& mod : mods)
			stores.push_back({ local_mod_toc(mod), {} });
		const size_t own = stores.size();
		try {
			if (!game.empty())
				for (const auto& source : archives(game, cancel))
					if (!source.m_pak)
						stores.push_back({ source.m_path, {} });
		} catch (const fs::filesystem_error&) {
			refuse_data("the game's archives cannot be listed. If it is being updated, try again when that is finished");
		}
		require_data(stores.size() <= UINT16_MAX, "too many package archives");

		std::vector<std::vector<s_index::s_row>> found(stores.size());
		constexpr uint32_t threads = 8; // they wait for the drive most of the time
		in_parallel(stores.size(), threads, cancel, [&](size_t i) {
			try {
				auto& [path, toc] = stores[i];
				plain_file(path);
				c_input_file file(path);
				toc = read_header(file, i >= own);
				const auto ids = file.read(144, size_t{ 12 } * toc.m_chunks);
				c_reader in(ids);
				for (uint32_t chunk = 0; chunk < toc.m_chunks; ++chunk) {
					const auto id = in.read<uint64_t>();
					const auto number = in.read<uint32_t>(); // of several streamed files and, in the last byte, the kind
					const auto kind = static_cast<chunk_kind>(number >> 24);
					if ((kind == chunk_kind::package || kind == chunk_kind::streamed) && !(number & 0xffffff))
						found[i].push_back({ id, chunk, static_cast<uint16_t>(i), kind });
				}
			} catch (const c_data_error&) {
				found[i].clear(); // as if it was not there, only a picture depends on it
			}
		});
		auto& rows = m_index->m_rows;
		size_t count = 0;
		for (const auto& each : found)
			count += each.size();
		rows.reserve(count);
		for (auto& each : found)
			rows.insert(rows.end(), each.begin(), each.end());
		std::sort(rows.begin(), rows.end());
	}

	c_packages::~c_packages() = default;

	bool c_packages::has(std::string_view package) const { return m_index->find(package, chunk_kind::package) != nullptr; }

	static byte_buffer read_row(const c_packages::s_index& index, const c_packages::s_index::s_row* row, s_range part, std::stop_token cancel) {
		if (!row)
			refuse_data("a package is in none of the archives", problem_kind::file_missing);
		const auto& [path, toc] = index.m_stores[row->m_store];
		std::optional<c_archive_cipher> cipher;
		if (toc.m_encrypted)
			cipher.emplace(path, toc.m_guid);
		const c_input_file file(path);
		size_t budget = max_package;
		return read_chunk(path, file, toc, cipher, row->m_chunk, budget, cancel, row->m_kind, part);
	}

	byte_buffer c_packages::read(std::string_view package, std::stop_token cancel) const {
		return read_row(*m_index, m_index->find(package, chunk_kind::package), {}, cancel);
	}

	byte_buffer c_packages::read_streamed(std::string_view package, uint64_t offset, uint64_t size, std::stop_token cancel) const {
		return read_row(*m_index, m_index->find(package, chunk_kind::streamed), { offset, size }, cancel);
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
