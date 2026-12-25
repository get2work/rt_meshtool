// SPDX-License-Identifier: GPL-3.0-or-later
// The layout is from AnimeStudio (MIT), see THIRD_PARTY.md.
#include "core/game/container.h"

#include <algorithm>
#include <limits>

#include "core/game/lz4.h"
#include "core/game/oodle.h"
#include "core/unity/serialized_file.h"

namespace rt_meshtool {
	namespace {
		constexpr std::array<uint8_t, 4> magic = { 'B', 'l', 'b', 3 };
		constexpr uint32_t supported_version = 5;
		constexpr uint32_t largest_block_shift = 24;              // the game has 18
		constexpr size_t largest_content = size_t{ 1 } << 30;     // the game's largest has half of that
		constexpr uint8_t written_compression = 9;

		struct s_container_start {
			std::array<uint8_t, 4> m_magic{};
			uint32_t m_header_size = 0;
			uint32_t m_version = 0;
			container_nonce m_nonce{};
		};
		static_assert(sizeof(s_container_start) == container_start_size);

		// each table is found by its distance from the field that names it
		struct s_header_fields {
			uint32_t m_total_size = 0;
			uint32_t m_last_raw_size = 0;
			uint32_t m_unknown = 0;
			int32_t m_blob_offset = 0;
			uint32_t m_blob_size = 0;
			uint8_t m_compression = 0;
			uint8_t m_block_shift = 0;
			std::array<uint8_t, 2> m_padding{};
			uint32_t m_block_count = 0;
			uint32_t m_file_count = 0;
			int64_t m_blocks = 0;
			int64_t m_files = 0;
			int64_t m_flags = 0;
		};
		static_assert(sizeof(s_header_fields) == 56);

		struct s_file_entry {
			uint32_t m_offset = 0;
			uint32_t m_size = 0;
			int64_t m_name = 0;
		};
		static_assert(sizeof(s_file_entry) == 16);
	}

	static c_reader reader_at(byte_view header, size_t field, int64_t distance) {
		const int64_t position = static_cast<int64_t>(field) + distance;
		require_data(distance > -static_cast<int64_t>(header.size()) && distance < static_cast<int64_t>(header.size()) && position >= 0, "a table of a bundle is outside its header");
		return c_reader(header, static_cast<size_t>(position));
	}

	static s_container_start read_start(byte_view start) {
		const auto read = c_reader(start).read<s_container_start>();
		require_data(read.m_magic == magic, "there is no bundle at this place");
		require_data(read.m_version == supported_version, "a bundle has an unknown version");
		return read;
	}

	size_t s_container::data_offset() const {
		return container_start_size + m_header_size;
	}

	size_t s_container::size() const {
		return data_offset() + (m_blocks.empty() ? 0 : m_blocks.back().m_end);
	}

	size_t s_container::content_size() const {
		return m_blocks.empty() ? 0 : ((m_blocks.size() - 1) << m_block_shift) + m_blocks.back().m_raw_size;
	}

	size_t container_head_size(byte_view start, size_t most) {
		const size_t size = container_start_size + read_start(start).m_header_size;
		require_data(size <= most, "the header of a bundle is longer than its file");
		return size;
	}

