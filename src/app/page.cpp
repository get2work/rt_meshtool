// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/page.h"

#include <algorithm>
#include <cmath>

#include "session/texts.h"
#include "system/files.h"
#include "system/library.h"

using namespace fgui;
using namespace rt_meshtool;

static constexpr float name_width = 108.f;   // the first column of all rows
static constexpr float button_width = 100.f;
static ui_color color_of(message_level level) {
	switch (level) {
	case message_level::good: return ui_color::status_success;
	case message_level::warning: return ui_color::status_warning;
	case message_level::error: return ui_color::status_error;
	default: return ui_color::text_secondary;
	}
}

static s_ui_group_desc fixed_group() {
	s_ui_group_desc desc;
	desc.m_collapsible = false;
	return desc;
}

void c_page::set_previews(c_preview_pictures* previews, c_preview_pictures* saved) {
	m_previews = previews;
	m_saved = saved;
	m_card_only = false;
	pause_views();
	if (!previews && m_open != dialog::none) {
		m_wanted = m_open;
		m_open = dialog::none;
	}
}

bool c_page::interactive() const {
	return m_focused && m_open == dialog::none && m_wanted == dialog::none && !m_status->locked() && !m_status->m_managing && !m_status->m_ask_replace;
}

bool c_page::layered() const {
	const auto count = m_status->m_inspection.m_variants.size();
	return !enlarged() && (m_page != page::home || m_folder.empty()) && !m_reviewing && m_game && m_game->m_id == game_id::genshin &&
		m_status->m_mod_state == mod_state::ready && !m_status->m_mod.empty() && count == m_form->m_options.size() &&
		std::ranges::any_of(m_status->m_inspection.m_variants, [](const auto& row) { return row.m_options.size() > 1; });
}

