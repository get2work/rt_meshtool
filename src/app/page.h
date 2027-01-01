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

#include "app/layers.h"
#include "app/preview_pictures.h"
#include "app/widgets.h"
#include "session/status.h"
#include "system/studio_settings.h"
#include "system/wardrobe_restore.h"

inline const rt_meshtool::s_game* page_game(const rt_meshtool::s_status& status) {
	const auto index = static_cast<size_t>(status.m_game);
	return index < status.m_games.size() ? &status.m_games[index] : nullptr;
}

inline constexpr float turned_front = -20.f; // a figure of Silver Palace is looked at a little from the side

struct s_preview_turn {
	using clock = std::chrono::steady_clock;
	float m_yaw = 0.f, m_pitch = 0.f;
	bool m_dragging = false, m_playing = true, m_pan = false;
	bool m_turned = false, m_accelerated = false;
	bool m_can_pose = false;
	int m_pose = 0; // preview only, independent of the camera and the outfit
	int m_pointer = -1;
	fgui::s_pointf m_position{};
	float m_wheel = 0.f;
	bool m_advanced = false;
	bool m_waiting_after_failure = false;
	bool m_started = false;  // there was a picture
	float m_front = 0.f;     // where it begins
	int m_zoom = 100;
	fgui::s_pointf m_offset{}; // fractions of the fitted picture

	std::optional<clock::time_point> m_last;
	double m_elapsed = 0.; // negative during the pause after dragging

	rt_meshtool::s_layer_camera camera() const {
		return { m_yaw, m_pitch, m_offset.m_x, m_offset.m_y, m_zoom, m_playing, m_turned };
	}

	void save_camera(rt_meshtool::s_studio_settings& settings) const {
		settings.m_has_camera = true;
		settings.m_yaw = m_yaw;
		settings.m_pitch = m_pitch;
		settings.m_pan_x = m_offset.m_x;
		settings.m_pan_y = m_offset.m_y;
		settings.m_zoom = m_zoom;
		settings.m_playing = m_playing;
	}

	void switch_view(rt_meshtool::s_layer_looks& looks, int previous) {
		looks.m_states[previous].m_camera = camera();
		restore_view(looks.current().m_camera);
	}

	void restore_view(const std::optional<rt_meshtool::s_layer_camera>& view) {
		pause();
		m_wheel = 0.f;
		m_elapsed = 0.;
		// A new tab starts at the angle the player was looking at.
		if (view) {
			m_yaw = view->m_yaw;
			m_pitch = view->m_pitch;
			m_offset = { view->m_x, view->m_y };
			m_zoom = view->m_zoom;
			m_playing = view->m_playing;
			m_turned = view->m_turned;
		}
	}

	void face(float yaw) { m_yaw = m_front = yaw; }

	float resolution(float side, float scale) const {
		return (std::min)(side * (std::max)(1.f, static_cast<float>(m_zoom) / 100.f), 768.f / scale);
	}

	void zoom(int delta) {
		m_zoom = std::clamp(m_zoom + delta, 50, 400);
		move(0.f, 0.f);
	}

	void wheel(float notches) {
		m_wheel += std::clamp(notches, -14.f, 14.f) * 25.f;
		const auto amount = static_cast<int>(m_wheel);
		m_wheel -= static_cast<float>(amount);
		zoom(amount);
	}

	void drag(float dx, float dy, float side, bool pan) {
		if (pan) {
			move(dx / side, dy / side);
		} else {
			m_yaw = std::remainder(m_yaw + dx * 0.6f, 360.f);
			m_pitch = std::clamp(m_pitch + dy * 0.4f, -35.f, 35.f);
			m_turned |= dx != 0.f || dy != 0.f;
		}
	}

	void move(float dx, float dy) {
		const float limit = static_cast<float>(m_zoom) * .005f - .1f;
		m_offset.m_x = std::clamp(m_offset.m_x + dx, -limit, limit);
		m_offset.m_y = std::clamp(m_offset.m_y + dy, -limit, limit);
	}

	void reset() {
		m_offset = {};
		m_pan = false;
		m_wheel = 0.f;
		m_zoom = 100;
		m_yaw = m_front;
		m_pitch = 0.f;
		m_elapsed = 0.;
		pause();
	}

	void pause() {
		m_dragging = false;
		m_pointer = -1;
		m_last.reset();
	}

	void end_frame(bool scheduled) {
		if (!m_advanced || !scheduled)
			pause();
		m_advanced = false;
	}

