// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/widgets.h"

#include <algorithm>
#include <cmath>

#include "system/files.h"

using namespace fgui;

static constexpr float arrow_width = 26.f;   // of a combo, like FlashGUI's
static constexpr float entry_inset = 11.f;   // of the text in a menu
static constexpr float tip_padding_x = 10.f, tip_padding_y = 7.f, tip_gap = 4.f;
static constexpr size_t most_kept = 256;     // shortened paths and widths, more are old ones
static const s_color invisible{ 0.f, 0.f, 0.f, 0.f };

void c_widgets::style(c_ui_context& ui) {
	s_ui_style style;
	auto palette = make_palette(ui_preset::vermilion);
	palette.m_lifted = true;
	palette.m_canvas = s_color::from_rgba8(16, 18, 23);
	palette.m_sidebar = s_color::from_rgba8(22, 25, 32);
	palette.m_surface = s_color::from_rgba8(29, 32, 40);
	palette.m_raised = s_color::from_rgba8(45, 49, 60);
	palette.m_accent = s_color::from_rgba8(255, 101, 97);
	style.m_theme = make_theme(palette);
	style.m_theme[ui_color::text_disabled] = s_color::from_rgba8(159, 164, 177);
	auto& metrics = style.m_metrics;
	metrics.m_text = 16.f;
	metrics.m_text_small = 14.f;
	metrics.m_text_title = 22.f;
	metrics.m_row = metrics.m_item = 38.f;
	metrics.m_control = metrics.m_combo = 34.f;
	metrics.m_group_header = 40.f;
	metrics.m_accent_bar_height = metrics.m_check = 20.f;
	metrics.m_control_padding = 10.f;
	metrics.m_scrollbar = 7.f;
	style.m_painter = paint;
	style.m_painter_user = this;
	ui.set_style(style);
}

void c_widgets::paint(c_ui_context& ui, const s_ui_paint& paint, void* user) {
	auto& self = *static_cast<c_widgets*>(user);
	if (paint.m_part == ui_part::field) {
		self.m_field = paint.m_bounds;
		self.m_editing = paint.m_editing;
	} else if (paint.m_part == ui_part::item) {
		self.m_item = paint.m_bounds;
		self.m_item_hot = paint.m_hover > 0.f;
	}
	ui.paint_default(paint);
}

void c_widgets::begin_frame(c_ui_context& ui) {
	m_ui = &ui;
	m_serial = 0;
	m_again = false;
	m_tip = {};
	m_texts.begin_frame();
	if (m_rooms.size() > most_kept)
		m_rooms.clear();
	if (m_paths.size() > most_kept)
		m_paths.clear();
}

float c_widgets::snapped(float units) const {
	const float scale = m_ui->renderer().dpi_scale();
	return std::floor(units * scale + 0.5f) / scale;
}

s_text_desc c_widgets::describe(const s_ui_label_desc& desc) const {
	s_text_desc text;
	text.m_family = L"Segoe UI";
	text.m_size = desc.m_small ? m_ui->metrics().m_text_small : m_ui->metrics().m_text;
	text.m_weight = desc.m_semibold ? 600 : 400;
	text.m_color = m_ui->color(desc.m_color);
	return text;
}

float c_widgets::width_of(std::string_view text) {
	return is_plain(text) ? m_ui->measure(text).m_x : m_texts.get(text, describe({}), 8192.f, false).m_width;
}

// text ------------------------------------------------------------------------------------------------------------

static void draw_picture(c_renderer& renderer, const s_text_picture& picture, s_pointf at, const s_color& color) {
	s_image_desc image;
	image.m_image = picture.m_image;
	image.m_bounds = s_rectf::from_extent({ at.m_x - picture.m_left, at.m_y - picture.m_left }, picture.m_size);
	image.m_tint = color;
	image.m_snap = pixel_snap::nearest;
	if (picture.m_image)
		renderer.draw_image_desc(image);
}

void c_widgets::draw_text(const s_rectf& bounds, std::string_view text, const s_ui_label_desc& desc, bool hovered) {
	if (is_plain(text)) {
		m_ui->draw_text(bounds, text, desc);
		return;
	}

	auto& renderer = m_ui->renderer();
	const auto style = describe(desc);
	s_text_metrics line;
	if (bounds.empty() || !renderer.get_text_metrics(style, line))
		return;
	const float room = static_cast<float>(bounds.width());
	const auto& picture = m_texts.get(text, style, room, false);
	const float spare = (std::max)(room - picture.m_width, 0.f);
	// where FlashGUI puts a line of its own
	const float x = bounds.m_left + (desc.m_align == ui_align::start ? 0.f : desc.m_align == ui_align::center ? spare * 0.5f : spare);
	const float y = (bounds.m_top + bounds.m_bottom + line.m_cap_height) * 0.5f - line.m_ascent;
	draw_picture(renderer, picture, { snapped(x), snapped(y) }, style.m_color);
	if (hovered && picture.m_cut)
		tip(bounds, text);
}

