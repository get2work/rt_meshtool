// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <flashgui/ui.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "app/preview_pictures.h"
#include "app/widgets.h"
#include "session/status.h"
#include "system/wardrobe_restore.h"

inline const rt_meshtool::s_game* page_game(const rt_meshtool::s_status& status) {
	const auto index = static_cast<size_t>(status.m_game);
	return index < status.m_games.size() ? &status.m_games[index] : nullptr;
}

struct s_preview_turn {
	using clock = std::chrono::steady_clock;
	float m_yaw = 0.f, m_pitch = 0.f;
	bool m_dragging = false, m_playing = true, m_pan = false;
	bool m_waiting_after_failure = false;
	int m_zoom = 100;
	fgui::s_pointf m_offset{}; // fractions of the fitted picture

	std::optional<clock::time_point> m_last;
	double m_elapsed = 0.; // negative during the pause after dragging

	float resolution(float side, float scale) const {
		return (std::min)(side * (std::max)(1.f, static_cast<float>(m_zoom) / 100.f), 768.f / scale);
	}

	void zoom(int delta) {
		m_zoom = std::clamp(m_zoom + delta, 50, 400);
		move(0.f, 0.f);
	}

	void move(float dx, float dy) {
		const float limit = static_cast<float>(m_zoom) * .005f - .1f;
		m_offset.m_x = std::clamp(m_offset.m_x + dx, -limit, limit);
		m_offset.m_y = std::clamp(m_offset.m_y + dy, -limit, limit);
	}

	void reset() {
		m_offset = {};
		m_zoom = 100;
		m_yaw = m_pitch = 0.f;
		m_elapsed = 0.;
		pause();
	}

	void pause() {
		m_dragging = false;
		m_last.reset();
	}

	float advance(clock::time_point now, bool dragging, float dx, float dy, bool covered = false, float side = 1.f) {
		if (covered) {
			pause();
			return 0.1f; // an indefinite rest also stops the check for uncovering
		}
		constexpr double interval = 1. / 60., spin_speed = 15., resume_after = 2.5;
		const double seconds = m_last ? std::chrono::duration<double>(now - *m_last).count() : 0.;
		m_last = now;
		if (dragging || m_dragging) {
			if (m_pan && m_dragging && dragging) {
				move(dx / side, dy / side);
			} else if (m_dragging && dragging) {
				m_yaw = std::remainder(m_yaw + dx * 0.6f, 360.f);
				m_pitch = std::clamp(m_pitch - dy * 0.4f, -35.f, 35.f);
			}
			m_dragging = dragging;
			m_elapsed = -resume_after;
			return dragging || !m_playing ? -1.f : static_cast<float>(resume_after);
		}

		if (!m_playing)
			return -1.f;

		// Extra frames from input and worker wakes must not add more turns.
		m_elapsed += seconds;
		if (m_elapsed < 0.)
			return static_cast<float>(-m_elapsed);
		const double steps = std::floor(m_elapsed / interval);
		m_elapsed -= steps * interval;
		m_yaw = static_cast<float>(std::remainder(m_yaw + steps * interval * spin_speed, 360.));
		return static_cast<float>(interval - m_elapsed);
	}
};

/*
* @brief The form and the full-window preview share one page. Neither owns the pictures.
*/
class c_page {
public:
	/*
	* @param form - written while the user types and chooses.
	*/
	rt_meshtool::s_action draw(fgui::c_ui_context& ui, c_widgets& widgets, const rt_meshtool::s_status& status, rt_meshtool::s_form& form,
		bool focused = true, bool covered = false);

	void ask_close() { m_wanted = dialog::close; }
	void show_about() { m_wanted = dialog::about; }
	void ask_remove(const rt_meshtool::s_model& model) {
		m_wanted = dialog::remove;
		m_pending_model = model.m_folder;
		m_pending_revision = revision(model);
	}

	void set_no_drop(bool no_drop) { m_no_drop = no_drop; } // the program runs as administrator
	void set_previews(c_preview_pictures* previews, c_preview_pictures* saved = nullptr);
	bool enlarged() const { return m_view != viewer::none; }
	std::string_view copy_details() const { return m_copy_details; } // only for this frame's copy action
	void show_card(const rt_meshtool::s_model& model);

	float redraw_after() const { return m_turn_after.value_or(-1.f); } // seconds until the large preview turns on its own, negative: never

private:
	enum class dialog : uint8_t { none, about, replace, remove, close, source, remove_preset, publish, discard, discard_draft };
	enum class page : uint8_t { home, group, model, preset, review, working };
	enum class viewer : uint8_t { none, mod, preset, saved };

	void draw_header();
	void draw_editor();
	void draw_content();
	void draw_folders(bool compact);
	void draw_mod();
	void draw_drop_area();
	void draw_source();
	void draw_found_mod();
	void draw_choices();
	bool layered() const;
	void draw_layers();
	void draw_notes(std::span<const std::string> wardrobe = {});
	void draw_wardrobe();
	bool can_discard_draft() const;
	bool source_available() const;
	void draw_preset(size_t index, std::span<const std::string_view> defaults);
	void draw_defaults();
	void draw_default(const std::string& context);
	void draw_wardrobe_review();
	void draw_wardrobe_notes();
	void draw_viewer();
	void draw_preview(s_preview_turn& turn, c_preview_pictures* source, const std::vector<int>& options, std::string_view note = {});
	bool interactive() const;
	bool silver_palace() const { return m_game && m_game->m_id == rt_meshtool::game_id::silver_palace; }
	static uint64_t revision(const rt_meshtool::s_model& model);
	void draw_convert();
	void draw_progress();
	void draw_result();
	void draw_models();
	void draw_model(int index, bool grouped);
	void edit_model(int index, const rt_meshtool::s_model_group* group = nullptr);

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
	const rt_meshtool::s_game* m_game = nullptr;
	rt_meshtool::s_form* m_form = nullptr;
	rt_meshtool::s_action m_answer;
	std::string m_copy_details;

	dialog m_wanted = dialog::none, m_open = dialog::none;
	std::filesystem::path m_pending_model;
	std::string m_pending_group;
	uint64_t m_pending_revision = 0;
	bool m_wardrobe_open = false, m_had_presets = false;
	page m_page = page::home;
	bool m_reviewing = false;
	bool m_had_warnings = false;
	uint32_t m_warning_serial = 0;
	std::string m_pending_preset, m_viewed_preset;
	uint32_t m_pending_serial = 0, m_page_serial = 0, m_pending_page_serial = 0;
	float m_game_room = 200.f; // for the text in the field of the game, as of the last frame
	c_preview_pictures* m_previews = nullptr;
	c_preview_pictures* m_saved = nullptr;
	viewer m_view = viewer::none;
	bool m_focused = false, m_covered = false, m_split = false;
	float m_group_room = 0.f;
	uint32_t m_mod_serial = 0, m_saved_serial = 0;
	std::filesystem::path m_folder;
	uint64_t m_revision = 0;
	std::string m_card_hash, m_card_name;
	bool m_card_only = false, m_saved_frame = false;
	s_preview_turn m_saved_turn;
	int m_about_tab = 0;
	std::string m_credits;
	bool m_no_drop = false;

	// kept across Enlarge, Back and device changes
	size_t m_layer_index = 0, m_layer_first = 0;
	s_preview_turn m_turn;
	std::optional<float> m_turn_after;
};