	s_container parse_container(byte_view head) {
		const auto start = read_start(head);
		c_reader whole(head, container_start_size);
		const auto stored = whole.view(start.m_header_size);
		byte_buffer header(stored.begin(), stored.end());
		decrypt(start.m_nonce, header);

		const auto fields = c_reader(header).read<s_header_fields>();
		require_data(fields.m_block_shift <= largest_block_shift && fields.m_block_count, "the header of a bundle is damaged");
		s_container container;
		container.m_version = start.m_version;
		container.m_nonce = start.m_nonce;
		container.m_header_size = start.m_header_size;
		container.m_total_size = fields.m_total_size;
		container.m_unknown = fields.m_unknown;
		container.m_blob_offset = fields.m_blob_offset;
		container.m_blob_size = fields.m_blob_size;
		container.m_compression = fields.m_compression;
		container.m_block_shift = fields.m_block_shift;

		const uint32_t raw_size = 1u << fields.m_block_shift;
		uint32_t end = 0;
		for (const uint32_t each : reader_at(header, offsetof(s_header_fields, m_blocks), fields.m_blocks).list<uint32_t>(fields.m_block_count)) {
			require_data(each >= end, "the blocks of a bundle are out of order");
			container.m_blocks.push_back({ each, raw_size });
			end = each;
		}
		require_data(fields.m_last_raw_size <= raw_size, "the last block of a bundle is larger than the others");
		container.m_blocks.back().m_raw_size = fields.m_last_raw_size;
		const size_t content = container.content_size();
		require_data(content <= largest_content, "a bundle is larger than expected");

		auto entries = reader_at(header, offsetof(s_header_fields, m_files), fields.m_files);
		for (uint32_t i = 0; i < fields.m_file_count; ++i) {
			const size_t position = entries.position();
			const auto entry = entries.read<s_file_entry>();
			require_data(entry.m_offset <= content && entry.m_size <= content - entry.m_offset, "a file of a bundle is outside of it");
			const uint32_t flags = reader_at(header, offsetof(s_header_fields, m_flags) + i / 32 * sizeof(uint32_t), fields.m_flags).read<uint32_t>();
			auto name = reader_at(header, position + offsetof(s_file_entry, m_name), entry.m_name).text_to_zero();
			container.m_files.push_back({ std::move(name), entry.m_offset, entry.m_size, (flags >> (i % 32) & 1) != 0 });
		}
		return container;
	}

	byte_buffer build_container_header(const s_container& container) {
		s_header_fields fields;
		fields.m_total_size = container.m_total_size;
		fields.m_last_raw_size = container.m_blocks.empty() ? 0 : container.m_blocks.back().m_raw_size;
		fields.m_unknown = container.m_unknown;
		fields.m_blob_offset = container.m_blob_offset;
		fields.m_blob_size = container.m_blob_size;
		fields.m_compression = container.m_compression;
		fields.m_block_shift = container.m_block_shift;
		fields.m_block_count = static_cast<uint32_t>(container.m_blocks.size());
		fields.m_file_count = static_cast<uint32_t>(container.m_files.size());

		c_writer out;
		out.write(fields); // written again at the end
		fields.m_blocks = out.size() - offsetof(s_header_fields, m_blocks);
		for (const auto& each : container.m_blocks)
			out.write(each.m_end);
		out.align(8);

		const size_t files = out.size();
		fields.m_files = files - offsetof(s_header_fields, m_files);
		size_t name = files + container.m_files.size() * sizeof(s_file_entry);
		for (const auto& each : container.m_files) {
			const size_t field = out.size() + offsetof(s_file_entry, m_name);
			out.write(s_file_entry{ each.m_offset, each.m_size, static_cast<int64_t>(name - field) });
			name += each.m_name.size() + 1;
		}
		for (const auto& each : container.m_files) {
			out.add(each.m_name);
			out.zeros(1);
		}

		std::vector<uint32_t> flags((container.m_files.size() + 31) / 32);
		for (size_t i = 0; i < container.m_files.size(); ++i)
			flags[i / 32] |= uint32_t{ container.m_files[i].m_serialized } << (i % 32);
		const byte_view flag_bytes(reinterpret_cast<const uint8_t*>(flags.data()), flags.size() * sizeof(uint32_t));

		// the game's own headers have the flags at the end only if the same bytes do not stand somewhere before by chance.
		// the distances are still 0 in this search, as far as they are not known yet
		auto header = out.take();
		s_header_fields searched = fields;
		searched.m_flags = 0;
		std::memcpy(header.data(), &searched, sizeof(searched));
		size_t at = 0;
		while (at + flag_bytes.size() <= header.size() && !std::equal(flag_bytes.begin(), flag_bytes.end(), header.begin() + at))
			at += 4;
		if (at + flag_bytes.size() > header.size()) {
			at = (header.size() + 3) / 4 * 4;
			header.resize(at);
			header.insert(header.end(), flag_bytes.begin(), flag_bytes.end());
		}
		fields.m_flags = static_cast<int64_t>(at) - static_cast<int64_t>(offsetof(s_header_fields, m_flags));
		std::memcpy(header.data(), &fields, sizeof(fields));
		return header;
	}

