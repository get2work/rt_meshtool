// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/page.h"

#include <cmath>

#include "session/texts.h"
#include "system/files.h"

using namespace fgui;
using namespace rt_meshtool;

static bool removable(const s_model_row& row) {
	const auto& install = row.m_install;
	return install.m_can_remove && !install.m_folder.empty() && install.m_folder == row.m_model.m_folder &&
		(install.m_presence == sp::presence::linked || install.m_presence == sp::presence::copied || install.m_presence == sp::presence::partial);
}

void c_page::separator(c_ui_key key) {
	s_ui_paint line;
	line.m_part = ui_part::separator;
	line.m_bounds = m_ui->item(key, ui_role::none, { 0.f, 5.f }).m_bounds;
	line.m_bounds.m_top += 2.f;
	line.m_bounds.m_bottom -= 2.f;
	m_ui->paint(line);
}

enum class studio_icon : uint8_t { gear, enlarge, back };

static bool draw_icon_button(c_ui_context& ui, const s_ui_item& item, studio_icon icon, std::string_view label) {
	const bool pressed = ui.button_behavior(item).m_activated;
	ui.tooltip(label);
	if (!item.m_visible)
		return pressed;
	const auto& box = item.m_bounds;
	auto& renderer = ui.renderer();
	if (item.m_enabled && (item.m_hover > 0.f || item.m_press > 0.f)) {
		s_rounded_quad_desc hover;
		hover.m_bounds = box;
		hover.m_color = ui.color(item.m_active ? ui_color::surface_control_down : ui_color::surface_hover);
		hover.m_color.m_a = (std::max)(item.m_hover, item.m_press);
		hover.m_radii = ui.metrics().m_radius_control;
		hover.m_snap = pixel_snap::nearest;
		renderer.draw_rounded_quad_desc(hover);
	}
	const auto color = ui.color(!item.m_enabled ? ui_color::text_disabled : item.m_hovered || item.m_show_focus ? ui_color::accent : ui_color::text_secondary);
	const float x = (box.m_left + box.m_right) * .5f, y = (box.m_top + box.m_bottom) * .5f;
	if (icon == studio_icon::back) {
		const s_pointf tip{ x - 8.f, y };
		renderer.draw_line_desc({ tip, { x + 8.f, y }, color, 2.f });
		for (const float dy : { -7.f, 7.f })
			renderer.draw_line_desc({ tip, { x - 1.f, y + dy }, color, 2.f });
	} else if (icon == studio_icon::gear) {
		s_outline_desc ring;
		ring.m_color = color;
		ring.m_width = 1.6f;
		for (const float r : { 3.f, 6.5f }) {
			ring.m_bounds = s_rectf::from_edges(x - r, y - r, x + r, y + r);
			renderer.draw_circle_outline_desc(ring);
		}
		for (int i = 0; i < 8; ++i) {
			const float a = static_cast<float>(i) * .78539816f;
			const float dx = std::cos(a), dy = std::sin(a);
			renderer.draw_line_desc({ { x + dx * 6.f, y + dy * 6.f }, { x + dx * 9.f, y + dy * 9.f }, color, 2.6f });
		}
	} else {
		for (const float dx : { -1.f, 1.f }) {
			for (const float dy : { -1.f, 1.f }) {
				const s_pointf corner{ x + dx * 7.f, y + dy * 7.f };
				renderer.draw_line_desc({ corner, { x + dx * 2.f, corner.m_y }, color, 1.7f });
				renderer.draw_line_desc({ corner, { corner.m_x, y + dy * 2.f }, color, 1.7f });
			}
		}
	}
	if (item.m_show_focus) {
		s_ui_paint focus;
		focus.m_part = ui_part::focus;
		focus.m_bounds = box;
		ui.paint(focus);
	}
	return pressed;
}

bool c_page::icon_button(const s_ui_item& item, bool gear) {
	return draw_icon_button(*m_ui, item, gear ? studio_icon::gear : studio_icon::enlarge,
		gear ? "Menu: folders, settings and About" : "Enlarge preview");
}

