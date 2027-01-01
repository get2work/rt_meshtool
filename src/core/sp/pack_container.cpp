// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/pack_container.h"

#include <algorithm>
#include <map>
#include <optional>

#include "core/game/hash.h"
#include "core/sp/pack_hash.h"
#include "core/sp/zen.h"

namespace rt_meshtool::sp {
	namespace {
		using chunk_id = std::array<uint8_t, 12>;
		enum class chunk_kind : uint8_t { package = 1, bulk = 2, header = 6 };

		constexpr size_t block_size = 0x10000;
		constexpr uint32_t none = UINT32_MAX;
		constexpr uint32_t pakchunk = 2; // the number in the file name
		constexpr uint64_t fnv_start = 0xcbf29ce484222325, fnv_prime = 0x100000001b3;
		constexpr std::string_view mount_point = "../../../", game_root = "/Game/";

		struct s_chunk {
			chunk_id m_id;
			byte_view m_data;
			std::string m_path; // empty for the container header
			uint64_t m_offset = 0; // in the unpacked data, always at the start of a block
		};

		chunk_id make_id(uint64_t value, chunk_kind kind) {
			chunk_id id{};
			std::memcpy(id.data(), &value, sizeof(value));
			id.back() = static_cast<uint8_t>(kind);
			return id;
		}

		uint64_t id_hash(const chunk_id& id, uint64_t start = fnv_start) {
			for (const uint8_t each : id)
				start = (start * fnv_prime) ^ each;
			return start;
		}

		// ascii, with its length and a zero
		void write_text(c_writer& out, std::string_view text) {
			out.write(static_cast<int32_t>(text.size() + 1));
			out.add(text);
			out.write(uint8_t{ 0 });
		}

		template <size_t bytes>
		void write_big(c_writer& out, uint64_t value) {
			for (size_t i = bytes; i-- > 0;)
				out.write(static_cast<uint8_t>(value >> 8 * i));
		}

		template <size_t bytes>
		void write_little(c_writer& out, uint64_t value) {
			for (size_t i = 0; i < bytes; ++i)
				out.write(static_cast<uint8_t>(value >> 8 * i));
		}

		// version 4: what each package imports, and nothing else
		byte_buffer container_header(uint64_t container, const std::map<uint64_t, std::vector<uint64_t>>& packages) {
			c_writer entries, imports;
			for (const auto& [id, imported] : packages) {
				const size_t from_here = entries.size();
				const auto count = static_cast<uint32_t>(imported.size());
				entries.write(count);
				entries.write(static_cast<uint32_t>(count ? 16 * packages.size() + imports.size() - from_here : 0));
				entries.zeros(8); // shader maps
				imports.list<uint64_t>(imported);
			}
			c_writer out;
			out.add("nCoI");
			out.write<uint32_t>(4);
			out.write(container);
			out.write(static_cast<uint32_t>(packages.size()));
			for (const auto& each : packages)
				out.write(each.first);
			out.write(static_cast<uint32_t>(entries.size() + imports.size()));
			out.add(entries.take());
			out.add(imports.take());
			out.zeros(20); // optional packages and their entries, redirected names, localised packages, redirects
			out.write(pakchunk);
			out.zeros(8);  // deleted packages, soft references
			return out.take();
		}

		struct s_folder { uint32_t m_name = none, m_child = none, m_next = none, m_file = none; };
		struct s_file { uint32_t m_name, m_next, m_chunk; };

		byte_buffer directory_index(std::span<const s_chunk* const> chunks) {
			std::vector<std::string> texts;
			std::vector<s_folder> folders(1);
			std::vector<s_file> files;
			std::map<std::string, uint32_t, std::less<>> known{ { "", 0 } };
			const auto number = [&](std::string_view text) {
				const auto found = std::ranges::find(texts, text);
				const auto place = static_cast<uint32_t>(found - texts.begin());
				if (found == texts.end())
					texts.emplace_back(text);
				return place;
			};
			for (uint32_t i = 0; i < chunks.size(); ++i) {
				const std::string_view path = chunks[i]->m_path;
				if (path.empty())
					continue;
				uint32_t folder = 0;
				size_t start = 0;
				for (size_t end; (end = path.find('/', start)) != path.npos; start = end + 1) {
					const auto [place, fresh] = known.try_emplace(std::string(path.substr(0, end + 1)), static_cast<uint32_t>(folders.size()));
					if (fresh) {
						folders.push_back({ number(path.substr(start, end - start)), none, folders[folder].m_child, none });
						folders[folder].m_child = place->second;
					}
					folder = place->second;
				}
				files.push_back({ number(path.substr(start)), folders[folder].m_file, i });
				folders[folder].m_file = static_cast<uint32_t>(files.size() - 1);
			}
			c_writer out;
			write_text(out, mount_point);
			out.write(static_cast<uint32_t>(folders.size()));
			out.list<s_folder>(folders);
			out.write(static_cast<uint32_t>(files.size()));
			out.list<s_file>(files);
			out.write(static_cast<uint32_t>(texts.size()));
			for (const auto& text : texts)
				write_text(out, text);
			return out.take();
		}

