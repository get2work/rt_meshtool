// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

// what the window and the command line share with the converter. all text is utf-8
namespace rt_meshtool {
	enum class game_id : uint8_t { genshin, silver_palace };
	enum class game_edition : uint8_t { global, china };

	enum class problem_kind : uint8_t {
		no_mod,            // nothing in the folder looks like a mod
		unknown_character,
		not_supported,     // the mod does something that cannot be converted
		file_missing,
		file_damaged,
		game_unknown,      // no game in the folder, or a version this program does not know
		game_unreadable,   // files of the game are missing or damaged, for example during an update
		no_access,
		disk_full,
		internal           // anything else
	};

	enum class problem_note : uint8_t {
		none,
		unproven // the statement that the game was not seen loading the result
	};

	struct s_problem {
		problem_kind m_kind = problem_kind::internal;
		std::string m_subject; // what it is about: a file name or a character. never a full path
		uint32_t m_line = 0;   // of the file in m_subject, from 1. 0: no line
		std::string m_detail;  // english, for "Copy details". no full path and no user name
		bool m_blocks = true;  // false: a warning, converting is possible
		std::string m_text;    // a sentence for the user, to show as it is. inspect, convert and previews always fill it
		problem_note m_note = problem_note::none; // for whoever shows some of them in another way
	};

	// one choice the mod offers, for example a jacket that can be off
	struct s_variant {
		std::string m_name;
		std::vector<std::string> m_options; // at least two
		uint32_t m_default = 0;             // index in m_options
		uint32_t m_parent_distance = 0, m_parent_mask = 0; // rows back to the parent (0: always shown), one bit per parent option

		bool applies_to(uint32_t parent_option) const {
			return !m_parent_distance || (parent_option < 32 && (m_parent_mask & (1u << parent_option)));
		}
	};

	enum class rig_match : uint8_t { unknown, compatible, incompatible };

	struct s_inspected_part {
		std::string m_name, m_asset_path, m_skeleton; // virtual paths only, empty when unknown
		bool m_matched = false; // matched the indexed mesh, not a skeleton or weights check
		std::vector<std::string> m_materials; // referenced packages by name, not material bindings
		rig_match m_rig = rig_match::unknown; // named hierarchy only, not bind pose or weights
		uint32_t m_bones = 0, m_target_bones = 0;
		std::vector<std::string> m_material_slots; // like m_bones, from the preview source, not the indexed mesh
		std::string m_outfit; // display name, empty if unknown
	};

	// one .utoc with its .ucas: a mod that somebody else has finished
	struct s_finished_set {
		std::string m_name;
		uint64_t m_bytes = 0;   // of all its files
		std::string m_replaces; // to show, like "Hero, Outfit: body, hat". empty: unknown
	};

	struct s_inspection {
		std::string m_character_id; // a-z, 0-9 and _ only. empty: not recognised
		std::string m_character;    // to show
		std::string m_outfit_id;    // a-z, 0-9 and _ only
		std::string m_outfit;       // to show
		std::string m_name;         // proposal for s_convert_request::m_name
		std::vector<s_variant> m_variants;
		std::vector<std::filesystem::path> m_mods; // several mods in the folder: inspect one of these. all fields above are empty then
		std::vector<s_problem> m_problems;
		std::vector<s_inspected_part> m_parts; // Silver Palace only
		bool m_convertible = false;            // Silver Palace only, there most files can just be looked at
		std::string m_preview_only;            // why it is not convertible, empty if it is
		std::vector<s_finished_set> m_finished; // Silver Palace only: these are the files of the game already. for each of m_mods, else the only one
	};

	struct s_convert_request {
		std::filesystem::path m_mod;    // folder of one mod, as given to inspect
		std::filesystem::path m_game;   // folder of the game's exe, only read
		game_edition m_edition = game_edition::global;
		std::string m_game_version;     // like "1.2.3"
		std::filesystem::path m_output; // an empty folder, the only place that is written to. whoever calls moves it to its final name
		std::string m_name;             // to show in the list of models
		std::vector<uint32_t> m_options; // the chosen index for each of s_inspection::m_variants, in their order
	};

	enum class convert_stage : uint8_t { reading_game, building_model, textures, picture, saving };

	struct s_progress {
		convert_stage m_stage = convert_stage::reading_game;
		float m_fraction = 0.f; // of the whole conversion, 0 to 1, never goes back
	};

	enum class convert_status : uint8_t { done, cancelled, failed };