s_action c_page::draw(c_ui_context& ui, c_widgets& widgets, const s_status& status, s_form& form, bool focused, bool covered) {
	m_ui = &ui;
	m_widgets = &widgets;
	m_status = &status;
	m_game = page_game(status);
	m_form = &form;
	m_focused = focused;
	m_covered = covered;
	// A conversion can finish before the next frame ever sees it running.
	const bool requested = m_answer.m_kind == action::convert || m_answer.m_kind == action::replace || m_answer.m_kind == action::wardrobe_prepare ||
		m_answer.m_kind == action::wardrobe_publish || m_answer.m_kind == action::edit_apply || m_answer.m_kind == action::preset_save ||
		m_answer.m_kind == action::wardrobe_save;
	const bool loaded = m_mod_serial != status.m_mod_serial;
	const bool warnings = !status.m_wardrobe_notes.empty() || (status.m_convert_state == convert_state::done && !status.m_notes.empty());
	if (warnings && (requested || !m_had_warnings || loaded || m_reviewing != status.m_wardrobe_review))
		++m_warning_serial;
	m_had_warnings = warnings;
	const auto preset_index = static_cast<size_t>(m_answer.m_index);
	if ((m_answer.m_kind == action::preset_preview || m_answer.m_kind == action::preset_edit) && preset_index < form.m_wardrobe.m_presets.size()) {
		const auto& preset = form.m_wardrobe.m_presets[preset_index];
		if (std::ranges::equal(preset.m_options, form.m_options, [](uint32_t a, int b) { return a == static_cast<uint32_t>(b); })) {
			m_show_wardrobe = false;
			m_layer_first = 0;
		}
	}
	const bool cancelled = m_answer.m_kind == action::edit_cancel && (m_page == page::model || m_page == page::group);
	m_answer = {};
	m_copy_details.clear();
	m_turn_after.reset();
	m_saved_frame = false;
	m_stage = false;
	if (loaded || status.m_mod != m_source_path || status.m_mod_state != m_source_state) {
		// A read finishing after Back must not take the user out of the library or settings.
		const bool background = m_source_state == mod_state::reading && status.m_mod == m_source_path && (m_library || m_folders != folders::none);
		m_source_path = status.m_mod;
		m_source_state = status.m_mod_state;
		if (!background && (!status.m_mod.empty() || !status.m_mod_message.m_text.empty()) && (m_initialized || m_view != viewer::saved)) {
			m_folder.clear();
			m_view = viewer::none;
			m_folders = folders::none;
			m_library = m_browsing = false;
		}
	}
	if (requested && !status.m_ask_replace)
		m_done.clear();
	const bool together = status.m_mod_state == mod_state::several && !status.m_mod_folder.empty();
	const bool new_source = loaded || (status.m_mod_state != mod_state::ready && !together);
	if (new_source) {
		m_layer_index = m_layer_first = 0;
		m_compare = m_show_wardrobe = false;
		m_turn = {};
		m_turn.face(silver_palace() ? turned_front : 0.f);
		if (!silver_palace() && std::ranges::any_of(status.m_inspection.m_variants, [](const auto& row) { return row.m_options.size() > 1; }))
			m_turn.m_playing = false;
		m_mod_serial = status.m_mod_serial;
		m_wardrobe_open = m_had_presets = false;
		if (m_view == viewer::mod || m_view == viewer::preset)
			m_view = viewer::none;
	}

	const bool editing = !status.m_editing_preset.empty() || !status.m_editing_model.empty();
	// Relinking an already open mod need not change its serial. A nested preset edit is not a new group.
	const bool entering_group = status.m_editing_group && !m_group_active;
	m_group_active = status.m_editing_group;
	update_layer_edit(m_looks, m_before_edit, m_turn, new_source || entering_group, editing);
	if (cancelled && !editing && !status.m_editing_group)
		show_library();
	if (status.m_scripts_serial != m_scripts_serial) {
		if (status.m_scripts.m_state != folder_state::good) {
			m_scripts_serial = status.m_scripts_serial;
		} else if (m_game && status.m_game_state == game_state::found) {
			m_scripts_serial = status.m_scripts_serial;
			m_search.clear();
			m_view = viewer::none;
			show_library();
		}
	}
	page next = page::home;
	if (!silver_palace()) {
		if (status.m_wardrobe_review)
			next = page::review;
		else if (status.locked())
			next = page::working;
		else if (!status.m_editing_preset.empty())
			next = page::preset;
		else if (!status.m_editing_model.empty())
			next = page::model;
		else if (status.m_editing_group)
			next = page::group;
	} else if (status.locked()) {
		next = page::working;
	}
	const bool presets = status.m_wardrobe_available && !form.m_wardrobe.m_presets.empty();
	if ((presets && !m_had_presets) || next == page::group)
		m_wardrobe_open = true;
	m_had_presets = presets;
	if (m_page != next) {
		// popups belong to their window. keep a close request across the end of staging.
		if (m_open == dialog::close)
			m_wanted = dialog::close;
		m_open = dialog::none;
		if (m_page != page::working && (next == page::group || next == page::model || next == page::preset))
			m_layer_index = m_layer_first = 0;
		m_compare = false;
		m_show_wardrobe = false;
		m_page = next;
		++m_page_serial;
		m_view = viewer::none;
		m_turn_after = 0.f;
	} else if ((loaded && layered()) || (requested && !status.m_ask_replace &&
		(status.m_convert_state == convert_state::done || status.m_convert_state == convert_state::failed))) {
		++m_page_serial;
	}

	m_reviewing = m_page == page::review;
	if (m_reviewing)
		m_view = viewer::none;
	s_ui_window_desc desc;
	desc.m_title_bar = false;
	desc.m_fill_target = true;
	const auto was = m_view;
	const auto padding = ui.override_metric(&s_ui_metrics::m_panel_padding, enlarged() || m_page == page::home || layered() ? 8.f : 16.f);
	// Separate scroll offsets: opening from the bottom of the library must still show Back.
	const auto key = enlarged() ? c_ui_key("viewer") : c_ui_key(m_page_serial);
	if (const auto window = ui.window(key, "rt_meshtool", desc)) {
		const auto inner = ui.override_metric(&s_ui_metrics::m_panel_padding, 12.f);
		if (m_reviewing) {
			draw_wardrobe_review();
		} else if (m_page == page::working) {
			draw_progress();
		} else if (enlarged()) {
			draw_viewer();
		} else {
			draw_content();
		}
		draw_dialogs();
	}
	if (m_saved) {
		if (!m_saved_frame)
			m_saved->begin_frame({}, {}, 0, {});
		m_saved->end_frame();
	}
	m_turn.end_frame(m_turn_after.has_value());
	m_saved_turn.end_frame(m_turn_after.has_value());
	if (was != m_view || !interactive() || m_covered || m_folders != folders::none || m_browsing)
		m_compare = false;
	if (was != m_view || m_answer.m_kind != action::none)
		m_turn_after = 0.f;
	return m_answer;
}

