// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/page.h"

#include <algorithm>
#include <cmath>

#include "core/version.h"
#include "session/texts.h"
#include "system/files.h"
#include "system/library.h"

using namespace fgui;
using namespace rt_meshtool;

static constexpr float name_width = 108.f;   // the first column of all rows
static constexpr float button_width = 100.f;
static constexpr float stage_width = 250.f;  // "100 %  Reading the game's files"
static constexpr float card_side = 104.f;   // of a converted model in the list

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
	m_turn.pause();
	m_saved_turn.pause();
	if (!previews && m_open != dialog::none) {
		m_wanted = m_open;
		m_open = dialog::none;
	}
}

bool c_page::interactive() const {
	return m_focused && m_open == dialog::none && m_wanted == dialog::none && !m_status->locked() && !m_status->m_ask_replace;
}

bool c_page::layered() const {
	const auto count = m_status->m_inspection.m_variants.size();
	return !enlarged() && !m_reviewing && m_game && m_game->m_id == game_id::genshin &&
		m_status->m_mod_state == mod_state::ready && !m_status->m_mod.empty() && count > 1 && count == m_form->m_options.size();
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
	m_answer = {};
	m_copy_details.clear();
	m_turn_after.reset();
	m_saved_frame = false;
	if (loaded || status.m_mod_state != mod_state::ready) {
		m_layer_index = m_layer_first = 0;
		m_turn = {};
		m_mod_serial = status.m_mod_serial;
		m_wardrobe_open = m_had_presets = false;
		if (m_view == viewer::mod || m_view == viewer::preset)
			m_view = viewer::none;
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
	const auto padding = ui.override_metric(&s_ui_metrics::m_panel_padding, enlarged() ? 12.f : 16.f);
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
	if (!m_turn_after || was == viewer::saved)
		m_turn.pause();
	if (!m_turn_after || was != viewer::saved)
		m_saved_turn.pause();
	if (was != m_view || m_answer.m_kind != action::none)
		m_turn_after = 0.f;
	return m_answer;
}

void c_page::draw_content() {
	const auto& status = *m_status;
	auto& ui = *m_ui;
	const bool home = m_page == page::home;
	if (home)
		draw_header();
	else
		draw_editor();
	if (!silver_palace() && (!home || status.m_convert_state != convert_state::idle))
		draw_result();
	const float width = ui.renderer().target_size().m_x;
	const bool ready = status.m_mod_state == mod_state::ready && !status.m_mod.empty();
	const bool layers = layered();
	const bool compact = home && layers && status.m_scripts.m_state == folder_state::good && status.m_game_state == game_state::found;
	m_split = ready && !layers && width >= 1040.f;
	// Allow for the window rim, scrollbar and fractional DPI snapping.
	m_group_room = (m_split ? (width - 56.f) * .5f : width - 40.f) - 26.f;
	{
		const auto columns = ui.columns(m_split ? 2 : 1);
		if (home && !compact)
			draw_folders(false);
		if (m_split)
			draw_mod();
		if (ready && !layers) {
			auto preview = fixed_group();
			preview.m_column = m_split ? 1 : 0;
			if (const auto group = ui.group("preview", silver_palace() ? "Geometry preview" : "Model preview", preview)) {
				const auto id = ui.push_id(m_mod_serial);
				if (source_available())
					draw_preview(m_turn, m_previews, m_form->m_options);
				else
					message({ message_level::warning, "Choose an available source appearance to preview this model." });
			}
		}
		if (!m_split)
			draw_mod();
		if (compact)
			draw_folders(true);
	}
	if (home)
		draw_models();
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
	const bool pressed = m_ui->button(key, text, desc).m_activated;
	if (pressed && kind != action::none) {
		if (kind == action::copy_details)
			m_copy_details = m_status->m_details;
		answer(kind);
	}
	return pressed;
}

void c_page::draw_header() {
	const bool source = layered();
	const auto row = source ? m_ui->row("workspace", { s_ui_track::content(152.f), s_ui_track::content(), s_ui_track::flex(),
		s_ui_track::fixed(88.f), s_ui_track::fixed(72.f), s_ui_track::fixed(90.f) }) :
		m_ui->row("header", { s_ui_track::flex(), s_ui_track::content(), s_ui_track::fixed(90.f) });
	{
		const auto size = m_ui->override_metric(&s_ui_metrics::m_text, m_ui->metrics().m_text_title);
		s_ui_label_desc title;
		title.m_semibold = true;
		m_ui->label("rt_meshtool", title);
	}
	s_ui_label_desc number;
	number.m_color = ui_color::text_muted;
	m_ui->label("v" + std::string(version()), number);
	if (source) {
		const auto off = m_ui->disabled(m_status->locked(), "Wait until the model is finished");
		draw_source();
	}
	if (button("about", "About", action::none))
		show_about();
}

void c_page::draw_editor() {
	const auto& status = *m_status;
	const bool group = m_page == page::group, preset = m_page == page::preset;
	if (const auto row = m_ui->row("editor", { s_ui_track::flex(), s_ui_track::fixed(button_width), s_ui_track::content() })) {
		{
			const auto size = m_ui->override_metric(&s_ui_metrics::m_text, m_ui->metrics().m_text_title);
			m_ui->label(group ? "Edit wardrobe" : preset ? "Edit preset" : "Edit model", { .m_semibold = true });
		}
		const auto off = m_ui->disabled(status.locked(), "Wait until the model is finished");
		button("back", group ? "Back" : "Cancel", action::edit_cancel);
		if (!group) {
			const auto& name = preset ? m_form->m_preset_name : m_form->m_name;
			const auto unnamed = m_ui->disabled(name.find_first_not_of(' ') == std::string::npos, "Enter a name first");
			const auto unavailable = m_ui->disabled(!source_available(), "Choose an available source appearance");
			const auto blocked = m_ui->disabled(!preset && !status.m_convert_off.empty(), status.m_convert_off);
			button("apply", "Apply changes", action::edit_apply, true);
		}
	}
}

// folders ---------------------------------------------------------------------------------------------------------

void c_page::draw_folders(bool compact) {
	const auto group = m_ui->group("folders", compact && m_status->m_update_shown ? "Folders and updates" : "Folders",
		{ .m_collapsible = compact, .m_open = !compact });
	if (!group)
		return;
	const auto off = m_ui->disabled(m_status->locked(), "Wait until the model is finished");
	const auto& scripts = m_status->m_scripts;
	if (const auto row = m_ui->row("scripts", { s_ui_track::fixed(name_width), s_ui_track::flex(), s_ui_track::fixed(button_width) })) {
		name_cell("Scripts folder");
		m_widgets->path_box("path", to_text(scripts.m_path), "No folder chosen");
		button("browse", "Browse..", action::browse_scripts);
	}
	auto scripts_text = scripts_message(scripts.m_state);
	if (silver_palace()) {
		if (scripts.m_state == folder_state::good)
			scripts_text.m_text = "ZIP files use rt_sp\\models for temporary files.";
		else if (scripts.m_state == folder_state::wrong || scripts.m_state == folder_state::empty)
			scripts_text.m_text = "For ZIP files, choose the scripts folder containing rt_sp.";
		else if (scripts.m_state == folder_state::no_access)
			scripts_text.m_text = "Choose a writable local scripts folder outside the game folder.";
	} else if (!m_game && (scripts.m_state == folder_state::wrong || scripts.m_state == folder_state::good)) {
		scripts_text = { message_level::note, "Select a game to check the scripts folder." };
	}
	message_row("scripts text", scripts_text);
	if (m_status->m_outside && !silver_palace())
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

	if (silver_palace()) {
		message_row("sp inspection", { message_level::note, "For packaged mods, choose a folder or ZIP with matching .utoc and .ucas files. A matching .pak is optional. Cooked previews need supported inline LOD0 data. Rig checks compare bone names and hierarchy only." });
	} else if (m_game && m_status->m_game_state == game_state::found && scripts.m_state == folder_state::good) {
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
	const auto title = silver_palace() ? "Silver Palace inspection" : layered() ? "Model preview and options" : "Mod";
	const auto group = m_ui->group("mod", title, fixed_group());
	if (!group)
		return;
	{
		const auto off = m_ui->disabled(m_status->locked(), "Wait until the model is finished");
		if (m_page != page::home) {
			draw_choices();
			if (m_page == page::group)
				draw_wardrobe();
			return;
		}
		if (m_status->m_mod.empty())
			draw_drop_area();
		else
			draw_found_mod();
	}
	const auto& status = *m_status;
	if (status.m_wardrobe_available && !silver_palace() && status.m_mod_state == mod_state::ready) {
		const auto off = m_ui->disabled(status.locked(), "Wait until the model is finished");
		draw_wardrobe();
	}
	s_ui_paint line;
	line.m_part = ui_part::separator;
	line.m_bounds = m_ui->item("line", ui_role::none, { 0.f, 13.f }).m_bounds;
	line.m_bounds.m_top += 6.f;
	line.m_bounds.m_bottom -= 6.f;
	m_ui->paint(line);
	draw_convert();
}

void c_page::draw_drop_area() {
	const auto area = m_ui->item("drop", ui_role::none, { 0.f, 112.f });
	if (area.m_visible) {
		s_rounded_quad_desc plate;
		plate.m_bounds = area.m_bounds;
		plate.m_radii = m_ui->metrics().m_radius_control;
		plate.m_color = m_ui->color(ui_color::surface_inset);
		plate.m_border_width = m_ui->metrics().m_border;
		plate.m_border_color = m_ui->color(ui_color::border_strong);
		plate.m_snap = pixel_snap::nearest;
		m_ui->renderer().draw_rounded_quad_desc(plate);

		s_ui_label_desc text;
		text.m_align = ui_align::center;
		text.m_semibold = true;
		if (silver_palace())
			m_ui->draw_text(area.m_bounds, m_no_drop ? "Choose a folder or file below" : "Drop a folder, .uasset, .glb, .fbx or .zip here", text);
		else
			m_ui->draw_text(area.m_bounds, m_no_drop ? "Choose a mod folder or .zip with the buttons" : "Drop a mod folder or .zip here", text);
	}
	m_ui->space(4.f);
	if (const auto row = m_ui->row("choose", { s_ui_track::flex(), s_ui_track::fixed(button_width), s_ui_track::fixed(button_width), s_ui_track::flex() })) {
		m_ui->space(0.f);
		button("folder", "Folder..", action::browse_mod);
		button("zip", silver_palace() ? "File.." : "Zip..", action::browse_zip);
		m_ui->space(0.f);
	}
	if (m_no_drop) {
		s_ui_label_desc text;
		text.m_wrap = true;
		text.m_color = ui_color::text_secondary;
		m_ui->label("The app was started as administrator. Windows does not allow dropping files on it then.", text);
	}
	if (!m_status->m_mod_message.m_text.empty())
		message(m_status->m_mod_message);
}

void c_page::draw_source() {
	m_widgets->path_box("path", to_text(m_status->m_mod), {});
	button("folder", "Folder..", action::browse_mod);
	button("zip", silver_palace() ? "File.." : "Zip..", action::browse_zip);
}

void c_page::draw_found_mod() {
	const auto& status = *m_status;
	const bool layers = layered();
	if (!layers) {
		const auto row = m_ui->row("path", { s_ui_track::fixed(name_width), s_ui_track::flex(), s_ui_track::fixed(button_width), s_ui_track::fixed(button_width) });
		name_cell(silver_palace() ? "Source" : "Mod");
		draw_source();
	}
	if (!status.m_mods.empty()) {
		if (!layers)
			message_row("several", { message_level::note, "This folder holds " + std::to_string(status.m_mods.size()) + (silver_palace() ? " assets. Choose one." : " mods. Choose one.") });
		const auto row = m_ui->row("mods", { s_ui_track::fixed(name_width), s_ui_track::flex() });
		name_cell(layers ? "Mod" : "Which one");
		if (m_widgets->choice("mods", m_form->m_mod, status.m_mods))
			answer(action::choose_mod);
	}

	switch (status.m_mod_state) {
	case mod_state::reading:
		message_row("state", { message_level::note, silver_palace() ? "Inspecting assets.." : "Reading the mod.." });
		return;
	case mod_state::refused:
		message_row("state", status.m_mod_message);
		if (!status.m_mod_place.empty() || !status.m_details.empty()) {
			const auto row = m_ui->row("place", { s_ui_track::fixed(name_width), s_ui_track::flex(), s_ui_track::content() });
			m_ui->space(0.f);
			name_cell(status.m_mod_place);
			if (!status.m_details.empty())
				button("copy", "Copy details", action::copy_details);
		}
		return;
	case mod_state::ready:
		break;
	default:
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
		step == wardrobe_step::preparing ? "Preparing wardrobe..." : step == wardrobe_step::publishing ? "Publishing wardrobe..." : "Converting model...";
	{
		const auto size = m_ui->override_metric(&s_ui_metrics::m_text, m_ui->metrics().m_text_title);
		m_ui->label(title, { .m_semibold = true });
	}
	m_widgets->label(step == wardrobe_step::none ? m_form->m_name : m_form->m_wardrobe.m_name, { .m_color = ui_color::text_secondary });
	if (blocked) {
		message(status.m_convert_message);
		const auto row = m_ui->row("blocked", { s_ui_track::flex(), s_ui_track::fixed(button_width), s_ui_track::fixed(button_width) });
		m_ui->space(0.f);
		button("cancel", "Cancel", action::cancel);
		button("again", "Try again", action::save_again, true);
		return;
	}
	const float fraction = saving ? 1.f : status.m_progress.m_fraction;
	const auto row = m_ui->row("progress", { s_ui_track::flex(), s_ui_track::fixed(stage_width), s_ui_track::fixed(button_width) });
	m_ui->progress(fraction);
	const auto percent = std::to_string(static_cast<int>(std::floor(fraction * 100.f))) + " %  ";
	m_ui->label(percent + stage_text(saving ? convert_stage::saving : status.m_progress.m_stage));
	if (!stopping && !saving)
		button("cancel", "Cancel", action::cancel);
}

void c_page::draw_result() {
	const auto& status = *m_status;
	const bool published = status.m_wardrobe_step == wardrobe_step::complete;
	if (published)
		m_ui->label("Done. No separate conversion is needed.", { .m_semibold = true });
	auto text = status.m_convert_message;
	if (text.m_text.empty() && m_page == page::model)
		text.m_text = status.m_convert_off;
	if ((status.m_convert_state == convert_state::failed || status.m_convert_state == convert_state::done) && !status.m_details.empty()) {
		const auto row = m_ui->row("details", { s_ui_track::flex(), s_ui_track::content() });
		message(text);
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
	if (silver_palace()) {
		const auto row = m_ui->row("convert row", { s_ui_track::flex(), s_ui_track::fixed(button_width) });
		const char* reason = "Inspection and preview only. No conversion, library updates or mounting.";
		message({ message_level::note, reason });
		const auto off = m_ui->disabled(true, reason);
		button("convert", "Convert", action::none, true);
		return;
	}
	if (status.m_convert_state == convert_state::idle)
		draw_result();
	const bool separate = m_had_presets || status.m_wardrobe_step == wardrobe_step::complete;
	if (status.m_wardrobe_available && m_wardrobe_open) {
		message({ message_level::note, "For a single model instead, uncheck the wardrobe heading above." });
		return;
	}
	const auto row = m_ui->row("convert row", { s_ui_track::flex(), s_ui_track::fixed(separate ? 204.f : 150.f) });
	if (status.m_convert_off == cannot_convert_yet)
		message({ message_level::note, std::string(cannot_convert_yet) });
	else if (separate)
		message({ message_level::note, "Optional: save the current look separately, without publishing presets." });
	else
		m_ui->space(0.f);
	const auto unavailable = m_ui->disabled(!source_available(), "Choose an available source appearance");
	const auto off = m_ui->disabled(!status.m_convert_off.empty(), status.m_convert_off);
	button("convert", separate ? "Convert single model" : "Convert model", action::convert, !separate);
}

// models ----------------------------------------------------------------------------------------------------------

void c_page::draw_models() {
	if (silver_palace() && m_status->m_models.empty())
		return;
	const auto group = m_ui->group("models", silver_palace() ? "Saved models (read only)" : "Converted models", fixed_group());
	if (!group)
		return;
	const auto& status = *m_status;
	if (!status.m_models_message.m_text.empty()) {
		const auto row = m_ui->row("message", { s_ui_track::flex(), s_ui_track::content() });
		message(status.m_models_message);
		if (!silver_palace() && status.m_remove_blocked)
			button("again", "Try again", action::remove_again);
	}
	if (!silver_palace() && !status.m_library_message.m_text.empty())
		message(status.m_library_message);
	if (status.m_models.empty()) {
		message({ message_level::note, status.m_scripts.m_state == folder_state::good ? "No converted models yet." : "Your models appear here once the scripts folder is chosen." });
		return;
	}
	const auto off = m_ui->disabled(status.locked(), "Wait until the model is finished");
	std::vector<bool> grouped;
	if (!silver_palace() && !status.m_model_groups.empty()) {
		grouped.resize(status.m_models.size());
		for (size_t i = 0; i < status.m_model_groups.size(); ++i) {
			const auto& wardrobe = status.m_model_groups[i];
			const auto& indices = wardrobe.m_indices;
			if (indices.empty() || std::ranges::any_of(indices, [&](size_t index) {
				return index >= grouped.size() || grouped[index] || status.m_models[index].m_model.m_manifest.m_game_id != game_id::genshin;
			}))
				continue;
			const auto id = m_ui->push_id(wardrobe.m_id);
			const auto& first = status.m_models[indices.front()].m_model;
			m_ui->space(6.f);
			if (const auto row = m_ui->row("wardrobe", { s_ui_track::flex(), s_ui_track::fixed(button_width) })) {
				m_widgets->label(wardrobe.m_name, { .m_semibold = true, .m_wrap = true });
				const auto version_id = m_ui->push_id(revision(first));
				edit_model(static_cast<int>(i), &wardrobe);
			}
			for (const int index : indices) {
				if (!grouped[index])
					draw_model(index, true);
				grouped[index] = true;
			}
		}
		if (std::ranges::find(grouped, true) != grouped.end() && std::ranges::find(grouped, false) != grouped.end())
			m_ui->section("Other models");
	}
	for (size_t i = 0; i < status.m_models.size(); ++i)
		if (grouped.empty() || !grouped[i])
			draw_model(static_cast<int>(i), false);
}

// A release after refresh must not activate a replacement in the same folder.
uint64_t c_page::revision(const s_model& model) {
	const auto& manifest = model.m_manifest;
	uint64_t id = c_ui_key(manifest.m_name).hash(model.m_damaged ? 1 : 0);
	id = c_ui_key(manifest.m_character_id).hash(id);
	id = c_ui_key(manifest.m_outfit_id).hash(id);
	id = c_ui_key(manifest.m_version).hash(id);
	id = c_ui_key(manifest.m_game_id).hash(id);
	id = c_ui_key(manifest.m_edition).hash(id);
	for (const auto& [name, option] : manifest.m_variants)
		id = c_ui_key(option).hash(c_ui_key(name).hash(id));
	for (const auto& file : manifest.m_files)
		id = c_ui_key(file.m_sha256).hash(c_ui_key(file.m_name).hash(c_ui_key(file.m_bytes).hash(id)));
	return id;
}

void c_page::edit_model(int index, const s_model_group* group) {
	const auto unavailable = m_ui->disabled(!m_game || m_game->m_id != game_id::genshin, "Choose a Genshin installation first");
	if (!button("edit", "Edit", action::none) || !interactive() || m_covered)
		return;
	const auto& status = *m_status;
	const auto& first = status.m_models[group ? group->m_indices.front() : index];
	const auto& model = first.m_model;
	const bool known = group ? std::ranges::any_of(group->m_indices, [&](int i) { return status.m_models[i].m_has_source; }) : first.m_has_source;
	if (known || (status.m_mod_state == mod_state::ready && linked_options(model.m_manifest, status.m_inspection))) {
		answer(group ? action::edit_group : action::edit_model, index);
		return;
	}
	m_pending_model = model.m_folder;
	m_pending_revision = revision(model);
	m_pending_group = group ? group->m_id : std::string();
	m_wanted = dialog::source;
}

void c_page::draw_model(int index, bool grouped) {
	const auto& row_data = m_status->m_models[static_cast<size_t>(index)];
	const auto& model = row_data.m_model;
	const auto& manifest = model.m_manifest;
	const auto id = m_ui->push_id(to_text(model.m_folder));
	const auto version_id = m_ui->push_id(revision(model));
	const auto height = m_ui->override_metric(&s_ui_metrics::m_row, card_side);
	const bool sp = manifest.m_game_id == game_id::silver_palace;
	const bool editable = !grouped && !silver_palace() && manifest.m_game_id == game_id::genshin;
	const bool again = editable && row_data.m_update && row_data.m_has_source;
	const bool narrow = m_ui->renderer().target_size().m_x < 800.f;
	const auto picture = s_ui_track::fixed(card_side), title = s_ui_track::flex();
	const auto control = s_ui_track::fixed(narrow ? 68.f : 84.f), last = s_ui_track::fixed(narrow ? 86.f : button_width);
	const auto row = again ? m_ui->row("model", { picture, title, control, control, s_ui_track::fixed(132.f), last }) :
		m_ui->row("model", { picture, title, control, control, last });
	const auto card = std::find_if(manifest.m_files.begin(), manifest.m_files.end(), [](const s_manifest_file& file) { return file.m_name == card_name; });
	const bool clicked = m_widgets->card("card", model.m_folder / "card.png", card == manifest.m_files.end() ? std::string() : card->m_sha256, manifest.m_character, card_side);
	const auto made_for = (sp ? "Silver Palace" : edition_name(manifest.m_edition)) + " " + manifest.m_version;
	const auto text = m_ui->item("text", ui_role::none, { 0.f, card_side });
	if (text.m_visible) {
		auto upper = text.m_bounds, lower = text.m_bounds, detail = text.m_bounds;
		upper.m_bottom = lower.m_top = upper.m_top + 37.f;
		lower.m_bottom = detail.m_top = upper.m_top + 65.f;
		s_ui_label_desc name, more;
		name.m_semibold = true;
		more.m_small = true;
		more.m_color = ui_color::text_secondary;
		if (!text.m_enabled)
			name.m_color = more.m_color = ui_color::text_disabled;
		auto line = manifest.m_character + ", " + manifest.m_outfit;
		if (model.m_damaged)
			line = sp ? "Files are missing or changed." : "Files are missing or changed. Convert it again.";
		else if (!sp && row_data.m_update && !again)
			line = grouped ? "Edit the wardrobe to update it." : "Edit to update this model.";
		m_widgets->draw_text(upper, manifest.m_name, name, text.m_hovered);
		m_widgets->draw_text(lower, line, more, text.m_hovered);
		if (text.m_enabled && (model.m_damaged || row_data.m_update))
			more.m_color = model.m_damaged ? ui_color::status_error : ui_color::status_warning;
		auto detail_text = model.m_damaged ? "Damaged" : row_data.m_update ? (sp ? "Different game build" : "Update available") : made_for;
		if (editable && !model.m_damaged && !row_data.m_update)
			detail_text += " / " + size_text(model.m_bytes);
		m_widgets->draw_text(detail, detail_text, more, text.m_hovered);
		if (narrow || model.m_damaged || row_data.m_update)
			m_ui->tooltip(manifest.m_name + " / " + line + " / " + made_for);
	}
	if ((button("view", "View", action::none) || clicked) && interactive() && !m_covered)
		show_card(model);
	if (editable)
		edit_model(index);
	if (again) {
		if (button("convert again", "Convert again", action::none))
			answer(action::convert_again, index);
	} else if (!editable) {
		s_ui_label_desc size;
		size.m_color = ui_color::text_secondary;
		size.m_align = ui_align::end;
		m_ui->label(size_text(model.m_bytes), size);
	}
	const auto read_only = m_ui->disabled(sp, "Silver Palace models are read only");
	if (button("remove", "Remove", action::none) && !sp)
		ask_remove(model);
}