	struct s_convert_result {
		convert_status m_status = convert_status::failed; // only after done the output folder is complete
		std::vector<s_problem> m_problems;                // failed: at least one that blocks. done: only warnings
	};

	using progress_callback = std::function<void(const s_progress& progress)>; // on the thread that converts. can be empty

	/*
	* @param mod - a folder. Archives are unpacked before.
	* @param game - folder of the game's exe, only read: a mod names no character, it is found by comparing with the game's.
	* @param cancel - what comes back then is not complete.
	* @brief Can take some seconds, call it on a worker. Failures come back in the result, only std::bad_alloc is thrown.
	*/
	using inspect_function = s_inspection(const std::filesystem::path& mod, const std::filesystem::path& game, std::stop_token cancel);

	/*
	* @param cancel - asked between two blocks of work.
	* @brief Runs until it is done, call it on a worker. Failures come back in the result, only std::bad_alloc is thrown.
	*/
	using convert_function = s_convert_result(const s_convert_request& request, const progress_callback& progress, std::stop_token cancel);

	struct s_preview_request {
		std::filesystem::path m_mod;     // as in s_convert_request
		std::filesystem::path m_game;
		game_edition m_edition = game_edition::global;
		std::string m_game_version;
		std::vector<uint32_t> m_options; // as in s_convert_request. empty: the defaults
		uint32_t m_size = 256;           // pixels of each side, 16 to 1024
		float m_yaw = 0.f;               // degrees, turned around the figure's upright axis
		float m_pitch = 0.f;             // degrees, clamped to 60 either way
	};

	struct s_preview {
		uint32_t m_width = 0; // 0: there is no picture, m_problems says why. after a cancel it is empty too
		uint32_t m_height = 0;
		std::vector<uint8_t> m_rgba; // 4 bytes for each pixel, top row first, straight alpha, transparent background
		std::vector<s_problem> m_problems;
		std::string m_partial_warning; // only when the picture is missing parts of the selected model
	};

	struct s_saved_figure;

	/*
	* @brief Pictures of one mod with any of its options. What was read for one picture is kept for the next, so keep the object as long
	* as the user looks at the mod: the first picture takes about a second, the others a moment. It writes no files and keeps none open.
	* Belongs to one thread at a time, a worker. The files of the mod have to stay, also those of an unpacked zip.
	*/
	class c_preview_source {
	public:
		virtual ~c_preview_source() = default;

		/*
		* @param options - as in s_convert_request. Empty: the defaults.
		* @param size - pixels of each side, 16 to 1024.
		* @brief Failures come back in the result, only std::bad_alloc is thrown. After a cancel or a failure it can be asked again.
		*/
		virtual s_preview draw(std::span<const uint32_t> options, uint32_t size, std::stop_token cancel) = 0;

		/*
		* @brief The same picture turned, yaw and pitch in degrees. The default leaves them out: a source that cannot turn draws the front.
		*/
		virtual s_preview draw(std::span<const uint32_t> options, uint32_t size, float, float, std::stop_token cancel) {
			return draw(options, size, cancel);
		}

		/*
		* @param options - as for draw. Call on the owning worker, not for camera changes.
		* @param report - warnings and partial preview text, or failure details. No pixels. Empty after cancellation.
		* @brief An immutable scene that outlives this source and later selections. Null: fall back to draw unless cancelled.
		*/
		virtual std::shared_ptr<const s_saved_figure> figure(std::span<const uint32_t>, std::stop_token, s_preview& report) {
			report = {};
			return {};
		}

		/*
		* @brief On the owning thread after a successful draw or figure. Returns an independent source for another worker, or null if unsupported.
		*/
		virtual std::unique_ptr<c_preview_source> fork_preview() const { return {}; }
	};

	/*
	* @param mod, game - as in inspect_function.
	* @brief Returns at once, the files are read by the first draw or figure. Never null.
	*/
	using open_preview_function = std::unique_ptr<c_preview_source>(const std::filesystem::path& mod, const std::filesystem::path& game);

	using preview_function = s_preview(const s_preview_request& request, std::stop_token cancel); // one picture, nothing is kept

	inspect_function inspect;
	convert_function convert;
	open_preview_function open_preview;
	open_preview_function open_card_preview; // CLI pictures use the converted card's diffuse-only materials
	open_preview_function open_saved_preview; // model folder, second path unused. draw with empty options
	preview_function preview;
}