void c_page::draw_content() {
	if (m_page == page::home) {
		draw_studio();
		return;
	}
	draw_editor();
	if (layered()) {
		separator("divider");
		draw_layers(m_ui->renderer().target_size().m_y - 38.f - control_pitch() - m_ui->metrics().m_row_gap);
		return;
	}
	draw_result();
	m_group_room = m_ui->renderer().target_size().m_x - 66.f;
	{
		const auto group = m_ui->row("preview", { s_ui_track::flex() });
		if (!group)
			return;
		const auto id = m_ui->push_id(m_mod_serial);
		if (source_available())
			draw_preview(m_turn, m_previews, m_form->m_options);
		else
			message({ message_level::warning, "Choose an available source appearance to preview this model." });
	}
	draw_mod();
}

// parts -----------------------------------------------------------------------------------------------------------

void c_page::name_cell(std::string_view text) {
	s_ui_label_desc desc;
	desc.m_color = ui_color::text_secondary;
	m_widgets->label(text, desc);
}

void c_page::message(const s_message& message) {
	s_ui_label_desc desc;
	desc.m_wrap = true;
	desc.m_color = color_of(message.m_level);
	m_widgets->label(message.m_text, desc);
}

void c_page::message_row(c_ui_key key, const s_message& text) {
	if (text.m_text.empty())
		return;
	const auto row = m_ui->row(key, { s_ui_track::fixed(name_width), s_ui_track::flex() });
	m_ui->space(0.f);
	message(text);
}

bool c_page::button(c_ui_key key, std::string_view text, action kind, bool primary) {
	s_ui_button_desc desc;
	desc.m_primary = primary;
	const auto ink = m_ui->override_color(ui_color::text_primary, m_ui->color(primary ? ui_color::text_on_accent : ui_color::text_primary));
	const bool pressed = m_ui->button(key, text, desc).m_activated;
	if (pressed && kind != action::none) {
		if (kind == action::copy_details)
			m_copy_details = m_status->m_details;
		answer(kind);
	}
	return pressed;
}

void c_page::draw_editor() {
	const auto& status = *m_status;
	const bool group = m_page == page::group, preset = m_page == page::preset;
	const auto back = s_ui_track::fixed(34.f);
	if (const auto row = group ? m_ui->row("editor", { back, s_ui_track::flex() }) :
		m_ui->row("editor", { back, s_ui_track::flex(), s_ui_track::fixed(button_width), s_ui_track::content() })) {
		const auto off = m_ui->disabled(status.locked(), "Wait until the model is finished");
		if (back_button("back", group ? "Back to library" : "Cancel edit and go back"))
			answer(action::edit_cancel);
		{
			const auto size = m_ui->override_metric(&s_ui_metrics::m_text, m_ui->metrics().m_text_title);
			m_ui->label(group ? "Edit wardrobe" : preset ? "Edit preset" : "Edit model", { .m_semibold = true });
		}
		if (!group) {
			button("cancel", "Cancel", action::edit_cancel);
			const auto& name = preset ? m_form->m_preset_name : m_form->m_name;
			const auto unnamed = m_ui->disabled(name.find_first_not_of(' ') == std::string::npos, "Enter a name first");
			const auto unavailable = m_ui->disabled(!source_available(), "Choose an available source appearance");
			const auto blocked = m_ui->disabled(!preset && !status.m_convert_off.empty(), status.m_convert_off);
			button("apply", "Apply changes", action::edit_apply, true);
		}
	}
}

// folders ---------------------------------------------------------------------------------------------------------

