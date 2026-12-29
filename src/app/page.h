// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <flashgui/ui.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>
#include <filesystem>
#include <string>
#include <vector>

#include "app/preview_pictures.h"
#include "app/widgets.h"
#include "session/status.h"

struct s_preview_turn {
	using clock = std::chrono::steady_clock;
	float m_yaw = 0.f, m_pitch = 0.f;
	bool m_dragging = false, m_playing = true, m_pan = false;
	int m_zoom = 100;
	fgui::s_pointf m_offset{}; // fractions of the fitted picture

	std::optional<clock::time_point> m_last;
	double m_elapsed = 0.; // negative during the pause after dragging

	float resolution(float side, float scale) const {
		// The software rasterizer takes sixteen samples per pixel. Refine at rest.
		const bool turning = m_dragging ? !m_pan || m_playing : m_playing && m_elapsed >= 0.;
		const float pixels = turning ? 320.f : 768.f;
		return (std::min)(side * (std::max)(1.f, static_cast<float>(m_zoom) / 100.f), pixels / scale);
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

// Names are all an old conversion recorded. Do not infer an option from its position or the current form.
inline std::optional<std::vector<int>> linked_options(const rt_meshtool::s_manifest& saved, const rt_meshtool::s_inspection& mod) {
	if (mod.m_character_id.empty() || mod.m_character_id != saved.m_character_id || mod.m_outfit_id.empty() ||
		mod.m_outfit_id != saved.m_outfit_id || mod.m_variants.size() != saved.m_variants.size())
		return {};
	std::vector<int> options;
	for (const auto& variant : mod.m_variants) {
		const auto same = [&](const auto& entry) { return entry.first == variant.m_name; };
		if (variant.m_name.empty() || std::count_if(saved.m_variants.begin(), saved.m_variants.end(), same) != 1 ||
			std::count_if(mod.m_variants.begin(), mod.m_variants.end(), [&](const auto& other) { return other.m_name == variant.m_name; }) != 1)
			return {};
		const auto& name = std::find_if(saved.m_variants.begin(), saved.m_variants.end(), same)->second;
		const auto& values = variant.m_options;
		if (name.empty() || std::count(values.begin(), values.end(), name) != 1)
			return {};
		options.push_back(static_cast<int>(std::find(values.begin(), values.end(), name) - values.begin()));
	}
	return options;
}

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
		m_removing = model.m_folder;
		m_removing_revision = revision(model);
	}

	void set_no_drop(bool no_drop) { m_no_drop = no_drop; } // the program runs as administrator
	void set_previews(c_preview_pictures* previews, c_preview_pictures* saved = nullptr);
	bool enlarged() const { return m_view != viewer::none; }
	void show_card(const rt_meshtool::s_model& model);

	float redraw_after() const { return m_turn_after.value_or(-1.f); } // seconds until the large preview turns on its own, negative: never

private:
	enum class dialog : uint8_t { none, about, replace, remove, close };
	enum class viewer : uint8_t { none, mod, saved };

	void draw_header();
	void draw_folders();
	void draw_mod();
	void draw_drop_area();
	void draw_found_mod();
	void draw_choices();
	void draw_notes();
	void draw_viewer();
	void draw_preview(s_preview_turn& turn, c_preview_pictures* source, const std::vector<int>& options, std::string_view note = {});
	bool interactive() const;
	static uint64_t revision(const rt_meshtool::s_model& model);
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
	uint64_t m_removing_revision = 0;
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
	s_preview_turn m_turn;
	std::optional<float> m_turn_after;
};