		struct s_order {
			std::vector<int32_t> m_seeds;
			std::vector<uint32_t> m_slots;    // the chunk in each place of the table
			std::vector<int32_t> m_overflow;  // places that only a plain search finds
		};

		// a hash without collisions as the engine's own writer makes it. two chunks that share the low bit need the overflow
		s_order perfect_hash(std::span<const s_chunk> chunks) {
			const size_t count = chunks.size();
			s_order order{ std::vector<int32_t>((std::max)((count + 1) / 2, size_t{ 1 })), std::vector<uint32_t>(count, none), {} };
			auto& slots = order.m_slots;
			const auto first_free = [&] { return static_cast<uint32_t>(std::ranges::find(slots, none) - slots.begin()); };

			struct s_bucket { uint64_t m_number; std::vector<uint32_t> m_chunks; };
			std::vector<s_bucket> buckets; // in the order of their first chunk
			for (uint32_t i = 0; i < count; ++i) {
				const uint64_t number = id_hash(chunks[i].m_id) % order.m_seeds.size();
				auto found = std::ranges::find(buckets, number, &s_bucket::m_number);
				if (found == buckets.end())
					found = buckets.insert(buckets.end(), { number, {} });
				found->m_chunks.push_back(i);
			}
			std::ranges::stable_sort(buckets, std::ranges::greater{}, [](const s_bucket& bucket) { return bucket.m_chunks.size(); });
			std::vector<uint32_t> left_over;
			for (const auto& [number, members] : buckets) {
				auto& seed = order.m_seeds[number];
				if (members.size() == 1) {
					const uint32_t slot = first_free();
					slots[slot] = members[0];
					seed = -static_cast<int32_t>(slot) - 1;
					continue;
				}
				constexpr int32_t most_seeds = 1 << 12;
				for (int32_t tried = 1; tried < most_seeds && !seed; ++tried) {
					std::vector<uint64_t> wanted;
					for (const uint32_t each : members) {
						const uint64_t slot = id_hash(chunks[each].m_id, static_cast<uint64_t>(tried)) % count;
						if (slots[slot] != none || std::ranges::find(wanted, slot) != wanted.end())
							break;
						wanted.push_back(slot);
					}
					if (wanted.size() != members.size())
						continue;
					for (size_t i = 0; i < members.size(); ++i)
						slots[wanted[i]] = members[i];
					seed = tried;
				}
				if (!seed) {
					left_over.insert(left_over.end(), members.begin(), members.end());
					seed = -static_cast<int32_t>(count) - 1;
				}
			}
			for (const uint32_t each : left_over) {
				const uint32_t slot = first_free();
				order.m_overflow.push_back(static_cast<int32_t>(slot));
				slots[slot] = each;
			}
			return order;
		}

		// what the engine looks for beside each .utoc: an archive with one small file that nobody reads
		byte_buffer companion_pak() {
			constexpr std::string_view name = "IoStoreEmptyPakPlaceholder.txt", text = "IoStore companion pak.\r\n\r";
			const byte_view content(reinterpret_cast<const uint8_t*>(text.data()), text.size());
			uint64_t path_hash = fnv_start;
			for (const char c : name) // of the small letters, as utf-16
				for (const uint8_t byte : { static_cast<uint8_t>(c >= 'A' && c <= 'Z' ? c + 'a' - 'A' : c), uint8_t{ 0 } })
					path_hash = (path_hash ^ byte) * fnv_prime;

			c_writer out;
			out.zeros(8); // offset
			out.write(uint64_t{ text.size() });
			out.write(uint64_t{ text.size() });
			out.zeros(4); // not compressed
			out.list<uint8_t>(sha1(content));
			out.zeros(5); // not encrypted, no block size
			out.add(text);
			const uint64_t index_at = out.size();

			c_writer hashed;
			hashed.write<int32_t>(1);
			hashed.write(path_hash);
			hashed.zeros(8); // the entry, no deleted ones
			c_writer full;
			full.write<int32_t>(1);
			write_text(full, "/");
			full.write<int32_t>(1);
			write_text(full, name);
			full.zeros(4);

			constexpr uint64_t index_size = 4 + mount_point.size() + 1 + 4 + 8 + 2 * (4 + 8 + 8 + 20) + 4 + 12 + 4;
			c_writer index;
			write_text(index, mount_point);
			index.write<int32_t>(1);
			index.zeros(8); // seed of the path hash
			c_writer tail;
			for (auto* const part : { &hashed, &full }) {
				const auto bytes = part->take();
				index.write<uint32_t>(1);
				index.write(index_at + index_size + tail.size());
				index.write(uint64_t{ bytes.size() });
				index.list<uint8_t>(sha1(bytes));
				tail.add(bytes);
			}
			index.write<int32_t>(12);
			index.write<uint32_t>(0xe0000000); // offset and sizes with 32 bits, not compressed
			index.zeros(4);
			index.write(static_cast<uint32_t>(text.size()));
			index.zeros(4);
			const auto bytes = index.take();
			require_data(bytes.size() == index_size, "the index of the companion file has another size than planned");
			out.add(bytes);
			out.add(tail.take());
			out.zeros(17); // no key
			out.write<uint32_t>(0x5a6f12e1);
			out.write<uint32_t>(11);
			out.write(index_at);
			out.write(index_size);
			out.list<uint8_t>(sha1(bytes));
			out.zeros(160); // no compression methods
			return out.take();
		}
	}