	byte_buffer unpack_blocks(const s_container& container, size_t first, size_t count, std::span<uint8_t> stored) {
		if (first > container.m_blocks.size() || count > container.m_blocks.size() - first)
			throw std::invalid_argument("unpack_blocks");
		byte_buffer content;
		size_t begin = first ? container.m_blocks[first - 1].m_end : 0;
		size_t position = 0;
		for (const auto& block : std::span(container.m_blocks).subspan(first, count)) {
			const size_t size = block.m_end - begin;
			begin = block.m_end;
			require_data(size <= stored.size() - position, "a bundle ends too early");
			const auto packed = stored.subspan(position, size);
			position += size;
			decrypt(container.m_nonce, packed);

			// grows with what was really unpacked: the sizes in a damaged header must not cost memory
			const size_t done = content.size();
			if (content.capacity() < done + block.m_raw_size)
				content.reserve((std::min)(container.content_size(), (std::max)(done + block.m_raw_size, 2 * done)));
			if (size == block.m_raw_size) {
				content.insert(content.end(), packed.begin(), packed.end());
				continue;
			}
			content.resize(done + block.m_raw_size);
			const auto raw = std::span(content).subspan(done);
			switch (container.m_compression) {
			case 2:
			case 3: unpack_lz4(packed, raw); break;
			case 9: unpack_oodle(packed, raw); break;
			default: refuse_data("a bundle is packed in an unknown way");
			}
		}
		return content;
	}

	s_bundle read_bundle(byte_view data) {
		s_bundle bundle;
		bundle.m_container = parse_container(data);
		const auto& container = bundle.m_container;
		const auto stored = c_reader(data, container.data_offset()).view(container.size() - container.data_offset());
		byte_buffer decrypted(stored.begin(), stored.end());
		const auto content = unpack_blocks(container, 0, container.m_blocks.size(), decrypted);
		for (const auto& each : container.m_files) {
			const auto file = byte_view(content).subspan(each.m_offset, each.m_size);
			bundle.m_files.push_back({ each.m_name, { file.begin(), file.end() }, each.m_serialized });
		}
		return bundle;
	}

	// where the asset bundle object ends in the first file. without one it is the end of the last object
	static size_t end_of_first_read(byte_view file) {
		size_t end = 0;
		for (const auto& each : parse_object_table(file).m_objects) {
			const size_t object_end = size_t{ each.m_offset } + each.m_size;
			if (each.m_class == class_id::asset_bundle)
				return object_end;
			end = (std::max)(end, object_end);
		}
		return end;
	}

	s_packed_bundle pack_bundle(const s_container& original, std::span<const s_bundle_file> files) {
		s_container container;
		container.m_version = original.m_version;
		container.m_nonce = original.m_nonce;
		container.m_compression = written_compression;
		container.m_block_shift = original.m_block_shift;
		size_t content = 0;
		for (const auto& each : files) {
			container.m_files.push_back({ each.m_name, static_cast<uint32_t>(content), static_cast<uint32_t>(each.m_data.size()), each.m_serialized });
			content += each.m_data.size();
			if (content > largest_content)
				refuse_data("a bundle would be too large", problem_kind::not_supported);
		}
		if (!content || original.m_version != supported_version || original.m_block_shift > largest_block_shift)
			throw std::invalid_argument("pack_bundle");

		const size_t raw_size = size_t{ 1 } << original.m_block_shift;
		for (size_t done = 0; done < content;) {
			const size_t size = (std::min)(raw_size, content - done);
			done += size;
			container.m_blocks.push_back({ static_cast<uint32_t>(done), static_cast<uint32_t>(size) });
		}
		// the total size stands in the header, and the game's flags are found in a header without it
		auto header = build_container_header(container);
		const auto total = static_cast<uint32_t>(container_start_size + header.size() + content);
		std::memcpy(header.data() + offsetof(s_header_fields, m_total_size), &total, sizeof(total));

		s_packed_bundle packed;
		const size_t first_content = (end_of_first_read(files[0].m_data) + raw_size - 1) / raw_size * raw_size;
		packed.m_first_read = static_cast<uint32_t>(container_start_size + header.size() + (std::min)(content, first_content));

		c_writer out;
		out.reserve(total);
		out.write(s_container_start{ magic, static_cast<uint32_t>(header.size()), supported_version, container.m_nonce });
		encrypt(container.m_nonce, header);
		out.add(header);
		for (const auto& each : files)
			out.add(each.m_data);
		packed.m_data = out.take();
		for (size_t at = 0; at < content; at += raw_size)
			encrypt(container.m_nonce, std::span(packed.m_data).subspan(container_start_size + header.size() + at, (std::min)(raw_size, content - at)));
		return packed;
	}
}