void c_widgets::label(std::string_view text, const s_ui_label_desc& desc) {
	if (is_plain(text)) {
		m_ui->label(text, desc);
		return;
	}
	if (desc.m_wrap) {
		wrapped(text, desc);
		return;
	}
	const auto id = m_ui->push_id("label");
	const auto item = m_ui->item(m_serial++, ui_role::none, { 0.f, m_ui->metrics().m_row });
	auto look = desc;
	if (!item.m_enabled)
		look.m_color = ui_color::text_disabled;
	if (item.m_visible)
		draw_text(item.m_bounds, text, look, item.m_hovered);
}

// its height depends on its width, and that is only known once it has a place. so a new one can take a second frame
void c_widgets::wrapped(std::string_view text, const s_ui_label_desc& desc) {
	auto& renderer = m_ui->renderer();
	const auto style = describe(desc);
	s_text_metrics line;
	if (!renderer.get_text_metrics(style, line))
		return;
	auto& room = m_rooms.try_emplace(std::string(text), 320.f).first->second;
	const auto& picture = m_texts.get(text, style, room, true);
	const float row = m_ui->metrics().m_row;
	const float more = (std::max)(picture.m_height - line.m_line_height, 0.f);

	const auto id = m_ui->push_id("label");
	const auto item = m_ui->item(m_serial++, ui_role::none, { 0.f, row + more });
	const float y = (2.f * item.m_bounds.m_top + row + line.m_cap_height) * 0.5f - line.m_ascent;
	if (item.m_visible)
		draw_picture(renderer, picture, { snapped(item.m_bounds.m_left), snapped(y) }, item.m_enabled ? style.m_color : m_ui->color(ui_color::text_disabled));
	if (const float width = static_cast<float>(item.m_bounds.width()); std::abs(width - room) > 0.5f && width > 0.f) {
		room = width;
		m_again = true;
	}
}

// tooltip ---------------------------------------------------------------------------------------------------------

void c_widgets::tip(const s_rectf& bounds, std::string_view text) {
	m_tip = { std::string(text), bounds };
}

float c_widgets::end_frame(c_renderer& renderer, float seconds) {
	const float after = m_again ? 0.f : -1.f;
	const bool same = m_tip.m_text == m_shown_tip.m_text;
	m_shown_tip = m_tip;
	if (m_tip.m_text.empty())
		return after;
	m_waited = same ? m_waited + seconds : 0.f;
	const float left = m_ui->style().m_motion.m_tooltip_delay / 1000.f - m_waited;
	if (left > 0.f)
		return after < 0.f ? left : after;

	const auto target = renderer.target_size();
	const auto& metrics = m_ui->metrics();
	const auto text = describe({ .m_small = true });
	const auto& picture = m_texts.get(m_tip.m_text, text, (std::min)(metrics.m_tooltip_width, target.m_x - 2.f * tip_gap) - 2.f * tip_padding_x, true);
	const s_pointf size{ picture.m_width + 2.f * tip_padding_x, picture.m_height + 2.f * tip_padding_y };
	const float below = m_tip.m_bounds.m_bottom + tip_gap, above = m_tip.m_bounds.m_top - tip_gap - size.m_y;
	const float scale = renderer.dpi_scale();
	const auto whole = [scale](float units) { return std::floor(units * scale + 0.5f) / scale; };
	const s_pointf at{ whole(std::clamp(m_tip.m_bounds.m_left, tip_gap, (std::max)(target.m_x - tip_gap - size.m_x, tip_gap))),
		whole(below + size.m_y > target.m_y - tip_gap && above > tip_gap ? above : below) };

	s_rounded_quad_desc box;
	box.m_bounds = s_rectf::from_extent(at, size);
	box.m_radii = metrics.m_radius_container;
	box.m_color = m_ui->color(ui_color::surface_popup);
	box.m_border_width = metrics.m_border;
	box.m_border_color = m_ui->color(ui_color::border_strong);
	box.m_snap = pixel_snap::nearest;
	renderer.draw_rounded_quad_desc(box);
	draw_picture(renderer, picture, { at.m_x + tip_padding_x, at.m_y + tip_padding_y }, text.m_color);
	return after;
}

