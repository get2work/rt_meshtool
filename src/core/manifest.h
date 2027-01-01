// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/convert.h"

namespace rt_meshtool {
	inline constexpr std::string_view manifest_name = "manifest.json", model_name = "model.blk", card_name = "card.png";
	inline constexpr std::string_view saved_preview_name = "preview.bin"; // optional, not needed by the library

	struct s_manifest_file {
		std::string m_name;
		uint64_t m_bytes = 0;
		std::string m_sha256; // 64 small hex digits
	};

	/*
	* @brief One of the bundles in model.blk that take the place of the game's.
	*/
	struct s_manifest_bundle {
		uint32_t m_id = 0;
		std::string m_role;        // mesh, texture or smoothing
		uint64_t m_offset = 0;     // from the start of model.blk
		uint64_t m_bytes = 0;
		uint32_t m_first_read = 0;
		// where the game has its own
		uint32_t m_game_block = 0;
		uint32_t m_game_offset = 0;
		uint32_t m_game_first_read = 0;
		std::vector<uint32_t> m_needs; // other bundles of this file: use all of them or none
		uint32_t m_alternative_of = 0; // a form-alternative of this bundle (the Traveler's element forms): either loads, 0 = none
	};

	/*
	* @brief One part of a Silver Palace converted model: a named piece of the character (a mesh, a texture set, ...).
	* Its artifact is one of m_files, which carries the bytes and the sha256. A converted body is a container: m_file is its .utoc,
	* and the .ucas and .pak with the same name belong to it. Textures and materials are in it too and are not listed.
	*/
	struct s_manifest_part {
		std::string m_name;       // a-z, 0-9 and _ only, unique within the manifest
		std::string m_file;       // the name of the artifact in m_files, unique within the parts
		std::string m_asset_path; // the virtual path of the asset in the game: plain names with '/' between them
		std::string m_skeleton;   // optional: the skeleton this part binds to, a-z, 0-9 and _
	};

	struct s_package_dependency {
		std::string m_package; // /Game/... without an extension
		std::string m_sha256;  // original package bytes, unknown for finished imports
		bool m_replaced = false;
	};

	/*
	* @brief A converted model:
	* { "format": 3, "app": "0.1.0", "name": "To show", "game": { "edition": "global", "version": "1.2.3", "index_sha256": ".." },
	*   "character": { "id": "abc", "name": "Abc", "outfit_id": "default", "outfit": "Default", "prefab_hashes": ["0123.."] },
	*   "variants": [ { "name": "Jacket", "option": "On" } ],
	*   "files": [ { "name": "model.blk", "bytes": 1, "sha256": ".." } ],
	*   "bundles": [ { "id": 1, "role": "mesh", "offset": 0, "bytes": 1, "first_read": 1,
	*                  "game_row": { "block": 1, "offset": 0, "first_read": 1 }, "needs": [2] } ] }
	* It holds no path of this PC and no name of a file of the mod. What else is in it is ignored.
	*
	* Silver Palace uses format 4 instead: it names the game id, replaces index_sha256 with a build_fingerprint
	* (of the game build the parts were made against) and lists parts instead of bundles:
	* { "format": 4, "app": "0.2.0", "name": "To show", "game": { "id": "silver_palace", "version": "0.8.1", "build_fingerprint": ".." },
	*   "character": { "id": "abc", "name": "Abc", "outfit_id": "default", "outfit": "Default" },
	*   "variants": [ { "name": "Jacket", "option": "On" } ],
	*   "files": [ { "name": "abc_99_P.utoc", "bytes": 1, "sha256": ".." }, .. ],
	*   "parts": [ { "name": "c_body01", "file": "abc_99_P.utoc", "asset_path": "SilverPalace/Content/Abc/Body.uasset", "skeleton": "abc_skel" } ] }
	* New conversions also list packages: { "package": "/Game/Abc/Body", "sha256": "..", "replaced": true }.
	* With finished: true, the list names replacements only, with empty hashes. The build identifies the import, not compatibility.
	* A manifest of one game never parses as the other's: the format and the game id must agree.
	*/
	struct s_manifest {
		std::string m_app;
		std::string m_name;
		game_id m_game_id = game_id::genshin; // which game this manifest is for; format 3 is always genshin, format 4 names it
		game_edition m_edition = game_edition::global;
		std::string m_version;
		std::string m_index_sha256;       // genshin only
		std::string m_build_fingerprint;  // silver_palace only: 40 small hex digits
		std::string m_character_id, m_character;
		std::string m_outfit_id, m_outfit;
		std::vector<uint64_t> m_prefab_hashes;
		std::vector<std::pair<std::string, std::string>> m_variants; // name and chosen option
		std::vector<s_manifest_file> m_files; // all but the manifest itself
		std::vector<s_manifest_bundle> m_bundles; // genshin only
		std::vector<s_manifest_part> m_parts;     // silver_palace only
		std::vector<s_package_dependency> m_packages; // silver_palace only
		bool m_finished = false; // imported without conversion
	};

	bool is_id(std::string_view text);         // a-z, 0-9 and _ only, not empty
	bool is_plain_name(std::string_view text); // of a file that lies directly in the folder of its model

	/*
	* @return Nothing if a part is missing or a file name could lead out of the folder: then it is not one of ours.
	*/
	std::optional<s_manifest> parse_manifest(std::string_view text);

	std::string manifest_text(const s_manifest& manifest);
}