void c_page::draw_folders() {
	if (const auto display = m_ui->group("display", "Appearance", fixed_group())) {
		constexpr int sizes[] = { 80, 90, 100, 110, 125 };
		const auto row = m_ui->row("scale", { s_ui_track::fixed(name_width), s_ui_track::flex() });
		name_cell("UI size");
		int chosen = static_cast<int>(std::ranges::find(sizes, m_ui_size) - sizes);
		const auto height = m_ui->override_metric(&s_ui_metrics::m_tab_bar, m_widgets->scaled(32.f));
		const auto padding = m_ui->override_metric(&s_ui_metrics::m_control_padding, 6.f);
		if (m_ui->tabs("size", chosen, { "80%", "90%", "100%", "110%", "125%" }).m_changed && static_cast<size_t>(chosen) < std::size(sizes)) {
			m_ui_size = sizes[chosen];
			m_turn_after = 0.f;
		}
	}
	const auto group = m_ui->group("folders", m_status->m_update_shown ? "Folders and updates" : "Folders", fixed_group());
	if (!group)
		return;
	const auto off = m_ui->disabled(m_status->locked(), "Wait until the model is finished");
	const auto& scripts = m_status->m_scripts;
	if (scripts.m_state == folder_state::good && scripts.m_path.empty()) {
		message({ message_level::note, "Read-only demo. Folder actions are unavailable and no models are saved." });
		return;
	}
	if (const auto row = m_ui->row("scripts", { s_ui_track::fixed(name_width), s_ui_track::flex(), s_ui_track::fixed(button_width) })) {
		name_cell("Scripts folder");
		m_widgets->path_box("path", to_text(scripts.m_path), "No folder chosen");
		button("browse", "Browse..", action::browse_scripts);
	}
	auto scripts_text = scripts_message(scripts.m_state, m_game ? m_game->m_id : game_id::genshin);
	if (!m_game && (scripts.m_state == folder_state::wrong || scripts.m_state == folder_state::good)) {
		scripts_text = { message_level::note, "Select a game to check the scripts folder." };
	}
	message_row("scripts text", scripts_text);
	if (m_status->m_outside)
		message_row("outside", { message_level::note, "Tip: put rt_meshtool.exe into your scripts folder, then it finds the folder by itself. From here it has to ask at each start." });

	const auto& games = m_status->m_games;
	if (const auto row = m_ui->row("game", { s_ui_track::fixed(name_width), s_ui_track::flex(), s_ui_track::fixed(button_width) })) {
		name_cell("Game");
		if (games.empty()) {
			m_widgets->path_box("none", {}, "Not found");
		} else {
			std::vector<std::string> names;
			for (const auto& game : games) {
				const auto name = (game.m_id == game_id::silver_palace ? "" : "Genshin Impact ") + game_name(game) + " - ";
				names.push_back(name + m_widgets->shortened(to_text(game.m_folder), m_game_room - m_ui->measure(name).m_x));
			}
			int chosen = m_status->m_game;
			if (m_widgets->choice("game", chosen, names))
				answer(action::select_game, chosen);
			m_game_room = m_widgets->choice_room();
		}
		button("browse", "Browse..", action::browse_game);
	}
	auto text = game_message(m_status->m_game_state, m_game ? m_game->m_version : std::string(), m_game ? m_game->m_id : game_id::genshin);
	if (m_status->m_game_state == game_state::wrong_folder && m_game)
		text.m_text = "No supported game in that folder. The selection above has not changed.";
	else if (!m_game)
		text.m_text = "Choose the Genshin Impact or Silver Palace installation folder.";
	message_row("game text", text);

	if (silver_palace() && scripts.m_state == folder_state::good && m_status->m_keys != key_state::found) {
		const auto keys_row = m_ui->row("keys", { s_ui_track::fixed(name_width), s_ui_track::flex() });
		name_cell("Archive keys");
		message(keys_message(m_status->m_keys));
	}
	if (m_game && m_status->m_game_state == game_state::found && scripts.m_state == folder_state::good) {
		if (const auto dest_row = m_ui->row("destination", { s_ui_track::fixed(name_width), s_ui_track::flex() })) {
			name_cell("Models to");
			m_widgets->path_box("dest", to_text(models_folder(scripts.m_path, m_game->m_id)), {});
		}
	}

	if (m_status->m_update_shown) {
		if (const auto row = m_ui->row("update", { s_ui_track::fixed(name_width), s_ui_track::flex() })) {
			name_cell("Updates");
			bool check = m_status->m_update_check;
			if (m_ui->checkbox("check", "Check for updates when the program starts", check).m_changed && check != m_status->m_update_check)
				answer(action::toggle_update);
		}
		message_row("update text", m_status->m_update_message);
	}
}

