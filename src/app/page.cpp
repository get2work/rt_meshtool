// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/page.h"

#include <algorithm>
#include <cmath>

#include "core/version.h"
#include "session/texts.h"
#include "system/files.h"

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

s_action c_page::draw(c_ui_context& ui, c_widgets& widgets, const s_status& status, s_form& form, bool focused, bool covered) {
	m_ui = &ui;
	m_widgets = &widgets;
	m_status = &status;
	m_game = page_game(status);
	m_form = &form;
	m_focused = focused;
	m_covered = covered;
	m_answer = {};
	m_turn_after.reset();
	m_saved_frame = false;
	if (m_mod_serial != status.m_mod_serial || status.m_mod_state != mod_state::ready) {
		m_turn = {};
		m_mod_serial = status.m_mod_serial;
		if (m_view == viewer::mod)
			m_view = viewer::none;
	}

	s_ui_window_desc desc;
	desc.m_title_bar = false;
	desc.m_fill_target = true;
	const auto was = m_view;
	const auto padding = ui.override_metric(&s_ui_metrics::m_panel_padding, enlarged() ? 12.f : 16.f);
	// Separate scroll offsets: opening from the bottom of the library must still show Back.
	if (const auto window = ui.window(enlarged() ? "viewer" : "page", "rt_meshtool", desc)) {
		const auto inner = ui.override_metric(&s_ui_metrics::m_panel_padding, 12.f);
		if (enlarged()) {
			draw_viewer();
		} else {
			draw_header();
			const float width = ui.renderer().target_size().m_x;
			const bool ready = status.m_mod_state == mod_state::ready && !status.m_mod.empty();
			m_split = ready && width >= 1040.f;
			// Allow for the window rim, scrollbar and fractional DPI snapping.
			m_group_room = (m_split ? (width - 56.f) * .5f : width - 40.f) - 26.f;
			{
				const auto columns = ui.columns(m_split ? 2 : 1);
				draw_folders();
				if (m_split)
					draw_mod();
				if (ready) {
					auto preview = fixed_group();
					preview.m_column = m_split ? 1 : 0;
					if (const auto group = ui.group("preview", silver_palace() ? "Geometry preview" : "Model preview", preview)) {
						const auto id = ui.push_id(m_mod_serial);
						draw_preview(m_turn, m_previews, form.m_options);
					}
				}
				if (!m_split)
					draw_mod();
			}
			draw_models();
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
	const auto row = m_ui->row("header", { s_ui_track::flex(), s_ui_track::content(), s_ui_track::fixed(90.f) });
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
	const auto group = m_ui->group("mod", silver_palace() ? "Silver Palace inspection" : "Mod", fixed_group());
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

void c_page::draw_found_mod() {
	const auto& status = *m_status;
	if (const auto row = m_ui->row("path", { s_ui_track::fixed(name_width), s_ui_track::flex(), s_ui_track::fixed(button_width), s_ui_track::fixed(button_width) })) {
		name_cell(silver_palace() ? "Source" : "Mod");
		m_widgets->path_box("path", to_text(status.m_mod), {});
		button("folder", "Folder..", action::browse_mod);
		button("zip", silver_palace() ? "File.." : "Zip..", action::browse_zip);
	}
	if (!status.m_mods.empty()) {
		message_row("several", { message_level::note, "This folder holds " + std::to_string(status.m_mods.size()) + (silver_palace() ? " assets. Choose one." : " mods. Choose one.") });
		const auto row = m_ui->row("mods", { s_ui_track::fixed(name_width), s_ui_track::flex() });
		name_cell("Which one");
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

void c_page::draw_convert() {
	const auto& status = *m_status;
	s_ui_paint line;
	line.m_part = ui_part::separator;
	line.m_bounds = m_ui->item("line", ui_role::none, { 0.f, 13.f }).m_bounds;
	line.m_bounds.m_top += 6.f;
	line.m_bounds.m_bottom -= 6.f;
	m_ui->paint(line);
	if (silver_palace()) {
		const auto row = m_ui->row("convert row", { s_ui_track::flex(), s_ui_track::fixed(button_width) });
		const char* reason = "Inspection and preview only. No conversion, library updates or mounting.";
		message({ message_level::note, reason });
		const auto off = m_ui->disabled(true, reason);
		button("convert", "Convert", action::none, true);
		return;
	}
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
	for (int i = 0; i < static_cast<int>(status.m_models.size()); ++i)
		draw_model(i);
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

void c_page::draw_model(int index) {
	const auto& row_data = m_status->m_models[static_cast<size_t>(index)];
	const auto& model = row_data.m_model;
	const auto& manifest = model.m_manifest;
	const auto id = m_ui->push_id(to_text(model.m_folder));
	const auto version_id = m_ui->push_id(revision(model));
	const auto height = m_ui->override_metric(&s_ui_metrics::m_row, card_side);
	const bool sp = manifest.m_game_id == game_id::silver_palace;
	const bool again = !sp && row_data.m_update && row_data.m_has_source;
	const bool narrow = m_ui->renderer().target_size().m_x < 800.f;
	const auto row = m_ui->row("model", { s_ui_track::fixed(card_side), s_ui_track::flex(), s_ui_track::fixed(84.f),
		s_ui_track::fixed(again ? 136.f : 86.f), s_ui_track::fixed(button_width) });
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
			line = "Drop the mod again to update it.";
		m_widgets->draw_text(upper, manifest.m_name, name, text.m_hovered);
		m_widgets->draw_text(lower, line, more, text.m_hovered);
		if (text.m_enabled && (model.m_damaged || row_data.m_update))
			more.m_color = model.m_damaged ? ui_color::status_error : ui_color::status_warning;
		const auto detail_text = model.m_damaged ? "Damaged" : row_data.m_update ? (sp ? "Different game build" : "Update available") : made_for;
		m_widgets->draw_text(detail, detail_text, more, text.m_hovered);
		if (narrow || model.m_damaged || row_data.m_update)
			m_ui->tooltip(manifest.m_name + " / " + line + " / " + made_for);
	}
	if ((button("view", "View", action::none) || clicked) && interactive() && !m_covered)
		show_card(model);
	if (again) {
		if (button("convert again", "Convert again", action::none))
			answer(action::convert_again, index);
	} else {
		s_ui_label_desc size;
		size.m_color = ui_color::text_secondary;
		size.m_align = ui_align::end;
		m_ui->label(size_text(model.m_bytes), size);
	}
	const auto read_only = m_ui->disabled(sp, "Silver Palace models are read only");
	if (button("remove", "Remove", action::none) && !sp)
		ask_remove(model);
}
