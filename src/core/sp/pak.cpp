// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/pak.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <bcrypt.h>
#include <limits>
#include <optional>
#include <set>
#include <miniz.h>

#include "core/game/input_file.h"
#include "core/game/oodle.h"
#include "core/sp/archive_cipher.h"
#include "core/sp/zen.h"

namespace rt_meshtool::sp {
	namespace {
		constexpr size_t footer_size = 221;
		constexpr size_t largest_index = 128 << 20;
		constexpr size_t largest_package = 128 << 20;
		constexpr size_t most_entries = 2'000'000;
		constexpr std::string_view content = "SilverPalace/Content/";
		constexpr std::string_view hero = "SilverPalace/Content/ArtRes/CharRes/Hero/";

		constexpr uint64_t aes_size(uint64_t size) {
			return (size + 15) & ~uint64_t{ 15 };
		}

		struct s_range {
			uint64_t m_offset = 0;
			uint64_t m_size = 0;
			byte_view m_hash;
		};

		struct s_entry {
			uint64_t m_offset = 0;
			uint64_t m_size = 0;
			uint64_t m_raw = 0;
			uint32_t m_method = 0;
			uint32_t m_block_size = 0;
			uint32_t m_count = 0;
			bool m_encrypted = false;
			std::vector<uint64_t> m_lengths;

			uint64_t stored_size(uint64_t length) const { return m_encrypted ? aes_size(length) : length; }

			size_t header_size() const { return 53 + (m_method ? 4 + 16 * m_count : 0); }
		};
	}

	static std::string folded(std::string text) {
		for (char& each : text)
			if (each >= 'A' && each <= 'Z')
				each += 'a' - 'A';
		return text;
	}