	float advance(clock::time_point now, bool dragging, float dx, float dy, bool covered = false, float side = 1.f, bool flat = false) {
		if (covered) {
			pause();
			return 0.1f; // an indefinite rest also stops the check for uncovering
		}
		m_advanced = true;
		constexpr double interval = 1. / 60., spin_speed = 15., resume_after = 2.5;
		const double seconds = m_last ? std::chrono::duration<double>(now - *m_last).count() : 0.;
		m_last = now;
		if (dragging || m_dragging) {
			if (m_dragging && dragging)
				drag(dx, dy, side, flat || m_pan);
			m_dragging = dragging;
			m_elapsed = -resume_after;
			return dragging || flat || !m_playing ? -1.f : static_cast<float>(resume_after);
		}

		if (flat || !m_playing)
			return -1.f;

		// Extra frames from input and worker wakes must not add more turns.
		m_elapsed += seconds;
		if (m_elapsed < 0.)
			return static_cast<float>(-m_elapsed);
		if (m_accelerated) {
			m_yaw = static_cast<float>(std::remainder(m_yaw + m_elapsed * spin_speed, 360.));
			m_elapsed = 0.;
			return 0.f; // hardware Present paces the next view
		}
		const double steps = std::floor(m_elapsed / interval);
		m_elapsed -= steps * interval;
		m_yaw = static_cast<float>(std::remainder(m_yaw + steps * interval * spin_speed, 360.));
		return static_cast<float>(interval - m_elapsed);
	}
};

inline std::string studio_model_key(const std::filesystem::path& folder) {
	const auto key = (folder.parent_path().filename() / folder.filename()).generic_u8string();
	return { reinterpret_cast<const char*>(key.data()), key.size() };
}

struct s_layer_layout {
	float m_rail, m_stage, m_options;

	explicit s_layer_layout(float width) {
		m_rail = std::clamp(std::floor(width * .222f), 156.f, 304.f);
		m_stage = width - 2.f * m_rail - 52.f; // panel insets, two gaps and focus rings
		m_options = m_rail - 16.f;
	}
};

struct s_studio_restore {
	rt_meshtool::s_studio_settings m_settings;
	std::filesystem::path m_scripts;
	bool m_pending = false;

	// Only the current library supplies paths. A late result must not take over a new source or another library.
	const rt_meshtool::s_model* take(const rt_meshtool::s_status& status) {
		if (!m_pending)
			return nullptr;
		const auto* const game = page_game(status);
		if (!game || game->m_id != m_settings.m_game || status.m_scripts.m_path != m_scripts ||
			status.m_scripts.m_state != rt_meshtool::folder_state::good || !status.m_mod.empty() ||
			status.m_mod_state != rt_meshtool::mod_state::none || !status.m_mod_message.m_text.empty()) {
			m_pending = false;
			return nullptr;
		}
		if (status.m_refreshing_models || (status.m_models.empty() && !status.m_models_message.m_text.empty()))
			return nullptr;
		m_pending = false;
		for (const auto& row : status.m_models) {
			const auto& model = row.m_model;
			if (model.m_manifest.m_game_id == game->m_id && studio_model_key(model.m_folder) == m_settings.m_model)
				return &model;
		}
		return nullptr;
	}

	void apply(s_preview_turn& turn) const {
		if (!m_settings.m_has_camera)
			return;
		turn.restore_view(rt_meshtool::s_layer_camera{ m_settings.m_yaw, m_settings.m_pitch, m_settings.m_pan_x, m_settings.m_pan_y,
			m_settings.m_zoom, m_settings.m_playing, true });
		turn.zoom(0); // limit pan to the restored zoom
	}
};

// Edit can start with a fresh source or continue behind the progress page.
inline void update_layer_edit(rt_meshtool::s_layer_looks& looks, std::optional<rt_meshtool::s_layer_looks>& before,
	s_preview_turn& turn, bool new_source, bool editing) {
	if (new_source) {
		looks = {};
		before.reset();
	}
	if (editing && !before) {
		looks.current().m_camera = turn.camera();
		before = std::move(looks);
		looks = {};
	} else if (!editing && before) {
		looks = std::move(*before);
		before.reset();
		turn.restore_view(looks.current().m_camera);
	}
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
		m_pending_model = model.m_folder;
		m_pending_revision = revision(model);
	}

	int ui_size() const { return m_ui_size; }
	void restore(const rt_meshtool::s_studio_settings& settings, const std::filesystem::path& scripts) {
		m_ui_size = settings.m_ui_size;
		m_restore = { settings, scripts, !settings.m_model.empty() };
	}
	rt_meshtool::s_studio_settings preferences(const rt_meshtool::s_status& status) const;

	void set_hardware(bool hardware) { m_hardware = hardware; }
	void pause_views() {
		m_turn.pause();
		m_saved_turn.pause();
	}
	void set_no_drop(bool no_drop) { m_no_drop = no_drop; } // the program runs as administrator
	void set_previews(c_preview_pictures* previews, c_preview_pictures* saved = nullptr);
	bool enlarged() const { return m_view != viewer::none; }
	std::string_view copy_details() const { return m_copy_details; } // only for this frame's copy action
	void show_card(const rt_meshtool::s_model& model);

	float redraw_after() const { return m_turn_after.value_or(-1.f); } // seconds until the large preview turns on its own, negative: never