// controls --------------------------------------------------------------------------------------------------------

std::string c_widgets::shortened(std::string_view path, float room) {
	const auto key = std::string(path) + '\n' + std::to_string(std::lround(room * 4.f)) + '\n' + std::to_string(m_ui->renderer().dpi_scale());
	auto& known = m_paths[key];
	if (known.empty())
		known = rt_meshtool::short_path(path, [&](std::string_view text) { return width_of(text) <= room; });
	return known;
}

static s_rectf in_the_middle(const s_rectf& row, float height) {
	const float top = row.m_top + (static_cast<float>(row.height()) - height) * 0.5f;
	return s_rectf::from_edges(row.m_left, top, row.m_right, top + height);
}

static s_rectf inside(s_rectf field, float padding) {
	field.m_left += padding;
	field.m_right = (std::max)(field.m_right - padding, field.m_left);
	return field;
}

void c_widgets::path_box(c_ui_key key, std::string_view path, std::string_view hint) {
	const auto item = m_ui->item(key, ui_role::none);
	const auto shown = path.empty() ? std::string(hint) : shortened(path, static_cast<float>(item.m_bounds.width()) - 2.f * m_ui->metrics().m_control_padding);
	if (shown != path && !path.empty() && is_plain(path))
		m_ui->tooltip(path);
	if (!item.m_visible)
		return;

	s_ui_paint face;
	face.m_part = ui_part::field;
	face.m_bounds = in_the_middle(item.m_bounds, m_ui->metrics().m_control);
	m_ui->paint(face);
	s_ui_label_desc text;
	text.m_color = !item.m_enabled ? ui_color::text_disabled : path.empty() ? ui_color::text_muted : ui_color::text_primary;
	draw_text(inside(face.m_bounds, m_ui->metrics().m_control_padding), shown, text);
	if (item.m_hovered && shown != path && !path.empty() && !is_plain(path))
		tip(face.m_bounds, path);
}

bool c_widgets::choice(c_ui_key key, int& index, const std::vector<std::string>& items) {
	const auto& metrics = m_ui->metrics();
	if (std::all_of(items.begin(), items.end(), [](const std::string& item) { return is_plain(item); })) {
		const bool changed = m_ui->combo(key, {}, index, items).m_changed;
		m_choice_room = static_cast<float>(m_field.width()) - metrics.m_control_padding - arrow_width;
		return changed;
	}

	// the same from other parts: a menu whose entries FlashGUI draws without a text
	const auto id = m_ui->push_id(key);
	const auto item = m_ui->item("field", ui_role::button);
	if (m_ui->button_behavior(item).m_activated)
		m_ui->open_popup("list");
	const bool chosen = index >= 0 && index < static_cast<int>(items.size());

	bool changed = false, open = false;
	s_ui_popup_desc list;
	list.m_width = static_cast<float>(item.m_bounds.width());
	if (auto popup = m_ui->popup("list", list)) {
		open = true;
		for (int i = 0; i < static_cast<int>(items.size()); ++i) {
			const auto& text = items[static_cast<size_t>(i)];
			s_ui_menu_item_desc entry;
			entry.m_checked = i == index;
			m_item = {}; // scrolled-out entries do not call the painter
			if (m_ui->menu_item(i, is_plain(text) ? text : std::string_view(), entry).m_activated) {
				changed = i != index;
				index = i;
			}
			s_ui_label_desc ink;
			ink.m_color = m_item_hot ? ui_color::text_primary : ui_color::text_secondary;
			if (!is_plain(text))
				draw_text(inside(m_item, entry_inset), text, ink);
		}
	}

	const auto field = in_the_middle(item.m_bounds, metrics.m_combo);
	m_choice_room = static_cast<float>(field.width()) - metrics.m_control_padding - arrow_width;
	if (!item.m_visible)
		return changed;
	s_ui_paint face;
	face.m_part = ui_part::field;
	face.m_bounds = field;
	face.m_inner = s_rectf::from_edges(field.m_left + metrics.m_control_padding, field.m_top, field.m_left + metrics.m_control_padding + (std::max)(m_choice_room, 0.f), field.m_bottom);
	face.m_hover = item.m_hover;
	face.m_press = item.m_press;
	face.m_enabled = item.m_enabled;
	face.m_selected = open;
	m_ui->paint(face);
	s_ui_label_desc ink;
	ink.m_color = item.m_enabled ? ui_color::text_primary : ui_color::text_disabled;
	if (chosen)
		draw_text(face.m_inner, items[static_cast<size_t>(index)], ink, item.m_hovered);
	if (item.m_show_focus) {
		s_ui_paint ring;
		ring.m_part = ui_part::focus;
		ring.m_bounds = field;
		m_ui->paint(ring);
	}
	return changed;
}

