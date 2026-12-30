// SPDX-License-Identifier: GPL-3.0-or-later
// the mod that was read: its picture, its choices as cards, and what a conversion left out
#include "app/page.h"

#include <flashgui/input.h>

#include <algorithm>
#include <cmath>

using namespace fgui;
using namespace rt_meshtool;

static constexpr float name_width = 108.f;    // as in page.cpp
static constexpr int most_cards = 5;          // in one line: a row has eight tracks
static constexpr size_t shown_notes = 3;

// a row has to know its tracks before its first child
static c_ui_scope card_row(c_ui_context& ui, c_ui_key key, int cards, float card) {
	const auto name = s_ui_track::fixed(name_width), each = s_ui_track::fixed(card), rest = s_ui_track::flex();
	switch (cards) {
	case 1: return ui.row(key, { name, each, rest });
	case 2: return ui.row(key, { name, each, each, rest });
	case 3: return ui.row(key, { name, each, each, each, rest });
	case 4: return ui.row(key, { name, each, each, each, each, rest });
	default: return ui.row(key, { name, each, each, each, each, each, rest });
	}
}

void c_page::draw_choices() {
	const auto& found = m_status->m_inspection;
	const auto& metrics = m_ui->metrics();
	const float card = 104.f;
	const int per_line = std::clamp(static_cast<int>((m_group_room - name_width - metrics.m_control_gap) / (card + metrics.m_control_gap)), 1, most_cards);
	auto& options = m_form->m_options;
	const size_t count = (std::min)(found.m_variants.size(), options.size());
	const bool previews = m_previews && m_previews->available();

	const bool active = interactive() && !m_covered;
	const auto* outfits = silver_palace() && count && found.m_variants[0].m_options.size() > 1 ? &found.m_variants[0].m_options : nullptr;
	if (outfits && static_cast<size_t>(options[0]) >= outfits->size())
		options[0] = 0;
	if (const auto row = m_ui->row("character", { s_ui_track::fixed(name_width), s_ui_track::flex(), s_ui_track::content(), s_ui_track::flex() })) {
		name_cell("Character");
		m_widgets->label(silver_palace() && found.m_character.empty() ? "Unknown" : found.m_character);
		name_cell("Outfit");
		if (outfits) {
			if (m_widgets->choice("outfit", options[0], *outfits) && !m_split)
				m_turn_after = 0.f; // the stacked layout already drew the preview
		} else {
			m_widgets->label(silver_palace() && found.m_outfit.empty() ? "Unknown" : found.m_outfit);
		}
	}
	if (silver_palace()) {
		if (const auto row = m_ui->row("name", { s_ui_track::fixed(name_width), s_ui_track::flex() })) {
			name_cell("Name");
			m_widgets->label(m_form->m_name, { .m_wrap = true });
		}
		const auto& outfit = outfits ? (*outfits)[static_cast<size_t>(options[0])] : found.m_outfit;
		const s_inspected_part* single = nullptr;
		size_t total = 0, matched = 0, compatible = 0, mismatched = 0;
		for (const auto& part : found.m_parts) {
			if (outfits && part.m_outfit != outfit)
				continue;
			single = &part;
			++total;
			matched += part.m_matched;
			compatible += part.m_rig == rig_match::compatible;
			mismatched += part.m_rig == rig_match::incompatible;
		}
		if (!single)
			return;
		if (total == 1) {
			const auto& part = *single;
			if (const auto row = m_ui->row("slot", { s_ui_track::fixed(name_width), s_ui_track::flex() })) {
				name_cell("Slot");
				m_widgets->label(part.m_name.empty() || part.m_name == "source" ? "Unknown" : part.m_name);
			}
			if (const auto row = m_ui->row("details", { s_ui_track::fixed(name_width), s_ui_track::flex() })) {
				name_cell("Details");
				const auto amount = [](size_t n) { return n ? std::to_string(n) : "unknown"; };
				auto text = "Source bones: " + amount(part.m_bones) + ". Installed bones: " + amount(part.m_target_bones) +
					". Material slots: " + amount(part.m_material_slots.size()) + ".";
				if (!part.m_materials.empty())
					text += " Material references: " + std::to_string(part.m_materials.size()) + ".";
				m_widgets->label(text, { .m_wrap = true });
			}
		}
		if (const auto row = m_ui->row("parts", { s_ui_track::fixed(name_width), s_ui_track::flex() })) {
			name_cell("Mesh names");
			const auto tally = std::to_string(matched) + " of " + std::to_string(total);
			message({ message_level::note, matched ? tally + " matched to installed references" : "No installed reference confirmed (" + tally + ")" });
		}
		if (const auto row = m_ui->row("rigs", { s_ui_track::fixed(name_width), s_ui_track::flex() })) {
			name_cell("Rig hierarchy");
			message({ mismatched ? message_level::warning : message_level::note, std::to_string(compatible) + " compatible, " +
				std::to_string(mismatched) + " mismatched, " + std::to_string(total - compatible - mismatched) + " unverified" });
		}
		return;
	}
	bool hidden = false;
	if (const auto row = m_ui->row("name", { s_ui_track::fixed(name_width), s_ui_track::flex() })) {
		name_cell("Name");
		s_ui_text_field_desc field;
		field.m_live = true; // the button wants to know at once whether there is a name
		field.m_max_bytes = 90;
		field.m_hint = "The name in the list of models";
		hidden = m_widgets->name_field("name", m_form->m_name, field);
	}
	if (hidden) {
		const auto row = m_ui->row("shown as", { s_ui_track::fixed(name_width), s_ui_track::flex() });
		m_ui->space(0.f);
		message({ message_level::note, "Shown as: " + m_form->m_name });
	}

	const auto has_children = [&](size_t index) {
		for (size_t child = index + 1; child < count; ++child)
			if (found.m_variants[child].m_parent_distance == child - index)
				return true;
		return false;
	};
	const auto id = m_ui->push_id("variants");
	for (size_t i = 0; i < count; ++i) {
		const auto& variant = found.m_variants[i];
		const auto distance = variant.m_parent_distance;
		if (distance && (distance > i || !variant.applies_to(static_cast<uint32_t>(options[i - distance]))))
			continue;
		if (variant.m_name == "Wardrobe" && has_children(i)) {
			const auto source = m_ui->push_id(m_mod_serial);
			if (const auto row = m_ui->row(i, { s_ui_track::fixed(name_width), s_ui_track::flex() })) {
				name_cell(variant.m_name);
				if (m_widgets->choice("wardrobe", options[i], variant.m_options) && !m_split)
					m_turn_after = 0.f;
			}
			continue;
		}
		const int total = static_cast<int>(variant.m_options.size());
		const auto row = card_row(*m_ui, i, per_line, card);
		for (int first = 0; first < total; first += per_line) {
			if (first == 0) {
				// at the top of its cards, not in the middle of them
				const auto cell = m_ui->item("name", ui_role::none, { name_width, 0.f });
				if (m_ui->measure(variant.m_name).m_x > name_width - 4.f)
					m_ui->tooltip(variant.m_name);
				s_ui_label_desc text;
				text.m_color = cell.m_enabled ? ui_color::text_secondary : ui_color::text_disabled;
				if (cell.m_visible)
					m_widgets->draw_text(s_rectf::from_edges(cell.m_bounds.m_left, cell.m_bounds.m_top, cell.m_bounds.m_right, cell.m_bounds.m_top + metrics.m_row), variant.m_name, text, cell.m_hovered);
			} else {
				m_ui->space(0.f);
			}
			for (int j = first; j < first + per_line; ++j) {
				if (j >= total) {
					m_ui->space(0.f);
					continue;
				}
				auto with = options;
				with[i] = j;
				const auto shown = previews ? m_previews->get(with, card - 8.f, active) : c_preview_pictures::s_shown{};
				c_widgets::s_option_card face;
				face.m_name = variant.m_options[static_cast<size_t>(j)];
				face.m_image = shown.m_image;
				face.m_chosen = options[i] == j;
				face.m_failed = shown.m_failed;
				face.m_why = shown.m_text;
				if (m_widgets->option_card(j, face, card) && !face.m_chosen) {
					options[i] = j;
					if (!m_split)
						m_turn_after = 0.f;
				}
			}
			m_ui->space(0.f);
		}
	}
}

