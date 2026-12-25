// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/unity/bytes.h"

// unity's serialized file, version 17 without type trees: the first file of each bundle
namespace rt_meshtool {
	namespace class_id {
		inline constexpr int32_t game_object = 1;
		inline constexpr int32_t transform = 4;
		inline constexpr int32_t material = 21;
		inline constexpr int32_t texture = 28;
		inline constexpr int32_t mesh = 43;
		inline constexpr int32_t script = 114;
		inline constexpr int32_t skinned_renderer = 137;
		inline constexpr int32_t asset_bundle = 142;
		inline constexpr int32_t lod_meshes = 1206;
		inline constexpr int32_t binary_data = 1208;
		inline constexpr int32_t smoothing = 0x45b6a57f;
	}

	struct s_object {
		int64_t m_id = 0;
		uint32_t m_type = 0;  // index in s_serialized_file::m_types
		uint32_t m_place = 0; // its rank in the data area, which has another order than the table
		byte_buffer m_data;
	};

	struct s_object_type {
		int32_t m_class = 0;
		byte_buffer m_raw; // the whole entry, with the class
	};

	struct s_script_reference {
		int32_t m_file = 0;
		int64_t m_id = 0;
	};

	std::string cab_name(std::string_view path); // the name files refer to each other by: behind the last slash, lower case

	struct s_external_file {
		std::string m_asset;
		std::array<uint8_t, 16> m_guid{};
		int32_t m_kind = 0;
		std::string m_path;

		std::string cab() const { return cab_name(m_path); } // compare it with c_game::cab
	};

	struct s_serialized_file {
		std::string m_unity;
		int32_t m_platform = 0;
		std::vector<s_object_type> m_types;
		std::vector<s_object> m_objects; // in the order of the table
		std::vector<s_script_reference> m_scripts;
		std::vector<s_external_file> m_externals; // a reference counts from 1, 0 is this file
		std::string m_user;

		int32_t class_of(const s_object& object) const { return m_types[object.m_type].m_class; }
		const s_object* find(int64_t id) const; // nullptr: not there
		s_object* find(int64_t id);
		const s_object* first_of(int32_t wanted_class) const;
	};

	/*
	* @brief Refuses a file that build_serialized_file would not give back byte for byte.
	*/
	s_serialized_file parse_serialized_file(byte_view data);
	byte_buffer build_serialized_file(const s_serialized_file& file); // objects may have changed their size

	struct s_object_place {
		int64_t m_id = 0;
		int32_t m_class = 0;
		uint32_t m_offset = 0; // from the start of the file
		uint32_t m_size = 0;
	};

	// what a file holds, without its objects
	struct s_object_table {
		std::vector<s_object_place> m_objects;
		std::vector<s_external_file> m_externals;

		const s_object_place* find(int64_t id) const;
	};

	inline constexpr size_t serialized_header_size = 20;
	size_t object_table_size(byte_view header); // of serialized_header_size bytes. how much from the start parse_object_table needs
	s_object_table parse_object_table(byte_view start);
}