bool c_widgets::name_field(c_ui_key key, std::string& value, const s_ui_text_field_desc& desc) {
	// not typed in, the field stays empty and the picture of the text lies over it
	const auto id = key.hash(0);
	const bool covered = m_typing_name != id && !is_plain(value);
	{
		const auto off = m_ui->color(ui_color::text_disabled);
		const auto primary = m_ui->override_color(ui_color::text_primary, covered ? invisible : m_ui->color(ui_color::text_primary));
		const auto disabled = m_ui->override_color(ui_color::text_disabled, covered ? invisible : off);
		m_editing = false;
		m_field = {};
		m_ui->text_field(key, {}, value, desc);
	}
	if (m_editing)
		m_typing_name = id;
	else if (m_typing_name == id)
		m_typing_name = 0;
	const auto item = inside(m_field, m_ui->metrics().m_control_padding);
	if (covered && !m_editing && !m_field.empty())
		draw_text(item, value);
	return m_editing && !is_plain(value);
}

void c_widgets::plate(const s_rectf& bounds, ui_color border, float width) {
	s_rounded_quad_desc plate;
	plate.m_bounds = bounds;
	plate.m_radii = m_ui->metrics().m_radius_control;
	plate.m_color = m_ui->color(ui_color::surface_inset);
	plate.m_border_width = width;
	plate.m_border_color = m_ui->color(border);
	plate.m_snap = pixel_snap::nearest;
	m_ui->renderer().draw_rounded_quad_desc(plate);
}

void c_widgets::image_in(const s_rectf& bounds, image_handle image, float inset, bool enabled) {
	const float side = (std::min)(static_cast<float>(bounds.width()), static_cast<float>(bounds.height())) - 2.f * inset;
	if (!image || side <= 0.f)
		return;
	s_image_desc picture;
	picture.m_image = image;
	picture.m_bounds = s_rectf::from_extent({ snapped((bounds.m_left + bounds.m_right - side) * 0.5f), snapped((bounds.m_top + bounds.m_bottom - side) * 0.5f) }, { side, side });
	picture.m_tint = { 1.f, 1.f, 1.f, enabled ? 1.f : 0.45f };
	picture.m_snap = pixel_snap::nearest;
	m_ui->renderer().draw_image_desc(picture);
}

bool c_widgets::card(c_ui_key key, const std::filesystem::path& file, const std::string& content, std::string_view name, float side) {
	const auto item = m_ui->item(key, ui_role::button, { side, side });
	const bool clicked = m_ui->button_behavior(item).m_activated;
	m_ui->tooltip("Open preview");
	if (!item.m_visible)
		return clicked;

	const auto image = content.empty() ? image_handle() : m_cards.get(file, content, side - 2.f * m_ui->metrics().m_border);
	plate(item.m_bounds, item.m_hovered ? ui_color::accent : ui_color::border_control, m_ui->metrics().m_border);
	if (image) {
		image_in(item.m_bounds, image, m_ui->metrics().m_border, item.m_enabled);
	} else if (!name.empty()) {
		s_ui_label_desc letter;
		letter.m_align = ui_align::center;
		letter.m_semibold = true;
		letter.m_color = ui_color::text_muted;
		m_ui->draw_text(item.m_bounds, name.substr(0, 1), letter); // of the character, those names are latin
	}
	if (item.m_show_focus) {
		s_ui_paint ring;
		ring.m_part = ui_part::focus;
		ring.m_bounds = item.m_bounds;
		m_ui->paint(ring);
	}
	return clicked;
}

void c_widgets::thumbnail(const s_ui_item& item, image_handle image, bool waiting, std::string_view why) {
	const float border = m_ui->metrics().m_border;
	plate(item.m_bounds, ui_color::border_control, border);
	if (image)
		image_in(item.m_bounds, image, border, item.m_enabled);
	else
		draw_text(item.m_bounds, waiting ? "Loading" : "No image", { .m_color = ui_color::text_secondary, .m_align = ui_align::center, .m_small = true });
	if (!why.empty())
		m_ui->tooltip(why);
}