bool c_page::back_button(c_ui_key key, std::string_view label) {
	const auto item = m_ui->item(key, ui_role::button, { 34.f, m_ui->metrics().m_control + 2.f * m_ui->metrics().m_focus });
	return draw_icon_button(*m_ui, item, studio_icon::back, label) && interactive() && !m_covered;
}

void c_widgets::wordmark() {
	auto& ui = *m_ui;
	const auto cell = ui.item("brand", ui_role::none, { 0.f, ui.metrics().m_control + 2.f * ui.metrics().m_focus });
	if (!cell.m_visible)
		return;
	const auto& box = cell.m_bounds;
	auto& renderer = ui.renderer();
	const float center = (box.m_top + box.m_bottom) * .5f;
	if (m_brand)
		image_in(s_rectf::from_extent({ box.m_left + 2.f, center - 13.f }, { 26.f, 26.f }), m_brand, 0.f, true);
	const float text_start = box.m_left + (m_brand ? 35.f : 3.f);
	const auto size = ui.override_metric(&s_ui_metrics::m_text, (std::min)(ui.metrics().m_text_title, box.width() < 140.f ? 17.f : 19.f));
	ui.draw_text(s_rectf::from_edges(text_start, box.m_top, box.m_right - 6.f, box.m_bottom), "Mesh Tool", { .m_semibold = true });
	renderer.draw_line_desc({ { box.m_right, center - 9.f }, { box.m_right, center + 9.f }, ui.color(ui_color::border_button), 1.f, pixel_snap::nearest });
}

static bool has_source(const s_status& status) {
	return status.m_mod_state != mod_state::none || !status.m_mod.empty() || !status.m_mod_message.m_text.empty();
}

static bool can_preview(const s_status& status) {
	return status.m_mod_state == mod_state::ready || (status.m_mod_state == mod_state::several && !status.m_mod_folder.empty());
}

float c_page::control_pitch() const {
	const auto& metrics = m_ui->metrics();
	return (std::max)(metrics.m_row, metrics.m_control + 2.f * metrics.m_focus) + metrics.m_row_gap;
}

float c_page::button_room(std::string_view label) const {
	return std::ceil(m_ui->measure(label).m_x + 2.f * m_ui->metrics().m_control_padding);
}

s_studio_settings c_page::preferences(const s_status& status) const {
	s_studio_settings settings;
	const auto* const game = page_game(status);
	if (game)
		settings.m_game = game->m_id;
	if (m_restore.m_pending && settings.m_game == m_restore.m_settings.m_game && status.m_scripts.m_path == m_restore.m_scripts) {
		settings = m_restore.m_settings;
	} else if (game && !m_last_model.empty() && std::ranges::any_of(status.m_models, [&](const auto& row) {
		return row.m_model.m_folder == m_last_model && row.m_model.m_manifest.m_game_id == game->m_id;
	})) {
		settings.m_model = studio_model_key(m_last_model);
		m_saved_turn.save_camera(settings);
	}
	settings.m_ui_size = m_ui_size;
	return settings;
}

void c_page::show_library() {
	m_folders = folders::none;
	m_browsing = false;
	m_library = true;
	m_turn_after = 0.f;
	const auto& models = m_status->m_models;
	if (m_folder.empty() && !models.empty()) {
		const auto previous = std::ranges::find_if(models, [&](const auto& row) { return row.m_model.m_folder == m_last_model; });
		select_model(previous == models.end() ? models.front().m_model : previous->m_model);
	}
}

