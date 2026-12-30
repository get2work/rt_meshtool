// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "core/sp/rig.h"
#include "core/unity/bytes.h"

namespace rt_meshtool::sp {
	struct s_zen_package {
		std::string m_package;
		std::vector<std::string> m_exports;
		std::vector<std::string> m_imports;
		std::vector<std::string> m_skeletal_meshes;
		// referenced packages identified by naming convention, not decoded object properties
		std::vector<std::string> m_materials;
		std::vector<std::string> m_skeletons;
		bool m_external_bulk = false;
		uint32_t m_header_size = 0;
		uint32_t m_cooked_header_size = 0;
		uint32_t m_package_flags = 0;
		uint32_t m_bulk_count = 0;

		// only with keep_layout; (offset from m_header_size, size) in m_skeletal_meshes order
		std::vector<std::string> m_names;
		std::vector<std::pair<uint64_t, uint64_t>> m_skeletal_ranges;

		std::vector<std::string> m_skeleton_exports;
		std::vector<std::string> m_material_exports;
		s_rig m_rig;
	};

	// Archive selection uses folded stems, not proof of an export's class.
	bool hero_asset_stem(std::string_view stem);
	size_t zen_metadata_size(const s_zen_package& package);

	/* @brief Reads UE 5.4 Zen metadata. Invalid tables throw c_data_error; unsupported rigs stay empty. */
	s_zen_package read_zen(byte_view bytes, bool keep_layout = false);
}