// mod -------------------------------------------------------------------------------------------------------------

void c_page::draw_mod() {
	const auto group = m_stage ? c_ui_scope{} : m_ui->group("mod", layered() ? "Model preview and options" : "Model", fixed_group());
	if (!m_stage && !group)
		return;
	{
		const auto off = m_ui->disabled(m_status->locked(), "Wait until the model is finished");
		if (m_page != page::home) {
			draw_choices();
			if (m_page == page::group)
				draw_wardrobe();
			return;
		}
		draw_found_mod();
	}
	const auto& status = *m_status;
	if (status.m_wardrobe_available && !silver_palace() && status.m_mod_state == mod_state::ready) {
		const auto off = m_ui->disabled(status.locked(), "Wait until the model is finished");
		draw_wardrobe();
	}
	separator("line");
	draw_convert();
}

static std::string source_name(const std::filesystem::path& path) {
	return to_text(path.has_filename() ? path.filename() : path.parent_path().filename());
}

void c_page::draw_drop_area() {
	auto& ui = *m_ui;
	const auto& status = *m_status;
	const bool reading = status.m_mod_state == mod_state::reading;
	const bool refused = status.m_mod_state == mod_state::refused;
	const bool unread = status.m_mod_state == mod_state::unread;
	const bool browse = !reading && status.m_mods.empty();
	const bool empty = browse && !refused && !unread && status.m_mod.empty();
	const bool silver = silver_palace();
	const auto file = source_name(status.m_mod);
	const auto progress = silver ? "Reading model..." : "Reading mod...";
	const float art = std::clamp(m_stage_height * .28f, 90.f, 192.f);
	const float rows = (browse ? 4.f : 2.f) + (!status.m_mods.empty() ? 2.f : 0.f) + (refused ? 2.f : 0.f) +
		(silver ? (browse ? 4.f : 1.f) : 0.f) + (m_no_drop && browse ? 1.f : 0.f);
	ui.space((std::max)(0.f, (m_stage_height - art - rows * (ui.metrics().m_row + ui.metrics().m_row_gap)) * .45f));
	m_widgets->source_mesh(art);
	{
		const auto size = ui.override_metric(&s_ui_metrics::m_text, m_widgets->scaled(19.f));
		const auto title = empty ? (m_no_drop ? "Choose a mod" : "Drop a mod here") : reading ? progress : "Check the file";
		m_widgets->label(file.empty() ? std::string_view(title) : std::string_view(file), { .m_align = ui_align::center, .m_semibold = true });
	}
	const s_ui_label_desc hint{ .m_color = ui_color::text_secondary, .m_align = ui_align::center, .m_wrap = true };
	if (empty)
		ui.label(silver ? "Mod folder, .zip, .7z, .rar or a rigged .glb" : "Mod folder, .zip, .7z or .rar", hint);
	if (reading && !file.empty())
		ui.label(progress, { .m_color = ui_color::accent, .m_align = ui_align::center });
	if (!status.m_mod_message.m_text.empty())
		m_widgets->label(status.m_mod_message.m_text, { .m_color = color_of(status.m_mod_message.m_level), .m_align = ui_align::center, .m_wrap = true });
	if (!status.m_mod_place.empty())
		m_widgets->label(status.m_mod_place, hint);
	if (!status.m_mods.empty()) {
		if (!reading)
			ui.label(silver ? "Choose a set to add to the library" : "Choose a mod from this folder", hint);
		// The session cannot switch the selection until the current inspection finishes.
		const auto busy = ui.disabled(reading, "Wait for reading to finish");
		int selected = m_form->m_mod;
		if (m_widgets->choice("mods", selected, status.m_mods))
			answer(action::choose_mod, selected);
	}
	if (unread || (refused && status.m_mod_message.m_text.empty()) || status.m_convert_off == cannot_convert_yet ||
		status.m_scripts.m_state != folder_state::good || status.m_game_state != game_state::found ||
		(status.m_mod_state == mod_state::several && !status.m_inspection.m_finished.empty())) {
		if (!status.m_convert_off.empty() && status.m_convert_off != status.m_mod_message.m_text)
			ui.label(status.m_convert_off, hint);
	}
	draw_result();
	const bool copy = !status.m_details.empty() && status.m_convert_state != convert_state::failed && status.m_convert_state != convert_state::done;
	if (browse || copy) {
		ui.space(8.f);
		const auto gap = ui.override_metric(&s_ui_metrics::m_control_gap, 8.f);
		const auto side = s_ui_track::flex(), action_width = s_ui_track::fixed((std::max)(m_widgets->scaled(124.f), button_room("Open mod folder")));
		const auto row = browse && copy ? ui.row("choose", { side, action_width, action_width, action_width, side }) :
			browse ? ui.row("choose", { side, action_width, action_width, side }) : ui.row("choose", { side, action_width, side });
		ui.space(0.f);
		if (browse) {
			button("file", "Browse", action::browse_zip, true);
			button("folder", "Open mod folder", action::browse_mod);
		}
		if (copy)
			button("copy", "Copy details", action::copy_details);
	}
	const s_ui_label_desc note{ .m_color = ui_color::text_muted, .m_align = ui_align::center, .m_small = true, .m_wrap = true };
	if (browse && m_no_drop)
		ui.label("The app was started as administrator. Windows does not allow dropping files on it then.", note);
	if (silver) {
		ui.space(10.f);
		if (empty || refused)
			ui.label(sp_rules_text, note);
		ui.label(sp_unproven_text, note);
	}
}

