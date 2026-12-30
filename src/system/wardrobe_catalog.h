// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rt_meshtool {
	inline constexpr size_t wardrobe_catalog_max_bytes = 256 * 1024;
	inline constexpr size_t wardrobe_max_entries = 64;
	inline constexpr size_t wardrobe_max_presets = 64;

	bool valid_wardrobe_context(std::string_view id);

	struct s_wardrobe_context {
		std::string m_id, m_default;
		std::vector<std::string> m_presets; // preset ids or @original, in choice order
	};

	struct s_wardrobe_reference {
		std::string m_id, m_name, m_model;
	};

	struct s_wardrobe_entry {
		std::string m_id, m_name, m_character_id, m_outfit_id;
		std::vector<s_wardrobe_context> m_contexts;
		std::vector<s_wardrobe_reference> m_presets;
	};

	struct s_wardrobe_catalog {
		std::string m_library_sha256;
		std::vector<s_wardrobe_entry> m_wardrobes;
	};

	struct s_wardrobe_model {
		std::string m_character_id, m_outfit_id, m_model;
	};

	std::optional<s_wardrobe_catalog> parse_wardrobe_catalog(std::string_view text);
	std::string wardrobe_catalog_text(const s_wardrobe_catalog& catalog); // empty on invalid input

	/*
	* @param models - only models included in the new library.
	* @param replacement - one whole wardrobe, or nullptr to prune only.
	* @brief Leaves the catalog unchanged on failure. The caller sets the new library digest.
	*/
	bool reconcile_wardrobes(s_wardrobe_catalog& catalog, std::span<const s_wardrobe_model> models, const s_wardrobe_entry* replacement);
}