private:
	enum class dialog : uint8_t { none, about, replace, remove, close, source, remove_preset, publish, discard, discard_draft, uninstall_all };
	enum class page : uint8_t { home, group, model, preset, review, working };
	enum class folders : uint8_t { none, setup, settings };
	enum class viewer : uint8_t { none, mod, preset, saved };

	void draw_studio();
	float control_pitch() const;
	float button_room(std::string_view label) const;
	void draw_header(bool compact);
	void show_library();
	bool back_button(fgui::c_ui_key key, std::string_view label);
	void draw_library(float height);
	void draw_library_messages();
	void draw_details(int index);
	void draw_install(int index, bool available);
	void draw_model_menu(int index, bool available);
	void select_model(const rt_meshtool::s_model& model);
	void draw_saved(const rt_meshtool::s_model& model);
	uint64_t installation_revision() const;
	void separator(fgui::c_ui_key key);
	void draw_editor();
	void draw_content();
	void draw_folders();
	void draw_mod();
	void draw_drop_area();
	void draw_found_mod();
	void draw_choices();
	void draw_outfits(const std::vector<std::string>& outfits);
	void draw_source_identity();
	bool layered() const;
	void draw_layers(float height);
	void select_visible_part(std::span<const size_t> visible);
	void draw_parts(float height);
	void draw_options(float width, float height);
	void remember_look();
	float draw_states(float room);
	float draw_versions(float width, float height);
	void draw_history(float hold, float undo, float reset, bool wrap);
	bool icon_button(const fgui::s_ui_item& item, bool gear);
	void draw_option(const fgui::s_ui_item& item, std::string_view name, const std::vector<int>& with,
		fgui::s_pointf frame, float label_height, bool chosen);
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
	void draw_canvas(s_preview_turn& turn, c_preview_pictures* source, const std::vector<int>& options, float height);
	void draw_preview(s_preview_turn& turn, c_preview_pictures* source, const std::vector<int>& options, std::string_view note = {});
	bool interactive() const;
	bool silver_palace() const { return m_game && m_game->m_id == rt_meshtool::game_id::silver_palace; }
	bool preview_only() const { return silver_palace() && !m_status->m_inspection.m_convertible && m_status->m_inspection.m_finished.empty(); }
	static uint64_t revision(const rt_meshtool::s_model& model);
	void draw_convert();
	void draw_convert_action();
	void draw_progress();
	void draw_result();
	void draw_models();
	bool matches(const rt_meshtool::s_model& model) const;
	void edit_model(int index, const rt_meshtool::s_model_group* group = nullptr, std::string_view label = "Edit");

	void draw_dialogs();
	void draw_question(const std::string& text, const char* no, const char* yes, rt_meshtool::action answer_no, rt_meshtool::s_action answer_yes, bool suggest_no = false);
	void draw_about();

	void name_cell(std::string_view text); // the first cell of a row
	void message_row(fgui::c_ui_key key, const rt_meshtool::s_message& message);
	void message(const rt_meshtool::s_message& message);
	bool button(fgui::c_ui_key key, std::string_view text, rt_meshtool::action answer, bool primary = false);
	void answer(rt_meshtool::action kind, int index = -1, int member = -1) { m_answer = { kind, index, member }; }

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
	bool m_pending_member = false;
	uint64_t m_pending_revision = 0;
	bool m_wardrobe_open = false, m_had_presets = false, m_group_active = false;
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
	bool m_focused = false, m_covered = false;
	int m_ui_size = 100;
	s_studio_restore m_restore;
	std::filesystem::path m_last_model;
	folders m_folders = folders::none;
	uint32_t m_scripts_serial = 0;
	bool m_library = false, m_browsing = false, m_initialized = false;
	bool m_stage = false;
	float m_stage_width = 0.f, m_stage_height = 0.f;
	std::string m_search;
	std::filesystem::path m_source_path, m_done, m_installation;
	rt_meshtool::mod_state m_source_state = rt_meshtool::mod_state::none;
	uint64_t m_pending_installation = 0;
	float m_group_room = 0.f;
	uint32_t m_mod_serial = 0, m_saved_serial = 0;
	std::filesystem::path m_folder;
	uint64_t m_revision = 0;
	std::string m_card_hash, m_card_name;
	bool m_embedded = false, m_card_only = false, m_saved_frame = false;
	s_preview_turn m_saved_turn;
	int m_about_tab = 0;
	std::string m_credits;
	bool m_hardware = false;
	bool m_no_drop = false;

	// kept across Enlarge, Back and device changes
	size_t m_layer_index = 0, m_layer_first = 0;
	std::optional<uint32_t> m_manage_states;
	bool m_show_wardrobe = false;
	rt_meshtool::s_layer_looks m_looks;
	std::optional<rt_meshtool::s_layer_looks> m_before_edit;
	bool m_compare = false;
	s_preview_turn m_turn;
	std::optional<float> m_turn_after;
};
