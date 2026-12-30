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
	* @brief What the program does, without the window. Everything that can take long runs on one worker, update takes over what it
	* found out. All calls belong to one thread.
	*/
	class c_session {
	public:
		/*
		* @param start - where to look for the scripts folder first: the folder of the program.
		* @param self_update - the real app checks for a newer release at its start, the demo does not.
		* @param updated - "vX.Y.Z" it was just updated to, shown once.
		*/
		c_session(s_converter converter, const std::filesystem::path& start, bool self_update = false, std::string_view updated = {});
		~c_session();

		void set_wake(std::function<void()> wake) {
			m_worker.set_wake(wake);
			m_update_worker.set_wake(std::move(wake));
		}
		void update(); // once per frame

		const s_status& status() const { return m_status; }
		s_form& form() { return m_form; }

		void choose_scripts(const std::filesystem::path& folder);
		void choose_game(const std::filesystem::path& folder);
		void select_game(int index);

		void open_mod(const std::filesystem::path& mod); // a folder, a .zip, a Genshin .ini or a Silver Palace mesh file
		void choose_mod(int index);

		/*
		* @brief What was dropped on the window: a mod, or a scripts folder.
		*/
		void drop(const std::vector<std::filesystem::path>& paths);

		void convert();              // asks first if there is a model of this name
		void answer_replace(bool replace);
		void save_again();
		void cancel(); // the conversion, or the reading of a mod
		void cancel_for_close(); // also discard updates and prevent restart while closing

		void remove(int index);
		void remove_again();
		void convert_again(int index);

		void refresh(); // the user was in another program meanwhile
		void toggle_update(); // the check for updates checkbox
		bool busy() const { return m_worker.busy(); }

	private:
		void take_scripts(const std::filesystem::path& folder);
		void check_scripts(const std::filesystem::path& folder);
		void take_games(const s_game* preferred = nullptr);
		void check_game();
		void refresh_folders();
		bool accepts_source(const std::filesystem::path& path) const;
		void list();
		void clear_mod(const std::filesystem::path& mod); // what a job still finds out about the one before is not taken
		void refuse_mod(s_message message);
		void read_mod(const std::filesystem::path& folder);
		void take_inspection(const std::filesystem::path& folder, s_inspection inspection);
		void start_conversion();
		void end_conversion(const s_convert_result& result, store_result stored);
		void start_removing(const std::filesystem::path& folder);
		void start_library(); // rebuild the library the script opens, after a conversion or a removal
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
		std::filesystem::path m_scripts_start;    // the nearest root can differ by title
		std::optional<s_game> m_added_game;        // by hand
		uint32_t m_mod_serial = 0;                 // of the mod that was opened last
		std::filesystem::path m_folder;            // that was inspected, for a zip not the one the user chose
		std::shared_ptr<void> m_unpacked;          // keeps the files of a zip
		std::filesystem::path m_next_mod;          // came while another one was being read
		std::filesystem::path m_unread;            // original input, not an extracted folder
		std::optional<s_manifest> m_again;         // the model that is made once more from the mod being read
		std::string m_again_inner;                 // which of several mods it was made from
		std::filesystem::path m_work, m_place;     // of the conversion that runs or is blocked
		std::string m_running_name;
		std::vector<s_problem> m_left_out;         // the warnings of a conversion that is blocked
		std::filesystem::path m_removing;

		struct s_source {
			std::filesystem::path m_mod; // as the user chose it
			std::string m_inner;         // which one, if there were several in it
		};
		std::map<std::filesystem::path, s_source> m_sources; // of the models converted since the start. written nowhere

		c_worker m_update_worker; // its own thread: the check must not hold up the reading of a mod
		c_worker m_worker; // the last member, its job can use all others
	};
}
