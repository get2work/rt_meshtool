// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

#include "core/convert.h"

// a mod folder as its ini files describe it. nothing here knows the game
namespace rt_meshtool {
	enum class texture_kind : uint8_t { diffuse, light_map, normal_map, material_map, count };

	// the values by which the ini names the game's buffers. the index buffer's cannot be computed from the game's files
	struct s_buffer_hashes {
		std::optional<uint32_t> m_position;
		std::optional<uint32_t> m_blend;
		std::optional<uint32_t> m_texcoord;
		std::optional<uint32_t> m_index;

		bool operator==(const s_buffer_hashes&) const = default;
	};

	// one mesh of the game that the mod replaces, without its data
	struct s_replaced_mesh {
		std::string m_name; // of its sections in the ini
		s_buffer_hashes m_hashes;
		std::vector<uint32_t> m_first_indices; // where its parts start in the game's index buffer, ascending

		bool operator==(const s_replaced_mesh&) const = default;
	};

	/*
	* @brief What was read of one mod, so that it is read again quickly with other options. For one folder and one thread.
	*/
	struct s_mod_cache {
		std::map<std::filesystem::path, std::vector<uint8_t>> m_files; // relative to the folder
		std::vector<uint8_t> m_hidden;                                 // 1 for each choice that changes nothing to see
		bool m_hidden_known = false;
	};

	struct s_mod_info {
		std::vector<s_replaced_mesh> m_meshes;
		std::vector<s_variant> m_variants;
		std::vector<std::filesystem::path> m_mods; // several mods in the folder: ask again for one of these. m_meshes is empty then
		std::vector<s_problem> m_problems;         // the first that blocks, and all warnings
	};

	// as in the file, 40 and 32 bytes
	struct s_position_vertex {
		std::array<float, 3> m_position;
		std::array<float, 3> m_normal;
		std::array<float, 4> m_tangent;
	};
	struct s_blend_vertex {
		std::array<float, 4> m_weights; // not negative, their sum is positive but not always 1
		std::array<int32_t, 4> m_bones; // not negative where the weight is not 0
	};
	static_assert(sizeof(s_position_vertex) == 40 && sizeof(s_blend_vertex) == 32);

	// relative to the mod's folder, for read_mod_file. empty: the mod has none
	using texture_files = std::array<std::filesystem::path, static_cast<size_t>(texture_kind::count)>;

	// what the mod draws in place of one index range of the game, or a piece of it that a toggle switches
	struct s_mod_part {
		std::string m_name;
		uint32_t m_first_index = 0;      // in the game's index buffer. several parts can have the same
		std::vector<uint32_t> m_indices; // whole triangles, each index checked. empty without slices: hidden
		texture_files m_textures;
		std::string m_condition;         // as in the ini, empty without one
		bool m_drawn = true;             // false: not with the chosen options
		std::vector<std::array<uint32_t, 2>> m_game_slices; // absolute first index and count, in draw order until take_game_triangles
	};

	struct s_mod_mesh {
		std::string m_name;
		s_buffer_hashes m_hashes;
		std::vector<s_position_vertex> m_positions; // zero normals are repaired
		std::vector<s_blend_vertex> m_blends;
		std::vector<std::array<uint8_t, 4>> m_colors;
		uint32_t m_uv_sets = 0;                  // 1 to 3
		std::vector<std::array<float, 2>> m_uvs; // m_uv_sets for each vertex, one vertex after the other
		std::vector<s_mod_part> m_parts;         // by m_first_index, else in the order of the ini
		bool m_hides_rest = false;               // true: index ranges of the game without a part are not drawn either
		bool m_game_triangles = false;           // true: the ini has no index section, the game draws its own with these vertices
		bool m_keep_unmatched = false;           // per-range overrides only: the game still draws ranges without an active part
		bool m_all_hidden = false;               // take_game_triangles matched an explicit hide for every range

		bool needs_game_triangles() const { return m_game_triangles || m_keep_unmatched; }
	};

	// a separate game mesh for which the wardrobe only skips draws
	struct s_attachment {
		std::string m_name;
		uint32_t m_hash = 0;
		std::vector<uint32_t> m_first_indices; // ascending, even when all are visible
		std::vector<uint32_t> m_hidden;        // the starts skipped with the chosen options
	};

