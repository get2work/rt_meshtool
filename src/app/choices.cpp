// SPDX-License-Identifier: GPL-3.0-or-later
// the mod that was read: its picture, its choices as cards, and what a conversion left out
#include "app/page.h"

#include <flashgui/input.h>

#include <algorithm>
#include <cmath>

#include "app/layers.h"
#include "session/texts.h"
#include "system/library.h"
#include "system/wardrobe_catalog.h"
#include "system/wardrobe_plans.h"

using namespace fgui;
using namespace rt_meshtool;

static constexpr float name_width = 108.f;    // as in page.cpp
static constexpr int most_cards = 5;          // in one line: a row has eight tracks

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

static bool wardrobe_source(const s_status& status) {
	const auto& rows = status.m_inspection.m_variants;
	return !rows.empty() && rows.front().m_name == "Wardrobe" && rows.front().m_options.size() == 10;
}

static bool supported_appearance(const s_inspection& found, uint32_t slot) {
	const auto context = wardrobe_context(slot);
	return !context.empty() && (context != "honor" || !wardrobe_transformation(found.m_character_id).empty());
}

static bool supported_preset(const s_inspection& found, const s_preset_choice& preset) {
	return valid_wardrobe_options(preset.m_options) && supported_appearance(found, preset.m_options.front()) &&
		(!preset.has_context("honor") || !wardrobe_transformation(found.m_character_id).empty());
}

bool c_page::source_available() const {
	return silver_palace() || !wardrobe_source(*m_status) || (!m_form->m_options.empty() &&
		supported_appearance(m_status->m_inspection, static_cast<uint32_t>(m_form->m_options.front())));
}

// Renaming an inspected option would invalidate saved drafts and linked previews.
static bool choose_appearance(c_widgets& widgets, const s_inspection& found, int& slot) {
	const auto& options = found.m_variants.front().m_options;
	std::vector<std::string> names;
	std::vector<int> slots;
	int chosen = -1;
	for (size_t i = 0; i < options.size(); ++i) {
		if (!supported_appearance(found, static_cast<uint32_t>(i)))
			continue;
		if (static_cast<int>(i) == slot)
			chosen = static_cast<int>(names.size());
		slots.push_back(static_cast<int>(i));
		auto& name = names.emplace_back(options[i]);
		const auto context = wardrobe_context(static_cast<uint32_t>(i));
		for (const auto& group : preset_groups)
			if (context == group.m_id && name.find(':') != name.npos)
				name.replace(0, name.find(':'), group.m_title);
	}
	if (!widgets.choice("wardrobe", chosen, names) || static_cast<size_t>(chosen) >= slots.size())
		return false;
	slot = slots[static_cast<size_t>(chosen)];
	return true;
}

static bool edit_name(c_widgets& widgets, std::string& name, bool preset) {
	s_ui_text_field_desc field;
	field.m_live = true; // the button wants to know at once whether there is a name
	field.m_max_bytes = preset ? 200 : 90;
	field.m_hint = preset ? "Preset name" : "The name in the list of models";
	return widgets.name_field(preset ? "edit preset name" : "name", name, field);
}

static bool appearance_parent(const s_status& status) {
	if (wardrobe_source(status))
		return true;
	const auto& rows = status.m_inspection.m_variants;
	if (!rows.empty() && rows.front().m_name == "Wardrobe")
		for (size_t i = 1; i < rows.size(); ++i)
			if (rows[i].m_parent_distance == i)
				return true;
	return false;
}

void c_page::draw_source_identity() {
	const auto& found = m_status->m_inspection;
	if (m_status->m_mod_state != mod_state::ready) {
		m_widgets->studio_heading("Source");
		return;
	}
	if (preview_only()) {
		m_widgets->studio_heading(m_form->m_name);
	} else {
		bool hidden = false;
		if (const auto row = m_ui->row("identity", { s_ui_track::fixed(54.f), s_ui_track::flex() })) {
			name_cell("Name");
			hidden = edit_name(*m_widgets, m_form->m_name, false);
		}
		if (hidden)
			name_cell(m_form->m_name);
	}
	if (!found.m_character.empty())
		m_widgets->label(found.m_character, { .m_color = ui_color::accent, .m_semibold = true });
}