	static std::string read_name(c_reader& in) {
		const auto count = in.read<int32_t>();
		require_data(count >= -4096 && count <= 4096, "a Pak path is too long");
		if (!count)
			return {};
		std::string text;
		if (count > 0) {
			const auto bytes = in.view(count);
			text.assign(bytes.begin(), bytes.end());
		} else {
			const auto wide = in.list<wchar_t>(-count);
			text.resize(3 * wide.size());
			const int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), -count, text.data(), static_cast<int>(text.size()), nullptr, nullptr);
			require_data(length > 0, "a Pak path is not valid UTF-16");
			text.resize(length);
		}
		require_data(text.find('\0') == text.size() - 1, "a Pak path is not terminated correctly");
		text.pop_back();
		std::replace(text.begin(), text.end(), '\\', '/');
		return text;
	}

	static std::string directory(std::string_view path, bool mount) {
		if (mount && path.starts_with("../../../"))
			path.remove_prefix(9);
		std::string result;
		while (!path.empty()) {
			const auto end = path.find('/');
			const auto part = path.substr(0, end);
			require_data(part != ".." && part.find(':') == part.npos, "a Pak path is outside its mount");
			if (!part.empty() && part != ".") {
				result.append(part);
				result += '/';
			}
			if (end == path.npos)
				break;
			path.remove_prefix(end + 1);
		}
		return result;
	}

	static s_range read_range(c_reader& in, uint64_t begin, uint64_t end, bool encrypted) {
		const auto offset = in.read<uint64_t>();
		const auto size = in.read<uint64_t>();
		require_data(offset >= begin && offset <= end && size && size <= end - offset, "a Pak index is outside the archive");
		require_data(!encrypted || size % 16 == 0, "an encrypted Pak index has an incomplete block");
		return { offset, size, in.view(20) };
	}

	static byte_buffer read_index(const c_input_file& file, const s_range& range, const std::optional<c_archive_cipher>& cipher) {
		auto data = file.read(range.m_offset, range.m_size);
		if (cipher) {
			cipher->decrypt(data);
			// UE includes the alignment bytes in the index checksum.
			std::array<uint8_t, 20> hash{};
			if (!BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA1_ALG_HANDLE, nullptr, 0, data.data(), static_cast<ULONG>(data.size()),
				hash.data(), static_cast<ULONG>(hash.size()))))
				refuse_data("windows could not check the Pak index", problem_kind::internal);
			require_data(std::equal(hash.begin(), hash.end(), range.m_hash.begin()), "the decrypted Pak index checksum differs");
		}
		return data;
	}

	// The compact table stores lengths. The full records (also at each payload) store pairs relative to the record, not the archive.
	static s_entry read_entry(c_reader& in, bool compact) {
		s_entry entry;
		if (compact) {
			const auto bits = in.read<uint32_t>();
			entry.m_encrypted = (bits & (1u << 22)) != 0;
			entry.m_count = (bits >> 6) & 0xffff;
			entry.m_method = (bits >> 23) & 63;
			entry.m_block_size = (bits & 63) == 63 ? in.read<uint32_t>() : (bits & 63) << 11;
			entry.m_offset = bits & (1u << 31) ? in.read<uint32_t>() : in.read<uint64_t>();
			entry.m_raw = bits & (1u << 30) ? in.read<uint32_t>() : in.read<uint64_t>();
			entry.m_size = entry.m_raw;
			if (entry.m_method)
				entry.m_size = bits & (1u << 29) ? in.read<uint32_t>() : in.read<uint64_t>();
		} else {
			entry.m_offset = in.read<uint64_t>();
			entry.m_size = in.read<uint64_t>();
			entry.m_raw = in.read<uint64_t>();
			entry.m_method = in.read<uint32_t>();
			in.skip(20);
			if (entry.m_method)
				entry.m_count = in.read<uint32_t>();
		}
		require_data(entry.m_method <= 5 && (entry.m_method != 0) == (entry.m_count != 0) && entry.m_count <= 65535,
			"a Pak compression table is invalid");
		const auto header = entry.header_size();
		constexpr auto max_entry_size = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
		require_data(entry.m_size <= max_entry_size && entry.m_raw <= max_entry_size, "a Pak entry size is invalid");
		// Full records put the encryption flag after the block table. Encrypted compact records include even a single length.
		const size_t stride = compact ? (entry.m_count > 1 || entry.m_encrypted ? 4 : 0) : 16;
		c_reader blocks(in.view(entry.m_count * stride));
		if (!compact) {
			const auto flags = in.read<uint8_t>();
			require_data(flags <= 1, "a Pak entry has unknown flags");
			entry.m_encrypted = flags != 0;
			entry.m_block_size = in.read<uint32_t>();
		}
		uint64_t used = 0;
		for (uint32_t i = 0; i < entry.m_count; ++i) {
			uint64_t length = entry.m_size;
			if (!compact) {
				const auto start = blocks.read<uint64_t>();
				const auto end = blocks.read<uint64_t>();
				require_data(start == header + used && end > start, "a Pak block is out of order");
				length = end - start;
			} else if (stride) {
				length = blocks.read<uint32_t>();
			}
			require_data(length && length <= entry.m_size - used, "a Pak block is outside its entry");
			entry.m_lengths.push_back(length);
			used += entry.stored_size(length);
			require_data(used <= entry.m_size, "Pak block padding is outside its entry");
		}
		// A single block has no following boundary; its compact size field may be zero.
		if (entry.m_count == 1)
			entry.m_block_size = static_cast<uint32_t>(entry.m_raw);
		if (entry.m_method)
			require_data(used == entry.m_size && entry.m_raw && entry.m_block_size && (entry.m_raw - 1) / entry.m_block_size + 1 == entry.m_count,
				"a Pak block table does not cover its entry");
		else
			require_data(entry.m_size == entry.m_raw, "a stored Pak entry has unequal sizes");
		return entry;
	}

	static byte_buffer payload(const c_input_file& file, const s_entry& entry, const std::optional<c_archive_cipher>& cipher,
		std::string_view method, std::stop_token cancel) {
		const auto bytes = file.read(entry.m_offset, entry.header_size());
		c_reader header(bytes);
		const auto local = read_entry(header, false);
		require_data(!header.left() && (!local.m_offset || local.m_offset == entry.m_offset) && local.m_size == entry.m_size && local.m_raw == entry.m_raw &&
			local.m_encrypted == entry.m_encrypted && local.m_method == entry.m_method && local.m_block_size == entry.m_block_size && local.m_lengths == entry.m_lengths,
			"a Pak entry differs from its index");
		if (entry.m_encrypted && !cipher)
			refuse_data("an encrypted Pak entry needs a key", problem_kind::not_supported);
		uint64_t offset = entry.m_offset + entry.header_size();
		const auto read_block = [&](uint64_t length) {
			auto block = file.read(offset, entry.stored_size(length));
			offset += block.size();
			if (entry.m_encrypted) {
				cipher->decrypt(block);
				block.resize(length);
			}
			return block;
		};
		if (!entry.m_method)
			return read_block(entry.m_raw);
		if (method != "oodle" && method != "zlib")
			refuse_data("this Pak compression method is not supported", problem_kind::not_supported);
		byte_buffer raw(entry.m_raw);
		size_t done = 0;
		for (const auto length : entry.m_lengths) {
			if (cancel.stop_requested())
				return {};
			const auto block = read_block(length);
			const auto out = std::span(raw).subspan(done, std::min<size_t>(entry.m_block_size, raw.size() - done));
			if (method == "oodle") {
				unpack_oodle(block, out);
			} else {
				auto packed_size = static_cast<mz_ulong>(length);
				auto raw_size = static_cast<mz_ulong>(out.size());
				require_data(mz_uncompress2(out.data(), &raw_size, block.data(), &packed_size) == MZ_OK && raw_size == out.size() && packed_size == length,
					"cannot unpack a Pak Zlib block");
			}
			done += out.size();
		}
		return raw;
	}

	std::vector<s_asset> read_pak(const std::filesystem::path& pak, std::stop_token cancel, std::span<const std::string> stems) {
		if (cancel.stop_requested())
			return {};
		const c_input_file file(pak);
		require_data(file.size() >= footer_size, "a Pak has no complete footer");
		const auto end = file.size() - footer_size;
		const auto tail = file.read(end, footer_size);
		c_reader footer(tail);
		const auto guid = footer.view(16);
		const auto encrypted = footer.read<uint8_t>();
		require_data(footer.read<uint32_t>() == 0x5a6f12e1, "a Pak has no v11 signature");
		if (footer.read<uint32_t>() != 11)
			refuse_data("only Pak version 11 is supported", problem_kind::not_supported);
		require_data(encrypted <= 1, "invalid Pak index encryption flag");
		std::optional<c_archive_cipher> cipher;
		if (encrypted)
			cipher.emplace(pak, guid);
		const auto primary = read_range(footer, 0, end, encrypted != 0);
		std::array<std::string, 6> methods;
		for (size_t i = 1; i < methods.size(); ++i)
			methods[i] = folded(c_reader(footer.view(32)).text_to_zero());

		require_data(primary.m_size <= largest_index, "a Pak index is too large");
		const auto index = read_index(file, primary, cipher);
		c_reader in(index);
		const auto mount = directory(read_name(in), true);
		const auto count = in.read<uint32_t>();
		require_data(count <= most_entries, "too many Pak entries");
		in.skip(8); // path hash seed
		const auto secondary = primary.m_offset + primary.m_size;
		s_range hashes;
		const auto has_hashes = in.read<uint32_t>();
		require_data(has_hashes <= 1, "invalid Pak path hash flag");
		if (has_hashes)
			hashes = read_range(in, secondary, end, encrypted != 0);
		if (in.read<uint32_t>() != 1)
			refuse_data("a Pak needs a full directory index", problem_kind::not_supported);
		const auto names = read_range(in, secondary, end, encrypted != 0);
		require_data(names.m_size <= largest_index && (hashes.m_offset + hashes.m_size <= names.m_offset || names.m_offset + names.m_size <= hashes.m_offset),
			"the Pak directory is too large or overlaps another index");

		// File locations must point at actual record starts, not just somewhere inside the table.
		const auto encoded = in.view(in.read<uint32_t>());
		c_reader entries(encoded);
		std::vector<size_t> positions;
		const auto check_entry = [&](const s_entry& entry) {
			require_data(entry.m_offset <= primary.m_offset && entry.header_size() <= primary.m_offset - entry.m_offset &&
				entry.stored_size(entry.m_size) <= primary.m_offset - entry.m_offset - entry.header_size(), "a Pak entry extends into its index");
		};
		while (entries.left()) {
			if (cancel.stop_requested())
				return {};
			require_data(positions.size() < count, "too many compact Pak entries");
			positions.push_back(entries.position());
			check_entry(read_entry(entries, true));
		}
		const auto compact_count = positions.size();
		const auto full_count = in.read<uint32_t>();
		require_data(full_count <= count - compact_count, "too many full Pak entries");
		for (uint32_t i = 0; i < full_count; ++i) {
			if (cancel.stop_requested())
				return {};
			positions.push_back(in.position());
			check_entry(read_entry(in, false));
		}
		const size_t max_padding = encrypted ? 15 : 0;
		require_data(in.left() <= max_padding, "unexpected data after the Pak entries");

		std::set<std::string> wanted;
		for (const auto& stem : stems) {
			if (cancel.stop_requested())
				return {};
			wanted.insert(folded(stem));
		}
		const auto listing = read_index(file, names, cipher);
		c_reader dirs(listing);
		const auto folders = dirs.read<uint32_t>();
		require_data(folders <= most_entries && folders <= dirs.left() / 8, "invalid Pak directory count");
		const auto prefix = folded(std::string(hero));
		std::vector<bool> visited(positions.size());
		std::vector<s_asset> result;
		size_t files = 0;
		size_t live = 0;
		size_t budget = size_t{ 2 } << 30;
		size_t metadata = 0;
		for (uint32_t d = 0; d < folders; ++d) {
			if (cancel.stop_requested())
				return {};
			auto folder = mount + directory(read_name(dirs), false);
			const bool selected = folded(folder).starts_with(prefix);
			if (selected)
				folder.replace(0, hero.size(), hero);
			const auto children = dirs.read<uint32_t>();
			require_data(children <= count - files && children <= dirs.left() / 8, "invalid Pak directory size");
			files += children;
			for (uint32_t i = 0; i < children; ++i) {
				if (cancel.stop_requested())
					return {};
				const auto name = read_name(dirs);
				require_data(!name.empty() && name.find_first_of("/:") == name.npos && name != "." && name != "..", "invalid Pak filename");
				const auto location = dirs.read<int32_t>();
				if (location == std::numeric_limits<int32_t>::min())
					continue; // deletion marker
				size_t slot;
				if (location >= 0) {
					const auto offset = static_cast<size_t>(location);
					const auto last = positions.begin() + compact_count;
					const auto found = std::lower_bound(positions.begin(), last, offset);
					require_data(found != last && *found == offset, "invalid compact Pak entry location");
					slot = found - positions.begin();
				} else {
					slot = compact_count + static_cast<size_t>(-location - 1);
					require_data(slot < positions.size(), "invalid full Pak entry location");
				}
				require_data(!visited[slot], "a Pak entry is listed twice");
				visited[slot] = true;
				++live;
				if (!selected)
					continue;
				auto stem = folded(name);
				if (!stem.ends_with(".uasset"))
					continue;
				stem.resize(stem.size() - 7);
				if (!hero_asset_stem(stem) || (!wanted.empty() && !wanted.contains(stem)))
					continue;

				require_data(result.size() < 65536, "too many Pak hero packages");
				s_asset asset;
				asset.m_path = folder + name;
				asset.m_package.m_package = "/Game/" + folder.substr(content.size()) + name.substr(0, stem.size());
				if (!wanted.empty()) {
					const bool compact = slot < compact_count;
					c_reader record(compact ? encoded : byte_view(index), positions[slot]);
					const auto entry = read_entry(record, compact);
					const auto cost = std::max(entry.stored_size(entry.m_size), entry.m_raw);
					require_data(cost <= largest_package && cost <= budget, "too much Pak package data");
					budget -= cost;
					if (entry.m_encrypted && !cipher)
						cipher.emplace(pak, guid);
					const auto bytes = payload(file, entry, cipher, methods[entry.m_method], cancel);
					if (cancel.stop_requested())
						return {};
					auto package = read_zen(bytes);
					require_data(folded(package.m_package) == folded(asset.m_package.m_package), "a Pak package name differs from its path");
					asset.m_package = std::move(package);
				}
				metadata += sizeof(asset) + asset.m_path.capacity() + zen_metadata_size(asset.m_package);
				require_data(metadata <= largest_index, "too much Pak hero metadata");
				result.push_back(std::move(asset));
			}
		}
		require_data(files == count && live == positions.size() && dirs.left() <= max_padding, "the Pak directory and entry counts differ");
		if (cancel.stop_requested())
			return {};
		return result;
	}
}
