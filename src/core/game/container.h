// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "core/game/cipher.h"
#include "core/unity/bytes.h"

// a bundle as it lies in the game's block files: a header, then the files of the bundle cut into blocks
namespace rt_meshtool {
	struct s_container_file {
		std::string m_name;
		uint32_t m_offset = 0; // in the unpacked content
		uint32_t m_size = 0;
		bool m_serialized = false; // else it is a resource, like the pixels of a texture

		bool operator==(const s_container_file&) const = default;
	};

	struct s_container_block {
		uint32_t m_end = 0; // of its stored bytes, counted from the first block
		uint32_t m_raw_size = 0;
	};

	struct s_container {
		uint32_t m_version = 0;
		container_nonce m_nonce{};
		uint32_t m_header_size = 0;
		uint32_t m_total_size = 0; // of the whole container, as the header says
		uint32_t m_unknown = 0;
		int32_t m_blob_offset = 0;
		uint32_t m_blob_size = 0;
		uint8_t m_compression = 0;
		uint8_t m_block_shift = 0; // every block but the last has 1 << m_block_shift bytes
		std::vector<s_container_block> m_blocks;
		std::vector<s_container_file> m_files;

		size_t data_offset() const; // of the first block, from the start of the container
		size_t size() const;        // of the whole container
		size_t content_size() const;
	};

	inline constexpr size_t container_start_size = 28; // what is in front of the header, never encrypted

	/*
	* @brief How much from the start of a container parse_container needs. Refuses a header larger than most.
	*/
	size_t container_head_size(byte_view start, size_t most);
	s_container parse_container(byte_view head);

	byte_buffer build_container_header(const s_container& container); // not encrypted, without the start

	/*
	* @param stored - the stored bytes of these blocks, one after the other. They are decrypted in place.
	*/
	byte_buffer unpack_blocks(const s_container& container, size_t first, size_t count, std::span<uint8_t> stored);

	struct s_bundle_file {
		std::string m_name;
		byte_buffer m_data;
		bool m_serialized = false;
	};

	struct s_bundle {
		s_container m_container;
		std::vector<s_bundle_file> m_files;
	};

	s_bundle read_bundle(byte_view data); // a whole container in memory

	struct s_packed_bundle {
		byte_buffer m_data;
		uint32_t m_first_read = 0; // what the game reads of it at first: up to the end of the asset bundle object
	};

	/*
	* @param original - the container of the game this one replaces: nonce, version and block size are taken from it.
	* @param files - the first one is a serialized file.
	* @brief The blocks are stored, not packed.
	*/
	s_packed_bundle pack_bundle(const s_container& original, std::span<const s_bundle_file> files);
}