void c_page::draw_header(bool compact) {
	auto& ui = *m_ui;
	const auto& status = *m_status;
	const bool setup = m_folders == folders::setup;
	const bool folders_open = m_folders != folders::none;
	const bool source = has_source(status);
	const bool first = setup || (!folders_open && !m_browsing && !source && !m_library && m_folder.empty() && status.m_models.empty());
	const bool ready = m_game && status.m_game_state == game_state::found && status.m_scripts.m_state == folder_state::good;
	const bool library = setup ? ready : !folders_open && !m_browsing && compact && !status.m_models.empty();
	const bool resume = !folders_open && source && (m_library || !m_folder.empty() || m_browsing);
	const bool narrow = ui.renderer().target_size().m_x < (std::max)(780.f, m_widgets->scaled(800.f));
	const auto gap = ui.override_metric(&s_ui_metrics::m_control_gap, narrow ? 5.f : 10.f);
	const auto pad = ui.override_metric(&s_ui_metrics::m_control_padding, narrow ? 6.f : ui.metrics().m_control_padding);
	const auto file = s_ui_track::fixed((std::max)(button_room("+ Add model"), narrow ? 108.f : 132.f));
	const auto menu = s_ui_track::fixed(34.f), lead = first ? s_ui_track::fixed(narrow ? 130.f : 144.f) : menu;
	const auto game = s_ui_track::fixed((std::max)(210.f, button_room("Genshin Impact / Global") + 32.f));
	const auto nav = s_ui_track::fixed((std::max)(button_room("Library"), narrow ? 72.f : 86.f));
	const auto row = library && resume ? ui.row("bar", { lead, game, s_ui_track::flex(), nav, nav, file, menu }) :
		library || resume ? ui.row("bar", { lead, game, s_ui_track::flex(), nav, file, menu }) :
		ui.row("bar", { lead, game, s_ui_track::flex(), file, menu });
	if (first) {
		m_widgets->wordmark();
	} else {
		const bool to_library = source && !resume && ready;
		const auto label = folders_open ? "Back from settings" : m_browsing ? "Back to preview" : to_library ? "Back to library" : "Back to setup";
		const auto key = folders_open ? "leave settings" : m_browsing ? "leave list" : to_library ? "leave source" : "leave library";
		if (back_button(key, label)) {
			if (folders_open)
				m_folders = folders::none;
			else if (m_browsing)
				m_browsing = false;
			else {
				if (status.m_mod_state == mod_state::reading)
					answer(action::cancel);
				if (to_library)
					show_library();
				else
					m_folders = folders::setup;
			}
			m_turn_after = 0.f;
		}
	}
	if (status.m_games.empty()) {
		button("game", "Choose game", action::browse_game);
	} else {
		std::vector<std::string> names;
		for (const auto& item : status.m_games)
			names.emplace_back(item.m_id == game_id::silver_palace ? "Silver Palace" : "Genshin Impact / " + edition_name(item.m_edition));
		int selected = status.m_game;
		if (m_widgets->choice("game", selected, names))
			answer(action::select_game, selected);
		if (m_game)
			ui.tooltip(game_name(*m_game));
	}
	if (compact || narrow || m_no_drop || (m_folder.empty() && !can_preview(status)))
		ui.space(0.f);
	else
		ui.label("Drop a file anywhere", { .m_color = ui_color::text_secondary, .m_align = ui_align::end, .m_small = true });
	if (library && button("library", "Library", action::none)) {
		if (setup)
			show_library();
		else
			m_browsing = true;
		m_turn_after = 0.f;
	}
	if (resume && button("source", "Source", action::none)) {
		m_folder.clear();
		m_library = m_browsing = false;
		m_turn_after = 0.f;
	}
	const bool workspace = !folders_open && !m_browsing && !m_library && m_folder.empty();
	const bool convert = workspace && status.m_mod_state == mod_state::ready && !preview_only() && status.m_convert_off.empty() && source_available();
	if (workspace && !can_preview(status) && status.m_mod_state != mod_state::reading && status.m_mods.empty())
		ui.space(0.f);
	else
		button("file", "+ Add model", action::browse_zip, !convert && (layered() || !workspace));
	if (icon_button(ui.item("Menu", ui_role::button, { 0.f, ui.metrics().m_control + 2.f * ui.metrics().m_focus }), true))
		ui.open_popup("tools");
	if (const auto tools = ui.popup("tools", { .m_width = m_widgets->scaled(212.f) })) {
		if (ui.menu_item("folder", "Open mod folder...").m_activated)
			answer(action::browse_mod);
		if (status.m_models.empty() && !status.m_refreshing_models && ui.menu_item("refresh", "Refresh library").m_activated) {
			m_card_only = false;
			answer(action::refresh_models);
		}
		if (!folders_open && ui.menu_item("settings", "Settings").m_activated) {
			m_folders = folders::settings;
			m_turn_after = 0.f;
		}
		if (ui.menu_item("about", "About Mesh Tool").m_activated)
			show_about();
	}
}

