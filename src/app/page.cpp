// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/page.h"

#include <algorithm>
#include <cmath>

#include "core/version.h"
#include "session/texts.h"
#include "system/files.h"

using namespace fgui;
using namespace rt_meshtool;

static constexpr float name_width = 100.f;   // the first column of all rows
static constexpr float button_width = 84.f;
static constexpr float stage_width = 210.f;  // "100 %  Reading the game's files"
static constexpr float card_side = 64.f;   // of a converted model in the list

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

s_action c_page::draw(c_ui_context& ui, c_widgets& widgets, const s_status& status, s_form& form) {
	m_ui = &ui;
	m_widgets = &widgets;
	m_status = &status;
	m_form = &form;
	m_answer = {};

	s_ui_window_desc desc;
	desc.m_title_bar = false;
	desc.m_fill_target = true;
	const auto padding = ui.override_metric(&s_ui_metrics::m_panel_padding, 16.f);
	if (const auto window = ui.window("page", "rt_meshtool", desc)) {
		const auto inner = ui.override_metric(&s_ui_metrics::m_panel_padding, 12.f);
		draw_header();
		draw_folders();
		draw_mod();
		draw_models();
		draw_dialogs();
	}
	return m_answer;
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
	if (pressed && kind != action::none)
		answer(kind);
	return pressed;
}

void c_page::draw_header() {
	const auto row = m_ui->row("header", { s_ui_track::flex(), s_ui_track::content(), s_ui_track::fixed(72.f) });
	{
		const auto size = m_ui->override_metric(&s_ui_metrics::m_text, m_ui->metrics().m_text_title);
		s_ui_label_desc title;
		title.m_semibold = true;
		m_ui->label("rt_meshtool", title);
	}
	s_ui_label_desc number;
	number.m_color = ui_color::text_muted;
	m_ui->label("v" + std::string(version()), number);
	if (button("about", "About", action::none))
		show_about();
}

// folders ---------------------------------------------------------------------------------------------------------

void c_page::draw_folders() {
	const auto group = m_ui->group("folders", "Folders", fixed_group());
	if (!group)
		return;
	const auto off = m_ui->disabled(m_status->locked(), "Wait until the model is finished");
	const auto& scripts = m_status->m_scripts;
	if (const auto row = m_ui->row("scripts", { s_ui_track::fixed(name_width), s_ui_track::flex(), s_ui_track::fixed(button_width) })) {
		name_cell("Scripts folder");
		m_widgets->path_box("path", to_text(scripts.m_path), "No folder chosen");
		button("browse", "Browse..", action::browse_scripts);
	}
	message_row("scripts text", scripts_message(scripts.m_state));
	if (m_status->m_outside)
		message_row("outside", { message_level::note, "Tip: put rt_meshtool.exe into your scripts folder, then it finds the folder by itself. From here it has to ask at each start." });

	const auto& games = m_status->m_games;
	if (const auto row = m_ui->row("game", { s_ui_track::fixed(name_width), s_ui_track::flex(), s_ui_track::fixed(button_width) })) {
		name_cell("Genshin");
		if (games.empty()) {
			m_widgets->path_box("none", {}, "Not found");
		} else {
			std::vector<std::string> names;
			for (const auto& game : games) {
				const auto name = game_name(game) + " - ";
				names.push_back(name + m_widgets->shortened(to_text(game.m_folder), m_game_room - m_ui->measure(name).m_x));
			}
			int chosen = m_status->m_game;
			if (m_widgets->choice("game", chosen, names))
				answer(action::select_game, chosen);
			m_game_room = m_widgets->choice_room();
		}
		button("browse", "Browse..", action::browse_game);
	}
	const auto* const game = m_status->m_game >= 0 && m_status->m_game < static_cast<int>(games.size()) ? &games[static_cast<size_t>(m_status->m_game)] : nullptr;
	auto text = game_message(m_status->m_game_state, game ? game->m_version : std::string());
	if (game && m_status->m_game_state == game_state::wrong_folder) // "this folder" would be the one above
		text.m_text = "GenshinImpact.exe is not in the folder you chose. The one above stays.";
	message_row("game text", text);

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
	const auto group = m_ui->group("mod", "Mod", fixed_group());
	if (!group)
		return;
	{
		const auto off = m_ui->disabled(m_status->locked(), "Wait until the model is finished");
		if (m_status->m_mod.empty())
			draw_drop_area();
		else
			draw_found_mod();
	}
	draw_convert();
}