void c_page::draw_found_mod() {
	const auto& status = *m_status;
	if (!status.m_mod.empty())
		name_cell(source_name(status.m_mod));
	if (!status.m_mods.empty()) {
		if (status.m_mod_state == mod_state::ready)
			name_cell(silver_palace() ? "Set" : "Mod");
		int selected = m_form->m_mod;
		if (m_widgets->choice("mods", selected, status.m_mods))
			answer(action::choose_mod, selected);
	}
	if (status.m_mod_state != mod_state::ready) {
		if (!status.m_mod_message.m_text.empty())
			message(status.m_mod_message);
		if (!status.m_mod_place.empty())
			m_widgets->label(status.m_mod_place, { .m_color = ui_color::text_secondary, .m_wrap = true });
		if (!status.m_details.empty() && status.m_convert_state != convert_state::failed && status.m_convert_state != convert_state::done)
			button("copy", "Copy details", action::copy_details);
		return;
	}
	draw_choices();
}

// convert ---------------------------------------------------------------------------------------------------------

void c_page::draw_progress() {
	const auto& status = *m_status;
	const bool stopping = status.m_convert_state == convert_state::stopping, saving = status.m_convert_state == convert_state::saving;
	const bool blocked = status.m_convert_state == convert_state::blocked;
	const auto step = status.m_wardrobe_step;
	const char* title = blocked ? "Model in use" : stopping ? "Stopping..." : saving ? "Saving model..." :
		step == wardrobe_step::preparing ? "Preparing wardrobe..." : step == wardrobe_step::publishing ? "Publishing wardrobe..." :
		silver_palace() && !status.m_inspection.m_finished.empty() ? "Adding to library..." : "Converting model...";
	auto& ui = *m_ui;
	const float height = ui.renderer().target_size().m_y - 32.f;
	const float art = std::clamp(height * .28f, 90.f, 192.f);
	const auto side = s_ui_track::flex();
	const auto layout = ui.row("progress", { side, s_ui_track::flex(20.f, 0.f, 584.f), side });
	ui.space(0.f);
	const auto center = ui.row("conversion", { side });
	ui.space((std::max)(0.f, (height - art - 5.f * control_pitch()) * .45f));
	m_widgets->source_mesh(art);
	{
		const auto size = ui.override_metric(&s_ui_metrics::m_text, m_widgets->scaled(19.f));
		ui.label(title, { .m_align = ui_align::center, .m_semibold = true });
	}
	m_widgets->label(step == wardrobe_step::none ? m_form->m_name : m_form->m_wardrobe.m_name,
		{ .m_color = ui_color::text_secondary, .m_align = ui_align::center });
	if (blocked) {
		m_widgets->label(status.m_convert_message.m_text, { .m_color = color_of(status.m_convert_message.m_level), .m_align = ui_align::center, .m_wrap = true });
	} else {
		const float fraction = saving ? 1.f : status.m_progress.m_fraction;
		ui.progress(fraction);
		const auto percent = std::to_string(static_cast<int>(std::floor(fraction * 100.f))) + " %  ";
		ui.label(percent + stage_text(saving ? convert_stage::saving : status.m_progress.m_stage), { .m_color = ui_color::accent, .m_align = ui_align::center });
	}
	if (!stopping && !saving) {
		const auto cell = s_ui_track::fixed(m_widgets->scaled(button_width));
		const auto row = blocked ? ui.row("blocked", { side, cell, cell, side }) : ui.row("actions", { side, cell, side });
		ui.space(0.f);
		button("cancel", "Cancel", action::cancel);
		if (blocked)
			button("again", "Try again", action::save_again, true);
	}
}