	struct s_mod {
		std::vector<s_mod_mesh> m_meshes;     // at least one
		std::filesystem::path m_face_diffuse; // relative to the mod's folder. empty: the mod leaves the game's
		std::vector<s_problem> m_warnings;
		std::vector<s_attachment> m_attachments;
	};

	/*
	* @param folder - of one mod, or one above it.
	* @brief Reads the ini files, all buffers and the headers of the textures, with the default of each toggle.
	*/
	s_mod_info inspect_mod(const std::filesystem::path& folder, s_mod_cache* cache = nullptr);

	/*
	* @param options - the chosen index for each of s_mod_info::m_variants. Empty: the defaults.
	* @param cancel - asked between two files.
	* @param problem - why there is no result. Untouched after a cancel.
	*/
	std::optional<s_mod> read_mod(const std::filesystem::path& folder, std::span<const uint32_t> options, std::stop_token cancel, s_problem& problem, s_mod_cache* cache = nullptr);

	/*
	* @param file - relative to folder, as in texture_files.
	* @brief The bytes of a file that the mod names, checked again to lie inside of the mod's folder.
	* @return Nothing if it cannot be read, with the reason in problem.
	*/
	std::optional<std::vector<uint8_t>> read_mod_file(const std::filesystem::path& folder, const std::filesystem::path& file, s_problem& problem);

	/*
	* @brief Gives vertices without a normal or a weight those of their triangles. For a mesh using the game's triangles, after its parts were filled in.
	* @return How many weights were missing, nothing if no vertex has any.
	*/
	std::optional<size_t> repair_vertices(s_mod_mesh& mesh);

	// the drawn part of a mesh, ready to be written: what no triangle uses is gone
	struct s_drawn_sub_mesh {
		std::string m_name;
		std::vector<uint32_t> m_indices; // empty: hidden by the mod
		texture_files m_textures;
	};
	struct s_drawn_mesh {
		std::vector<s_position_vertex> m_positions;
		std::vector<s_blend_vertex> m_blends;
		std::vector<std::array<uint8_t, 4>> m_colors;
		uint32_t m_uv_sets = 0;
		std::vector<std::array<float, 2>> m_uvs;
		std::vector<s_drawn_sub_mesh> m_sub_meshes; // one for each of the game's, except between drawn_parts and join_parts
		bool m_empty = false; // draws nothing with these options: one degenerate triangle keeps the game's part hidden
	};

	/*
	* @param first_indices - where each sub-mesh of the game's mesh starts, in its order.
	* @brief Puts the parts of each sub-mesh together and keeps the order of the vertices.
	* @return Nothing if the parts do not fit the game's sub-meshes, or nothing at all is drawn.
	*/
	std::optional<s_drawn_mesh> drawn_mesh(const s_mod_mesh& mesh, std::span<const uint32_t> first_indices, s_problem& problem);

	/*
	* @param materials - on success, the index in first_indices for each temporary sub-mesh.
	* @brief Like drawn_mesh, but keeps consecutive draws with different textures apart for packing.
	* A hidden range keeps one empty sub-mesh. A fully hidden per-range mesh needs one degenerate triangle to be written.
	* Different material maps in one range cannot be packed.
	*/
	std::optional<s_drawn_mesh> drawn_parts(const s_mod_mesh& mesh, std::span<const uint32_t> first_indices, std::vector<uint32_t>& materials, s_problem& problem);

	/*
	* @param materials - as returned by drawn_parts for this mesh.
	* @brief After all textures are packed, puts each range back together with its new indices in draw order.
	*/
	void join_parts(s_drawn_mesh& mesh, std::span<const uint32_t> materials);

	/*
	* @param meshes - one pointer for each mesh of the mod, null where it stays the game's or is left out.
	* @brief A mesh hidden by the options is skipped with a warning; only when none draws is the whole picture refused.
	* @return True when at least one mesh is present but none of them draws anything.
	*/
	bool all_hidden(std::span<const s_drawn_mesh* const> meshes);

	/* @brief The nonblocking warning for one mesh that draws nothing with the chosen options. */
	s_problem hidden_mesh_note(const std::string& name);
}