void c_page::draw_drop_area() {
	const auto area = m_ui->item("drop", ui_role::none, { 0.f, 72.f });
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
		m_ui->draw_text(area.m_bounds, m_no_drop ? "Choose a mod folder or .zip with the buttons" : "Drop a mod folder or .zip here", text);
	}
	m_ui->space(4.f);
	if (const auto row = m_ui->row("choose", { s_ui_track::flex(), s_ui_track::fixed(button_width), s_ui_track::fixed(button_width), s_ui_track::flex() })) {
		m_ui->space(0.f);
		button("folder", "Folder..", action::browse_mod);
		button("zip", "Zip..", action::browse_zip);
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

void c_page::draw_found_mod() {
	const auto& status = *m_status;
	if (const auto row = m_ui->row("path", { s_ui_track::fixed(name_width), s_ui_track::flex(), s_ui_track::fixed(button_width), s_ui_track::fixed(button_width) })) {
		name_cell("Mod");
		m_widgets->path_box("path", to_text(status.m_mod), {});
		button("folder", "Folder..", action::browse_mod);
		button("zip", "Zip..", action::browse_zip);
	}
	if (!status.m_mods.empty()) {
		message_row("several", { message_level::note, "This folder holds " + std::to_string(status.m_mods.size()) + " mods. Choose one." });
		const auto row = m_ui->row("mods", { s_ui_track::fixed(name_width), s_ui_track::flex() });
		name_cell("Which one");
		if (m_widgets->choice("mods", m_form->m_mod, status.m_mods))
			answer(action::choose_mod);
	}

	switch (status.m_mod_state) {
	case mod_state::reading:
		message_row("state", { message_level::note, "Reading the mod.." });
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

void c_page::draw_convert() {
	const auto& status = *m_status;
	s_ui_paint line;
	line.m_part = ui_part::separator;
	line.m_bounds = m_ui->item("line", ui_role::none, { 0.f, 13.f }).m_bounds;
	m_inner_width = static_cast<float>(line.m_bounds.width());
	line.m_bounds.m_top += 6.f;
	line.m_bounds.m_bottom -= 6.f;
	m_ui->paint(line);
	if (status.m_convert_state == convert_state::running || status.m_convert_state == convert_state::stopping || status.m_convert_state == convert_state::saving) {
		const bool stopping = status.m_convert_state == convert_state::stopping, saving = status.m_convert_state == convert_state::saving;
		const float fraction = saving ? 1.f : status.m_progress.m_fraction;
		if (const auto row = m_ui->row("progress", { s_ui_track::flex(), s_ui_track::fixed(stage_width) })) {
			m_ui->progress(fraction);
			const auto percent = std::to_string(static_cast<int>(std::floor(fraction * 100.f))) + " %  ";
			m_ui->label(stopping ? "Stopping.." : percent + stage_text(saving ? convert_stage::saving : status.m_progress.m_stage));
		}
		const auto row = m_ui->row("answers", { s_ui_track::flex(), s_ui_track::fixed(button_width), s_ui_track::fixed(button_width) });
		m_ui->space(0.f);
		{
			const auto off = m_ui->disabled(stopping || saving, stopping ? "It is being stopped" : "Almost done");
			button("cancel", "Cancel", action::cancel);
		}
		const auto off = m_ui->disabled(true, "A model is being converted");
		button("convert", "Convert", action::none, true);
		return;
	}

	auto text = status.m_convert_message;
	if (text.m_text.empty() && status.m_convert_off == cannot_convert_yet)
		text.m_text = cannot_convert_yet;
	if (status.m_convert_state == convert_state::blocked) {
		const auto row = m_ui->row("blocked", { s_ui_track::flex(), s_ui_track::fixed(button_width), s_ui_track::fixed(button_width) });
		message(text);
		button("cancel", "Cancel", action::cancel);
		button("again", "Try again", action::save_again, true);
		return;
	}

	const bool details = (status.m_convert_state == convert_state::failed || status.m_convert_state == convert_state::done) && !status.m_details.empty();
	const auto convert = [&] {
		const auto off = m_ui->disabled(!status.m_convert_off.empty(), status.m_convert_off);
		button("convert", "Convert", action::convert, true);
	};
	if (details) {
		{
			const auto row = m_ui->row("failed", { s_ui_track::flex(), s_ui_track::content(), s_ui_track::fixed(button_width) });
			message(text);
			button("copy", "Copy details", action::copy_details);
			convert();
		}
		draw_notes();
	} else {
		const auto row = m_ui->row("convert row", { s_ui_track::flex(), s_ui_track::fixed(button_width) });
		message(text);
		convert();
	}
}

// models ----------------------------------------------------------------------------------------------------------

void c_page::draw_models() {
	const auto group = m_ui->group("models", "Converted models", fixed_group());
	if (!group)
		return;
	const auto& status = *m_status;
	if (!status.m_models_message.m_text.empty()) {
		const auto row = m_ui->row("message", { s_ui_track::flex(), s_ui_track::content() });
		message(status.m_models_message);
		if (status.m_remove_blocked)
			button("again", "Try again", action::remove_again);
	}
	if (!status.m_library_message.m_text.empty())
		message(status.m_library_message);
	if (status.m_models.empty()) {
		message({ message_level::note, status.m_scripts.m_state == folder_state::good ? "No converted models yet." : "Your models appear here once the scripts folder is chosen." });
		return;
	}
	const auto off = m_ui->disabled(status.locked(), "Wait until the model is finished");
	for (int i = 0; i < static_cast<int>(status.m_models.size()); ++i)
		draw_model(i);
}

void c_page::draw_model(int index) {
	const auto& row_data = m_status->m_models[static_cast<size_t>(index)];
	const auto& model = row_data.m_model;
	const auto& manifest = model.m_manifest;
	const auto id = m_ui->push_id(to_text(model.m_folder));
	const auto height = m_ui->override_metric(&s_ui_metrics::m_row, card_side);

	const bool again = row_data.m_update && row_data.m_has_source;
	// the second button takes the place of the size, so that the badges still lie below each other
	const float badge_width = again ? 56.f : 96.f, size_width = again ? 104.f : 64.f;
	const auto row = m_ui->row("model", { s_ui_track::fixed(card_side), s_ui_track::flex(1.f, 100.f), s_ui_track::fixed(badge_width), s_ui_track::fixed(size_width), s_ui_track::fixed(button_width) });

	const auto card = std::find_if(manifest.m_files.begin(), manifest.m_files.end(), [](const s_manifest_file& file) { return file.m_name == "card.png"; });
	if (m_widgets->card("card", model.m_folder / "card.png", card == manifest.m_files.end() ? std::string() : card->m_sha256, manifest.m_character, card_side))
		show_card(model);

	const auto text = m_ui->item("text", ui_role::none, { 0.f, card_side });
	if (text.m_visible) {
		const float middle = (text.m_bounds.m_top + text.m_bounds.m_bottom) * 0.5f;
		auto upper = text.m_bounds, lower = text.m_bounds;
		upper.m_bottom = middle + 1.f;
		lower.m_top = middle + 1.f;
		s_ui_label_desc name, more;
		name.m_semibold = true;
		more.m_small = true;
		more.m_color = ui_color::text_secondary;
		if (!text.m_enabled)
			name.m_color = more.m_color = ui_color::text_disabled;
		auto line = manifest.m_character + ", " + manifest.m_outfit;
		if (model.m_damaged)
			line = "Files are missing or changed. Convert it again.";
		else if (row_data.m_update && !again)
			line = "Drop the mod again to update it.";
		m_widgets->draw_text(upper, manifest.m_name, name, text.m_hovered);
		m_widgets->draw_text(lower, line, more, text.m_hovered);
	}

	const auto made_for = edition_name(manifest.m_edition) + " " + manifest.m_version;
	if (model.m_damaged) {
		m_ui->badge("Damaged", ui_color::status_error);
	} else if (row_data.m_update) {
		m_ui->badge("Update", ui_color::status_warning);
		m_ui->tooltip("Made for " + made_for + ". A newer version of Genshin is installed.");
	} else {
		s_ui_label_desc desc;
		desc.m_color = ui_color::text_secondary;
		m_ui->label(made_for, desc);
	}
	if (again) {
		if (button("convert again", "Convert again", action::none))
			answer(action::convert_again, index);
	} else {
		s_ui_label_desc size;
		size.m_color = ui_color::text_secondary;
		size.m_align = ui_align::end;
		m_ui->label(size_text(model.m_bytes), size);
	}
	if (button("remove", "Remove", action::none))
		ask_remove(model.m_folder);
}