void c_page::draw_studio() {
	auto& ui = *m_ui;
	const auto& status = *m_status;
	const auto target = ui.renderer().target_size();
	const auto game = m_game ? m_game->m_folder : std::filesystem::path{};
	if (!m_initialized || game != m_installation) {
		m_initialized = true;
		m_installation = game;
		m_folders = !m_game || status.m_game_state != game_state::found || status.m_scripts.m_state != folder_state::good ?
			folders::setup : folders::none;
		m_browsing = false;
		m_search.clear();
		m_folder.clear();
	}
	const bool source = has_source(status);
	const auto& models = status.m_models;
	if (const auto* restored = m_restore.take(status)) {
		select_model(*restored);
		m_restore.apply(m_saved_turn);
	}
	if (!status.m_refreshing_models && status.m_done_folder != m_done) {
		m_done = status.m_done_folder;
		if (!m_done.empty() && status.m_convert_state == convert_state::done) {
			const auto added = std::ranges::find_if(models, [&](const auto& row) { return row.m_model.m_folder == m_done; });
			if (added != models.end() && m_folder.empty())
				select_model(added->m_model);
			m_search.clear();
		}
	}
	const auto found = std::ranges::find_if(models, [&](const auto& row) { return row.m_model.m_folder == m_folder; });
	if (found == models.end()) {
		m_folder.clear();
		if ((!source || m_library) && !models.empty() && !m_restore.m_pending)
			select_model(models.front().m_model);
	} else if (revision(found->m_model) != m_revision) {
		select_model(found->m_model);
	}
	const auto workspace = [&] { return layered() || (m_folder.empty() && status.m_mod_state == mod_state::ready && status.m_wardrobe_available && !silver_palace()); };
	const bool compact = target.m_x < 972.f || workspace();
	if (!compact || models.empty())
		m_browsing = false;
	const auto off = ui.disabled(status.m_managing, "Wait for the library change to finish");
	const auto spacing = ui.override_metric(&s_ui_metrics::m_row_gap, 6.f);
	draw_header(compact);
	separator("divider");
	const float height = (std::max)(target.m_y - 40.f - control_pitch(), 260.f);
	if (m_folders != folders::none) {
		const auto area = ui.scroll_area("settings pane", height);
		draw_folders();
		if (silver_palace())
			name_cell(sp_unproven_text);
		return;
	}
	if (m_browsing || (m_library && models.empty())) {
		draw_library(height - (silver_palace() ? 44.f : 0.f));
		if (silver_palace())
			name_cell(sp_unproven_text);
		return;
	}
	if (layered()) {
		draw_layers(height);
		return;
	}
	if (workspace()) {
		const auto area = ui.scroll_area("workspace", height);
		m_group_room = target.m_x - 66.f;
		draw_library_messages();
		if (status.m_convert_state != convert_state::idle)
			draw_result();
		draw_preview(m_turn, m_previews, m_form->m_options);
		draw_mod();
		return;
	}

	const auto panes = ui.override_metric(&s_ui_metrics::m_control_gap, 12.f);
	const bool library = !compact && !models.empty();
	const float rail = library ? std::clamp(target.m_x * .219f, 208.f, 310.f) : 0.f;
	const auto body = !library ? ui.row("body", { s_ui_track::flex() }) : ui.row("body", { s_ui_track::fixed(rail), s_ui_track::flex() });
	const float detail = compact ? std::clamp(target.m_x * .36f, 236.f, 302.f) : std::clamp(target.m_x * .225f, 220.f, 342.f);
	const bool ready = can_preview(status);
	m_widgets->studio_panels(rail, !m_folder.empty() || ready ? detail : 0.f, height);
	if (library) {
		const auto column = ui.row("rail", { s_ui_track::flex() });
		draw_library(height);
	}
	const auto current = std::ranges::find_if(models, [&](const auto& row) { return row.m_model.m_folder == m_folder; });
	const bool saved = current != models.end();
	const bool preview = saved || ready;
	if (!preview) {
		const auto id = ui.push_id(to_text(status.m_mod));
		const auto area = ui.scroll_area(status.m_mod_state, height);
		const auto layout = ui.row("landing", { s_ui_track::flex(), s_ui_track::flex(20.f, 0.f, 584.f), s_ui_track::flex() });
		ui.space(0.f);
		const auto center = ui.row("intake", { s_ui_track::flex() });
		m_stage_height = height;
		draw_drop_area();
		if (!library) {
			if (status.m_refreshing_models)
				ui.label("Checking the library...", { .m_color = ui_color::text_secondary, .m_align = ui_align::center, .m_small = true });
			draw_library_messages();
		}
		return;
	}
	const auto content = ui.row("studio", { s_ui_track::flex(), s_ui_track::fixed(detail) });
	const auto inset = ui.override_metric(&s_ui_metrics::m_control_gap, 8.f);
	m_stage = true;
	m_stage_width = target.m_x - 48.f - (library ? rail + 12.f : 0.f) - detail;
	m_stage_height = height;
	m_group_room = detail - 10.f;
	{
		const auto center = ui.row("stage", { s_ui_track::flex() });
		if (saved) {
			draw_saved(current->m_model);
		} else if (source_available()) {
			const auto origin = ui.push_id("source");
			const auto id = ui.push_id(m_mod_serial);
			draw_preview(m_turn, m_previews, m_form->m_options);
		} else {
			message({ message_level::warning, "Choose an available source appearance to preview this model." });
		}
	}
	draw_details(saved ? static_cast<int>(current - models.begin()) : -1);
}

