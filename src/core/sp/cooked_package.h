// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// what the body, the textures and the container of a converted Silver Palace model hand to each other
namespace rt_meshtool {
	struct s_source_image {
		uint32_t m_width = 0, m_height = 0;
		std::vector<uint8_t> m_rgba; // top row first, straight alpha
	};

	// a material of the user's file, by the rules of glTF
	struct s_source_material {
		std::string m_name;
		bool m_two_sided = false, m_cutout = false;
		float m_cutoff = 0.5f;
		std::array<float, 4> m_base_factor{ 1, 1, 1, 1 }; // linear
		float m_metallic = 1.f, m_roughness = 1.f;
		float m_normal_scale = 1.f, m_occlusion_strength = 1.f; // not in the pictures yet, several materials can share one
		std::array<float, 3> m_emissive_factor{};
		std::shared_ptr<const s_source_image> m_base, m_normal, m_metal_rough, m_occlusion, m_emissive; // null: the file has none

		bool operator==(const s_source_material&) const = default; // the pictures by pointer
	};

	struct s_cooked_package {
		std::string m_package;                // like "/Game/Folder/Name"
		std::vector<uint8_t> m_bytes, m_bulk; // a whole zen package, and its .ubulk or empty
	};
}