void c_page::draw_notes() {
	const auto& notes = m_status->m_notes;
	if (m_status->m_convert_state != convert_state::done || notes.empty())
		return;
	s_ui_label_desc text;
	text.m_wrap = true;
	text.m_small = true;
	text.m_color = ui_color::text_secondary;
	for (size_t i = 0; i < (std::min)(notes.size(), shown_notes); ++i)
		m_widgets->label(notes[i], text);
	if (notes.size() <= shown_notes)
		return;
	std::string rest;
	for (size_t i = shown_notes; i < notes.size(); ++i)
		rest += (rest.empty() ? "" : "\n") + notes[i];
	text.m_wrap = false;
	m_ui->label("and " + std::to_string(notes.size() - shown_notes) + " more", text);
	m_ui->tooltip(rest);
}

void c_page::show_card(const s_model& model) {
	m_folder = model.m_folder;
	m_revision = revision(model);
	m_card_name = model.m_manifest.m_name;
	m_card_hash.clear();
	for (const auto& file : model.m_manifest.m_files)
		if (file.m_name == card_name)
			m_card_hash = file.m_sha256;
	m_saved_turn = {};
	m_card_only = false;
	++m_saved_serial;
	m_view = viewer::saved;
}

void c_page::draw_viewer() {
	const bool saved = m_view == viewer::saved;
	bool back = false;
	if (const auto row = m_ui->row("title", { s_ui_track::fixed(100.f), s_ui_track::fixed(44.f), s_ui_track::flex() })) {
		back = button("back", "Back", action::none, true);
		name_cell("Esc");
		const auto size = m_ui->override_metric(&s_ui_metrics::m_text, m_ui->metrics().m_text_title);
		m_widgets->label(saved ? m_card_name : m_form->m_name, { .m_semibold = true });
	}
	if (!saved) {
		draw_preview(m_turn, m_previews, m_form->m_options);
	} else {
		const auto& rows = m_status->m_models;
		const auto row = std::find_if(rows.begin(), rows.end(), [&](const auto& each) { return each.m_model.m_folder == m_folder; });
		if (row == rows.end() || revision(row->m_model) != m_revision || m_folder.empty() ||
			row->m_model.m_manifest.m_game_id != (m_game ? m_game->m_id : game_id::genshin)) {
			message({ message_level::warning, "This model changed or was removed. Go back to the list and choose a model." });
		} else {
			const auto& manifest = row->m_model.m_manifest;
			const bool embedded = std::any_of(manifest.m_files.begin(), manifest.m_files.end(), [](const auto& file) { return file.m_name == saved_preview_name; });
			std::vector<int> options;
			std::string_view note;
			if (m_saved && !m_card_only) {
				if (embedded) {
					m_saved->begin_frame(m_folder, {}, m_saved_serial, {});
					m_saved_frame = true;
				} else if (!silver_palace() && m_game && m_previews && m_previews->available() && m_status->m_mod_state == mod_state::ready) {
					if (auto matched = linked_options(manifest, m_status->m_inspection)) {
						options = std::move(*matched);
						m_saved->begin_frame(m_status->m_mod_folder, m_game->m_folder, m_mod_serial, m_status->m_mod_keep, m_previews);
						m_saved_frame = true;
						note = "Loaded mod with saved choices, not verified. Convert again to save a 3D preview.";
					}
				}
			}
			const bool live = m_saved_frame && m_saved->available();
			if (!live && silver_palace())
				note = "No saved 3D preview. Showing the card only.";
			else if (!live)
				note = m_card_only || embedded ? "3D preview unavailable. Showing the card only. Convert again to restore rotation." :
					"Static card. Load the original mod or convert again to enable rotation.";
			const auto id = m_ui->push_id(m_saved_serial);
			draw_preview(m_saved_turn, live ? m_saved : nullptr, options, note);
		}
	}
	if (interactive() && !m_covered && (back || m_ui->renderer().input().state().key_pressed[VK_ESCAPE]))
		m_view = viewer::none;
}