bool c_page::matches(const s_model& model) const {
	if (m_search.empty())
		return true;
	const auto fold = [](char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : static_cast<int>(c); };
	const auto contains = [&](std::string_view text) {
		return !std::ranges::search(text, m_search, {}, fold, fold).empty();
	};
	const auto& manifest = model.m_manifest;
	return contains(manifest.m_name) || contains(manifest.m_character) || contains(manifest.m_outfit);
}

void c_page::draw_library_messages() {
	const auto& status = *m_status;
	const auto& models = status.m_models_message;
	if (!models.m_text.empty()) {
		if (models.m_level == message_level::error || models.m_level == message_level::warning)
			message({ message_level::warning, "!  " + models.m_text });
		else
			message(models);
	}
	if ((status.m_update_message.m_level == message_level::error || status.m_update_message.m_level == message_level::warning) && !status.m_update_message.m_text.empty())
		message(status.m_update_message);
	if (status.m_remove_blocked)
		button("again", "Try again", action::remove_again);
	if (!status.m_library_message.m_text.empty())
		message(status.m_library_message);
}

void c_page::draw_library(float height) {
	auto& ui = *m_ui;
	const auto& status = *m_status;
	const auto gap = ui.override_metric(&s_ui_metrics::m_control_gap, 8.f);
	const bool remove_all = silver_palace() && !status.m_refreshing_models && status.m_game_state == game_state::found &&
		status.m_scripts.m_state == folder_state::good && std::ranges::any_of(status.m_models, removable);
	const bool busy = status.m_refreshing_models || status.m_managing;
	const auto pad = ui.override_metric(&s_ui_metrics::m_control_padding, 5.f);
	const auto refresh = status.m_managing ? "Working..." : busy ? "Checking..." : "Refresh";
	if (const auto row = ui.row("library", { s_ui_track::flex(), s_ui_track::fixed((std::max)(82.f, button_room(refresh))) })) {
		{
			const auto title = ui.override_metric(&s_ui_metrics::m_text, (std::min)(ui.metrics().m_text_title, 18.f));
			ui.label("Library", { .m_semibold = true });
		}
		const auto waiting = ui.disabled(busy);
		if (button("refresh", refresh, action::refresh_models))
			m_card_only = false;
	}
	s_ui_text_field_desc field;
	field.m_live = true;
	field.m_hint = "Find a model";
	field.m_max_bytes = 120;
	const bool show = m_widgets->name_field("search", m_search, field);
	const float stride = control_pitch();
	if (const auto list = ui.scroll_area("cards", height - 2.f * stride - (remove_all ? stride + 16.f : 0.f))) {
		if (show)
			m_widgets->label(m_search);
		draw_library_messages();
		const auto space = ui.override_metric(&s_ui_metrics::m_row_gap, remove_all ? 6.f : 8.f);
		draw_models();
	}
	if (remove_all) {
		separator("remove divider");
		if (button("remove all", "Remove all from game folder", action::none) && interactive() && !m_covered) {
			m_pending_installation = installation_revision();
			m_wanted = dialog::uninstall_all;
		}
	}
}

