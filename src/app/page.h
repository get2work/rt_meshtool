// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <flashgui/ui.h>

#include <chrono>
#include <filesystem>
#include <string>
#include <vector>

#include "app/preview_pictures.h"
#include "app/widgets.h"
#include "session/status.h"

/*
* @brief The one page that fills the window. It draws an s_status and answers with what the user wants. Of its own it only knows
* which question is open.
*/
class c_page {
public:
	/*
	* @param form - written while the user types and chooses.
	*/
	rt_meshtool::s_action draw(fgui::c_ui_context& ui, c_widgets& widgets, const rt_meshtool::s_status& status, rt_meshtool::s_form& form);

	void ask_close() { m_wanted = dialog::close; }
	void show_about() { m_wanted = dialog::about; }
	void ask_remove(const std::filesystem::path& folder) { m_wanted = dialog::remove; m_removing = folder; }

	void set_no_drop(bool no_drop) { m_no_drop = no_drop; } // the program runs as administrator
	void set_previews(c_preview_pictures* previews) { m_previews = previews; } // null: none
	void show_card(const rt_meshtool::s_model& model);

	float redraw_after() const { return m_turn_after; } // seconds until the large preview turns on its own, negative: never

private:
	enum class dialog : uint8_t { none, about, replace, remove, close, card };

	void draw_header();
	void draw_folders();
	void draw_mod();
	void draw_drop_area();
	void draw_found_mod();
	void draw_choices();
	void draw_notes();
	void draw_card();
	void draw_convert();
	void draw_models();
	void draw_model(int index);

	void draw_dialogs();
	void draw_question(const std::string& text, const char* no, const char* yes, rt_meshtool::action answer_no, rt_meshtool::s_action answer_yes, bool suggest_no = false);
	void draw_about();

	void name_cell(std::string_view text); // the first cell of a row
	void message_row(fgui::c_ui_key key, const rt_meshtool::s_message& message);
	void message(const rt_meshtool::s_message& message);
	bool button(fgui::c_ui_key key, std::string_view text, rt_meshtool::action answer, bool primary = false);
	void answer(rt_meshtool::action kind, int index = -1) { m_answer = { kind, index }; }

	// only during draw
	fgui::c_ui_context* m_ui = nullptr;
	c_widgets* m_widgets = nullptr;
	const rt_meshtool::s_status* m_status = nullptr;
	rt_meshtool::s_form* m_form = nullptr;
	rt_meshtool::s_action m_answer;

	dialog m_wanted = dialog::none, m_open = dialog::none;
	std::filesystem::path m_removing;
	float m_game_room = 200.f; // for the text in the field of the game, as of the last frame
	float m_inner_width = 0.f; // of the content of a group, as of the last frame
	c_preview_pictures* m_previews = nullptr;
	std::filesystem::path m_card_file;
	std::string m_card_hash, m_card_name;
	int m_about_tab = 0;
	std::string m_credits;
	bool m_no_drop = false;

	// the large preview: turned by a drag on it, on its own while idle
	float m_yaw = 0.f, m_pitch = 0.f;
	float m_idle = 100.f;   // seconds since the last turn by hand
	float m_turn_after = -1.f;
	bool m_dragging = false, m_preview_visible = false;
	std::chrono::steady_clock::time_point m_last_turn;
	uint32_t m_large_serial = 0;
	std::vector<int> m_large_options; // of the last picture that was shown, kept while the next is drawn
	float m_large_yaw = 0.f, m_large_pitch = 0.f;
	bool m_large_kept = false;
};
