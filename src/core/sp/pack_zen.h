// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/sp/zen.h"
#include "core/unity/bytes.h"

// UE 5.4 zen packages taken apart to change and write them, and the tagged properties in them
namespace rt_meshtool::sp {
	inline constexpr uint64_t no_object = UINT64_MAX; // in the import map and for the links of an export

	struct s_zen_bulk {
		int64_t m_offset;    // from the start of the export, or in the .ubulk
		int64_t m_duplicate; // -1: none
		int64_t m_size;
		uint32_t m_flags;
		uint32_t m_cooked_index;
	};
	static_assert(sizeof(s_zen_bulk) == 32);

	struct s_zen_dependencies {
		uint32_t m_first;
		std::array<uint32_t, 4> m_counts;

		bool operator==(const s_zen_dependencies&) const = default;
	};
	static_assert(sizeof(s_zen_dependencies) == 20);

	/*
	* @brief A whole package. What nothing here changes is kept as it is in the file.
	*/
	class c_zen_parts {
	public:
		/*
		* @brief Takes a package apart. Throws c_data_error also if bytes() would not give back the very same file.
		*/
		explicit c_zen_parts(byte_view file);

		/*
		* @brief Only to look at, for files of other tools too: without the check that bytes() gives back the same.
		*/
		static c_zen_parts to_read(byte_view file) { return c_zen_parts(file, false); }

		byte_buffer bytes(); // the offsets of the tables and the offset and size of each export are made anew

		std::string text(s_mapped_name name) const;
		std::string package() const { return text(m_summary.m_name); }
		std::string imported(size_t i) const; // package behind m_packages[i]
		uint32_t add_name(std::string_view name); // ascii only. its place, also if it was there before

		/*
		* @brief Another name for a package whose main export is called like it. Name, export and public hash follow.
		*/
		void rename(const std::string& package);

		std::vector<std::string> m_names;     // utf-8
		std::vector<s_zen_bulk> m_bulk;
		std::vector<uint64_t> m_hashes;       // public hashes of what is imported from other packages
		std::vector<uint64_t> m_imports;      // 2 << 62: an export of another package, its place in m_packages << 32, its place in m_hashes
		std::vector<s_zen_export> m_exports;
		std::vector<s_zen_dependencies> m_dependencies; // one for each export
		std::vector<int32_t> m_entries;
		std::vector<std::pair<std::string, uint32_t>> m_packages; // that are imported. with the number of s_mapped_name
		std::vector<byte_buffer> m_data;      // of each export

	private:
		c_zen_parts(byte_view file, bool exact);

		s_zen_summary m_summary{};
		byte_buffer m_versions, m_commands;
	};

	struct s_property {
		s_mapped_name m_name{};
		std::vector<std::pair<s_mapped_name, int32_t>> m_type; // from the outside in, each with the number of its parts
		uint8_t m_flags = 0;
		int32_t m_index = 0;
		std::array<uint8_t, 16> m_guid{};
		byte_buffer m_value;                          // as in the file, for everything that is not in m_blocks
		std::vector<std::vector<s_property>> m_blocks; // of a tagged struct one, of a list of them one each
	};
	using property_list = std::vector<s_property>;

	/*
	* @brief The properties of an export up to the None at their end. Names and types are looked up in package.
	*/
	property_list read_properties(c_reader& in, const c_zen_parts& package);
	void write_properties(c_writer& out, const property_list& properties, const c_zen_parts& package);

	s_property* find_property(property_list& properties, std::string_view name, const c_zen_parts& package); // null: it is not there
	s_property& need_property(property_list& properties, std::string_view name, const c_zen_parts& package); // throws if it is not there

	// a value that is one plain number or name
	template <typename type> type property_value(const s_property& property) {
		require_data(property.m_value.size() == sizeof(type), "a property has another size than expected");
		return c_reader(property.m_value).read<type>();
	}
	template <typename type> void set_property(s_property& property, const type& value) {
		require_data(property.m_value.size() == sizeof(type), "a property has another size than expected");
		std::memcpy(property.m_value.data(), &value, sizeof(type));
	}
}
