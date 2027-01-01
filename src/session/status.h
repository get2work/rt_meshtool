// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "core/convert.h"
#include "system/game_folder.h"
#include "system/model_store.h"
#include "system/scripts_folder.h"
#include "system/sp_install.h"
#include "system/wardrobe_export.h"
#include "system/wardrobe_groups.h"

// everything the page shows. it is only data: the page draws it and answers with an s_action
namespace rt_meshtool {
	enum class message_level : uint8_t { note, good, warning, error };

	struct s_message {
		message_level m_level = message_level::note;
		std::string m_text; // empty: nothing to say
	};

	enum class game_state : uint8_t {
		found,
		not_found,
		wrong_folder,    // the one chosen by hand
		unreadable,      // no version in it, for example during an update
		unknown_version
	};

	// the user's own key file, which only a conversion for Silver Palace needs
	enum class key_state : uint8_t { found, missing, wrong_setting };

	enum class mod_state : uint8_t {
		none,
		reading,
		unread,  // chosen, but this version has no converter
		several, // one of s_status::m_mods has to be chosen
		ready,
		refused  // s_status::m_mod_message says why
	};

	enum class convert_state : uint8_t {
		idle,
		running,
		stopping,
		saving,  // the second try to put it into its place
		blocked, // converted, but the old model is in use
		done,
		cancelled,
		failed
	};

	enum class wardrobe_step : uint8_t { none, preparing, publishing, complete };

	struct s_model_row {
		s_model m_model;
		bool m_update = false;    // made for another version than the one installed
		bool m_has_source = false; // the mod is still where it was, as far as this run of the program knows
		sp::s_install_row m_install; // Silver Palace only; empty folder until checked
	};

	struct s_status {
		s_scripts_folder m_scripts;
		uint32_t m_scripts_serial = 0; // accepted folder choices, not discovery or refresh
		bool m_outside = false; // the program lies in none, so the folder has to be chosen at each start
		key_state m_keys = key_state::found;

		std::vector<s_game> m_games;
		int m_game = -1;
		game_state m_game_state = game_state::not_found;

		std::filesystem::path m_mod; // as chosen
		mod_state m_mod_state = mod_state::none;
		s_message m_mod_message;
		std::string m_mod_place; // of what is wrong: file and line
		std::vector<std::string> m_mods; // several in one folder
		s_inspection m_inspection;
		std::filesystem::path m_mod_folder; // that was read, once it is ready or has several finished sets: the previews draw it
		uint32_t m_mod_serial = 0;          // another one for each mod that is read, also the same one again
		std::shared_ptr<void> m_mod_keep;   // keeps the files of an unpacked archive

		convert_state m_convert_state = convert_state::idle;
		s_progress m_progress;
		s_message m_convert_message;
		std::string m_convert_off; // why the button is off. empty: it is on
		std::string m_details;     // for "Copy details", empty: there are none
		std::vector<std::string> m_notes; // what a finished conversion left out, a sentence each
		std::filesystem::path m_done_folder; // of the finished model, Silver Palace only
		bool m_ask_replace = false;

		std::string m_editing_preset; // stable ID, independent of the row order
		std::filesystem::path m_editing_model; // ordinary model folder, never a wardrobe preset
		bool m_editing_group = false;
		bool m_wardrobe_available = false;
		bool m_draft_dirty = false;
		wardrobe_step m_wardrobe_step = wardrobe_step::none;
		bool m_wardrobe_review = false;
		uint64_t m_wardrobe_bytes = 0;
		std::vector<std::string> m_wardrobe_notes;
		size_t m_wardrobe_removal_count = 0; // leading notes to keep visible during review

		std::vector<s_model_row> m_models;
		std::vector<s_model_group> m_model_groups;
		s_message m_models_message;
		bool m_refreshing_models = false; // checking Silver Palace links and game files in the background
		bool m_managing = false; // changing a Silver Palace model or its files in the game folder
		bool m_remove_blocked = false; // the model that m_models_message is about can be tried again
		s_message m_library_message; // the library that the script opens, after a conversion or a removal

		bool m_update_shown = false;   // the real app offers the checkbox, the demo does not update itself
		bool m_update_check = true;    // kept in rt_meshtool.cfg in the scripts folder
		s_message m_update_message;    // "Updating to .." / "Updated to .."
		bool m_update_restart = false; // the new exe was started, this one goes

		// the folders, the mod and the list stay as they are meanwhile
		bool locked() const {
			return m_wardrobe_review || m_convert_state == convert_state::running || m_convert_state == convert_state::stopping ||
				m_convert_state == convert_state::saving || m_convert_state == convert_state::blocked;
		}
	};

	// what the user types and chooses for the mod
	struct s_form {
		int m_mod = -1; // of s_status::m_mods
		std::string m_name;
		std::vector<int> m_options; // one for each of s_inspection::m_variants
		s_wardrobe_plan m_wardrobe;
		std::string m_preset_name;
		int m_wardrobe_state = 0; // Normal, Combat, Swimming, Transformation
	};

	enum class action : uint8_t {
		none,
		browse_scripts, browse_game, browse_mod, browse_zip,
		select_game, // m_index of s_status::m_games
		choose_mod,  // m_index of s_status::m_mods
		convert, replace, keep,
		cancel,      // while it runs, and when it is blocked
		save_again,  // when it is blocked
		copy_details,
		remove, convert_again, // m_index of s_status::m_models
		remove_again,
		toggle_update, // the check for updates checkbox
		stop_and_close, stay,
		preset_save, preset_update, preset_preview, preset_remove,
		wardrobe_save, wardrobe_prepare, wardrobe_publish, wardrobe_discard,
		preset_edit, edit_model, edit_model_folder, edit_model_zip, edit_apply, edit_cancel,
		edit_group, edit_group_folder, edit_group_zip,
		wardrobe_discard_draft,
		open_folder, // of s_status::m_models, without an index s_status::m_done_folder
		install, switch_model, uninstall, uninstall_all, refresh_models, open_target,
		make_preview // m_index of s_status::m_models
	};

	struct s_action {
		action m_kind = action::none;
		int m_index = -1;
		int m_member = -1; // absolute model row for group edits, or -1 for the Normal default
	};
}