void c_page::draw_choices() {
	const auto& found = m_status->m_inspection;
	const auto& metrics = m_ui->metrics();
	const float card = std::clamp(m_group_room - name_width - 2.f * metrics.m_control_gap, 64.f, 104.f);
	const int per_line = std::clamp(static_cast<int>((m_group_room - name_width - metrics.m_control_gap) / (card + metrics.m_control_gap)), 1, most_cards);
	auto& options = m_form->m_options;
	const size_t count = (std::min)(found.m_variants.size(), options.size());
	const bool previews = m_previews && m_previews->available();

	const bool active = interactive() && !m_covered;
	const auto* outfits = silver_palace() && count && found.m_variants[0].m_options.size() > 1 ? &found.m_variants[0].m_options : nullptr;
	if (outfits && static_cast<size_t>(options[0]) >= outfits->size())
		options[0] = 0;
	const bool pictures = outfits && found.m_finished.size() == 1;
	if (pictures)
		draw_outfits(*outfits);
	if (silver_palace() && !found.m_finished.empty()) {
		message({ message_level::note, finished_set_text(found.m_finished.front()) + "." });
		message({ message_level::warning, "! Game version unknown for this finished mod." });
	} else if (silver_palace() && m_status->m_keys != key_state::found) {
		message(keys_message(m_status->m_keys));
	}
	if (const auto row = pictures ? c_ui_scope{} : m_stage ? m_ui->row("character", { s_ui_track::fixed(name_width), s_ui_track::flex() }) :
		m_ui->row("character", { s_ui_track::fixed(name_width), s_ui_track::flex(), s_ui_track::content(), s_ui_track::flex() })) {
		if (!m_stage) {
			name_cell("Character");
			m_widgets->label(silver_palace() && found.m_character.empty() ? "Unknown" : found.m_character);
		}
		name_cell("Outfit");
		if (outfits) {
			if (m_widgets->choice("outfit", options[0], *outfits))
				m_turn_after = 0.f;
		} else {
			m_widgets->label(silver_palace() && found.m_outfit.empty() ? "Unknown" : found.m_outfit);
		}
	}
	if (preview_only()) {
		if (!m_stage) {
			const auto row = m_ui->row("name", { s_ui_track::fixed(name_width), s_ui_track::flex() });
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
	const bool preset = !m_status->m_editing_preset.empty();
	if (!m_stage && (preset || !m_status->m_editing_group)) {
		auto& name = preset ? m_form->m_preset_name : m_form->m_name;
		bool hidden = false;
		if (const auto row = m_ui->row("name", { s_ui_track::fixed(name_width), s_ui_track::flex() })) {
			name_cell("Name");
			hidden = edit_name(*m_widgets, name, preset);
		}
		if (hidden) {
			const auto row = m_ui->row("shown as", { s_ui_track::fixed(name_width), s_ui_track::flex() });
			m_ui->space(0.f);
			message({ message_level::note, "Shown as: " + name });
		}
	}
	if (silver_palace()) {
		const auto notes = m_ui->push_id("notes");
		for (size_t i = 0; i < found.m_problems.size(); ++i)
			if (!found.m_problems[i].m_blocks && found.m_problems[i].m_note != problem_note::unproven)
				message_row(i, { message_level::note, note_text(found.m_problems[i]) });
	}

	const auto has_children = [&](size_t index) {
		for (size_t child = index + 1; child < count; ++child)
			if (found.m_variants[child].m_parent_distance == child - index)
				return true;
		return false;
	};
	const auto id = m_ui->push_id("variants");
	for (size_t i = pictures ? 1 : 0; i < count; ++i) {
		const auto& variant = found.m_variants[i];
		const auto distance = variant.m_parent_distance;
		if (variant.m_options.size() <= 1 || (distance && (distance > i || !variant.applies_to(static_cast<uint32_t>(options[i - distance])))))
			continue;
		const bool wardrobe = i == 0 && wardrobe_source(*m_status);
		if (wardrobe || (variant.m_name == "Wardrobe" && has_children(i))) {
			const auto source = m_ui->push_id(m_mod_serial);
			if (const auto row = m_ui->row(i, { s_ui_track::fixed(name_width), s_ui_track::flex() })) {
				name_cell(wardrobe ? "Appearance" : variant.m_name);
				const bool changed = wardrobe ? choose_appearance(*m_widgets, found, options[i]) : m_widgets->choice("wardrobe", options[i], variant.m_options);
				if (changed)
					m_turn_after = 0.f;
			}
			if (!source_available()) {
				message({ message_level::warning, "This saved appearance is unavailable for this character. Choose another appearance." });
				return;
			}
			if (wardrobe) {
				const auto transformation = wardrobe_transformation(found.m_character_id);
				if (!transformation.empty())
					m_widgets->label("Transformation: " + std::string(transformation), { .m_color = ui_color::text_secondary, .m_small = true, .m_wrap = true });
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
				const auto item = m_ui->item(j, ui_role::button, { card, m_widgets->option_card_height(card) });
				c_preview_pictures::s_shown shown;
				if (item.m_visible && previews) {
					auto with = options;
					with[i] = j;
					shown = m_previews->get(with, card - 8.f, active);
				}
				c_widgets::s_option_card face;
				face.m_name = variant.m_options[static_cast<size_t>(j)];
				face.m_image = shown.m_image;
				face.m_chosen = options[i] == j;
				face.m_failed = shown.m_failed;
				face.m_why = shown.m_text;
				if (m_widgets->option_card(item, face, card) && !face.m_chosen) {
					options[i] = j;
					m_turn_after = 0.f;
				}
			}
			m_ui->space(0.f);
		}
	}
}

static void part_icon(c_renderer& renderer, std::string_view name, s_pointf at, s_color color) {
	const auto stroke = [&](std::initializer_list<s_pointf> points) {
		auto last = *points.begin();
		for (auto p = points.begin() + 1; p != points.end(); ++p) {
			renderer.draw_line_desc({ { at.m_x + last.m_x, at.m_y + last.m_y }, { at.m_x + p->m_x, at.m_y + p->m_y }, color, 1.45f });
			last = *p;
		}
	};
	if (name == "Upper" || name == "Sapphire top" || name == "Jacket") {
		stroke({ { -3,-7 }, { 0,-4 }, { 3,-7 }, { 8,-4 }, { 6,0 }, { 4,-1 }, { 4,7 }, { -4,7 }, { -4,-1 }, { -6,0 }, { -8,-4 }, { -3,-7 } });
	} else if (name == "Skirt") {
		stroke({ { -4,-6 }, { 4,-6 }, { 8,6 }, { -8,6 }, { -4,-6 } });
		stroke({ { -4,-3 }, { 4,-3 } });
		stroke({ { -1,-3 }, { -2,6 } });
		stroke({ { 1,-3 }, { 2,6 } });
	} else if (name == "Underwear" || name == "Sapphire bottom") {
		stroke({ { -8,-4 }, { 8,-4 }, { 7,0 }, { 4,1 }, { 2,5 }, { -2,5 }, { -4,1 }, { -7,0 }, { -8,-4 } });
		stroke({ { -7,-1 }, { 7,-1 } });
	} else if (name == "Arms & gloves" || name == "Gloves") {
		stroke({ { -4,7 }, { -4,4 }, { -8,-1 }, { -6,-3 }, { -3,0 }, { -3,-6 }, { 0,-7 }, { 4,-6 }, { 5,-1 }, { 4,7 }, { -4,7 } });
		stroke({ { -4,4 }, { 4,4 } });
	} else if (name == "Stockings") {
		stroke({ { -5,-7 }, { 2,-7 }, { 2,1 }, { 7,4 }, { 6,7 }, { 2,7 }, { -5,4 }, { -5,-7 } });
		stroke({ { -5,-4 }, { 2,-4 } });
	} else if (name == "Shoes") {
		stroke({ { -7,-5 }, { -3,-3 }, { 0,-5 }, { 4,0 }, { 8,2 }, { 8,5 }, { -7,5 }, { -7,-5 } });
		stroke({ { -7,2 }, { 8,2 } });
	} else if (name == "Ears") {
		stroke({ { -7,6 }, { -6,-7 }, { 0,-1 }, { 6,-7 }, { 7,6 } });
		stroke({ { -4,3 }, { 0,5 }, { 4,3 } });
	} else if (name == "Accessories") {
		stroke({ { -8,-2 }, { -4,-6 }, { 4,-6 }, { 8,-2 }, { 0,7 }, { -8,-2 }, { 8,-2 } });
		stroke({ { 0,-6 }, { -3,-2 }, { 0,7 }, { 3,-2 }, { 0,-6 } });
	} else {
		stroke({ { -8,-3 }, { 0,-7 }, { 8,-3 }, { 0,1 }, { -8,-3 } });
		stroke({ { -8,1 }, { 0,5 }, { 8,1 } });
	}
}

static int option_step(c_ui_context& ui, const s_ui_item& item, int columns) {
	if (!item.m_focused || !item.m_enabled)
		return 0;
	const auto& events = ui.renderer().input().events();
	for (size_t i = 0; i < events.m_count; ++i) {
		const auto& event = events.m_data[i];
		if (event.m_type != input_event_type::key_down || !ui.event_owned(item, i))
			continue;
		switch (event.m_key) {
		case VK_LEFT: return -1;
		case VK_RIGHT: return 1;
		case VK_UP: return -columns;
		case VK_DOWN: return columns;
		}
	}
	return 0;
}

void c_page::remember_look() {
	m_looks.current().remember(m_form->m_options);
	m_layer_first = 0;
	m_turn_after = 0.f;
}

static std::string_view version_name(std::string_view name) {
	const auto colon = name.find(": ");
	return colon == name.npos ? name : name.substr(colon + 2);
}

static constexpr std::string_view state_hint = "The game shows a new look the next time it loads the character.";

float c_page::draw_states(float room) {
	auto& ui = *m_ui;
	std::string_view names[4];
	int states[4];
	int count = 0, selected = 0;
	for (int i = 0; i < m_looks.m_count; ++i) {
		const auto& group = preset_groups[i];
		if (!m_looks.enabled(i))
			continue;
		if (i == m_looks.m_state)
			selected = count;
		states[count] = i;
		names[count++] = group.m_title;
	}
	const bool narrow = room < m_widgets->scaled(454.f);
	const auto size = ui.override_metric(&s_ui_metrics::m_text, narrow ? ui.metrics().m_text_small : ui.metrics().m_text);
	const auto padding = ui.override_metric(&s_ui_metrics::m_control_padding, narrow ? 0.f : 6.f);
	const auto bar = ui.override_metric(&s_ui_metrics::m_tab_bar, m_widgets->scaled(28.f));
	const auto row_height = ui.override_metric(&s_ui_metrics::m_row, ui.metrics().m_tab_bar);
	const auto control = ui.override_metric(&s_ui_metrics::m_control, m_widgets->scaled(24.f));
	const float pitch = control_pitch();
	const auto space = s_ui_track::flex();
	if (m_manage_states == m_page_serial) {
		const auto check = ui.override_metric(&s_ui_metrics::m_check, (std::min)(ui.metrics().m_check, narrow ? 16.f : 20.f));
		const float gap = narrow ? 4.f : 8.f;
		const auto spacing = ui.override_metric(&s_ui_metrics::m_control_gap, gap);
		const auto choice = [&](int i) {
			return s_ui_track::fixed(std::ceil(ui.measure(preset_groups[i].m_title).m_x + ui.metrics().m_check + gap));
		};
		const auto done = s_ui_track::fixed(std::ceil(ui.measure("Done").m_x + 4.f * gap));
		const auto row = m_looks.m_count == 4 ? ui.row("player states", { space, done, choice(1), choice(2), choice(3), space }) :
			ui.row("player states", { space, done, choice(1), choice(2), space });
		ui.space(0.f);
		// Keep the opener focused so Tab goes straight to Combat.
		if (button("Manage states", "Done", action::none)) {
			m_manage_states.reset();
			m_turn_after = 0.f;
		}
		for (int i = 1; i < m_looks.m_count; ++i) {
			const auto& group = preset_groups[i];
			bool enabled = m_looks.enabled(i);
			if (ui.leading_checkbox(group.m_id, group.m_title, enabled).m_changed) {
				m_looks.enable(i, enabled, m_form->m_options);
				m_manage_states.reset();
				m_layer_first = 0;
				m_turn_after = 0.f;
			}
		}
	} else {
		const auto tabs = std::span<const std::string_view>(names, static_cast<size_t>(count));
		float wanted = 0.f;
		for (const auto title : tabs)
			wanted += std::ceil(ui.measure(title, { .m_semibold = true }).m_x + 12.f + 2.f * ui.metrics().m_control_padding);
		constexpr std::string_view label = "Add state";
		const float side = narrow ? 8.f : 10.f;
		const float gap = (std::max)(3.f, ui.measure(" ").m_x);
		const float content = side + gap + ui.measure(label).m_x;
		const float width = std::ceil(content + (narrow ? 12.f : 16.f));
		const bool icon = wanted + width > room;
		const auto center = ui.override_metric(&s_ui_metrics::m_control_gap, 0.f);
		const auto manage = s_ui_track::fixed(icon ? 28.f : width);
		const auto row = ui.row("player states", { space, s_ui_track::fixed(wanted), manage, space });
		ui.space(0.f);
		if (ui.tabs("state", selected, tabs).m_changed && selected >= 0 && selected < count) {
			m_looks.select(states[selected], m_form->m_options);
			m_layer_first = 0;
			m_turn_after = 0.f;
		}
		const auto item = ui.item("Manage states", ui_role::button);
		if (ui.button_behavior(item).m_activated) {
			m_manage_states = m_page_serial;
			m_turn_after = 0.f;
		}
		ui.tooltip("Add state: show or hide states without losing edits or changing presets.");
		if (item.m_visible) {
			s_ui_paint face;
			face.m_part = ui_part::button;
			face.m_bounds = item.m_bounds;
			const float inset = (ui.metrics().m_row - ui.metrics().m_control) * .5f;
			face.m_bounds.m_top += inset;
			face.m_bounds.m_bottom -= inset;
			face.m_enabled = item.m_enabled;
			face.m_hover = item.m_hover;
			face.m_press = item.m_press;
			ui.paint(face);

			auto text = face.m_bounds;
			if (item.m_active && item.m_hovered) {
				text.m_top += 1.f;
				text.m_bottom += 1.f;
			}
			const auto ink = item.m_enabled ? ui_color::text_primary : ui_color::text_disabled;
			const float half = side * .5f;
			const float x = (text.m_left + text.m_right - (icon ? side : content)) * .5f + half;
			const float y = (text.m_top + text.m_bottom) * .5f;
			s_fill_desc stroke;
			stroke.m_color = ui.color(ink);
			stroke.m_snap = pixel_snap::nearest;
			stroke.m_bounds = s_rectf::from_edges(x - half, y - 1.f, x + half, y + 1.f);
			ui.renderer().draw_quad_desc(stroke);
			stroke.m_bounds = s_rectf::from_edges(x - 1.f, y - half, x + 1.f, y + half);
			ui.renderer().draw_quad_desc(stroke);
			if (!icon) {
				text.m_left = x + half + gap;
				ui.draw_text(text, label, { .m_color = ink });
			}
			if (item.m_show_focus) {
				face.m_part = ui_part::focus;
				ui.paint(face);
			}
		}
	}
	const auto line = ui.override_metric(&s_ui_metrics::m_row, m_widgets->scaled(18.f));
	ui.label(state_hint, { .m_color = ui_color::text_secondary, .m_align = ui_align::center, .m_small = true });
	return pitch + ui.metrics().m_row + ui.metrics().m_row_gap;
}

void c_page::select_visible_part(std::span<const size_t> visible) {
	const auto& found = m_status->m_inspection;
	const auto& rows = found.m_variants;
	const int slot = m_form->m_options.front();
	const auto category = [&](size_t i) { return layer_category(found, i, slot, m_looks.versions(slot)); };
	if (m_layer_index < rows.size() && rows[m_layer_index].m_options.size() > 1 &&
		(category(m_layer_index).m_paired || std::ranges::find(visible, m_layer_index) != visible.end()))
		return;
	const auto first = std::ranges::find_if(visible, [&](size_t i) { return rows[i].m_options.size() > 1; });
	m_layer_index = first == visible.end() ? rows.size() : category(*first).m_key;
	m_layer_first = 0;
}

void c_page::draw_parts(float height) {
	auto& ui = *m_ui;
	const auto& status = *m_status;
	const auto& found = status.m_inspection;
	auto& options = m_form->m_options;
	const auto column = ui.row("parts", { s_ui_track::flex() });
	m_widgets->character_heading(found.m_character.empty() ? m_form->m_name : found.m_character);
	const bool appearance = appearance_parent(status) && found.m_variants.front().m_options.size() > 1;
	const bool states = wardrobe_source(status);
	if (appearance && !states) {
		int slot = options.front();
		if (m_widgets->choice("appearance", slot, found.m_variants.front().m_options)) {
			remember_look();
			options.front() = slot;
		}
	}
	m_widgets->parts_rule();
	const auto visible = visible_layers(found, options, appearance);
	const auto available = [&](size_t index) { return std::ranges::find(visible, index) != visible.end(); };
	const auto& rows = found.m_variants;
	select_visible_part(visible);
	const bool wardrobe = status.m_wardrobe_available && (m_page == page::home || m_page == page::group);
	const float heading = ui.metrics().m_row + 2.f * ui.metrics().m_row_gap + 5.f;
	const float area_height = height - heading - (appearance && !states ? control_pitch() : 0.f) - (wardrobe ? control_pitch() : 0.f);
	if (const auto area = ui.scroll_area("categories", area_height)) {
		const auto gap = ui.override_metric(&s_ui_metrics::m_row_gap, 4.f);
		for (size_t key = appearance ? 1 : 0; key < rows.size(); ++key) {
			const auto versions = m_looks.versions(options.front());
			const auto category = layer_category(found, key, options.front(), versions);
			if (category.m_key != key)
				continue;
			const auto i = category.m_part;
			const auto& part = rows[i];
			if (part.m_options.size() < 2)
				continue;
			const bool enabled = available(i);
			const bool selected = !m_show_wardrobe && key == m_layer_index;
			const int required = !enabled && states ? compatible_version(found, i, versions) : -1;
			const auto off = ui.disabled(!enabled && required < 0, "Choose a compatible appearance first");
			const auto item = ui.item(key, ui_role::tree_item, { 0.f, m_widgets->scaled(42.f) });
			const int step = option_step(ui, item, 1);
			if (ui.button_behavior(item).m_activated || step) {
				if (!enabled && required >= 0) {
					if (options.front() != required) {
						remember_look();
						options.front() = required;
					}
				} else if (step) {
					const int next = std::clamp(options[i] + step, 0, static_cast<int>(part.m_options.size()) - 1);
					if (next != options[i]) {
						remember_look();
						options[i] = next;
					}
				}
				m_layer_index = key;
				m_layer_first = 0;
				m_show_wardrobe = false;
				m_turn_after = 0.f;
			}
			if (!item.m_visible)
				continue;
			const auto& box = item.m_bounds;
			if (selected || item.m_hovered || item.m_show_focus) {
				s_rounded_quad_desc face;
				face.m_bounds = box;
				face.m_radii = ui.metrics().m_radius_control;
				face.m_color = ui.color(selected ? ui_color::nav_selected : ui_color::surface_hover);
				face.m_bottom_color = ui.color(selected ? ui_color::surface_control_down : ui_color::surface_panel);
				face.m_border_width = 1.f;
				face.m_border_color = ui.color(item.m_show_focus ? ui_color::focus_ring : selected ? ui_color::accent_deep : ui_color::border_strong);
				face.m_snap = pixel_snap::nearest;
				ui.renderer().draw_rounded_quad_desc(face);
				if (selected) {
					face.m_bounds = s_rectf::from_edges(box.m_left, box.m_top + 9.f, box.m_left + 3.f, box.m_bottom - 9.f);
					face.m_color = ui.color(ui_color::primary_top);
					face.m_bottom_color = ui.color(ui_color::primary_bottom);
					face.m_border_width = 0.f;
					ui.renderer().draw_rounded_quad_desc(face);
				}
			}
			const auto color = !enabled || !item.m_enabled ? ui_color::text_disabled : selected ? ui_color::accent : ui_color::text_primary;
			part_icon(ui.renderer(), part.m_name, { box.m_left + 20.f, box.m_top + m_widgets->scaled(21.f) }, ui.color(color));
			const auto choice = static_cast<size_t>(options[i]);
			std::string_view value = choice < part.m_options.size() ? category.option(part.m_options[choice]) : "Not selected";
			std::string reason;
			if (!enabled) {
				reason = required >= 0 ? "Requires " + std::string(version_name(rows.front().m_options[required])) :
					states && state_versions[m_looks.m_state].includes(options.front()) ?
					"Not in " + std::string(preset_groups[m_looks.m_state].m_title) : "Other appearance";
				value = reason;
			}
			auto line = s_rectf::from_edges(box.m_left + 38.f, box.m_top + 2.f, box.m_right - 6.f, box.m_top + m_widgets->scaled(21.f));
			m_widgets->draw_text(line, category.m_name, { .m_color = color, .m_semibold = true }, item.m_hovered);
			line.m_top += m_widgets->scaled(17.f);
			line.m_bottom += m_widgets->scaled(17.f);
			m_widgets->draw_text(line, value, { .m_color = ui_color::text_secondary, .m_small = true }, item.m_hovered);
			if ((item.m_hovered || item.m_show_focus) && (ui.measure(category.m_name, { .m_semibold = true }).m_x > line.width() ||
				ui.measure(value, { .m_small = true }).m_x > line.width()))
				m_widgets->tip(box, std::string(category.m_name) + ": " + std::string(value));
		}
	}
	const auto title = button_room("Wardrobe & presets") <= m_group_room + 16.f ? "Wardrobe & presets" : "Wardrobe";
	if (wardrobe && button("looks", m_show_wardrobe ? "Back to parts" : title, action::none)) {
		m_show_wardrobe = !m_show_wardrobe;
		m_wardrobe_open = true;
		m_turn_after = 0.f;
	}
}

// The preview frames the whole figure in a square. Keep the same crop for every option of a part.
static s_pointf part_frame(std::string_view name) {
	if (name == "Upper" || name == "Sapphire top" || name == "Jacket")
		return { 2.5f, .32f };
	if (name == "Arms & gloves" || name == "Gloves")
		return { 1.8f, .42f };
	if (name == "Skirt")
		return { 1.85f, .57f };
	if (name == "Stockings")
		return { 2.15f, .7f };
	if (name == "Underwear" || name == "Sapphire bottom")
		return { 2.f, .5f };
	if (name == "Shoes")
		return { 3.6f, .86f };
	if (name == "Ears" || name == "Hair" || name == "Head")
		return { 3.f, .17f };
	if (name == "Accessories")
		return { 2.f, .25f };
	return { 1.f, .5f };
}

void c_page::draw_option(const s_ui_item& item, std::string_view name, const std::vector<int>& with,
	s_pointf frame, float label_height, bool chosen) {
	if (!item.m_visible)
		return;
	auto& ui = *m_ui;
	auto box = item.m_bounds;
	box.m_bottom -= label_height;
	const bool live = m_previews && m_previews->available();
	const float side = static_cast<float>(box.width());
	const float crop_side = side * frame.m_x;
	const auto shown = live ? m_previews->get(with, crop_side, interactive() && !m_covered) : c_preview_pictures::s_shown{};
	auto image = item;
	image.m_bounds = box;
	if (shown.m_image)
		image.m_bounds = s_rectf::from_extent({ box.m_left + (side - crop_side) * .5f, (box.m_top + box.m_bottom) * .5f - frame.m_y * crop_side }, { crop_side, crop_side });
	ui.renderer().push_clip_rect_f(box);
	m_widgets->thumbnail(image, shown.m_image, live && !shown.m_failed, {}, &box);
	ui.renderer().pop_clip_rect();
	if (chosen || item.m_hovered || item.m_show_focus) {
		s_rounded_quad_desc border;
		border.m_bounds = box;
		border.m_color = s_color::from_rgba8(0, 0, 0, 0);
		border.m_border_color = ui.color(chosen ? ui_color::primary_bottom : ui_color::border_strong);
		border.m_border_width = chosen ? 2.f : 1.f;
		border.m_radii = ui.metrics().m_radius_control;
		ui.renderer().draw_rounded_quad_desc(border);
	}
	if (item.m_show_focus) {
		s_ui_paint focus;
		focus.m_part = ui_part::focus;
		focus.m_bounds = box;
		ui.paint(focus);
	}
	auto line = item.m_bounds;
	line.m_top = box.m_bottom;
	const s_ui_label_desc label{ .m_color = chosen ? ui_color::accent : ui_color::text_primary, .m_align = ui_align::center, .m_small = true };
	const bool pointed = item.m_hovered || item.m_show_focus;
	if (!label_height) {
		if (pointed && !chosen)
			m_widgets->tip(item.m_bounds, name);
		return;
	}
	const bool cut = ui.measure(name, label).m_x > side;
	if (cut && label_height >= 30.f) {
		const auto split = name.rfind(' ', name.size() / 2 + 2);
		if (split != name.npos && ui.measure(name.substr(0, split), label).m_x <= side && ui.measure(name.substr(split + 1), label).m_x <= side) {
			line.m_bottom -= label_height * .5f;
			m_widgets->draw_text(line, name.substr(0, split), label);
			line.m_top = line.m_bottom;
			line.m_bottom = item.m_bounds.m_bottom;
			m_widgets->draw_text(line, name.substr(split + 1), label);
			return;
		}
	}
	m_widgets->draw_text(line, name, label, pointed);
	if (cut && pointed)
		m_widgets->tip(item.m_bounds, name);
}

void c_page::draw_outfits(const std::vector<std::string>& outfits) {
	auto& ui = *m_ui;
	auto& selected = m_form->m_options.front();
	const auto source = ui.push_id(m_mod_serial);
	m_widgets->section_heading("Outfit preview");
	ui.label("Add to library saves the whole set.", { .m_color = ui_color::text_secondary, .m_small = true, .m_wrap = true });
	const float side = std::floor((m_group_room - ui.metrics().m_control_gap) * .5f);
	const float label = (std::max)(32.f, ui.metrics().m_text_small * 2.8f);
	const auto each = s_ui_track::fixed(side);
	const auto grid = ui.row("outfits", { each, each });
	auto with = m_form->m_options;
	const int count = static_cast<int>(outfits.size());
	for (int i = 0; i < count; ++i) {
		const auto item = ui.item(i, ui_role::tree_item, { side, side + label });
		const auto pick = ui.button_behavior(item);
		const int step = option_step(ui, item, 2);
		if ((pick.m_activated || step) && interactive() && !m_covered) {
			selected = step ? std::clamp(selected + step, 0, count - 1) : i;
			m_turn_after = 0.f;
		}
		with.front() = i;
		draw_option(item, outfits[i], with, { 1.f, .5f }, label, selected == i);
	}
}

float c_page::draw_versions(float width, float height) {
	auto& ui = *m_ui;
	auto& options = m_form->m_options;
	const auto& names = m_status->m_inspection.m_variants.front().m_options;
	const auto range = m_looks.versions(options.front());
	const auto spacing = ui.override_metric(&s_ui_metrics::m_control_gap, 4.f);
	const int total = range.m_end - range.m_first;
	const float quarter = std::floor((width + 4.f) / 4.f) - 4.f;
	const float half = std::floor((width + 4.f) / 2.f) - 4.f;
	float longest = 0.f;
	for (int i = range.m_first; i < range.m_end; ++i)
		longest = (std::max)(longest, ui.measure(version_name(names[i]), { .m_small = true }).m_x);
	const bool short_pane = height < 2.f * half + 6.f * control_pitch();
	const int columns = total == 4 && (quarter >= longest || short_pane) ? 4 : 2;
	const float side = columns == 4 ? quarter : half;
	const auto each = s_ui_track::fixed(side);
	const bool compact = side < longest;
	const float label_height = compact ? 0.f : m_widgets->scaled(22.f);
	float heading = ui.metrics().m_row + ui.metrics().m_row_gap;
	const auto title = [&] {
		if (compact && range.includes(options.front())) {
			const auto name = version_name(names[options.front()]);
			ui.label("Version: " + std::string(name), { .m_color = ui_color::accent, .m_small = true });
		} else {
			m_widgets->section_heading("Version");
		}
	};
	if (!m_looks.m_state) {
		title();
	} else {
		const auto padding = ui.override_metric(&s_ui_metrics::m_control_padding, 4.f);
		const auto control = ui.override_metric(&s_ui_metrics::m_control, m_widgets->scaled(24.f));
		const float copy = (std::max)(98.f, button_room("Copy Normal"));
		const bool stacked = compact || width < copy + m_widgets->scaled(84.f) + 4.f;
		const bool compatible = m_looks.normal_version(options.front()) >= 0;
		const std::string_view reason = range.m_first == state_versions[2].m_first ?
			"Set Normal to Frostveil or Sapphire to copy." : "Choose a version in Normal first.";
		const float pitch = control_pitch();
		heading = stacked ? heading + pitch : pitch;
		if (const auto row = stacked ? ui.row("version heading", { s_ui_track::flex() }) :
			ui.row("version heading", { s_ui_track::flex(), s_ui_track::fixed(copy) })) {
			title();
			const auto off = ui.disabled(!compatible);
			if (button("copy normal", "Copy Normal", action::none) && m_looks.copy_normal(m_status->m_inspection, options)) {
				m_layer_first = 0;
				m_turn_after = 0.f;
			}
			if (compatible)
				ui.tooltip("Copy the version and matching parts once, then edit independently.");
		}
		if (!compatible) {
			const auto line = ui.override_metric(&s_ui_metrics::m_row, 18.f);
			ui.label(reason, { .m_color = ui_color::text_secondary, .m_small = true, .m_wrap = true });
			heading += 18.f * std::ceil(ui.measure(reason, { .m_small = true }).m_x / (width - 12.f)) + ui.metrics().m_row_gap;
		}
	}
	const auto grid = columns == 2 ? ui.row("versions", { each, each }) : ui.row("versions", { each, each, each, each });
	auto with = options;
	for (int i = range.m_first; i < range.m_end; ++i) {
		const auto item = ui.item(i, ui_role::tree_item, { side, side + label_height });
		const int step = option_step(ui, item, columns);
		if (ui.button_behavior(item).m_activated || step) {
			const int next = step ? std::clamp(options.front() + step, range.m_first, range.m_end - 1) : i;
			if (next != options.front()) {
				remember_look();
				options.front() = next;
			}
		}
		with.front() = i;
		draw_option(item, version_name(names[i]), with, { 1.f, .5f }, label_height, options.front() == i);
	}
	return heading + (side + label_height + ui.metrics().m_row_gap) * static_cast<float>(total / columns);
}

void c_page::draw_options(float width, float height) {
	auto& ui = *m_ui;
	const auto& rows = m_status->m_inspection.m_variants;
	if (m_layer_index >= rows.size()) {
		name_cell("No adjustable parts for this appearance.");
		return;
	}
	auto& options = m_form->m_options;
	const auto versions = m_looks.versions(options.front());
	const auto category = layer_category(m_status->m_inspection, m_layer_index, options.front(), versions);
	const auto id = ui.push_id(category.m_part);
	const auto& part = rows[category.m_part];
	m_widgets->section_heading(category.m_name);
	if (category.m_paired && !part.applies_to(static_cast<uint32_t>(options.front()))) {
		const int required = compatible_version(m_status->m_inspection, category.m_part, versions);
		if (required >= 0 && button("use version", "Use " + std::string(version_name(rows.front().m_options[required])), action::none)) {
			remember_look();
			options.front() = required;
		}
		return;
	}
	const auto total = part.m_options.size();
	auto& selected = options[category.m_part];
	const float gap = 8.f;
	const float side = std::floor((width - gap) * .5f);
	const float label = (std::max)(32.f, ui.metrics().m_text_small * 2.8f);
	const float room = height - ui.metrics().m_row - ui.metrics().m_row_gap - 10.f;
	const float desired = static_cast<float>((total + 1) / 2);
	const float shortest = label + ui.metrics().m_row_gap + side * .78f;
	const bool paging = desired * shortest > room;
	const float lines = paging ? (std::max)(1.f, std::floor((room - control_pitch()) / shortest)) : desired;
	// Give up some crop height before pushing a two-line label or the pager below the fold.
	const float least = (std::min)(side * .78f, (std::max)(32.f, side * .5f));
	const float picture = std::clamp((room - (paging ? control_pitch() : 0.f)) / lines - label - ui.metrics().m_row_gap, least, side);
	const auto capacity = 2 * static_cast<size_t>(lines);
	const size_t first = layer_page(total, capacity, selected, m_layer_first);
	const auto frame = part_frame(part.m_name);
	const auto length = (std::min)(capacity, total - first);
	const auto change = [&](int index) {
		if (index != selected && static_cast<size_t>(index) < total) {
			remember_look();
			selected = index;
		}
	};
	{
		const auto spacing = ui.override_metric(&s_ui_metrics::m_control_gap, gap);
		const auto grid = ui.row("options", { s_ui_track::fixed(side), s_ui_track::fixed(side) });
		auto with = options;
		for (size_t slot = 0; slot < length; ++slot) {
			const auto i = first + slot;
			const auto name = category.option(part.m_options[i]);
			const auto item = ui.item(i, ui_role::tree_item, { side, picture + label });
			const auto pick = ui.button_behavior(item);
			if (pick.m_activated)
				change(static_cast<int>(i));
			if (const int step = option_step(ui, item, 2))
				change(std::clamp(selected + step, 0, static_cast<int>(total) - 1));
			with[category.m_part] = static_cast<int>(i);
			draw_option(item, name, with, frame, label, selected == static_cast<int>(i));
		}
	}
	if (total > capacity) {
		const auto gap_size = ui.override_metric(&s_ui_metrics::m_control_gap, 4.f);
		const auto pad = ui.override_metric(&s_ui_metrics::m_control_padding, 3.f);
		const auto font = ui.override_metric(&s_ui_metrics::m_text, ui.metrics().m_text_small);
		const auto counter = std::to_string(first / capacity + 1) + " / " + std::to_string((total - 1) / capacity + 1);
		const float count_width = std::ceil(ui.measure(counter).m_x) + 2.f;
		const bool arrows = 2.f * (std::max)(button_room("Prev"), button_room("Next")) + count_width + 8.f > width;
		const auto row = ui.row("pages", { s_ui_track::flex(), s_ui_track::fixed(count_width), s_ui_track::flex() });
		{
			const auto off = ui.disabled(first == 0);
			if (button("previous", arrows ? "<" : "Prev", action::none) && first >= capacity) {
				m_layer_first = first - capacity + 1;
				m_turn_after = 0.f;
			}
		}
		ui.label(counter, { .m_align = ui_align::center });
		const auto off = ui.disabled(first + capacity >= total);
		if (button("next", arrows ? ">" : "Next", action::none)) {
			m_layer_first = first + capacity + 1;
			m_turn_after = 0.f;
		}
	}
}

void c_page::draw_history(float hold, float undo, float reset, bool wrap) {
	auto& ui = *m_ui;
	const auto space = s_ui_track::flex();
	auto row = wrap ? ui.row("compare", { space, s_ui_track::fixed(hold), space }) :
		ui.row("history", { space, s_ui_track::fixed(hold), s_ui_track::fixed(undo), s_ui_track::fixed(reset), space });
	ui.space(0.f);
	const auto item = ui.item("Hold to see original", ui_role::button, { 0.f, ui.metrics().m_control });
	const auto& input_state = ui.renderer().input().state();
	const bool held = interactive() && !m_covered && item.m_enabled && item.m_visible && (item.m_active ||
		(item.m_focused && (input_state.key_down[VK_SPACE] || input_state.key_down[VK_RETURN])));
	if (held != m_compare) {
		m_compare = held;
		m_turn.pause();
		m_turn_after = 0.f;
	}
	if (item.m_visible) {
		s_ui_paint face;
		face.m_bounds = item.m_bounds;
		face.m_part = ui_part::button;
		face.m_enabled = item.m_enabled;
		face.m_hover = item.m_hover;
		face.m_press = held ? 1.f : 0.f;
		ui.paint(face);
		ui.draw_text(item.m_bounds, "Hold to see original", { .m_color = held ? ui_color::accent : ui_color::text_primary, .m_align = ui_align::center });
		if (item.m_show_focus) {
			face.m_part = ui_part::focus;
			ui.paint(face);
		}
	}
	if (wrap)
		row.close();
	const auto next = wrap ? ui.row("history", { space, s_ui_track::fixed(undo), s_ui_track::fixed(reset), space }) : c_ui_scope{};
	if (wrap)
		ui.space(0.f);
	{
		auto& look = m_looks.current();
		const auto off = ui.disabled(look.m_undo.empty(), "No changes to undo");
		if (button("undo", "Undo", action::none)) {
			look.undo(m_form->m_options);
			m_layer_first = 0;
			m_turn_after = 0.f;
		}
	}
	if (button("default", "Reset to default", action::none)) {
		const auto versions = wardrobe_source(*m_status) ? m_looks.versions(m_form->m_options.front()) : s_versions{};
		auto original = layer_defaults(m_status->m_inspection, versions);
		if (original != m_form->m_options) {
			remember_look();
			m_form->m_options = std::move(original);
		}
	}
}

void c_page::draw_layers(float height) {
	auto& ui = *m_ui;
	const auto& status = *m_status;
	const auto target = ui.renderer().target_size();
	const auto source = ui.push_id(m_mod_serial);
	const s_layer_layout layout(target.m_x);
	const float rail = layout.m_rail;
	const auto gap = ui.override_metric(&s_ui_metrics::m_control_gap, 12.f);
	const bool states = wardrobe_source(status);
	auto& options = m_form->m_options;
	const int previous = m_looks.m_state;
	if (states) {
		const bool transforms = !wardrobe_transformation(status.m_inspection.m_character_id).empty();
		m_looks.sync_wardrobe(status.m_inspection, *m_form, transforms, m_before_edit ? &*m_before_edit : nullptr);
	} else {
		m_looks.sync(options, 0);
	}
	m_stage = true;
	m_stage_width = layout.m_stage;
	m_group_room = layout.m_options;
	// Move the whole strip above the rails before its longest combination can squeeze a tab.
	float state_width = 0.f;
	if (states) {
		float tabs = 28.f, checks = std::ceil(ui.measure("Done").m_x + 32.f) + 8.f * static_cast<float>(m_looks.m_count + 1);
		for (int i = 0; i < m_looks.m_count; ++i) {
			const auto title = preset_groups[i].m_title;
			tabs += std::ceil(ui.measure(title, { .m_semibold = true }).m_x + 24.f);
			if (i)
				checks += std::ceil(ui.measure(title).m_x + (std::min)(ui.metrics().m_check, 20.f) + 8.f);
		}
		state_width = (std::max)({ tabs, checks, ui.measure(state_hint, { .m_small = true }).m_x });
	}
	const auto states_row = [&](float room) {
		const float used = draw_states(room);
		if (previous != m_looks.m_state) {
			m_turn.switch_view(m_looks, previous);
			m_compare = false;
			m_layer_first = 0;
			m_turn_after = 0.f;
		}
		return used;
	};
	const bool above = states && state_width > m_stage_width;
	if (above)
		height -= states_row(target.m_x - 32.f);
	m_stage_height = height;
	const auto body = ui.row("look", { s_ui_track::fixed(rail), s_ui_track::flex(), s_ui_track::fixed(rail) });
	m_widgets->studio_panels(rail, rail, height);
	const auto inset = ui.override_metric(&s_ui_metrics::m_control_gap, 8.f);
	draw_parts(height);
	const int shown_version = states ? options.front() : 0;
	{
		const auto center = ui.row("stage", { s_ui_track::flex() });
		if (states && !above)
			m_stage_height -= states_row(m_stage_width);
		const bool redraw = m_turn_after == 0.f;
		const bool narrow = m_stage_width < (std::max)(410.f, m_widgets->scaled(432.f));
		const auto compact_row = ui.override_metric(&s_ui_metrics::m_row, narrow ? (std::min)(ui.metrics().m_row, 28.f) : ui.metrics().m_row);
		const auto compact_control = ui.override_metric(&s_ui_metrics::m_control, narrow ? (std::min)(ui.metrics().m_control, 28.f) : ui.metrics().m_control);
		const auto compact_combo = ui.override_metric(&s_ui_metrics::m_combo, ui.metrics().m_control);
		const auto spacing = ui.override_metric(&s_ui_metrics::m_control_gap, narrow ? 4.f : 8.f);
		const auto size = ui.override_metric(&s_ui_metrics::m_text, narrow ? ui.metrics().m_text_small : ui.metrics().m_text);
		const auto pad = ui.override_metric(&s_ui_metrics::m_control_padding, narrow ? 3.f : 6.f);
		const float hold = (std::max)(button_room("Hold to see original"), narrow ? 112.f : 158.f);
		const float undo = (std::max)(button_room("Undo"), narrow ? 51.f : 74.f);
		const float reset = (std::max)(button_room("Reset to default"), narrow ? 94.f : 142.f);
		const bool wrap = hold + undo + reset + 4.f * ui.metrics().m_control_gap > m_stage_width;
		m_stage_height -= control_pitch() * (wrap ? 2.f : 1.f);
		if (source_available())
			draw_preview(m_turn, m_previews, m_compare ? m_looks.current().m_original : options);
		else
			message({ message_level::warning, "Choose a different version to preview this character." });
		draw_history(hold, undo, reset, wrap);
		if (redraw)
			m_turn_after = 0.f;
	}
	const auto column = ui.row("looks", { s_ui_track::flex() });
	m_form->m_wardrobe_state = m_looks.m_state;
	if (m_show_wardrobe && status.m_wardrobe_available) {
		const auto area = ui.scroll_area("wardrobe pane");
		draw_result();
		draw_wardrobe();
	} else {
		const auto& metrics = ui.metrics();
		const bool home = m_page == page::home;
		const bool preset = m_page == page::preset;
		const bool tight = rail < 210.f && height < m_widgets->scaled(340.f);
		const auto action_gap = tight ? ui.override_metric(&s_ui_metrics::m_row_gap, 4.f) : c_ui_scope{};
		const auto action_row = tight ? ui.override_metric(&s_ui_metrics::m_row, 26.f) : c_ui_scope{};
		const auto action_control = tight ? ui.override_metric(&s_ui_metrics::m_control, 26.f) : c_ui_scope{};
		const float pitch = control_pitch();
		const std::string_view reason = !source_available() ? std::string_view("Choose a different version.") : std::string_view(status.m_convert_off);
		const float line = metrics.m_text_small * 1.6f;
		const float warning = !home || reason.empty() ? 0.f : metrics.m_row + metrics.m_row_gap +
			line * std::floor(ui.measure(reason, { .m_small = true }).m_x / (rail - 32.f));
		const float warning_room = (std::min)(warning, metrics.m_row + metrics.m_row_gap + 2.f * line);
		const float fixed = (m_page == page::group ? 0.f : pitch) + (home ? m_widgets->scaled(34.f) + metrics.m_row_gap : 0.f) + 20.f + warning_room;
		if (const auto area = ui.scroll_area(c_ui_key(m_layer_index).hash(1 + m_looks.m_state), (std::max)(height - fixed, 72.f))) {
			{
				const auto grid_gap = tight ? ui.override_metric(&s_ui_metrics::m_row_gap, 2.f) : c_ui_scope{};
				const auto heading = tight ? ui.override_metric(&s_ui_metrics::m_row, 21.f) : c_ui_scope{};
				const auto title = tight ? ui.override_metric(&s_ui_metrics::m_text_title, metrics.m_text_small) : c_ui_scope{};
				const auto pager = tight ? ui.override_metric(&s_ui_metrics::m_control, 22.f) : c_ui_scope{};
				const float versions = states ? draw_versions(m_group_room, height - fixed) : 0.f;
				if (states && shown_version != options.front())
					select_visible_part(visible_layers(status.m_inspection, options, true));
				draw_options(m_group_room, height - fixed - versions);
			}
			if (home) {
				draw_library_messages();
				int selected = m_form->m_mod;
				if (!status.m_mods.empty() && m_widgets->choice("mods", selected, status.m_mods))
					answer(action::choose_mod, selected);
			}
			draw_result();
		}
		if (m_page != page::group) {
			separator("actions");
			auto& name = preset ? m_form->m_preset_name : m_form->m_name;
			const float label = std::ceil(ui.measure("Name").m_x) + 4.f;
			const auto row = ui.row("name", { s_ui_track::fixed(label), s_ui_track::flex() });
			name_cell("Name");
			edit_name(*m_widgets, name, preset);
			if (ui.measure(name).m_x > rail - label - metrics.m_control_gap - 2.f * metrics.m_control_padding)
				ui.tooltip(name);
		}
		if (home) {
			if (!reason.empty()) {
				const auto area = warning > warning_room ? ui.scroll_area("convert warning", warning_room - metrics.m_row_gap) : c_ui_scope{};
				ui.label(reason, { .m_color = ui_color::text_secondary, .m_small = true, .m_wrap = true });
			}
			draw_convert_action();
		}
	}
	m_looks.current().m_choices = options;
}

static size_t selected_count(const s_wardrobe_plan& plan) {
	return static_cast<size_t>(std::count_if(plan.m_presets.begin(), plan.m_presets.end(), [](const auto& preset) { return preset.m_selected; }));
}

static std::string preset_label(const s_wardrobe_plan& plan, size_t index) {
	return "#" + std::to_string(index + 1) + "  " + plan.m_presets[index].m_name;
}

// Match the export's fallback when there is no selected explicit default.
static std::string_view default_id(const s_wardrobe_plan& plan, const std::string& context) {
	const auto chosen = plan.m_defaults.find(context);
	std::string_view first = context == "honor" ? "@original" : "";
	for (const auto& preset : plan.m_presets) {
		if (!preset.m_selected || !preset.has_context(context))
			continue;
		if (chosen != plan.m_defaults.end() && chosen->second == preset.m_id)
			return preset.m_id;
		if (first.empty())
			first = preset.m_id;
	}
	return first;
}

bool c_page::can_discard_draft() const {
	const auto& status = *m_status;
	return m_wardrobe_open && (m_page == page::home || m_page == page::group) && !enlarged() &&
		m_game && m_game->m_id == game_id::genshin && status.m_mod_state == mod_state::ready &&
		status.m_wardrobe_available && status.m_draft_dirty && !status.locked() && !status.m_ask_replace;
}

void c_page::draw_wardrobe() {
	const auto id = m_ui->push_id("character presets");
	const auto source = m_ui->push_id(m_mod_serial);
	auto& plan = m_form->m_wardrobe;
	const bool group = m_status->m_editing_group && m_status->m_editing_preset.empty();
	if (m_show_wardrobe) {
		m_widgets->studio_heading("Wardrobe");
	} else if (const auto row = m_ui->row("heading", { s_ui_track::flex(), s_ui_track::content() })) {
		const char* title = "Step 1 of 2: Select wardrobe presets";
		if (group)
			m_ui->label(title, { .m_semibold = true });
		else
			m_ui->checkbox("show", m_wardrobe_open ? title : "Export wardrobe presets", m_wardrobe_open);
		name_cell(std::to_string(plan.m_presets.size()) + " in draft");
	}
	if (!group && !m_wardrobe_open && !m_show_wardrobe)
		return;

	message({ message_level::note, "Name the current appearance and choose Add preset. Check Export on the presets you want and choose when each applies." });
	s_ui_text_field_desc field;
	field.m_live = true;
	field.m_max_bytes = 200;
	bool hidden = false;
	if (const auto row = m_show_wardrobe ? m_ui->row("wardrobe", { s_ui_track::flex() }) :
		m_ui->row("wardrobe", { s_ui_track::fixed(name_width), s_ui_track::flex() })) {
		name_cell("Wardrobe");
		field.m_hint = "Wardrobe name";
		hidden = m_widgets->name_field("wardrobe name", plan.m_name, field);
	}
	if (hidden)
		message({ message_level::note, "Shown as: " + plan.m_name });
	if (const auto row = m_show_wardrobe ? m_ui->row("preset", { s_ui_track::flex() }) :
		m_ui->row("preset", { s_ui_track::fixed(name_width), s_ui_track::flex(), s_ui_track::fixed(112.f) })) {
		name_cell("Preset");
		field.m_hint = "Name these choices";
		hidden = m_widgets->name_field("preset name", m_form->m_preset_name, field);
		const auto unavailable = m_ui->disabled(!source_available(), "Choose an available source appearance");
		const bool full = plan.m_presets.size() >= wardrobe_max_presets;
		const auto off = m_ui->disabled(full || m_form->m_preset_name.find_first_not_of(' ') == std::string::npos,
			full ? "A wardrobe holds up to 64 presets" : "Enter a preset name");
		button("add", "Add preset", action::preset_save);
	}
	if (hidden)
		message({ message_level::note, "Shown as: " + m_form->m_preset_name });

	const auto stage = [&](c_ui_key key, size_t selected) {
		const auto row = m_show_wardrobe ? m_ui->row(key, { s_ui_track::flex() }) :
			m_ui->row(key, { s_ui_track::flex(), s_ui_track::fixed(122.f), s_ui_track::fixed(164.f) });
		m_ui->label(std::to_string(selected) + " selected for export", { .m_semibold = true, .m_wrap = true });
		const auto named = m_ui->disabled(plan.m_name.find_first_not_of(' ') == std::string::npos, "Enter a wardrobe name");
		button("save", "Save draft", action::wardrobe_save);
		m_ui->tooltip("Optional: save your edits without changing the library");
		const bool unavailable = std::ranges::any_of(plan.m_presets, [&](const auto& preset) {
			return preset.m_selected && !supported_preset(m_status->m_inspection, preset);
		});
		const auto off = m_ui->disabled(!selected || unavailable, unavailable ? "Remove or uncheck unavailable presets" : "Check Export on at least one preset");
		button("stage", "Review & export", action::wardrobe_prepare, true);
	};
	m_ui->label("Review & export builds and checks the selected presets automatically. Save draft is optional.",
		{ .m_color = ui_color::text_secondary, .m_small = true, .m_wrap = true });
	stage("stage", selected_count(plan));
	if (can_discard_draft()) {
		const auto row = m_show_wardrobe ? m_ui->row("unsaved", { s_ui_track::flex() }) :
			m_ui->row("unsaved", { s_ui_track::flex(), s_ui_track::fixed(164.f) });
		name_cell("Unsaved wardrobe edits");
		if (button("discard draft", "Discard edits", action::none)) {
			m_pending_serial = m_mod_serial;
			m_pending_page_serial = m_page_serial;
			m_wanted = dialog::discard_draft;
		}
	}
	if (!plan.m_presets.empty()) {
		m_ui->section("Presets");
		m_ui->label("Select Edit to change a preset's name or appearance. * marks the default for a context.",
			{ .m_color = ui_color::text_secondary, .m_small = true, .m_wrap = true });
		const auto cards = m_ui->push_id("cards");
		std::string_view defaults[std::size(preset_groups)];
		for (size_t i = 0; i < std::size(preset_groups); ++i)
			defaults[i] = default_id(plan, preset_groups[i].m_id);
		for (size_t i = 0; i < plan.m_presets.size(); ++i)
			draw_preset(i, defaults);
	} else {
		name_cell("No presets in this draft yet.");
	}

	const auto selected = selected_count(plan);
	if (selected)
		draw_defaults();
	if (plan.m_presets.size() > 2)
		stage("stage below", selected);
}

void c_page::draw_preset(size_t index, std::span<const std::string_view> defaults) {
	auto& plan = m_form->m_wardrobe;
	auto& preset = plan.m_presets[index];
	const auto id = m_ui->push_id(preset.m_id);
	const bool transforms = !wardrobe_transformation(plan.m_character_id).empty();
	const bool supported = supported_preset(m_status->m_inspection, preset);
	const bool live = supported && m_previews && m_previews->available();
	const float side = 2.f * m_ui->metrics().m_row + m_ui->metrics().m_row_gap;
	m_ui->space(6.f);
	const bool stacked = m_show_wardrobe && m_group_room < side + button_room("Remove") + m_ui->metrics().m_control_gap;
	if (const auto row = stacked ? m_ui->row("card", { s_ui_track::flex() }) :
		m_ui->row("card", { s_ui_track::fixed(side), s_ui_track::flex() })) {
		const auto thumb = m_ui->item("thumbnail", supported ? ui_role::button : ui_role::none, { side, side });
		if (supported && m_ui->button_behavior(thumb).m_activated) {
			answer(action::preset_preview, static_cast<int>(index));
		}
		if (thumb.m_visible) {
			c_preview_pictures::s_shown shown;
			if (live) {
				const std::vector<int> saved(preset.m_options.begin(), preset.m_options.end());
				shown = m_previews->get(saved, side, interactive() && !m_covered);
			}
			m_widgets->thumbnail(thumb, shown.m_image, live && !shown.m_failed, shown.m_text);
			if (supported)
				m_ui->tooltip("Wear this preset");
			if (thumb.m_show_focus) {
				s_ui_paint focus;
				focus.m_part = ui_part::focus;
				focus.m_bounds = thumb.m_bounds;
				m_ui->paint(focus);
			}
		}
		const auto details = m_ui->row("details", { s_ui_track::flex() });
		if (const auto title = m_show_wardrobe ? m_ui->row("title", { s_ui_track::flex() }) :
			m_ui->row("title", { s_ui_track::flex(), s_ui_track::fixed(88.f) })) {
			m_widgets->label(preset_label(plan, index), { .m_semibold = true });
			const auto off = m_ui->disabled(!supported && !preset.m_selected, "This preset is unavailable for this character");
			if (m_ui->checkbox("include", "Export", preset.m_selected).m_changed)
				m_turn_after = 0.f;
			m_ui->tooltip("Publishing removes previously exported models left unchecked in this wardrobe.");
		}
		if (const auto actions = m_show_wardrobe ? m_ui->row("actions", { s_ui_track::flex() }) :
			m_ui->row("actions", { s_ui_track::flex(), s_ui_track::fixed(60.f), s_ui_track::flex() })) {
			{
				const auto off = m_ui->disabled(!live, "Preview unavailable");
				if (button("preview", "Preview", action::none)) {
					m_viewed_preset = preset.m_id;
					m_view = viewer::preset;
				}
			}
			{
				const auto off = m_ui->disabled(!supported, "This preset is unavailable for this character");
				if (button("edit", "Edit", action::none))
					answer(action::preset_edit, static_cast<int>(index));
				m_ui->tooltip("Edit this preset's name and appearance");
			}
			if (button("remove", "Remove", action::none)) {
				m_pending_preset = preset.m_id;
				m_pending_serial = m_mod_serial;
				m_wanted = dialog::remove_preset;
			}
		}
	}
	if (!supported) {
		message({ message_level::warning, "Unavailable for this character. Uncheck Export or remove this preset." });
		return;
	}

	const auto size = m_ui->override_metric(&s_ui_metrics::m_text, m_ui->metrics().m_text_small);
	const auto height = m_ui->override_metric(&s_ui_metrics::m_row, 30.f);
	const auto row = m_group_room < m_widgets->scaled(280.f) ? m_ui->row("contexts", { s_ui_track::flex() }) :
		m_group_room < 460.f ? m_ui->row("contexts", { s_ui_track::flex(), s_ui_track::flex() }) :
		m_ui->row("contexts", { s_ui_track::flex(88.f), s_ui_track::flex(90.f), s_ui_track::flex(110.f), s_ui_track::flex(142.f) });
	for (size_t i = 0; i < std::size(preset_groups); ++i) {
		const auto& group = preset_groups[i];
		if (!transforms && std::string_view(group.m_id) == "honor")
			continue;
		bool assigned = preset.has_context(group.m_id);
		const bool chosen = assigned && preset.m_selected && defaults[i] == preset.m_id;
		const auto off = m_ui->disabled(assigned && preset.m_contexts.size() == 1, "Assign another context before removing the last one");
		const auto label = std::string(group.m_title) + (chosen ? " *" : "");
		if (m_ui->checkbox(group.m_id, label, assigned).m_changed && set_preset_context(plan, index, group.m_id, assigned))
			m_turn_after = 0.f;
	}
}

void c_page::draw_defaults() {
	const auto transformation = wardrobe_transformation(m_form->m_wardrobe.m_character_id);
	if (!m_reviewing)
		m_ui->section("Defaults by context");
	for (const auto& group : preset_groups) {
		const bool honor = std::string_view(group.m_id) == "honor";
		if (honor && transformation.empty())
			continue;
		const auto scope = m_ui->push_id(group.m_id);
		if (m_reviewing) {
			m_ui->section(group.m_title);
			if (honor)
				name_cell(transformation);
			draw_default(group.m_id);
		} else if (const auto row = m_show_wardrobe ? m_ui->row("default", { s_ui_track::flex() }) :
			m_ui->row("default", { s_ui_track::fixed(134.f), s_ui_track::flex() })) {
			name_cell(group.m_title);
			draw_default(group.m_id);
		}
	}
}

void c_page::draw_default(const std::string& context) {
	auto& plan = m_form->m_wardrobe;
	const auto current = default_id(plan, context);
	std::vector<std::string> names, ids;
	if (context == "honor") {
		names.emplace_back("Original outfit");
		ids.emplace_back("@original");
	}
	for (size_t i = 0; i < plan.m_presets.size(); ++i) {
		const auto& preset = plan.m_presets[i];
		if (preset.m_selected && preset.has_context(context)) {
			names.push_back(preset_label(plan, i));
			ids.push_back(preset.m_id);
		}
	}
	const size_t first = context == "honor" ? 1 : 0;
	if (ids.size() == first) {
		name_cell(m_reviewing ? "Not included" : "No preset selected");
		return;
	}
	const auto it = std::find(ids.begin(), ids.end(), current);
	int chosen = it == ids.end() ? 0 : static_cast<int>(it - ids.begin());
	if (m_reviewing) {
		m_widgets->label("Default: " + names[static_cast<size_t>(chosen)], { .m_semibold = true, .m_wrap = true });
		for (size_t i = 0; i < names.size(); ++i)
			if (i != static_cast<size_t>(chosen))
				m_widgets->label(names[i], { .m_wrap = true });
		return;
	}
	const auto pinned = plan.m_defaults.find(context);
	const bool temporary = pinned != plan.m_defaults.end() && pinned->second != current;
	if (context != "honor") {
		names.insert(names.begin(), "First selected: " + names.front());
		ids.insert(ids.begin(), std::string());
		chosen = pinned != plan.m_defaults.end() ? chosen + 1 : 0;
	}
	// Keep the fallback distinct so choosing it permanently can replace an unchecked pin.
	if (temporary) {
		names.insert(names.begin(), "Fallback: " + names[static_cast<size_t>(chosen)]);
		ids.insert(ids.begin(), pinned->second);
		chosen = 0;
	}
	if (m_widgets->choice("choose", chosen, names) && static_cast<size_t>(chosen) < ids.size()) {
		if (ids[static_cast<size_t>(chosen)].empty())
			plan.m_defaults.erase(context);
		else
			plan.m_defaults[context] = ids[static_cast<size_t>(chosen)];
		m_turn_after = 0.f;
	}
}

void c_page::draw_wardrobe_notes() {
	const auto bytes = m_status->m_wardrobe_bytes;
	if (bytes || m_status->m_wardrobe_review) {
		const bool over = bytes > library_max_bytes;
		const std::string label = m_status->m_convert_state == convert_state::done ? "Published library: " : "Projected library: ";
		message({ over ? message_level::error : message_level::note, label + std::to_string(bytes) + " bytes / 1 GiB (" +
			std::to_string(library_max_bytes) + " bytes)." + (over ? " Over the limit. Select fewer presets." : "") });
	}
	const std::span<const std::string> notes = m_status->m_wardrobe_notes;
	const auto removals = (std::min)(notes.size(), m_status->m_wardrobe_removal_count);
	for (const auto& note : notes.first(removals))
		m_widgets->label(note, { .m_color = ui_color::status_warning, .m_wrap = true });
	draw_notes(notes.subspan(removals));
}

void c_page::draw_wardrobe_review() {
	const auto& plan = m_form->m_wardrobe;
	const auto selected = selected_count(plan);
	{
		const auto size = m_ui->override_metric(&s_ui_metrics::m_text, m_ui->metrics().m_text_title);
		m_ui->label("Step 2 of 2: Review and publish", { .m_semibold = true });
	}
	m_widgets->label(plan.m_name + " / " + std::to_string(selected) + (selected == 1 ? " unique preset" : " unique presets"), { .m_semibold = true, .m_wrap = true });
	if (!m_status->m_convert_message.m_text.empty())
		message(m_status->m_convert_message);
	draw_defaults();
	draw_wardrobe_notes();
	const bool removals = m_status->m_wardrobe_removal_count > 0;
	message({ message_level::note, removals ? "Confirm the removals to publish this wardrobe. No separate Convert step is needed." :
		"Publish wardrobe confirms these choices and updates the library. No separate Convert step is needed." });
	const auto row = m_ui->row("decision", { s_ui_track::flex(), s_ui_track::fixed(156.f), s_ui_track::fixed(188.f) });
	m_ui->space(0.f);
	button("back", "Back to editing", action::wardrobe_discard);
	m_ui->tooltip("Keep your draft and leave the library unchanged");
	const auto off = m_ui->disabled(!selected || !m_status->m_wardrobe_bytes || m_status->m_wardrobe_bytes > library_max_bytes, "Go back and change the selection first");
	if (button("publish", "Publish wardrobe", action::none, true)) {
		if (removals)
			m_wanted = dialog::publish;
		else
			answer(action::wardrobe_publish);
	}
}

void c_page::draw_notes(std::span<const std::string> wardrobe) {
	const auto& notes = m_status->m_notes;
	const bool done = m_status->m_convert_state == convert_state::done;
	const size_t count = wardrobe.size() + (done ? notes.size() : 0);
	if (!count)
		return;
	const auto result = m_ui->push_id(m_warning_serial);
	const auto group = m_ui->group("warnings", "Warnings (" + std::to_string(count) + ")", { .m_open = false });
	if (!group)
		return;
	for (const auto& note : wardrobe)
		m_widgets->label(note, { .m_color = ui_color::status_warning, .m_wrap = true });
	if (done)
		for (const auto& note : notes)
			m_widgets->label(note, { .m_color = ui_color::text_secondary, .m_small = true, .m_wrap = true });
}

void c_page::show_card(const s_model& model) {
	select_model(model);
	m_view = viewer::saved;
}

void c_page::select_model(const s_model& model) {
	m_last_model = m_folder = model.m_folder;
	m_restore.m_pending = false;
	m_revision = revision(model);
	m_card_name = model.m_manifest.m_name;
	m_card_hash.clear();
	m_embedded = false;
	for (const auto& file : model.m_manifest.m_files) {
		if (file.m_name == card_name)
			m_card_hash = file.m_sha256;
		else if (file.m_name == saved_preview_name)
			m_embedded = true;
	}
	m_saved_turn = {};
	m_saved_turn.face(model.m_manifest.m_game_id == game_id::silver_palace ? turned_front : 0.f);
	m_card_only = false;
	++m_saved_serial;
}

void c_page::draw_viewer() {
	const bool saved = m_view == viewer::saved;
	const auto& plan = m_form->m_wardrobe;
	const auto preset = m_view == viewer::preset ? std::ranges::find(plan.m_presets, m_viewed_preset, &s_preset_choice::m_id) : plan.m_presets.end();
	bool back = false;
	if (const auto row = m_ui->row("title", { s_ui_track::fixed(34.f), s_ui_track::fixed(44.f), s_ui_track::flex() })) {
		back = back_button("back", "Back");
		name_cell("Esc");
		const auto size = m_ui->override_metric(&s_ui_metrics::m_text, m_ui->metrics().m_text_title);
		if (preset != plan.m_presets.end())
			m_widgets->label(preset_label(plan, static_cast<size_t>(preset - plan.m_presets.begin())), { .m_semibold = true });
		else if (!saved && !m_status->m_editing_preset.empty())
			m_widgets->label(m_form->m_preset_name, { .m_semibold = true });
		else if (!saved && m_status->m_editing_group)
			m_widgets->label(plan.m_name, { .m_semibold = true });
		else
			m_widgets->label(saved ? m_card_name : m_form->m_name, { .m_semibold = true });
	}
	if (m_view == viewer::preset) {
		if (!m_status->m_wardrobe_available || preset == plan.m_presets.end() || !supported_preset(m_status->m_inspection, *preset)) {
			message({ message_level::warning, "This preset is no longer available. Go back and choose another preset." });
		} else {
			const std::vector<int> options(preset->m_options.begin(), preset->m_options.end());
			draw_preview(m_turn, m_previews, options);
		}
	} else if (!saved) {
		draw_preview(m_turn, m_previews, m_form->m_options);
	} else {
		const auto& rows = m_status->m_models;
		const auto row = std::find_if(rows.begin(), rows.end(), [&](const auto& each) { return each.m_model.m_folder == m_folder; });
		if (row == rows.end() || revision(row->m_model) != m_revision || m_folder.empty() ||
			row->m_model.m_manifest.m_game_id != (m_game ? m_game->m_id : game_id::genshin)) {
			message({ message_level::warning, "This model changed or was removed. Go back to the list and choose a model." });
		} else {
			draw_saved(row->m_model);
		}
	}
	if (interactive() && !m_covered && (back || m_ui->renderer().input().state().key_pressed[VK_ESCAPE]))
		m_view = viewer::none;
}

void c_page::draw_saved(const s_model& model) {
	const auto& manifest = model.m_manifest;
	std::vector<int> options;
	std::string_view note;
	if (m_saved && !m_card_only) {
		if (m_embedded) {
			m_saved->begin_frame(m_folder, {}, m_saved_serial, {});
			m_saved_frame = true;
		} else if (!silver_palace() && m_game && m_previews && m_previews->available() && m_status->m_mod_state == mod_state::ready) {
			if (auto matched = linked_options(manifest, m_status->m_inspection)) {
				options = std::move(*matched);
				m_saved->begin_frame(m_status->m_mod_folder, m_game->m_folder, m_mod_serial, m_status->m_mod_keep, m_previews);
				m_saved_frame = true;
				note = "Using the loaded mod (unverified).";
			}
		}
	}
	const bool live = m_saved_frame && m_saved->available();
	if (!live && enlarged())
		note = "Still image";
	const auto id = m_ui->push_id(m_saved_serial);
	draw_preview(m_saved_turn, live ? m_saved : nullptr, options, note);
}

void c_page::draw_preview(s_preview_turn& turn, c_preview_pictures* source, const std::vector<int>& options, std::string_view note) {
	auto& ui = *m_ui;
	const auto target = ui.renderer().target_size();
	const auto& metrics = ui.metrics();
	const bool full = enlarged();
	const bool live = source && source->available();
	const auto off = ui.disabled(m_open != dialog::none || m_wanted != dialog::none || m_status->locked() || m_status->m_ask_replace);
	const bool narrow = m_stage && m_stage_width < (std::max)(410.f, m_widgets->scaled(432.f));
	const auto size = ui.override_metric(&s_ui_metrics::m_text, narrow ? metrics.m_text_small : metrics.m_text);
	const auto gap = ui.override_metric(&s_ui_metrics::m_control_gap, narrow ? 3.f : 6.f);
	const auto pad = ui.override_metric(&s_ui_metrics::m_control_padding, narrow ? 3.f : 6.f);
	const float spin = live ? (std::max)(narrow ? 101.f : 124.f, std::ceil(ui.measure("Auto-rotate").m_x + metrics.m_check + metrics.m_control_gap)) : 0.f;
	const float step = narrow ? 26.f : 30.f;
	const float zoom = (std::max)(42.f, std::ceil(ui.measure("400%").m_x) + 2.f);
	const float reset = (std::max)(narrow ? 77.f : 100.f, button_room("Reset view"));
	const bool pose = live && turn.m_can_pose;
	const float pose_label = std::ceil(ui.measure("Pose").m_x);
	const float pose_room = pose ? pose_label + metrics.m_control_gap + std::ceil(ui.measure("Relaxed arms").m_x) + metrics.m_control_padding + 32.f : 0.f;
	const float width = m_stage ? m_stage_width : target.m_x - 66.f;
	const float wanted = spin + 2.f * step + zoom + reset + pose_room + (pose ? 7.f : 6.f) * metrics.m_control_gap;
	const bool wrap = live && wanted > width;
	const float rows = (full ? 2.f : 1.f) + (wrap ? 1.f : 0.f) + (note.empty() ? 0.f : 1.f);
	const float room = (m_stage ? m_stage_height : target.m_y - 32.f) - rows * control_pitch();
	const float normal = std::clamp(target.m_y - 196.f, 260.f, (std::max)(m_group_room, 260.f));
	{
		const auto view = ui.row("view", { s_ui_track::flex() });
		draw_canvas(turn, source, options, full || m_stage ? (std::max)(room, 140.f) : normal);
	}
	if (!note.empty())
		ui.label(note, { .m_color = ui_color::text_secondary, .m_align = ui_align::center, .m_small = true });
	const auto flex = s_ui_track::flex(), change = s_ui_track::fixed(step);
	const auto value = s_ui_track::fixed(zoom), home = s_ui_track::fixed(reset);
	const auto auto_turn = s_ui_track::fixed(spin + (wrap && pose ? 6.f : 0.f)), pose_cell = s_ui_track::fixed(pose_room);
	const auto rotate = [&] {
		if (ui.leading_checkbox("auto", "Auto-rotate", turn.m_playing).m_changed) {
			turn.m_elapsed = 0.;
			turn.pause();
			m_turn_after = 0.f;
		}
		if (pose && turn.m_can_pose) {
			const auto row = ui.row("pose", { s_ui_track::fixed(pose_label), flex });
			name_cell("Pose");
			if (ui.combo("pose choice", {}, turn.m_pose, { "Original", "Relaxed arms", "Arms out" }).m_changed)
				m_turn_after = 0.f;
			ui.tooltip("Preview only. The saved model does not change.");
		} else if (pose) {
			ui.space(0.f);
		}
	};
	if (wrap) {
		const auto row = pose ? ui.row("rotate", { flex, auto_turn, pose_cell, flex }) : ui.row("rotate", { flex, auto_turn, flex });
		ui.space(0.f);
		rotate();
	}
	const bool together = live && !wrap;
	const auto row = !together ? ui.row("tools", { flex, change, value, change, home, flex }) :
		pose ? ui.row("tools", { flex, auto_turn, pose_cell, change, value, change, home, flex }) :
		ui.row("tools", { flex, auto_turn, change, value, change, home, flex });
	ui.space(0.f);
	if (together)
		rotate();
	{
		const auto disabled = ui.disabled(turn.m_zoom <= 50);
		if (button("out", "-", action::none)) {
			turn.zoom(-25);
			m_turn_after = 0.f;
		}
		ui.tooltip("Zoom out");
	}
	ui.label(std::to_string(turn.m_zoom) + "%", { .m_align = ui_align::center });
	{
		const auto disabled = ui.disabled(turn.m_zoom >= 400);
		if (button("in", "+", action::none)) {
			turn.zoom(25);
			m_turn_after = 0.f;
		}
		ui.tooltip("Zoom in");
	}
	if (button("reset", "Reset view", action::none)) {
		turn.reset();
		m_turn_after = 0.f;
	}
	ui.tooltip("Reset zoom, pan and rotation");
}

void c_page::draw_canvas(s_preview_turn& turn, c_preview_pictures* source, const std::vector<int>& options, float height) {
	auto& ui = *m_ui;
	auto& renderer = ui.renderer();
	const auto& metrics = ui.metrics();
	const bool live = source && source->available(), saved = &turn == &m_saved_turn;
	const bool active = interactive() && !m_covered;
	const bool report = live && !saved && source->failure();
	const auto item = ui.item("canvas", report ? ui_role::none : ui_role::viewport, { 0.f, report ? metrics.m_row : height });
	if (!item.m_visible && !report)
		return;
	const float side = (std::min)(static_cast<float>(item.m_bounds.width()), height);
	if (!(side > 0.f))
		return;
	const bool card = saved && !live;
	if (active && (live || card) && !report) {
		size_t cursor = 0;
		s_input_event event;
		while (ui.next_viewport_event(item, cursor, event)) {
			if (event.m_type == input_event_type::cancel) {
				turn.pause();
				continue;
			}
			const s_pointf at{ static_cast<float>(event.m_position.x), static_cast<float>(event.m_position.y) };
			if (event.m_type == input_event_type::mouse_down && event.m_button < 2) {
				turn.m_pointer = event.m_button;
				turn.m_position = at;
			} else if (turn.m_pointer >= 0 && (event.m_type == input_event_type::mouse_move || event.m_type == input_event_type::mouse_up)) {
				const float scale = renderer.dpi_scale();
				turn.drag((at.m_x - turn.m_position.m_x) / scale, (at.m_y - turn.m_position.m_y) / scale, side, card || turn.m_pointer == 1);
				turn.m_position = at;
				if (event.m_type == input_event_type::mouse_up && event.m_button == turn.m_pointer) {
					turn.m_pointer = -1;
					turn.m_elapsed = -2.5;
				}
			}
			if (event.m_type == input_event_type::wheel)
				turn.wheel(event.m_wheel.y);
			if (event.m_type != input_event_type::key_down)
				continue;
			const float x = event.m_key == VK_RIGHT ? 1.f : event.m_key == VK_LEFT ? -1.f : 0.f;
			const float y = event.m_key == VK_DOWN ? 1.f : event.m_key == VK_UP ? -1.f : 0.f;
			if (!x && !y)
				continue;
			if (card || (event.m_modifiers & modifier_shift))
				turn.move(x * .05f, y * .05f);
			else {
				turn.m_yaw = std::remainder(turn.m_yaw + 10.f * x, 360.f);
				turn.m_pitch = std::clamp(turn.m_pitch - 5.f * y, -35.f, 35.f);
			}
			turn.m_elapsed = -2.5;
		}
	}
	if (!item.m_active)
		turn.m_pointer = -1;
	const bool dragging = active && turn.m_pointer >= 0;
	if ((live || card) && interactive()) {
		if ((turn.m_waiting_after_failure || !turn.m_started || m_compare) && !dragging)
			turn.pause();
		m_turn_after = turn.advance(std::chrono::steady_clock::now(), dragging, 0.f, 0.f, m_covered, side, card);
		if (m_compare && !dragging)
			m_turn_after = -1.f;
	}
	const float zoom = static_cast<float>(turn.m_zoom) / 100.f;
	c_preview_pictures::s_shown shown;
	if (live) {
		// after a drop the explorer still has the focus, one picture can be drawn anyway
		const bool first = !turn.m_started && !m_covered && !m_status->locked();
		const float pixels = (std::max)(1.f, std::round((side - 8.f) * renderer.dpi_scale()));
		shown = source->get_view(options, pixels, turn.m_yaw, turn.m_pitch, zoom, turn.m_offset.m_x, turn.m_offset.m_y, active || first, turn.m_pose);
		turn.m_accelerated = m_hardware && shown.m_gpu && shown.m_image;
		if (turn.m_can_pose != shown.m_can_pose) {
			turn.m_can_pose = shown.m_can_pose;
			m_turn_after = 0.f;
		}
		turn.m_started = turn.m_started || shown.m_image;
		if (shown.m_image || shown.m_failed)
			turn.m_waiting_after_failure = shown.m_failed && shown.m_retry_after < 0.f;
		if (active && shown.m_retry_after >= 0.f) {
			if (!dragging)
				turn.pause();
			m_turn_after = shown.m_retry_after;
		} else if (active && (shown.m_failed || turn.m_waiting_after_failure) && !dragging) {
			m_turn_after.reset();
			// An older angle can fail while a newer one is still being drawn.
			if (saved && source->failure()) {
				m_card_only = true;
				turn.m_waiting_after_failure = false;
				m_turn_after = 0.f;
			}
		}
	} else if (card) {
		shown.m_image = m_widgets->card_image(m_folder / "card.png", m_card_hash);
		shown.m_text = "No picture available.";
	} else {
		shown.m_text = "No preview available.";
	}
	if (shown.m_failed && shown.m_text.find_first_of("/\\") != std::string::npos)
		shown.m_text = without_paths(shown.m_text);
	const auto* problems = live && !saved ? source->failure() : nullptr;
	if (report) {
		const float remaining = height - metrics.m_row - metrics.m_row_gap;
		if (!problems) {
			ui.space(remaining);
			m_turn_after = 0.f;
			return;
		}
		ui.draw_text(item.m_bounds, "Preview unavailable", { .m_color = ui_color::status_error, .m_semibold = true });
		const auto row = ui.row("preview failure", { s_ui_track::flex(), s_ui_track::content(112.f) });
		if (const auto area = ui.scroll_area("reason", remaining))
			m_widgets->label(shown.m_text, { .m_wrap = true });
		if (button("copy preview", "Copy details", action::none)) {
			m_copy_details = shown.m_text + "\n" + details_text(*problems, {});
			answer(action::copy_details);
		}
		return;
	}
	if (problems)
		m_turn_after = 0.f; // the next layout can put the controls in the canvas
	// a note gets a row of its own, it would hide the feet
	const auto& notice = shown.m_fallback.empty() ? shown.m_text : shown.m_fallback;
	const bool noted = !shown.m_fallback.empty() || (silver_palace() && live && shown.m_image && !shown.m_text.empty());
	auto plate = item.m_bounds;
	if (noted)
		plate.m_bottom -= metrics.m_control;
	m_widgets->picture_plate(plate, shown.m_image, live && !shown.m_failed, shown.m_text,
		shown.m_gpu ? 1.f : zoom, shown.m_gpu ? s_pointf{} : turn.m_offset, zoom == 1.f && turn.m_offset.m_x == 0.f && turn.m_offset.m_y == 0.f);
	if (item.m_show_focus) {
		const float x = plate.m_left + 12.f, y = plate.m_bottom - 12.f;
		const auto color = ui.color(ui_color::focus_ring);
		renderer.draw_line_desc({ { x - 5.f, y }, { x + 5.f, y }, color, 2.f });
		renderer.draw_line_desc({ { x, y - 5.f }, { x, y + 5.f }, color, 2.f });
		ui.tooltip(card ? "Use the arrow keys to pan" : "Arrows rotate. Shift and arrows move the view.");
	}
	if (!enlarged()) {
		const auto corner = s_rectf::from_extent({ static_cast<float>(item.m_bounds.width()) - 34.f, 2.f }, { 30.f, 30.f });
		if (icon_button(ui.item_at("Enlarge", ui_role::button, corner), false)) {
			if (saved && m_embedded)
				m_card_only = false;
			m_view = saved ? viewer::saved : viewer::mod;
		}
		if ((live && !turn.m_turned) || card) {
			const auto line = s_rectf::from_edges(plate.m_left + 6.f, plate.m_top, plate.m_left + 124.f, plate.m_top + 24.f);
			ui.draw_text(line, card ? "Still image" : "Drag to rotate", { .m_color = ui_color::text_secondary, .m_small = true });
		}
	}
	if (noted) {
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
			m_widgets->draw_text(line, notice, text, item.m_hovered && line.contains(renderer.logical_mouse_position()));
		}
	}
}