void c_page::draw_preview(s_preview_turn& turn, c_preview_pictures* source, const std::vector<int>& options, std::string_view note) {
	auto& ui = *m_ui;
	auto& renderer = ui.renderer();
	const auto target = renderer.target_size();
	const auto& metrics = ui.metrics();
	const bool full = enlarged(), saved = m_view == viewer::saved;
	const bool live = source && source->available();
	const bool active = interactive() && !m_covered;
	const auto off = ui.disabled(!active);
	const bool inline_hint = full && target.m_x >= 680.f;
	const auto hint = [&] {
		s_ui_label_desc text;
		text.m_color = ui_color::text_secondary;
		text.m_align = inline_hint ? ui_align::end : ui_align::start;
		ui.label(turn.m_pan || !live ? "Drag to pan" : "Drag to rotate and tilt", text);
	};
	if (const auto row = ui.row("tools", { s_ui_track::fixed(122.f), s_ui_track::fixed(62.f), s_ui_track::fixed(42.f),
		s_ui_track::fixed(54.f), s_ui_track::fixed(42.f), s_ui_track::fixed(78.f), s_ui_track::flex() })) {
		{
			const auto disabled = ui.disabled(!live, "A 3D preview is needed to rotate");
			bool playing = live && turn.m_playing;
			if (ui.checkbox("auto", "Auto-rotate", playing).m_changed) {
				turn.m_playing = playing;
				turn.m_elapsed = 0.;
				turn.pause();
			}
			if (button("pan", "Pan", action::none, turn.m_pan || !live)) {
				turn.m_pan = !turn.m_pan;
				turn.pause();
			}
			ui.tooltip("Switch between panning and rotating");
		}
		{
			const auto disabled = ui.disabled(turn.m_zoom <= 50);
			if (button("out", "-", action::none))
				turn.zoom(-25);
			ui.tooltip("Zoom out");
		}
		ui.label(std::to_string(turn.m_zoom) + "%", { .m_align = ui_align::center });
		{
			const auto disabled = ui.disabled(turn.m_zoom >= 400);
			if (button("in", "+", action::none))
				turn.zoom(25);
			ui.tooltip("Zoom in");
		}
		if (button("reset", "Reset", action::none))
			turn.reset();
		if (inline_hint)
			hint();
	}
	if (!full) {
		const auto row = ui.row("more", { s_ui_track::flex(), s_ui_track::fixed(112.f) });
		hint();
		if (button("enlarge", "Enlarge", action::none, true))
			m_view = viewer::mod;
	} else if (!inline_hint) {
		hint();
	}
	if (!note.empty())
		ui.label(note, { .m_color = ui_color::status_warning, .m_small = true });

	const float rows = (inline_hint ? 2.f : 3.f) + (note.empty() ? 0.f : 1.f);
	const float room = target.m_y - 32.f - rows * (metrics.m_row + metrics.m_row_gap);
	const float normal = std::clamp(target.m_y - (m_split ? 246.f : 196.f), 260.f, (std::max)(m_group_room, 260.f));
	const auto item = ui.item("canvas", ui_role::none, { 0.f, full ? (std::max)(room, 140.f) : normal });
	if (!item.m_visible)
		return;
	const float side = static_cast<float>((std::min)(item.m_bounds.width(), item.m_bounds.height()));
	if (!(side > 0.f))
		return;
	const auto& mouse = renderer.input().state();
	const bool dragging = active && item.m_active && item.m_hovered && mouse.mouse_down[0] && item.m_bounds.contains(renderer.logical_mouse_position());
	const bool card = saved && !live;
	if (card) {
		turn.m_pan = true;
		turn.m_playing = false;
	}
	if ((live || card) && interactive()) {
		const float scale = renderer.dpi_scale();
		m_turn_after = turn.advance(std::chrono::steady_clock::now(), dragging, static_cast<float>(mouse.mouse_delta.x) / scale,
			static_cast<float>(mouse.mouse_delta.y) / scale, m_covered, side);
	}
	const float zoom = static_cast<float>(turn.m_zoom) / 100.f;
	c_preview_pictures::s_shown shown;
	if (live) {
		shown = source->get(options, turn.resolution(side, renderer.dpi_scale()), turn.m_yaw, turn.m_pitch, active);
		if (active && shown.m_retry_after >= 0.f) {
			if (!dragging)
				turn.pause();
			m_turn_after = shown.m_retry_after;
		} else if (active && shown.m_failed && !dragging) {
			m_turn_after.reset();
			if (saved) {
				m_card_only = true;
				m_turn_after = 0.f;
			}
		}
	} else if (card) {
		shown.m_image = m_widgets->card_image(m_folder / "card.png", m_card_hash);
		shown.m_text = silver_palace() ? "The card could not be read." : "The card could not be read. Convert this model again.";
	} else {
		shown.m_text = "No preview available.";
	}
	m_widgets->picture_plate(item.m_bounds, shown.m_image, live && !shown.m_failed, shown.m_text, zoom, turn.m_offset, dragging);
	if (silver_palace() && live && shown.m_image && !shown.m_text.empty()) {
		s_ui_label_desc text;
		text.m_color = ui_color::status_warning;
		text.m_align = ui_align::center;
		text.m_small = true;
		const float padding = metrics.m_control_padding;
		const auto& bounds = item.m_bounds;
		const auto line = s_rectf::from_edges(bounds.m_left + padding, bounds.m_bottom - metrics.m_control,
			bounds.m_right - padding, bounds.m_bottom - 4.f);
		if (!line.empty()) {
			s_rounded_quad_desc strip;
			strip.m_bounds = line;
			strip.m_color = ui.color(ui_color::surface_inset);
			strip.m_radii = metrics.m_radius_control;
			strip.m_snap = pixel_snap::nearest;
			renderer.draw_rounded_quad_desc(strip);
			m_widgets->draw_text(line, shown.m_text, text, item.m_hovered && line.contains(renderer.logical_mouse_position()));
		}
	}
}