void c_page::draw_models() {
	const auto& status = *m_status;
	bool shown = false;
	const auto card = [&](size_t index) {
		const auto& row = status.m_models[index];
		const auto& model = row.m_model;
		if (!matches(model))
			return;
		shown = true;
		const auto id = m_ui->push_id(to_text(model.m_folder));
		if (m_widgets->library_card(revision(model), row, m_folder == model.m_folder) && interactive() && !m_covered) {
			if (m_folder != model.m_folder)
				select_model(model);
			m_browsing = false;
			m_turn_after = 0.f;
		}
	};
	std::vector<bool> grouped(status.m_models.size());
	if (!silver_palace()) {
		for (size_t i = 0; i < status.m_model_groups.size(); ++i) {
			const auto& wardrobe = status.m_model_groups[i];
			const auto& indices = wardrobe.m_indices;
			if (indices.empty() || std::ranges::any_of(indices, [&](size_t index) {
				return index >= grouped.size() || grouped[index] || status.m_models[index].m_model.m_manifest.m_game_id != game_id::genshin;
			}))
				continue;
			const auto id = m_ui->push_id(wardrobe.m_id);
			if (std::ranges::any_of(indices, [&](size_t index) { return matches(status.m_models[index].m_model); })) {
				const auto row = m_ui->row("wardrobe", { s_ui_track::flex(), s_ui_track::fixed(68.f) });
				m_widgets->label(wardrobe.m_name, { .m_semibold = true, .m_wrap = true });
				edit_model(static_cast<int>(i), &wardrobe);
			}
			for (const size_t index : indices) {
				if (!grouped[index])
					card(index);
				grouped[index] = true;
			}
		}
		if (shown && std::ranges::find(grouped, false) != grouped.end() && m_search.empty())
			m_ui->section("Other models");
	}
	for (size_t i = 0; i < status.m_models.size(); ++i)
		if (!grouped[i])
			card(i);
	if (!shown)
		message({ message_level::note, !status.m_models.empty() ? "No matching models." : status.m_refreshing_models ? "Checking models..." :
			status.m_scripts.m_state == folder_state::good ? "No models yet." : "Choose the scripts folder in Settings." });
}

void c_page::draw_model_menu(int index, bool available) {
	auto& ui = *m_ui;
	const auto& model = m_status->m_models[index].m_model;
	const auto row = ui.row("library actions", { s_ui_track::flex(), s_ui_track::flex() });
	if (button("more", "More", action::none))
		ui.open_popup("menu");
	ui.tooltip("Library actions for this model");
	if (const auto menu = ui.popup("menu", { .m_width = m_widgets->scaled(232.f) })) {
		ui.label(size_text(model.m_bytes), { .m_color = ui_color::text_secondary });
		if (ui.menu_item("open", "Open library folder").m_activated)
			answer(action::open_folder, index);
	}
	const auto busy = ui.disabled(m_status->m_refreshing_models || !available, "Check the library and game folder first");
	if (button("delete", "Delete", action::none) && interactive() && !m_covered)
		ask_remove(model);
	ui.tooltip("Delete from the library");
}

