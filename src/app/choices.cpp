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

struct s_preset_group {
	const char* m_id;
	const char* m_title;
};

static constexpr s_preset_group preset_groups[] = {
	{ "everyday", "Normal" },
	{ "combat", "Combat" },
	{ "swimming", "Swimming" },
	{ "honor", "Transformation" }
};

static bool wardrobe_source(const s_status& status) {
	const auto& rows = status.m_inspection.m_variants;
	return status.m_wardrobe_available || (!rows.empty() && rows.front().m_name == "Wardrobe" && rows.front().m_options.size() == 10);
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

void c_page::draw_choices() {
	const auto& found = m_status->m_inspection;
	const auto& metrics = m_ui->metrics();
	const float card = 104.f;
	const int per_line = std::clamp(static_cast<int>((m_group_room - name_width - metrics.m_control_gap) / (card + metrics.m_control_gap)), 1, most_cards);
	auto& options = m_form->m_options;
	const size_t count = (std::min)(found.m_variants.size(), options.size());
	const bool previews = m_previews && m_previews->available();

	if (layered()) {
		const auto scope = m_ui->push_id("layers");
		const auto source = m_ui->push_id(m_mod_serial);
		const bool preset = !m_status->m_editing_preset.empty();
		const bool named = preset || !m_status->m_editing_group;
		const bool appearance = appearance_parent(*m_status);
		const bool beside = appearance && (!named || m_group_room >= 760.f);
		auto& name = preset ? m_form->m_preset_name : m_form->m_name;
		bool hidden = false;
		const auto picker = [&] {
			name_cell("Appearance");
			const bool changed = wardrobe_source(*m_status) ? choose_appearance(*m_widgets, found, options.front()) :
				m_widgets->choice("wardrobe", options.front(), found.m_variants.front().m_options);
			if (changed)
				m_layer_first = 0;
		};
		{
			const auto identity = s_ui_track::flex(), label = s_ui_track::fixed(52.f), field = s_ui_track::flex(1.2f);
			const auto title = s_ui_track::fixed(94.f), choice = s_ui_track::flex(1.3f);
			const auto row = named && beside ? m_ui->row("identity", { identity, label, field, title, choice }) :
				beside ? m_ui->row("identity", { identity, title, choice }) : m_ui->row("identity", { identity, label, field });
			m_widgets->label(found.m_outfit.empty() ? found.m_character : found.m_character + " / " + found.m_outfit, { .m_semibold = true });
			if (named) {
				name_cell("Name");
				hidden = edit_name(*m_widgets, name, preset);
			}
			if (beside)
				picker();
		}
		if (hidden)
			message({ message_level::note, "Shown as: " + name });
		if (appearance && !beside) {
			const auto row = m_ui->row("appearance", { s_ui_track::fixed(name_width), s_ui_track::flex() });
			picker();
		}
		if (!source_available()) {
			message({ message_level::warning, "This saved appearance is unavailable for this character. Choose another appearance." });
			return;
		}
		draw_preview(m_turn, m_previews, options);
		draw_layers();
		return;
	}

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
	const bool preset = !m_status->m_editing_preset.empty();
	if (preset || !m_status->m_editing_group) {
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
		const bool wardrobe = i == 0 && wardrobe_source(*m_status);
		if (wardrobe || (variant.m_name == "Wardrobe" && has_children(i))) {
			const auto source = m_ui->push_id(m_mod_serial);
			if (const auto row = m_ui->row(i, { s_ui_track::fixed(name_width), s_ui_track::flex() })) {
				name_cell(wardrobe ? "Appearance" : variant.m_name);
				const bool changed = wardrobe ? choose_appearance(*m_widgets, found, options[i]) : m_widgets->choice("wardrobe", options[i], variant.m_options);
				if (changed && !m_split)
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

static constexpr float layer_gap = 12.f, layer_card = 148.f;

static c_ui_scope layer_strip(c_ui_context& ui, size_t cards, float side) {
	const auto each = s_ui_track::fixed(side);
	switch (cards) {
	case 1: return ui.row("strip", { each });
	case 2: return ui.row("strip", { each, each });
	case 3: return ui.row("strip", { each, each, each });
	case 4: return ui.row("strip", { each, each, each, each });
	case 5: return ui.row("strip", { each, each, each, each, each });
	case 6: return ui.row("strip", { each, each, each, each, each, each });
	case 7: return ui.row("strip", { each, each, each, each, each, each, each });
	default: return ui.row("strip", { each, each, each, each, each, each, each, each });
	}
}

void c_page::draw_layers() {
	auto& ui = *m_ui;
	const auto& found = m_status->m_inspection;
	auto& options = m_form->m_options;
	const auto layers = visible_layers(found, options, appearance_parent(*m_status));
	if (layers.empty()) {
		name_cell("No adjustable layers for this appearance.");
		m_layer_index = m_layer_first = 0;
		return;
	}

	int tab = 0;
	std::vector<std::string> names;
	names.reserve(layers.size());
	float width = 0.f;
	uint64_t key = 0;
	for (const auto i : layers) {
		if (i == m_layer_index)
			tab = static_cast<int>(names.size());
		key = c_ui_key(i).hash(key); // a different set must not inherit pending input
		const auto& name = names.emplace_back(found.m_variants[i].m_name);
		if (is_plain(name))
			width += std::ceil(ui.measure(name, { .m_semibold = true }).m_x + 2.f * (6.f + ui.metrics().m_control_padding));
		else
			width = m_group_room + 1.f;
	}
	if (width <= m_group_room) {
		const auto height = ui.override_metric(&s_ui_metrics::m_tab_bar, ui.metrics().m_row);
		ui.tabs(key, tab, names);
	} else if (const auto row = ui.row("picker", { s_ui_track::fixed(name_width), s_ui_track::flex() })) {
		name_cell("Layer");
		m_widgets->choice(key, tab, names);
	}
	if (static_cast<size_t>(tab) >= layers.size())
		return;
	const auto index = layers[static_cast<size_t>(tab)];
	if (index != m_layer_index) {
		m_layer_index = index;
		m_layer_first = 0;
	}

	const auto id = ui.push_id(index);
	const auto& layer = found.m_variants[index];
	const auto total = layer.m_options.size();
	const auto selected = static_cast<size_t>(options[index]);
	const float strip_room = m_group_room - 2.f * layer_gap; // the two flexible tracks around the strip
	const auto capacity = static_cast<size_t>(std::clamp(std::floor((strip_room + layer_gap) / (120.f + layer_gap)), 1.f, 8.f));
	const auto first = layer_page(total, capacity, options[index], m_layer_first);
	const bool paged = total > capacity;
	{
		const auto row = paged ? ui.row("pages", { s_ui_track::flex(), s_ui_track::fixed(92.f), s_ui_track::fixed(84.f), s_ui_track::fixed(72.f) }) :
			ui.row("current", { s_ui_track::flex() });
		m_widgets->label(layer.m_name + ": " + (selected < total ? layer.m_options[selected] : "Not selected"), { .m_semibold = true });
		if (paged) {
			auto requested = first; // change the counter and cards together on redraw
			{
				const auto off = ui.disabled(!first);
				if (button("previous", "Previous", action::none) && first >= capacity)
					requested = first - capacity;
			}
			ui.label(std::to_string(first / capacity + 1) + " / " + std::to_string((total - 1) / capacity + 1), { .m_align = ui_align::center });
			const bool last = first + capacity >= total;
			const auto off = ui.disabled(last);
			if (button("next", "Next", action::none) && !last)
				requested = first + capacity;
			if (requested != first) {
				m_layer_first = requested + 1;
				m_turn_after = 0.f;
			}
		} else {
			m_layer_first = 0;
		}
	}

	const auto gap = ui.override_metric(&s_ui_metrics::m_control_gap, layer_gap);
	const auto slots = static_cast<float>((std::min)(total, capacity));
	const auto side = std::clamp(std::floor((strip_room - (slots - 1.f) * layer_gap) / slots), 1.f, layer_card);
	const auto count = (std::min)(capacity, total - first);
	const float strip = (side + layer_gap) * static_cast<float>(count) - layer_gap;
	const auto center = ui.row("center", { s_ui_track::flex(), s_ui_track::fixed(strip), s_ui_track::flex() });
	ui.space(0.f);
	const auto row = layer_strip(ui, count, side);
	const bool active = interactive() && !m_covered;
	const bool live = m_previews && m_previews->available();
	auto with = options;
	for (size_t i = first; i < first + count; ++i) {
		with[index] = static_cast<int>(i);
		const auto shown = live ? m_previews->get(with, side - 8.f, active) : c_preview_pictures::s_shown{};
		c_widgets::s_option_card face;
		face.m_name = layer.m_options[i];
		face.m_image = shown.m_image;
		face.m_chosen = selected == i;
		face.m_failed = shown.m_failed;
		face.m_why = shown.m_text;
		if (m_widgets->option_card(i, face, side) && !face.m_chosen) {
			options[index] = static_cast<int>(i);
			m_layer_first = 0;
			m_turn_after = 0.f;
		}
	}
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
	if (const auto row = m_ui->row("heading", { s_ui_track::flex(), s_ui_track::content() })) {
		const char* title = "Step 1 of 2: Select wardrobe presets";
		if (group)
			m_ui->label(title, { .m_semibold = true });
		else
			m_ui->checkbox("show", m_wardrobe_open ? title : "Export wardrobe presets", m_wardrobe_open);
		name_cell(std::to_string(plan.m_presets.size()) + " in draft");
	}
	if (!group && !m_wardrobe_open)
		return;

	message({ message_level::note, "Name the current appearance and choose Add preset. Check Export on the presets you want and choose when each applies." });
	s_ui_text_field_desc field;
	field.m_live = true;
	field.m_max_bytes = 200;
	bool hidden = false;
	if (const auto row = m_ui->row("wardrobe", { s_ui_track::fixed(name_width), s_ui_track::flex() })) {
		name_cell("Wardrobe");
		field.m_hint = "Wardrobe name";
		hidden = m_widgets->name_field("wardrobe name", plan.m_name, field);
	}
	if (hidden)
		message({ message_level::note, "Shown as: " + plan.m_name });
	if (const auto row = m_ui->row("preset", { s_ui_track::fixed(name_width), s_ui_track::flex(), s_ui_track::fixed(112.f) })) {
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
		const auto row = m_ui->row(key, { s_ui_track::flex(), s_ui_track::fixed(122.f), s_ui_track::fixed(164.f) });
		m_ui->label(std::to_string(selected) + " selected for export", { .m_semibold = true });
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
		const auto row = m_ui->row("unsaved", { s_ui_track::flex(), s_ui_track::fixed(164.f) });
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
	if (const auto row = m_ui->row("card", { s_ui_track::fixed(side), s_ui_track::flex() })) {
		const auto thumb = m_ui->item("thumbnail", ui_role::none, { side, side });
		if (thumb.m_visible) {
			c_preview_pictures::s_shown shown;
			if (live) {
				const std::vector<int> saved(preset.m_options.begin(), preset.m_options.end());
				shown = m_previews->get(saved, side, interactive() && !m_covered);
			}
			m_widgets->thumbnail(thumb, shown.m_image, live && !shown.m_failed, shown.m_text);
		}
		const auto details = m_ui->row("details", { s_ui_track::flex() });
		if (const auto title = m_ui->row("title", { s_ui_track::flex(), s_ui_track::fixed(88.f) })) {
			m_widgets->label(preset_label(plan, index), { .m_semibold = true });
			const auto off = m_ui->disabled(!supported && !preset.m_selected, "This preset is unavailable for this character");
			if (m_ui->checkbox("include", "Export", preset.m_selected).m_changed)
				m_turn_after = 0.f;
			m_ui->tooltip("Publishing removes previously exported models left unchecked in this wardrobe.");
		}
		if (const auto actions = m_ui->row("actions", { s_ui_track::flex(), s_ui_track::fixed(60.f), s_ui_track::flex() })) {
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
	const auto row = m_group_room < 460.f ? m_ui->row("contexts", { s_ui_track::flex(), s_ui_track::flex() }) :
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
		} else if (const auto row = m_ui->row("default", { s_ui_track::fixed(134.f), s_ui_track::flex() })) {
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
	const auto& plan = m_form->m_wardrobe;
	const auto preset = m_view == viewer::preset ? std::ranges::find(plan.m_presets, m_viewed_preset, &s_preset_choice::m_id) : plan.m_presets.end();
	bool back = false;
	if (const auto row = m_ui->row("title", { s_ui_track::fixed(100.f), s_ui_track::fixed(44.f), s_ui_track::flex() })) {
		back = button("back", "Back", action::none, true);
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
	const bool layers = layered();
	const auto transformation = layers && wardrobe_source(*m_status) ? wardrobe_transformation(m_status->m_inspection.m_character_id) : std::string_view{};
	const bool inline_hint = layers ? m_group_room >= (transformation.empty() ? 728.f : 976.f) : full && target.m_x >= 680.f;
	const auto hint = [&] {
		s_ui_label_desc text;
		text.m_color = ui_color::text_secondary;
		text.m_align = inline_hint ? ui_align::end : ui_align::start;
		text.m_small = layers;
		std::string line = turn.m_pan || !live ? "Drag to pan" : "Drag to rotate and tilt";
		if (!transformation.empty())
			line += "    /    Transformation: " + std::string(transformation);
		ui.label(line, text);
	};
	const auto enlarge = [&] {
		if (button("enlarge", "Enlarge", action::none, true))
			m_view = viewer::mod;
	};
	const auto rotate = s_ui_track::fixed(122.f), pan = s_ui_track::fixed(62.f), step = s_ui_track::fixed(42.f);
	const auto zoom_level = s_ui_track::fixed(54.f), reset = s_ui_track::fixed(78.f), rest = s_ui_track::flex();
	if (const auto row = layers ? ui.row("tools", { rotate, pan, step, zoom_level, step, reset, rest, s_ui_track::fixed(100.f) }) :
		ui.row("tools", { rotate, pan, step, zoom_level, step, reset, rest })) {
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
		else if (layers)
			ui.space(0.f);
		if (layers)
			enlarge();
	}
	if (!full && !layers) {
		const auto row = ui.row("more", { s_ui_track::flex(), s_ui_track::fixed(112.f) });
		hint();
		enlarge();
	} else if (!inline_hint) {
		hint();
	}
	if (!note.empty())
		ui.label(note, { .m_color = ui_color::status_warning, .m_small = true });

	const float rows = (inline_hint ? 2.f : 3.f) + (note.empty() ? 0.f : 1.f);
	const float room = target.m_y - 32.f - rows * (metrics.m_row + metrics.m_row_gap);
	float overhead = m_split ? 246.f : 196.f;
	if (layers) {
		// Window and group insets, title, identity, tools, tabs, current choice and one card strip.
		const float lines = 5.f + (inline_hint ? 0.f : 1.f) + (m_group_room < 760.f && appearance_parent(*m_status) ? 1.f : 0.f);
		overhead = 56.f + metrics.m_group_header + lines * (metrics.m_row + metrics.m_row_gap) + m_widgets->option_card_height(layer_card);
	}
	const float normal = std::clamp(target.m_y - overhead, 260.f, (std::max)(m_group_room, 260.f));
	// Keep the requested resolution when the failure takes the picture's place.
	const float height = full ? (std::max)(room, 140.f) : normal;
	const bool report = live && !saved && source->failure();
	const auto item = ui.item("canvas", ui_role::none, { 0.f, report ? metrics.m_row : height });
	if (!item.m_visible && !report)
		return;
	const float side = (std::min)(static_cast<float>(item.m_bounds.width()), height);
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
		// A failed older angle needs a stationary target until the exact draw arrives.
		if (turn.m_waiting_after_failure && !dragging)
			turn.pause();
		m_turn_after = turn.advance(std::chrono::steady_clock::now(), dragging, static_cast<float>(mouse.mouse_delta.x) / scale,
			static_cast<float>(mouse.mouse_delta.y) / scale, m_covered, side);
	}
	const float zoom = static_cast<float>(turn.m_zoom) / 100.f;
	c_preview_pictures::s_shown shown;
	if (live) {
		shown = source->get(options, turn.resolution(side, renderer.dpi_scale()), turn.m_yaw, turn.m_pitch, active);
		if (!saved && (shown.m_image || shown.m_failed))
			turn.m_waiting_after_failure = shown.m_failed && shown.m_retry_after < 0.f;
		if (active && shown.m_retry_after >= 0.f) {
			if (!dragging)
				turn.pause();
			m_turn_after = shown.m_retry_after;
		} else if (active && (shown.m_failed || turn.m_waiting_after_failure) && !dragging) {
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
