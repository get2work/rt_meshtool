// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "core/mod/ini.h"
#include "core/mod/mod.h"
#include "core/mod/mod_files.h"

// runs the sections of one ini that replace meshes. only for the files of this folder
namespace rt_meshtool {
	/*
	* @brief Knows the commands that say what is drawn. A section with another command is refused: a mod is converted as its author draws it, or not at all.
	*/
	class c_mesh_reader {
	public:
		/*
		* @param file - of the ini, relative to folder.
		* @param variables - with the chosen values already set.
		*/
		c_mesh_reader(const std::filesystem::path& folder, const std::filesystem::path& file, const s_ini& ini, ini_variables variables, s_problem& problem, mod_files::file_cache* cache = nullptr);

		static bool replaces_a_mesh(const s_ini& ini);
		std::optional<std::vector<s_replaced_mesh>> describe(); // reads no buffers
		bool bypasses_meshes(); // all replacement sections leave the game's geometry alone
		bool read(std::stop_token cancel, std::vector<s_mod_mesh>& meshes, std::vector<s_problem>& warnings); // false: refused or cancelled

		static bool is_face_section(std::string_view lower_name);
		bool read_face(std::filesystem::path& diffuse, std::vector<s_problem>& warnings); // diffuse stays as it is without a face section

	private:
		struct s_place {
			std::string m_value;
			uint32_t m_line = 0;
		};
		struct s_binding {
			texture_kind m_kind = texture_kind::count;
			std::filesystem::path m_file;
			uint64_t m_step = 0;
		};
		struct s_state {
			std::optional<s_place> m_positions, m_blends, m_indices, m_draw;
			std::map<std::string_view, s_binding> m_slots;
			std::map<const s_ini_section*, s_binding> m_saved;
			bool m_skips = false;

			texture_files textures() const;
		};
		struct s_draw {
			std::optional<s_place> m_indices;
			texture_files m_textures;
			std::string m_condition;
			std::string m_range;
			uint32_t m_line = 0;
			bool m_on = true;
			bool m_skipped_draw = false;
		};
		struct s_resource {
			std::filesystem::path m_file;
			uint32_t m_line = 0; // where the section names it
			std::string m_stride;
			std::string m_format;
		};
		struct s_component {
			s_replaced_mesh m_mesh;
			const s_ini_section* m_position = nullptr;
			const s_ini_section* m_blend = nullptr;
			const s_ini_section* m_texcoord = nullptr;
			const s_ini_section* m_index = nullptr; // can be missing
			std::vector<const s_ini_section*> m_parts;
			std::vector<const s_ini_section*> m_auxiliary;
		};

		bool refuse(uint32_t line, std::string detail, problem_kind kind = problem_kind::not_supported);
		bool find_components(std::vector<s_component>& components);
		bool find_implicit_parts(std::string_view start, s_component& component);
		bool sets(const std::vector<s_ini_item>& body, std::string_view key);
		const std::set<const s_ini_section*>& lists_that_set(std::string_view key);
		bool find_hash(const s_ini_section& section, std::optional<uint32_t>& hash);
		bool find_first_index(const s_ini_section& section, uint32_t& first);

		bool run(const std::vector<s_ini_item>& body, s_state& state, const std::string& condition, bool on, int depth);
		bool run_if(const s_ini_item& item, s_state& state, const std::string& condition, bool on, int depth);
		bool run_command(const s_ini_item& item, s_state& state, const std::string& condition, bool on, int depth);
		bool set_texture(const s_ini_item& item, std::string_view slot, s_state& state, bool on);
		bool run_section(const s_ini_section& section, s_state& state);

		bool find_resource(const std::string& name, uint32_t line, s_resource& resource, bool optional_normal = false);
		std::optional<std::vector<uint8_t>> load(const s_resource& resource);
		bool read_buffer(const std::optional<s_place>& place, const s_ini_section& section, std::string_view what, std::span<const uint32_t> strides, std::vector<uint8_t>& bytes, uint32_t& stride);
		bool read_vertices(const s_component& component, const s_state& position, s_mod_mesh& mesh);
		bool check_vertices(const s_component& component, const s_mod_mesh& mesh);
		bool read_parts(const s_ini_section& section, bool rest_is_hidden, s_mod_mesh& mesh, bool auxiliary = false);
		bool read_game_slices(const s_ini_section& section, const s_state& state, const s_mod_part& base, s_mod_mesh& mesh);
		bool read_indices(const s_draw& draw, uint32_t vertices, std::vector<uint32_t>& indices);

		const std::filesystem::path& m_folder;
		const std::filesystem::path& m_file;
		const s_ini& m_ini;
		ini_variables m_variables;
		s_problem& m_problem;
		mod_files::file_cache* m_cache;

		std::vector<s_draw> m_draws;
		std::map<std::filesystem::path, std::vector<uint32_t>> m_index_files;
		std::map<std::string, std::set<const s_ini_section*>, std::less<>> m_lists_that_set;
		std::set<const s_ini_item*> m_known_ifs;
		std::optional<std::map<const s_ini_item*, texture_kind>> m_filter_roles;
		std::map<uint32_t, bool> m_unknown_filters; // line and whether there was a fallback
		uint64_t m_steps = 0;
		uint64_t m_loaded = 0;
		uint64_t m_index_count = 0;
		struct s_left_out {
			uint32_t m_line = 0;
			std::string m_command;
		};
		std::vector<s_left_out> m_left_out; // commands that do not change the shape
		std::map<uint32_t, std::string> m_missing_normals;
		std::vector<uint32_t> m_cut_draws;  // that draw more indices than their file has
		bool m_buffers_switch = false; // the vertex buffers depend on a toggle, so draws that are off belong to other ones
	};
}