static constexpr float card_name_gap = 3.f, card_inset = 4.f, check_inset = 5.f;

float c_widgets::option_card_height(float width) const {
	return width + card_name_gap + m_ui->metrics().m_row - 6.f;
}

bool c_widgets::option_card(c_ui_key key, const s_option_card& card, float width) {
	const auto& metrics = m_ui->metrics();
	const auto item = m_ui->item(key, ui_role::button, { width, option_card_height(width) });
	const bool picked = m_ui->button_behavior(item).m_activated;
	s_ui_label_desc name;
	name.m_small = true;
	name.m_align = ui_align::center;
	const bool cut = width_of(card.m_name) * metrics.m_text_small / metrics.m_text > width - 4.f;
	if (card.m_failed && !card.m_why.empty())
		m_ui->tooltip(std::string(card.m_name) + ". " + std::string(card.m_why));
	else if (cut && is_plain(card.m_name))
		m_ui->tooltip(card.m_name);
	if (!item.m_visible)
		return picked;

	const auto square = s_rectf::from_extent({ item.m_bounds.m_left, item.m_bounds.m_top }, { width, width });
	const auto rim = card.m_chosen ? ui_color::accent : item.m_hovered ? ui_color::border_strong : ui_color::border_control;
	plate(square, rim, card.m_chosen ? 2.f : metrics.m_border);
	image_in(square, card.m_image, card_inset, item.m_enabled);
	if (card.m_chosen) {
		s_ui_paint check;
		check.m_part = ui_part::check;
		check.m_bounds = s_rectf::from_extent({ square.m_right - check_inset - metrics.m_check, square.m_top + check_inset }, { metrics.m_check, metrics.m_check });
		check.m_value = 1.f;
		check.m_enabled = item.m_enabled;
		m_ui->paint(check);
	}
	if (item.m_show_focus) {
		s_ui_paint ring;
		ring.m_part = ui_part::focus;
		ring.m_bounds = square;
		m_ui->paint(ring);
	}

	auto line = item.m_bounds;
	line.m_top = square.m_bottom + card_name_gap;
	name.m_color = !item.m_enabled ? ui_color::text_disabled : card.m_chosen ? ui_color::text_primary : ui_color::text_secondary;
	draw_text(line, card.m_name, name, item.m_hovered);
	return picked;
}

// few words, so a simple break at the spaces is enough
void c_widgets::picture_plate(const s_rectf& bounds, image_handle image, bool waiting, std::string_view why, float zoom, s_pointf offset, bool active) {
	plate(bounds, active ? ui_color::accent : ui_color::border_control, m_ui->metrics().m_border);
	auto& renderer = m_ui->renderer();
	auto clip = inside(bounds, 2.f);
	clip.m_top += 2.f;
	clip.m_bottom -= 2.f;
	renderer.push_clip_rect_f(clip);
	if (image) {
		const float fit = static_cast<float>((std::min)(bounds.width(), bounds.height()));
		const float side = fit * zoom;
		const float left = (bounds.m_left + bounds.m_right - side) * .5f + offset.m_x * fit;
		const float top = (bounds.m_top + bounds.m_bottom - side) * .5f + offset.m_y * fit;
		image_in(s_rectf::from_extent({ left, top }, { side, side }), image, 0.f, true);
		renderer.pop_clip_rect();
		return;
	}
	s_ui_label_desc text;
	text.m_small = true;
	text.m_align = ui_align::center;
	text.m_color = ui_color::text_muted;
	const std::string_view shown = waiting ? "Drawing the preview.." : why;
	const float room = static_cast<float>(bounds.width()) - 24.f;
	std::vector<std::string> lines(1);
	for (size_t at = 0; at < shown.size();) {
		const size_t end = (std::min)(shown.find(' ', at), shown.size());
		const auto word = std::string(shown.substr(at, end - at));
		const auto longer = lines.back().empty() ? word : lines.back() + ' ' + word;
		if (!lines.back().empty() && m_ui->measure(longer, text).m_x > room)
			lines.push_back(word);
		else
			lines.back() = longer;
		at = end + 1;
	}
	const float height = m_ui->metrics().m_text_small + 6.f;
	float top = (bounds.m_top + bounds.m_bottom - height * static_cast<float>(lines.size())) * 0.5f;
	for (const auto& line : lines) {
		draw_text(s_rectf::from_edges(bounds.m_left + 12.f, top, bounds.m_right - 12.f, top + height), line, text);
		top += height;
	}
	renderer.pop_clip_rect();
}