void c_page::draw_details(int index) {
	auto& ui = *m_ui;
	const auto& status = *m_status;
	const auto column = ui.row("details", { s_ui_track::flex() });
	const bool compact = ui.renderer().target_size().m_x < 972.f;
	const auto messages = [&] {
		if (compact || status.m_models.empty()) {
			if (status.m_managing)
				name_cell("Updating the library...");
			draw_library_messages();
		}
	};
	if (index < 0) {
		if (status.m_mod_state == mod_state::several)
			m_widgets->studio_heading(silver_palace() ? "Choose a set" : "Choose a mod");
		else
			draw_source_identity();
		if (!preview_only() && status.m_mod_state == mod_state::ready)
			draw_convert_action();
		separator("rule");
		if (const auto area = ui.scroll_area(c_ui_key(m_mod_serial).hash(2))) {
			messages();
			if (status.m_convert_state != convert_state::idle)
				draw_result();
			draw_mod();
			if (silver_palace())
				ui.label(sp_unproven_text, { .m_color = ui_color::text_secondary, .m_small = true, .m_wrap = true });
		}
		return;
	}

	const auto& row = status.m_models[index];
	const auto& model = row.m_model;
	const auto& manifest = model.m_manifest;
	const auto& install = row.m_install;
	const bool silver = silver_palace();
	const bool available = !silver || (status.m_game_state == game_state::found && !install.m_folder.empty() && install.m_folder == model.m_folder);
	const bool remove = silver && available && !status.m_refreshing_models && removable(row);
	const bool outdated = silver ? install.m_fit == sp::fit::changed : row.m_update;
	const bool missing = !m_embedded || m_card_only;
	const auto& groups = status.m_model_groups;
	const auto group = silver ? groups.end() : std::ranges::find_if(groups, [&](const s_model_group& item) {
		return std::ranges::find(item.m_indices, index) != item.m_indices.end() &&
			std::ranges::all_of(item.m_indices, [&](size_t i) { return i < status.m_models.size(); });
	});
	const bool again = outdated && row.m_has_source && group == groups.end() &&
		(!silver || (available && !manifest.m_finished && install.m_presence == sp::presence::absent));
	const auto id = ui.push_id(m_saved_serial);
	m_widgets->studio_heading(manifest.m_name);
	m_widgets->label(manifest.m_character, { .m_color = ui_color::accent, .m_semibold = true });
	{
		const auto line = ui.override_metric(&s_ui_metrics::m_row, 26.f);
		const auto control = ui.override_metric(&s_ui_metrics::m_control, 22.f);
		const bool checking = silver && status.m_refreshing_models;
		const bool unusual = silver && (install.m_presence == sp::presence::partial || install.m_presence == sp::presence::foreign);
		if (silver && !checking && available && !unusual && install.m_presence != sp::presence::absent)
			m_widgets->label(presence_text(install));
		if (checking) {
			name_cell("Checking game files...");
		} else if (model.m_damaged || unusual || outdated) {
			const auto reason = model.m_damaged ? "Files missing or changed" : unusual ? presence_text(install) :
				silver && !again ? fit_text(install) : "Update available";
			m_widgets->label("!  " + reason, { .m_color = ui_color::status_warning, .m_semibold = true });
		} else if (silver) {
			m_widgets->label(fit_text(install), { .m_color = install.m_fit == sp::fit::matches ? ui_color::status_success : ui_color::text_secondary });
		}
	}
	{
		const auto busy = ui.disabled(status.m_refreshing_models, "Wait for the library check to finish");
		if (again && button("again", "Convert again", action::none, true))
			answer(action::convert_again, index);
		if (silver) {
			if (missing && !model.m_damaged && status.m_game_state == game_state::found && status.m_scripts.m_state == folder_state::good &&
				button("make preview", "Make 3D preview", action::none))
				answer(action::make_preview, index);
			if (remove) {
				if (button("remove", "Remove", action::none) && interactive() && !m_covered)
					answer(action::uninstall, index);
				ui.tooltip("Remove from the game folder and keep the library model");
			}
		} else {
			const auto label = missing ? "Make 3D preview" : group != groups.end() ? "Edit wardrobe" : "Edit";
			if (group != groups.end())
				edit_model(static_cast<int>(group - groups.begin()), &*group, label);
			else
				edit_model(index, nullptr, label);
		}
	}
	draw_model_menu(index, available);
	separator("rule");
	if (const auto area = ui.scroll_area("model details")) {
		messages();
		if (status.m_draft_dirty && !status.m_convert_message.m_text.empty())
			message(status.m_convert_message);
		if (silver) {
			if (outdated && !row.m_has_source && !manifest.m_finished)
				ui.label("Choose the original file with Add model.", { .m_color = ui_color::text_secondary, .m_small = true, .m_wrap = true });
			draw_install(index, available);
		} else {
			if (missing)
				ui.label(group != groups.end() ? "Open the original mod and publish the wardrobe again." :
					"Open the original mod and apply changes to save the preview.", { .m_color = ui_color::text_secondary, .m_small = true, .m_wrap = true });
			else if (row.m_update && group != groups.end())
				name_cell("Edit the wardrobe to update.");
			m_widgets->label(manifest.m_outfit, { .m_wrap = true });
			name_cell(edition_name(manifest.m_edition) + " " + manifest.m_version);
			if (group != groups.end())
				m_widgets->label("Wardrobe: " + group->m_name, { .m_wrap = true });
		}
		if (status.m_done_folder == m_folder && status.m_convert_state == convert_state::done) {
			draw_notes();
			if (!status.m_details.empty())
				button("copy", "Copy details", action::copy_details);
		}
	}
}

