// SPDX-License-Identifier: GPL-3.0-or-later
// the mod that was read: its picture, its choices as cards, and what a conversion left out
#include "app/page.h"

#include <flashgui.h>
#include <flashgui/input.h>

#include <algorithm>
#include <cmath>

using namespace fgui;
using namespace rt_meshtool;

static constexpr float name_width = 100.f;    // as in page.cpp
static constexpr float guessed_width = 700.f; // of a group's content, before it was measured once
static constexpr int most_cards = 5;          // in one line: a row has eight tracks
static constexpr size_t shown_notes = 3;

static constexpr float turn_per_pixel = 0.6f; // degrees of yaw for one pixel of drag
static constexpr float pitch_per_pixel = 0.4f;
static constexpr float most_pitch = 35.f;     // degrees either way
static constexpr float spin_speed = 15.f;     // degrees a second on its own
static constexpr float spin_step = 3.f;       // degrees, one render
static constexpr float resume_after = 2.5f;   // seconds of idle before it turns on its own

// a row has to know its tracks before its first child
static c_ui_scope card_row(c_ui_context& ui, c_ui_key key, int cards, float card, float picture) {
	const auto name = s_ui_track::fixed(name_width), each = s_ui_track::fixed(card), rest = s_ui_track::flex(), slot = s_ui_track::fixed(picture);
	switch (cards) {
	case 1: return ui.row(key, { name, each, rest, slot });
	case 2: return ui.row(key, { name, each, each, rest, slot });
	case 3: return ui.row(key, { name, each, each, each, rest, slot });
	case 4: return ui.row(key, { name, each, each, each, each, rest, slot });
	default: return ui.row(key, { name, each, each, each, each, each, rest, slot });
	}
}