void c_page::draw_result() {
	const auto& status = *m_status;
	const bool published = status.m_wardrobe_step == wardrobe_step::complete;
	if (published)
		m_ui->label("Done. No separate conversion is needed.", { .m_semibold = true });
	auto text = status.m_convert_message;
	if (text.m_text.empty() && m_page == page::model)
		text.m_text = status.m_convert_off;
	const bool done = status.m_convert_state == convert_state::done;
	const bool copy = (status.m_convert_state == convert_state::failed || done) && !status.m_details.empty();
	const bool open = done && !status.m_done_folder.empty();
	if (copy || open) {
		const auto row = m_stage ? m_ui->row("result", { s_ui_track::flex() }) : copy && open ? m_ui->row("details", { s_ui_track::flex(), s_ui_track::content(), s_ui_track::content() }) :
			m_ui->row("details", { s_ui_track::flex(), s_ui_track::content() });
		message(text);
		if (open)
			button("open", "Open folder", action::open_folder);
		if (copy)
			button("copy", "Copy details", action::copy_details);
	} else if (!text.m_text.empty()) {
		message(text);
	}
	if (published || !status.m_wardrobe_notes.empty() || status.m_wardrobe_bytes)
		draw_wardrobe_notes();
	else
		draw_notes();
}

void c_page::draw_convert() {
	const auto& status = *m_status;
	if (status.m_convert_state == convert_state::idle)
		draw_result();
	const bool separate = m_had_presets || status.m_wardrobe_step == wardrobe_step::complete;
	if (status.m_wardrobe_available && m_wardrobe_open) {
		message({ message_level::note, "For a single model instead, uncheck the wardrobe heading above." });
		return;
	}
	const auto row = m_stage ? m_ui->row("convert row", { s_ui_track::flex() }) : m_ui->row("convert row", { s_ui_track::flex(), s_ui_track::fixed(separate ? 204.f : 150.f) });
	if (m_stage && status.m_mod_state == mod_state::ready && !preview_only())
		return;
	if (status.m_convert_off == cannot_convert_yet)
		message({ message_level::note, std::string(cannot_convert_yet) });
	else if ((silver_palace() || m_stage) && !status.m_convert_off.empty())
		message({ status.m_mod_state == mod_state::ready && status.m_inspection.m_finished.empty() ? message_level::warning : message_level::note, status.m_convert_off + (status.m_convert_off.ends_with('.') ? "" : ".") });
	else if (separate)
		message({ message_level::note, "Optional: save the current look separately, without publishing presets." });
	else if (!m_stage)
		m_ui->space(0.f);
	if (!m_stage)
		draw_convert_action();
}