	byte_view empty_companion_pak() {
		static const auto bytes = companion_pak();
		return bytes;
	}

	std::string file_of_package(std::string_view package) {
		require_data(package.starts_with(game_root), "a package is not below the game's content");
		return "SilverPalace/Content/" + std::string(package.substr(game_root.size()));
	}

	s_container_files make_container(std::string_view stem, std::span<const s_cooked_package> packages, std::stop_token cancel) {
		const uint64_t container = package_id(stem);
		std::vector<s_chunk> chunks;
		std::map<uint64_t, std::vector<uint64_t>> imports;
		for (const auto& each : packages) {
			if (cancel.stop_requested())
				return {};
			const auto package = read_zen(each.m_bytes);
			require_data(package.m_package == each.m_package, "a package calls itself something else");
			const uint64_t id = package_id(each.m_package);
			const auto [place, fresh] = imports.try_emplace(id);
			require_data(fresh, "two packages have the same id");
			for (const auto& name : package.m_imports)
				place->second.push_back(package_id(name));
			const auto path = file_of_package(each.m_package);
			chunks.push_back({ make_id(id, chunk_kind::package), each.m_bytes, path + ".uasset" });
			if (!each.m_bulk.empty())
				chunks.push_back({ make_id(id, chunk_kind::bulk), each.m_bulk, path + ".ubulk" });
		}
		const auto header = container_header(container, imports);
		chunks.push_back({ make_id(container, chunk_kind::header), header, {} }); // the last one, as in the game's

		c_writer data, blocks;
		size_t total = 0, block_count = 0;
		for (const auto& chunk : chunks)
			total += chunk.m_data.size() + 16 * (chunk.m_data.size() / block_size + 1);
		require_data(total < size_t{ 1 } << 32, "the packages are too large for one container");
		data.reserve(total);
		for (auto& chunk : chunks) {
			if (cancel.stop_requested())
				return {};
			chunk.m_offset = block_count * block_size;
			for (size_t at = 0; at < chunk.m_data.size(); at += block_size, ++block_count) {
				const auto part = chunk.m_data.subspan(at, (std::min)(block_size, chunk.m_data.size() - at));
				write_little<5>(blocks, data.size());
				write_little<3>(blocks, part.size());
				write_little<3>(blocks, part.size());
				write_little<1>(blocks, 0); // not compressed
				data.add(part);
				data.align(16); // the game reads whole units of 16 bytes
			}
		}

		const auto order = perfect_hash(chunks);
		std::vector<const s_chunk*> sorted;
		for (const uint32_t each : order.m_slots)
			sorted.push_back(&chunks[each]);
		const auto index = directory_index(sorted);
		c_writer toc;
		toc.add("-==--==--==--==-");
		toc.write<uint32_t>(7); // version
		for (const size_t value : { size_t{ 144 }, chunks.size(), block_count, size_t{ 12 }, size_t{ 0 }, size_t{ 32 }, block_size, index.size(), size_t{ 1 } })
			toc.write(static_cast<uint32_t>(value));
		toc.write(container);
		toc.zeros(16); // no key
		toc.write<uint32_t>(8); // with a directory index
		toc.write(static_cast<uint32_t>(order.m_seeds.size()));
		toc.write(UINT64_MAX); // never split
		toc.write(static_cast<uint32_t>(order.m_overflow.size()));
		// number, hash and sha-1 of the deleted chunks: what there is for none
		toc.zeros(4);
		toc.write(fnv_start);
		toc.list<uint8_t>(sha1({}));
		toc.zeros(12);
		for (const auto* chunk : sorted)
			toc.write(chunk->m_id);
		for (const auto* chunk : sorted) {
			write_big<5>(toc, chunk->m_offset);
			write_big<5>(toc, chunk->m_data.size());
		}
		toc.list<int32_t>(order.m_seeds);
		toc.list<int32_t>(order.m_overflow);
		toc.add(blocks.take());
		toc.add(index);
		for (const auto* chunk : sorted) {
			if (cancel.stop_requested())
				return {};
			toc.write(chunk_hash(chunk->m_data));
			toc.zeros(13); // the rest of the hash, and not compressed
		}
		return { companion_pak(), toc.take(), data.take() };
	}
}