void c_page::draw_choices() {
	const auto& found = m_status->m_inspection;
	const auto& metrics = m_ui->metrics();
	const float width = m_inner_width > 0.f ? m_inner_width : guessed_width, gap = metrics.m_control_gap;
	const float picture_side = std::floor(std::clamp(width * 0.3f, 120.f, 240.f));
	const float card = width < 640.f ? 64.f : 76.f;
	const int per_line = std::clamp(static_cast<int>((width - name_width - picture_side - 2.f * gap) / (card + gap)), 1, most_cards);
	auto& options = m_form->m_options;
	const size_t count = (std::min)(found.m_variants.size(), options.size());
	const bool previews = m_previews && m_previews->available();

	// turn the large preview: a drag on it, or slowly on its own while idle
	const auto now = std::chrono::steady_clock::now();
	const float seconds = m_last_turn.time_since_epoch().count() ? std::chrono::duration<float>(now - m_last_turn).count() : 0.f;
	m_last_turn = now;
	const auto& mouse = fgui::input.state();
	if (m_dragging && !mouse.mouse_down[0]) {
		m_dragging = false;
		m_idle = 0.f;
	}
	if (m_dragging) {
		const float scale = m_ui->renderer().dpi_scale();
		m_yaw += static_cast<float>(mouse.mouse_delta.x) * turn_per_pixel / scale;
		m_pitch = std::clamp(m_pitch - static_cast<float>(mouse.mouse_delta.y) * pitch_per_pixel / scale, -most_pitch, most_pitch);
		m_idle = 0.f;
	} else {
		m_idle += seconds;
	}
	const bool was_visible = m_preview_visible;
	m_preview_visible = false;
	m_turn_after = -1.f;
	const bool alive = previews && was_visible && fgui::window->state().m_focused && m_open == dialog::none && !m_status->locked();
	if (alive && !m_dragging) {
		if (m_idle >= resume_after) {
			m_yaw += spin_speed * (std::min)(seconds, 1.f);
			m_turn_after = spin_step / spin_speed;
		} else {
			m_turn_after = resume_after - m_idle;
		}
	}

	// the large one first, the worker draws in the order of asking
	c_preview_pictures::s_shown large;
	if (previews) {
		if (m_large_serial != m_status->m_mod_serial) {
			m_large_serial = m_status->m_mod_serial;
			m_large_kept = false;
		}
		large = m_previews->get(options, picture_side, m_yaw, m_pitch);
		if (large.m_image) {
			m_large_options.assign(options.begin(), options.end());
			m_large_yaw = m_yaw;
			m_large_pitch = m_pitch;
			m_large_kept = true;
		} else if (!large.m_failed && m_large_kept) {
			const auto kept = m_previews->get(m_large_options, picture_side, m_large_yaw, m_large_pitch);
			if (kept.m_image)
				large.m_image = kept.m_image; // the last picture stays while the next angle is drawn
		}
	}

	s_rectf picture{};
	float bottom = 0.f;
	const auto slot = [&](c_ui_key key) {
		const auto item = m_ui->item(key, ui_role::none, { picture_side, 0.f });
		if (picture.empty())
			picture = s_rectf::from_extent({ item.m_bounds.m_left, item.m_bounds.m_top }, { picture_side, picture_side });
		bottom = item.m_bounds.m_bottom;
		if (item.m_visible)
			m_preview_visible = true;
		if (item.m_active && mouse.mouse_down[0])
			m_dragging = true;
	};

	if (const auto row = m_ui->row("character", { s_ui_track::fixed(name_width), s_ui_track::flex(), s_ui_track::content(), s_ui_track::flex(), s_ui_track::fixed(picture_side) })) {
		name_cell("Character");
		m_widgets->label(found.m_character);
		name_cell("Outfit");
		m_widgets->label(found.m_outfit);
		slot("picture");
	}
	bool hidden = false;
	if (const auto row = m_ui->row("name", { s_ui_track::fixed(name_width), s_ui_track::flex(), s_ui_track::fixed(picture_side) })) {
		name_cell("Name");
		s_ui_text_field_desc field;
		field.m_live = true; // the button wants to know at once whether there is a name
		field.m_max_bytes = 90;
		field.m_hint = "The name in the list of models";
		hidden = m_widgets->name_field("name", m_form->m_name, field);
		slot("beside name");
	}
	if (hidden) {
		const auto row = m_ui->row("shown as", { s_ui_track::fixed(name_width), s_ui_track::flex(), s_ui_track::fixed(picture_side) });
		m_ui->space(0.f);
		message({ message_level::note, "Shown as: " + m_form->m_name });
		slot("beside shown");
	}

	const auto id = m_ui->push_id("variants");
	for (size_t i = 0; i < count; ++i) {
		const auto& variant = found.m_variants[i];
		const int total = static_cast<int>(variant.m_options.size());
		const auto row = card_row(*m_ui, i, per_line, card, picture_side);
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
				const auto shown = previews ? m_previews->get(with, card - 8.f) : c_preview_pictures::s_shown{};
				c_widgets::s_option_card face;
				face.m_name = variant.m_options[static_cast<size_t>(j)];
				face.m_image = shown.m_image;
				face.m_chosen = options[i] == j;
				face.m_failed = shown.m_failed;
				face.m_why = shown.m_text;
				if (m_widgets->option_card(j, face, card))
					options[i] = j;
			}
			m_ui->space(0.f);
			slot(first);
		}
	}

	// the picture is higher than what stands beside it
	if (!picture.empty() && bottom + gap < picture.m_bottom) {
		const auto row = m_ui->row("below picture", { s_ui_track::flex(), s_ui_track::fixed(picture_side) });
		m_ui->space(0.f);
		const auto rest = m_ui->item("rest", ui_role::none, { picture_side, picture.m_bottom - bottom - metrics.m_row_gap });
		if (rest.m_visible)
			m_preview_visible = true;
		if (rest.m_active && mouse.mouse_down[0])
			m_dragging = true;
	}
	if (!picture.empty())
		m_widgets->picture_plate(picture, large.m_image, previews && !large.m_failed, previews ? std::string_view(large.m_text) : "No preview in this version.");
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
	const auto& files = model.m_manifest.m_files;
	const auto card = std::find_if(files.begin(), files.end(), [](const s_manifest_file& file) { return file.m_name == "card.png"; });
	if (card == files.end())
		return;
	m_card_file = model.m_folder / "card.png";
	m_card_hash = card->m_sha256;
	m_card_name = model.m_manifest.m_name;
	m_wanted = dialog::card;
}

void c_page::draw_card() {
	const float side = std::clamp(m_ui->renderer().target_size().m_y - 160.f, 160.f, 400.f);
	const auto item = m_ui->item("large", ui_role::none, { 0.f, side });
	const float left = (item.m_bounds.m_left + item.m_bounds.m_right - side) * 0.5f;
	m_widgets->picture_plate(s_rectf::from_extent({ left, item.m_bounds.m_top }, { side, side }), m_widgets->card_image(m_card_file, m_card_hash, side), false,
		"The picture could not be read.");
	m_ui->space(4.f);
	const auto row = m_ui->row("answers", { s_ui_track::flex(), s_ui_track::fixed(84.f) });
	s_ui_label_desc name;
	name.m_semibold = true;
	m_widgets->label(m_card_name, name);
	if (button("close", "Close", action::none))
		m_ui->close_popup();
}
