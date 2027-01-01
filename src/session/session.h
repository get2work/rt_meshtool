// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include "session/converter.h"
#include "session/status.h"
#include "session/worker.h"
#include "system/update.h"

namespace rt_meshtool {
	/*
	* @brief What the program does, without the window. Long jobs run on workers, update takes over what it
	* found out. All calls belong to one thread.
	*/
	class c_session {
	public:
		/*
		* @param start - where to look for the scripts folder first: the folder of the program.
		* @param self_update - the real app checks for a newer release at its start, the demo does not.
		* @param updated - "vX.Y.Z" it was just updated to, shown once.
		* @param initial_game - prefer this title if detected, before opening the scripts folder.
		*/
		c_session(s_converter converter, const std::filesystem::path& start, bool self_update = false, std::string_view updated = {},
			std::optional<game_id> initial_game = {});
		~c_session();

		void set_wake(std::function<void()> wake) {
			m_worker.set_wake(wake);
			m_models_worker.set_wake(wake);
			m_update_worker.set_wake(std::move(wake));
		}
		void update(); // once per frame

		const s_status& status() const { return m_status; }
		s_form& form() { return m_form; }

		void choose_scripts(const std::filesystem::path& folder);
		void choose_game(const std::filesystem::path& folder);
		void select_game(int index);

		void open_mod(const std::filesystem::path& mod); // a folder, an archive, a Genshin .ini or a Silver Palace mesh file
		void choose_mod(int index);

		/*
		* @brief What was dropped on the window: a mod, or a scripts folder.
		*/
		void drop(const std::vector<std::filesystem::path>& paths);

		void convert();              // asks first if there is a model of this name
		void answer_replace(bool replace);
		void wardrobe_action(action kind, int index = -1);
		void save_again();
		void cancel(); // the conversion, or the reading of a mod
		void cancel_for_close(); // also discard updates and prevent restart while closing

		void install(int index, bool switch_model = false);
		void uninstall(int index);
		void uninstall_all();
		void refresh_models();
		void make_preview(int index);
		void remove(int index); // delete from the library
		void remove_again();
		void convert_again(int index);
		void edit_model(int index, const std::filesystem::path& source = {});
		void edit_group(int index, const std::filesystem::path& source = {}, int member = -1);

		void refresh(); // the user was in another program meanwhile
		void toggle_update(); // the check for updates checkbox
		bool busy() const { return m_worker.busy() || m_models_worker.busy(); }

	private:
		void take_scripts(const std::filesystem::path& folder, std::optional<game_id> initial_game = {});
		void check_scripts(const std::filesystem::path& folder);
		void take_games(const s_game* preferred = nullptr);
		void check_game();
		void refresh_folders(bool tidied = false);
		void recall_game(const std::filesystem::path& scripts); // the Silver Palace folder that was chosen by hand earlier
		void note_game(); // for the next start, if no launcher knows it
		void tidy(); // what a program that was ended in the middle left in the models folder, and models in the folder of an earlier version
		bool accepts_source(const std::filesystem::path& path) const;
		void list();
		void check_models();
		void manage_model(sp::install_action kind, int index);
		bool importing() const;
		void clear_mod(const std::filesystem::path& mod); // what a job still finds out about the one before is not taken
		void refuse_mod(s_message message);
		void read_mod(const std::filesystem::path& folder);
		void take_inspection(const std::filesystem::path& folder, s_inspection inspection);
		struct s_wardrobe_job;
		void clear_wardrobe();
		void load_wardrobe(std::string_view group = {});
		bool dirty_wardrobe() const;
		std::string save_draft(const s_wardrobe_plan& plan);
		struct s_relink {
			std::shared_ptr<const s_model> m_model;
			std::string m_group;
			std::filesystem::path m_member; // stable across a relink and relisting
		};
		void begin_edit(int index, const std::filesystem::path& source, std::string group, std::filesystem::path member = {});
		void take_edit(s_relink link);
		void finish_edit(bool restore);
		void request_conversion();
		void start_wardrobe(bool publish);
		bool current_wardrobe(const s_wardrobe_job& job) const;
		void discard_wardrobe(bool changed);
		void start_conversion();
		store_result store_sp(s_convert_result& result, std::stop_token cancel) const;
		void end_conversion(const s_convert_result& result, store_result stored);
		void start_removing(const std::filesystem::path& folder);
		void forget_model(const std::filesystem::path& folder);
		void start_library(bool removed = false); // rebuild the library the script opens, after a conversion or a removal
		void drop_blocked();
		void find_reason();
		void read_waiting_mod();
		void invalidate_on_game_switch();
		friend struct s_update_test;
		friend struct s_session_test;
		void set_check(bool enabled);
		void stop_update();
		void start_update();
		void finish_update(s_update result);
		void apply_update(); // the verified new exe is in place, this one goes

		const s_game* game() const;
		game_id selected_game_id() const;
		std::filesystem::path models() const { return models_folder(m_status.m_scripts.m_path, selected_game_id()); }
		std::string drive() const;

		const s_converter m_converter;
		const bool m_self_update;
		s_status m_status;
		s_form m_form;
		enum class check_state { idle, pending, running, closing };
		check_state m_check = check_state::idle;
		s_update m_staged;

		bool m_refresh_pending = false;
		bool m_verifying_import = false;
		uint64_t m_models_serial = 0; // a new listing invalidates even a completed check awaiting poll
		bool m_models_notice = false;
		std::filesystem::path m_scripts_start;    // the nearest root can differ by title
		std::optional<s_game> m_added_game;        // by hand
		uint32_t m_mod_serial = 0;                 // of the mod that was opened last
		std::filesystem::path m_folder;            // that was inspected, for an archive not the one the user chose
		std::shared_ptr<void> m_unpacked;          // keeps the files of an archive
		std::filesystem::path m_next_mod;          // came while another one was being read
		std::filesystem::path m_unread;            // original input, not an extracted folder
		std::optional<s_manifest> m_again;         // the model that is made once more from the mod being read
		std::string m_again_inner;                 // which of several mods it was made from
		std::filesystem::path m_work, m_place;     // of the conversion that runs or is blocked
		std::string m_running_name;
		bool m_replacing = false; // what the user agreed to, including a later save attempt
		std::vector<s_problem> m_left_out;         // the warnings of a conversion that is blocked
		std::filesystem::path m_removing;
		struct s_edit {
			s_form m_before;
			uint32_t m_serial;
			std::shared_ptr<const s_model> m_model;
			std::vector<int> m_confirmed;
		};
		std::optional<s_edit> m_edit;
		std::optional<s_relink> m_relink; // awaiting inspection, possibly a choice of several mods
		s_wardrobe_plan m_clean_wardrobe; // last loaded or saved, including unchecked presets
		std::optional<s_wardrobe_plan> m_unsaved_export; // published but not saved as the clean draft
		bool m_restore_failed = false;
		bool m_recovered_wardrobe = false; // based on the catalog, not a saved draft
		std::filesystem::path m_draft_root;
		bool m_emptied_wardrobe = false; // removing the last preset can match a new, empty draft
		std::shared_ptr<s_wardrobe_job> m_review;

		struct s_source {
			std::filesystem::path m_mod; // as the user chose it
			std::string m_inner;         // which one, if there were several in it
		};
		std::map<std::filesystem::path, s_source> m_sources; // of the models converted since the start. written nowhere

		c_worker m_models_worker; // status only: never holds up selection or opening a mod
		c_worker m_update_worker; // its own thread: the check must not hold up the reading of a mod
		c_worker m_worker; // the last member, its job can use all others
	};
}