void c_page::draw_install(int index, bool available) {
	auto& ui = *m_ui;
	const auto& install = m_status->m_models[index].m_install;
	if (!install.m_target.empty()) {
		const auto path = to_text(install.m_target);
		const auto folder = install.m_target.parent_path();
		const auto short_name = folder.parent_path().filename() / folder.filename();
		ui.label("Game folder", { .m_color = ui_color::text_secondary, .m_small = true, .m_semibold = true });
		const auto item = ui.item("path", ui_role::none, { 0.f, 26.f });
		if (item.m_visible) {
			m_widgets->draw_text(item.m_bounds, to_text(short_name));
			if (item.m_hovered)
				m_widgets->tip(item.m_bounds, path);
		}
		const float room = m_group_room - ui.metrics().m_control_gap;
		const auto controls = 2.f * (std::max)(button_room("Open folder"), button_room("Copy path")) > room ?
			ui.row("target", { s_ui_track::flex() }) : ui.row("target", { s_ui_track::flex(), s_ui_track::flex() });
		const auto waiting = ui.disabled(m_status->m_refreshing_models || !available);
		if (button("open", "Open folder", action::none))
			answer(action::open_target, index);
		if (button("copy", "Copy path", action::none)) {
			m_copy_details = path;
			answer(action::copy_details);
		}
		ui.tooltip("Copy the full file path");
	}
	ui.label(sp_unproven_text, { .m_color = ui_color::text_secondary, .m_small = true, .m_wrap = true });
}

// A confirmation belongs to the installation and models the user saw, not to their positions after refresh.
uint64_t c_page::installation_revision() const {
	auto id = c_ui_key(to_text(m_status->m_scripts.m_path)).hash(0);
	if (m_game)
		id = c_ui_key(to_text(m_game->m_folder)).hash(id);
	for (const auto& row : m_status->m_models) {
		id = c_ui_key(to_text(row.m_model.m_folder)).hash(c_ui_key(revision(row.m_model)).hash(id));
		id = c_ui_key(to_text(row.m_install.m_target)).hash(id);
		id = c_ui_key(static_cast<int>(row.m_install.m_can_remove)).hash(id);
		id = c_ui_key(row.m_install.m_presence).hash(c_ui_key(row.m_install.m_fit).hash(id));
	}
	return id;
}
