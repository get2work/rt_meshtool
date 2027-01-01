// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "core/sp/model_rig.h"
#include "core/unity/bytes.h"

// the skeletal mesh of a cooked UE 5.4 package, taken apart so that its geometry can be replaced and the rest kept byte for byte
namespace rt_meshtool::sp {
	struct s_mesh_section {
		std::array<uint8_t, 2> m_strip{};
		uint16_t m_slot = 0;
		uint32_t m_first_index = 0, m_triangles = 0;
		std::array<uint8_t, 13> m_drawing{}; // tangents and shadows, taken over as they are
		uint32_t m_first_vertex = 0;
		std::vector<uint16_t> m_bones; // what a bone number of a vertex means
		uint32_t m_vertices = 0, m_influences = 0;
		std::array<uint8_t, 22> m_cloth{};
		std::vector<uint32_t> m_twins; // vertices in the same place, for each vertex one after another
		std::vector<std::array<uint32_t, 2>> m_twin_ranges; // count and start
	};

	struct s_mesh_lod {
		std::vector<uint16_t> m_needed_bones, m_used_bones;
		std::vector<s_mesh_section> m_sections;
		uint32_t m_channels = 1;
		bool m_full_uvs = false;
		std::vector<uint32_t> m_indices;
		std::vector<std::array<float, 3>> m_positions;
		std::vector<std::array<int8_t, 8>> m_tangents; // tangent, 127, normal, sign
		std::vector<std::array<float, 2>> m_uvs;       // m_channels for each vertex
		std::vector<std::array<uint8_t, 8>> m_weights; // four bone numbers, four weights
		std::vector<std::array<uint8_t, 4>> m_colors;  // empty: none
	};

	struct s_mesh_slot {
		int32_t m_object = 0;
		std::array<uint32_t, 2> m_name{};
		std::array<uint32_t, 3> m_flags{};
		std::array<float, 4> m_density{}; // centimetres for one unit of each uv channel
		std::string m_text, m_package;    // what m_name and m_object mean
	};

	// rounds to what the channel can hold
	float stored_uv(double value, bool full);

	class c_cooked_mesh {
	public:
		/*
		* @brief Throws c_data_error for everything that it could not write back: morph targets, cloth, more than four influences, streamed LODs.
		*/
		explicit c_cooked_mesh(byte_view package);

		const std::string& package() const { return m_package; }
		const s_game_skeleton& skeleton() const { return m_skeleton; }

		/*
		* @brief Brings bounds, centres, sampling regions and uv densities up to date with the geometry and puts it all together.
		*/
		byte_buffer to_package();

		std::vector<s_mesh_slot> m_slots;
		std::vector<s_mesh_lod> m_lods;
		bool m_colors = false; // every LOD has them

	private:
		struct s_property {
			std::array<uint32_t, 2> m_name{};
			std::vector<std::array<uint32_t, 3>> m_type; // name, number, children
			uint8_t m_flags = 0;
			byte_buffer m_more; // index and guid
			byte_buffer m_value;
		};
		struct s_properties {
			std::vector<s_property> m_items;
			std::array<uint32_t, 2> m_end{};
		};

		s_properties read_properties(c_reader& in) const;
		static void write_properties(c_writer& out, const s_properties& properties);
		std::vector<s_properties> read_list(byte_view value) const;
		static byte_buffer written_list(const std::vector<s_properties>& list);
		const std::string& text(const s_property& property) const { return m_names[property.m_name[0]]; }
		s_property* find(s_properties& properties, std::string_view name) const;

		void read_slots(c_reader& in, byte_view package, uint32_t imports, const std::vector<std::string>& packages);
		void read_skeleton(c_reader& in, const std::vector<std::string>& names);
		s_mesh_lod read_lod(c_reader& in) const;
		void write_lod(c_writer& out, const s_mesh_lod& lod) const;
		void update_centers();
		void update_samples();
		void update_region(s_properties& region, c_reader& in, c_writer& out) const;
		void update_densities();

		std::string m_package;
		std::vector<std::string> m_names;
		s_game_skeleton m_skeleton;
		byte_buffer m_before, m_after; // the export
		size_t m_export_row = 0, m_bulk_entry = 0;
		uint64_t m_size = 0, m_bulk_place = 0;
		s_properties m_properties;
		std::array<double, 7> m_bounds{};
		byte_buffer m_bones, m_tail; // as they are
	};
}
