// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/game/container.h"
#include "core/unity/bytes.h"
#include "core/unity/serialized_file.h"

namespace rt_meshtool {
	struct s_bundle_row {
		uint32_t m_bundle = 0;
		uint32_t m_block = 0;
		uint32_t m_offset = 0;
		uint32_t m_first_read = 0;
	};

	/*
	* @brief The installed game: its asset index and its bundles. Its files are only read, and nobody is kept from changing
	* them. Every function can be called from several threads and throws c_data_error for files that are missing or damaged.
	*/
	class c_game {
	public:
		/*
		* @param folder - of the game's exe, or the data folder in it.
		* @brief Reads the index, which takes a moment. problem_kind::game_unknown: no game, or an index of another version.
		*/
		explicit c_game(const std::filesystem::path& folder);

		const std::string& version() const { return m_version; } // from config.ini, like "1.2.3". can be empty
		const std::string& index_sha256() const { return m_index_sha256; }

		std::span<const s_bundle_row> bundles() const { return m_rows; } // sorted by their number
		const s_bundle_row* row(uint32_t bundle) const;                  // nullptr: no such bundle

		std::optional<uint32_t> bundle_of(uint64_t path_hash) const;
		std::vector<uint64_t> path_hashes(uint32_t bundle) const;

		std::filesystem::path block_file(uint32_t block) const; // where the game keeps this block, only read. throws if it is not installed

		// a bundle can be named here without having a row
		std::span<const uint32_t> dependencies(uint32_t bundle) const;
		std::span<const uint32_t> dependents(uint32_t bundle) const; // sorted

		s_bundle load(uint32_t bundle) const;
		s_container container(uint32_t bundle) const;                   // only the header is read
		byte_buffer read(uint32_t bundle, size_t offset, size_t size) const;  // of the content. unpacks no other blocks than it needs
		s_object_table objects(uint32_t bundle) const;                  // of the first file, without reading the objects
		std::string cab(uint32_t bundle) const;                         // name of the first file, lower case. files refer to each other by it

	private:
		struct s_block_folder {
			uint32_t m_block = 0;
			uint32_t m_folder = 0;
		};
		struct s_named_bundle {
			uint64_t m_path_hash = 0;
			uint32_t m_bundle = 0;
		};
		// lists of bundles by bundle, in one piece
		struct s_links {
			std::vector<uint32_t> m_bundles; // sorted
			std::vector<uint32_t> m_starts;  // in m_linked, one more than bundles
			std::vector<uint32_t> m_linked;

			std::span<const uint32_t> of(uint32_t bundle) const;
		};

		void parse_index(byte_view index);
		std::filesystem::path block_path(uint32_t block) const;
		const s_bundle_row& known_row(uint32_t bundle) const;

		std::filesystem::path m_data;
		std::string m_version;
		std::string m_index_sha256;
		std::vector<s_bundle_row> m_rows;
		std::vector<s_block_folder> m_folders;
		std::vector<s_named_bundle> m_names; // sorted by path hash
		std::vector<s_named_bundle> m_names_by_bundle;
		s_links m_dependencies;
		s_links m_dependents;

		mutable std::mutex m_cab_lock;
		mutable std::unordered_map<uint32_t, std::string> m_cabs;
	};
}