void c_page::draw_convert_action() {
	const auto& status = *m_status;
	const bool add = silver_palace() && !status.m_inspection.m_finished.empty();
	const bool separate = m_had_presets || status.m_wardrobe_step == wardrobe_step::complete;
	const auto unavailable = m_ui->disabled(!source_available(), "Choose an available source appearance");
	if (m_stage && !layered() && !status.m_convert_off.empty() && status.m_mod_state == mod_state::ready)
		m_ui->label(status.m_convert_off, { .m_color = ui_color::text_secondary, .m_small = true, .m_wrap = true });
	const bool choose = add && (status.m_mod_state != mod_state::ready || status.m_inspection.m_finished.size() != 1);
	const auto off = m_ui->disabled(choose || !status.m_convert_off.empty(), status.m_convert_off);
	const auto control = m_ui->override_metric(&s_ui_metrics::m_control, m_stage ? m_widgets->scaled(30.f) : m_ui->metrics().m_control);
	const auto pitch = m_ui->override_metric(&s_ui_metrics::m_row, m_stage ? m_widgets->scaled(32.f) : m_ui->metrics().m_row);
	button(add ? "add" : "convert", add ? "Add to library" : separate && !layered() ? "Convert single model" : "Convert", action::convert, !choose && status.m_convert_off.empty() && source_available() && (!separate || layered()));
}

// models ----------------------------------------------------------------------------------------------------------

// A release after refresh must not activate a replacement in the same folder.
uint64_t c_page::revision(const s_model& model) {
	const auto& manifest = model.m_manifest;
	uint64_t id = c_ui_key(manifest.m_name).hash(model.m_damaged ? 1 : 0);
	id = c_ui_key(manifest.m_character_id).hash(id);
	id = c_ui_key(manifest.m_outfit_id).hash(id);
	id = c_ui_key(manifest.m_version).hash(id);
	id = c_ui_key(manifest.m_game_id).hash(id);
	id = c_ui_key(manifest.m_edition).hash(id);
	id = c_ui_key(manifest.m_build_fingerprint).hash(id);
	id = c_ui_key(static_cast<int>(manifest.m_finished)).hash(id);
	for (const auto& package : manifest.m_packages) {
		id = c_ui_key(package.m_sha256).hash(c_ui_key(package.m_package).hash(id));
		id = c_ui_key(static_cast<int>(package.m_replaced)).hash(id);
	}
	for (const auto& [name, option] : manifest.m_variants)
		id = c_ui_key(option).hash(c_ui_key(name).hash(id));
	for (const auto& file : manifest.m_files)
		id = c_ui_key(file.m_sha256).hash(c_ui_key(file.m_name).hash(c_ui_key(file.m_bytes).hash(id)));
	return id;
}

void c_page::edit_model(int index, const s_model_group* group, std::string_view label) {
	const auto unavailable = m_ui->disabled(!m_game || m_game->m_id != game_id::genshin, "Choose a Genshin installation first");
	const auto& status = *m_status;
	int member = -1;
	if (group && !m_folder.empty()) {
		const auto selected = std::ranges::find_if(group->m_indices, [&](int i) { return status.m_models[i].m_model.m_folder == m_folder; });
		if (selected != group->m_indices.end())
			member = *selected;
	}
	const auto& row = status.m_models[!group ? index : member >= 0 ? member : group->m_indices.front()];
	const auto& model = row.m_model;
	const auto identity = group ? m_ui->push_id(to_text(model.m_folder)) : c_ui_scope{};
	const auto version = group ? m_ui->push_id(revision(model)) : c_ui_scope{};
	if (!button("edit", label, action::none) || !interactive() || m_covered)
		return;
	const bool known = group ? std::ranges::any_of(group->m_indices, [&](int i) { return status.m_models[i].m_has_source; }) : row.m_has_source;
	if (known || (status.m_mod_state == mod_state::ready && linked_options(model.m_manifest, status.m_inspection))) {
		answer(group ? action::edit_group : action::edit_model, index, member);
		return;
	}
	m_pending_model = model.m_folder;
	m_pending_revision = revision(model);
	m_pending_group = group ? group->m_id : std::string();
	m_pending_member = member >= 0;
	m_wanted = dialog::source;
}
