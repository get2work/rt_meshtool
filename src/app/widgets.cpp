// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/widgets.h"

#include <algorithm>
#include <cmath>

#include "app/brand.h"
#include "session/texts.h"
#include "system/files.h"

using namespace fgui;

static constexpr float arrow_width = 26.f;   // of a combo, like FlashGUI's
static constexpr size_t most_kept = 256;     // shortened paths and widths, more are old ones
static const s_color invisible{ 0.f, 0.f, 0.f, 0.f };

// Reuse the falloff beneath the full-window wash for reflections and contact shadows.
static constexpr uint32_t studio_width = 384, studio_height = 256, shadow_height = 64;
static constexpr s_color canvas = s_color::from_rgba8(2, 3, 4);
static constexpr s_color vermilion = s_color::from_rgba8(225, 76, 80);
static constexpr s_color ember = s_color::from_rgba8(231, 130, 69);

static float soft_light(float x, float y) {
	const float t = (std::max)(0.f, 1.f - x * x - y * y);
	return t * t * t;
}

c_widgets::c_widgets(c_renderer& renderer) : m_renderer(renderer), m_texts(renderer), m_cards(renderer) {
	std::vector<uint8_t> pixels(studio_width * (studio_height + shadow_height) * 4);
	for (uint32_t row = 0; row < studio_height; ++row) {
		const float y = static_cast<float>(row) / (studio_height - 1);
		for (uint32_t col = 0; col < studio_width; ++col) {
			const float x = static_cast<float>(col) / (studio_width - 1);
			const float key = soft_light((x - .51f) / .32f, (y - .41f) / .59f);
			const float flank = soft_light((x - .26f) / .16f, (y - .34f) / .60f)
				+ soft_light((x - .74f) / .16f, (y - .68f) / .56f);
			// Correlated rounding keeps long falloffs free of coloured contour lines.
			const float noise = std::fmod(.75487767f * static_cast<float>(col) + .56984029f * static_cast<float>(row), 1.f);
			const auto tone = [&](float base, float slope, float light, float red) {
				return static_cast<uint8_t>(base * 255.f + slope * y + .16f * light * key + red * flank + noise);
			};
			auto* pixel = pixels.data() + (row * studio_width + col) * 4;
			pixel[0] = tone(canvas.m_r, 2.f, 39.f, 28.f);
			pixel[1] = tone(canvas.m_g, 2.f, 41.f, 3.f);
			pixel[2] = tone(canvas.m_b, 3.f, 48.f, 5.f);
			pixel[3] = 255;
		}
	}
	for (uint32_t row = 0; row < shadow_height; ++row) {
		const float y = 2.f * static_cast<float>(row) / (shadow_height - 1) - 1.f;
		for (uint32_t col = 0; col < studio_width; ++col) {
			const float x = 2.f * static_cast<float>(col) / (studio_width - 1) - 1.f;
			auto* pixel = pixels.data() + ((studio_height + row) * studio_width + col) * 4;
			pixel[0] = pixel[1] = pixel[2] = 255;
			pixel[3] = static_cast<uint8_t>(
				78.f * soft_light(x, y) + 103.f * soft_light(2.f * x, 2.8f * y));
		}
	}
	m_studio = renderer.load_image(pixels.data(), studio_width, studio_height + shadow_height);
	try {
		m_brand = rt_meshtool::load_brand_image(renderer);
	} catch (...) {
		if (m_studio)
			renderer.unload_image(m_studio);
		throw;
	}
}

c_widgets::~c_widgets() {
	if (m_brand)
		m_renderer.unload_image(m_brand);
	if (m_studio)
		m_renderer.unload_image(m_studio);
}

void c_widgets::backdrop(s_rectf bounds, float opacity) {
	const auto target = m_renderer.target_size();
	bounds.m_left = (std::max)(bounds.m_left, 0.f);
	bounds.m_top = (std::max)(bounds.m_top, 0.f);
	bounds.m_right = (std::min)(bounds.m_right, target.m_x);
	bounds.m_bottom = (std::min)(bounds.m_bottom, target.m_y);
	if (bounds.empty())
		return;
	if (!m_studio) {
		auto fill = canvas;
		fill.m_a = opacity;
		m_renderer.draw_quad_desc({ bounds, fill });
		return;
	}
	// Preserve the same window-space UVs even on a one-pixel strip. No per-strip texel clamp.
	const auto u = [&](float x) { return .5f + (studio_width - 1) * x / target.m_x; };
	const auto v = [&](float y) { return .5f + (studio_height - 1) * y / target.m_y; };
	s_image_desc wash;
	wash.m_image = m_studio;
	wash.m_bounds = bounds;
	wash.m_tint.m_a = opacity;
	wash.m_source = s_rectf::from_edges(u(bounds.m_left), v(bounds.m_top), u(bounds.m_right), v(bounds.m_bottom));
	wash.m_snap = pixel_snap::nearest;
	m_renderer.draw_image_desc(wash);
}

void c_widgets::feather(const s_rectf& bounds, const s_rectf& frame) {
	// The GPU fades in resolve. For a moving CPU picture, restore the exact backdrop only at cropped edges.
	const float pixel = 1.f / m_renderer.dpi_scale();
	const float width = (std::min)(112.f, .065f * static_cast<float>((std::min)(bounds.width(), bounds.height())) / pixel);
	const auto left = snapped(bounds.m_left), right = snapped(bounds.m_right);
	const auto top = snapped(bounds.m_top), bottom = snapped(bounds.m_bottom);
	for (int i = 0; i < static_cast<int>(std::ceil(width)); ++i) {
		const float d = static_cast<float>(i) * pixel;
		const float t = static_cast<float>(i) / width;
		const float opacity = 1.f - t * t * (3.f - 2.f * t);
		if (frame.m_left < left)
			backdrop(s_rectf::from_edges(left + d, top, left + d + pixel, bottom), opacity);
		if (frame.m_right > right)
			backdrop(s_rectf::from_edges(right - d - pixel, top, right - d, bottom), opacity);
		if (frame.m_top < top)
			backdrop(s_rectf::from_edges(left, top + d, right, top + d + pixel), opacity);
		if (frame.m_bottom > bottom)
			backdrop(s_rectf::from_edges(left, bottom - d - pixel, right, bottom - d), opacity);
	}
}

static s_ui_metrics studio_metrics(float scale) {
	auto m = make_metrics(ui_density::compact);
	m.m_text = 13.f;
	m.m_text_small = 12.f;
	m.m_text_title = 17.f;
	m.m_row = m.m_control = m.m_combo = m.m_item = 28.f;
	m.m_row_gap = 6.f;
	m.m_group_gap = 12.f;
	m.m_scrollbar = 6.f;
	m.m_radius_control = 5.f;
	m.m_radius_container = 8.f;

	// m_popup_items counts rows, all other metrics are lengths.
	for (auto* length : { &m.m_text, &m.m_text_small, &m.m_text_title, &m.m_row, &m.m_row_gap, &m.m_control, &m.m_combo,
		&m.m_item, &m.m_control_gap, &m.m_control_padding, &m.m_panel_padding, &m.m_group_gap, &m.m_group_header, &m.m_title_bar,
		&m.m_tab_bar, &m.m_nav_item, &m.m_check, &m.m_icon, &m.m_swatch_width, &m.m_swatch_height, &m.m_track, &m.m_blade_width,
		&m.m_blade_height, &m.m_progress, &m.m_accent_bar_width, &m.m_accent_bar_height, &m.m_scrollbar, &m.m_tree_indent,
		&m.m_radius_mark, &m.m_radius_control, &m.m_radius_container, &m.m_border, &m.m_focus, &m.m_value_min, &m.m_inline_min,
		&m.m_column_min, &m.m_tooltip_width, &m.m_notice_width, &m.m_notice_bottom })
		*length *= scale;
	return m;
}

void c_widgets::style(c_ui_context& ui, int percent) {
	if (percent != 80 && percent != 90 && percent != 100 && percent != 110 && percent != 125)
		percent = 100;
	const float scale = static_cast<float>(percent) / 100.f;
	if (scale != m_scale) {
		m_scale = scale;
		m_paths.clear();
		m_rooms.clear();
		m_shown_tip = {};
	}
	s_ui_style style;
	s_ui_palette palette;
	palette.m_lifted = true;
	palette.m_canvas = canvas;
	palette.m_sidebar = s_color::from_rgba8(5, 6, 9);
	palette.m_surface = s_color::from_rgba8(7, 8, 12);
	palette.m_raised = s_color::from_rgba8(21, 22, 27);
	palette.m_ink = s_color::from_rgba8(232, 236, 244);
	palette.m_accent = vermilion;
	palette.m_accent_ink = s_color::from_rgba8(7, 9, 12);
	palette.m_accent_second = ember;
	auto& theme = style.m_theme;
	theme = make_theme(palette);
	theme[ui_color::accent] = s_color::from_rgba8(255, 140, 137);
	theme[ui_color::accent_deep] = s_color::from_rgba8(174, 37, 41);
	theme[ui_color::surface_popup] = s_color::from_rgba8(14, 15, 19);
	theme[ui_color::surface_header_top] = palette.m_raised;
	theme[ui_color::surface_header_bottom] = s_color::from_rgba8(11, 12, 16);
	theme[ui_color::surface_header_glint] = s_color::from_rgba8(95, 65, 69);
	theme[ui_color::surface_control_top] = s_color::from_rgba8(24, 25, 30);
	theme[ui_color::surface_control_bottom] = s_color::from_rgba8(12, 13, 17);
	theme[ui_color::surface_control_hot_top] = s_color::from_rgba8(63, 51, 56);
	theme[ui_color::surface_control_hot_bottom] = s_color::from_rgba8(39, 30, 35);
	theme[ui_color::surface_control_down] = s_color::from_rgba8(43, 19, 24);
	theme[ui_color::surface_control_off] = s_color::from_rgba8(10, 11, 14);
	theme[ui_color::border_subtle] = s_color::from_rgba8(45, 45, 51);
	theme[ui_color::border_control] = s_color::from_rgba8(58, 59, 65);
	theme[ui_color::border_button] = s_color::from_rgba8(69, 69, 76);
	theme[ui_color::border_strong] = s_color::from_rgba8(165, 123, 126);
	theme[ui_color::text_secondary] = s_color::from_rgba8(196, 199, 207);
	theme[ui_color::text_muted] = s_color::from_rgba8(166, 169, 178);
	theme[ui_color::text_disabled] = s_color::from_rgba8(145, 147, 157);
	theme[ui_color::status_success] = s_color::from_rgba8(245, 215, 181);
	theme[ui_color::status_info] = theme[ui_color::text_secondary];
	theme[ui_color::status_warning] = s_color::from_rgba8(255, 187, 136);
	theme[ui_color::status_error] = theme[ui_color::accent];
	theme[ui_color::focus_ring] = s_color::from_rgba8(255, 227, 210);
	theme[ui_color::nav_selected] = s_color::from_rgba8(80, 29, 34);
	theme[ui_color::surface_edit] = theme[ui_color::surface_inset];
	theme[ui_color::selection] = s_color::from_rgba8(103, 36, 44);
	theme[ui_color::primary_top] = s_color::from_rgba8(255, 115, 102);
	theme[ui_color::primary_bottom] = vermilion;
	style.m_metrics = studio_metrics(m_scale);
	style.set_painter(ui_part::window, paint, this);
	style.set_painter(ui_part::scroll_thumb, paint, this);
	style.set_painter(ui_part::field, paint, this);
	style.set_painter(ui_part::item, paint, this);
	style.set_painter(ui_part::button, paint, this);
	style.set_painter(ui_part::check, paint, this);
	style.set_painter(ui_part::focus, paint, this);
	ui.set_style(style);
}

static s_color blend(s_color from, s_color to, float amount) {
	return { from.m_r + (to.m_r - from.m_r) * amount, from.m_g + (to.m_g - from.m_g) * amount,
		from.m_b + (to.m_b - from.m_b) * amount, from.m_a + (to.m_a - from.m_a) * amount };
}

static void paint_check(c_ui_context& ui, const s_ui_paint& state) {
	const float dpi = ui.renderer().dpi_scale();
	// Match the default box and focus ring, including their tolerance at half pixels.
	const auto snap = [dpi](double v) { return static_cast<float>(std::floor(v * dpi + .5 + 1. / 256.)) / dpi; };
	const auto& bounds = state.m_bounds;
	const float side = snap((std::min)(bounds.width(), bounds.height()));
	if (side <= 0.f)
		return;
	const float x = snap(bounds.m_left), y = snap(bounds.m_top);
	s_rounded_quad_desc face;
	face.m_bounds = s_rectf::from_edges(x, y, x + side, y + side);
	face.m_radii = ui.metrics().m_radius_mark;
	face.m_border_width = (std::max)(1.f, std::floor(ui.metrics().m_border * dpi)) / dpi;
	face.m_snap = pixel_snap::nearest;
	if (state.m_enabled) {
		face.m_color = blend(blend(ui.color(ui_color::nav_selected), ui.color(ui_color::selection), state.m_hover),
			ui.color(ui_color::surface_control_down), state.m_press);
		face.m_border_color = blend(vermilion, ui.color(ui_color::accent), state.m_hover);
	} else {
		face.m_color = ui.color(ui_color::surface_control_off);
		face.m_border_color = ui.color(ui_color::border_control);
	}
	ui.renderer().draw_rounded_quad_desc(face);

	// Scale the tick as a unit. Rounding its legs separately can turn it into a chevron.
	const float unit = side / 18.f;
	const s_pointf joint{ x + 7.f * unit, y + 12.5f * unit };
	const auto ink = ui.color(state.m_enabled ? ui_color::text_primary : ui_color::text_disabled);
	ui.renderer().draw_line_desc({ { x + 4.f * unit, y + 9.5f * unit }, joint, ink, 2.1f * unit });
	ui.renderer().draw_line_desc({ joint, { x + 14.f * unit, y + 5.5f * unit }, ink, 2.1f * unit });
}

static void paint_button(c_ui_context& ui, const s_ui_paint& state) {
	s_rounded_quad_desc face;
	face.m_bounds = state.m_bounds;
	face.m_radii = state.m_selected && state.m_bounds.height() > ui.metrics().m_title_bar ? ui.metrics().m_radius_container : ui.metrics().m_radius_control;
	face.m_border_width = ui.metrics().m_border;
	face.m_snap = pixel_snap::nearest;
	const auto shade = [&](ui_color rest, ui_color hover, ui_color down) {
		return blend(blend(ui.color(rest), ui.color(hover), state.m_hover), ui.color(down), state.m_press);
	};
	if (!state.m_enabled) {
		face.m_color = ui.color(ui_color::surface_control_off);
		face.m_border_color = ui.color(ui_color::border_subtle);
	} else if (state.m_selected) {
		// FlashGUI draws the label in text_primary. Only fill bright when the caller scoped the dark ink.
		const auto& ink = ui.color(ui_color::text_primary);
		if (ink.m_r + ink.m_g + ink.m_b < 1.f) {
			face.m_color = shade(ui_color::primary_top, ui_color::focus_ring, ui_color::primary_bottom);
			face.m_bottom_color = shade(ui_color::primary_bottom, ui_color::primary_top, ui_color::primary_bottom);
			face.m_border_width = 0.f;
		} else {
			face.m_color = shade(ui_color::nav_selected, ui_color::selection, ui_color::surface_control_down);
			face.m_border_color = ui.color(ui_color::accent);
		}
	} else {
		face.m_color = shade(ui_color::surface_control_top, ui_color::surface_control_hot_top, ui_color::surface_control_down);
		face.m_bottom_color = shade(ui_color::surface_control_bottom, ui_color::surface_control_hot_bottom, ui_color::surface_control_down);
		face.m_border_color = shade(ui_color::border_button, ui_color::border_strong, ui_color::accent);
	}
	if (state.m_enabled && face.m_border_width == 0.f) {
		s_rounded_quad_desc lift;
		lift.m_bounds = face.m_bounds;
		lift.m_bounds.m_top += 2.f;
		lift.m_bounds.m_bottom += 2.f;
		lift.m_radii = face.m_radii;
		lift.m_color = { 0.f, 0.f, 0.f, .32f * (1.f - state.m_press) };
		lift.m_snap = face.m_snap;
		ui.renderer().draw_rounded_quad_desc(lift);
	}
	ui.renderer().draw_rounded_quad_desc(face);
}

void c_widgets::paint(c_ui_context& ui, const s_ui_paint& paint, void* user) {
	auto& self = *static_cast<c_widgets*>(user);
	if (paint.m_part == ui_part::window && paint.m_value_end >= 1.f)
		return self.backdrop(paint.m_bounds, 1.f);
	if (paint.m_part == ui_part::scroll_thumb) {
		// Leave the full lane clickable but keep its thumb inside the panel keyline.
		s_rounded_quad_desc thumb;
		thumb.m_bounds = paint.m_bounds;
		thumb.m_bounds.m_left += 1.f;
		thumb.m_bounds.m_right = (std::min)(thumb.m_bounds.m_right, thumb.m_bounds.m_left + (paint.m_hover > 0.f ? 4.f : 3.f));
		thumb.m_color = ui.color(paint.m_press > 0.f ? ui_color::accent : paint.m_hover > 0.f ? ui_color::text_secondary : ui_color::border_strong);
		thumb.m_radii = 2.f;
		thumb.m_snap = pixel_snap::nearest;
		if (!thumb.m_bounds.empty())
			ui.renderer().draw_rounded_quad_desc(thumb);
		return;
	}
	if (paint.m_part == ui_part::check && paint.m_value == 1.f)
		return paint_check(ui, paint);
	if (paint.m_part == ui_part::button)
		return paint_button(ui, paint);
	if (paint.m_part == ui_part::focus && paint.m_value < 1.f && (std::min)(paint.m_bounds.width(), paint.m_bounds.height()) > ui.metrics().m_check + ui.metrics().m_border) {
		// Inside the clip, with a dark keyline against a filled action or a picture.
		s_rounded_quad_desc ring;
		ring.m_bounds = paint.m_bounds;
		ring.m_radii = paint.m_bounds.height() > ui.metrics().m_title_bar ? ui.metrics().m_radius_container : ui.metrics().m_radius_control;
		ring.m_snap = pixel_snap::nearest;
		ring.m_color = invisible;
		ring.m_border_width = ui.metrics().m_focus + ui.metrics().m_border;
		ring.m_border_color = ui.color(ui_color::surface_window);
		ui.renderer().draw_rounded_quad_desc(ring);
		ring.m_border_width = ui.metrics().m_focus;
		ring.m_border_color = ui.color(ui_color::focus_ring);
		ui.renderer().draw_rounded_quad_desc(ring);
		return;
	}
	if (paint.m_part == ui_part::field) {
		self.m_field = paint.m_bounds;
		self.m_editing = paint.m_editing;
	} else if (paint.m_part == ui_part::item) {
		self.m_item = paint.m_bounds;
		self.m_item_hot = paint.m_hover > 0.f;
		if (paint.m_value == static_cast<float>(ui_item_look::tab) && paint.m_selected) {
			s_rounded_quad_desc tab;
			tab.m_bounds = paint.m_inner;
			tab.m_radii = ui.metrics().m_radius_control;
			tab.m_snap = pixel_snap::nearest;
			tab.m_color = blend(ui.color(ui_color::nav_selected), ui.color(ui_color::selection), paint.m_hover);
			tab.m_bottom_color = ui.color(ui_color::surface_control_down);
			ui.renderer().draw_rounded_quad_desc(tab);
			const float center = (tab.m_bounds.m_left + tab.m_bounds.m_right) * .5f;
			const float half = static_cast<float>(tab.m_bounds.width()) * .25f;
			tab.m_bounds = s_rectf::from_edges(center - half, tab.m_bounds.m_bottom - 2.f, center + half, tab.m_bounds.m_bottom);
			tab.m_color = ui.color(paint.m_enabled ? ui_color::accent : ui_color::text_disabled);
			tab.m_bottom_color.reset();
			ui.renderer().draw_rounded_quad_desc(tab);
			return;
		}
	}
	ui.paint_default(paint);
}

void c_widgets::begin_frame(c_ui_context& ui) {
	m_ui = &ui;
	m_serial = 0;
	m_again = false;
	m_tip = {};
	m_texts.begin_frame();
	m_cards.begin_frame();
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
		if (hovered && !bounds.empty() && m_ui->measure(text, desc).m_x > bounds.width())
			tip(bounds, text);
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

void c_widgets::reflection(const s_rectf& bounds, s_color color, bool trailing) {
	if (!m_studio || bounds.empty())
		return;
	s_image_desc light;
	light.m_image = m_studio;
	light.m_bounds = bounds;
	// Sample the centre along the thin axis so the glint stays bright at fractional DPI.
	constexpr float x = studio_width * .5f, y = studio_height + shadow_height * .5f;
	const float dx = bounds.width() < 2. ? 1.f : x;
	const float dy = bounds.height() < 2. ? 1.f : shadow_height * .5f;
	light.m_source = s_rectf::from_edges(trailing ? x : x - dx, y - dy, x + dx, y + dy);
	light.m_tint = color;
	light.m_snap = pixel_snap::nearest;
	light.m_sampling = image_sampling::linear;
	m_renderer.draw_image_desc(light);
}

void c_widgets::studio_panels(float left, float right, float height) {
	if (left <= 0.f && right <= 0.f)
		return;
	// The first cell origin follows root scrolling without advancing the row.
	const auto anchor = m_ui->item_at("rails", ui_role::none, s_rectf::from_extent({}, { 1.f, height }));
	if (!anchor.m_visible)
		return;
	const auto& box = anchor.m_bounds;
	const float edge = box.m_left, end = m_renderer.target_size().m_x - edge;
	const auto panel = [&](float x, float stop) {
		const auto bounds = s_rectf::from_edges(x, box.m_top - 5.f, stop, box.m_bottom + 15.f);
		const float radius = m_ui->metrics().m_radius_container + 2.f;
		s_rounded_quad_desc face;
		face.m_snap = pixel_snap::nearest;
		face.m_bounds = s_rectf::from_edges(x - 2.f, bounds.m_top, stop + 2.f, bounds.m_bottom + 4.f);
		face.m_radii = radius + 2.f;
		face.m_color = s_color::from_rgba8(0, 0, 0, 105);
		m_renderer.draw_rounded_quad_desc(face);
		face.m_bounds = bounds;
		face.m_radii = radius;
		face.m_color = s_color::from_rgba8(13, 12, 16, 219);
		face.m_bottom_color = s_color::from_rgba8(4, 5, 8, 221);
		face.m_border_width = m_ui->metrics().m_border;
		face.m_border_color = s_color::from_rgba8(71, 57, 63, 205);
		m_renderer.draw_rounded_quad_desc(face);

		// Light catches the top bevel, the glass underneath and a short section of the inner edge.
		const float width = stop - x, top = bounds.m_top, foot = bounds.m_bottom;
		const float mid = x + .5f * width;
		const float inner = x < edge ? stop - face.m_border_width : x;
		reflection(s_rectf::from_edges(x, top, stop, foot), s_color::from_rgba8(93, 92, 115, 16));
		reflection(s_rectf::from_edges(x, top, x + .86f * width, top + 166.f), s_color::from_rgba8(195, 48, 56, 29));
		reflection(s_rectf::from_edges(mid, foot - 134.f, stop, foot), s_color::from_rgba8(196, 74, 47, 22));
		reflection(s_rectf::from_edges(x + radius, top, stop - radius, top + face.m_border_width), vermilion);
		reflection(s_rectf::from_edges(x + radius, top, mid, top + face.m_border_width), s_color::from_rgba8(255, 217, 184, 224));
		reflection(s_rectf::from_edges(inner, top + radius, inner + face.m_border_width, top + 222.f), s_color::from_rgba8(245, 101, 88, 184));
		reflection(s_rectf::from_edges(mid, foot - face.m_border_width, stop - radius, foot), s_color::from_rgba8(239, 151, 116, 148));
	};
	if (left > 0.f)
		panel(edge - 6.f, edge + left + 9.f);
	if (right > 0.f)
		panel(end - right - 9.f, end + 6.f);
}

void c_widgets::source_mesh(float height) {
	const auto item = m_ui->item("mesh", ui_role::none, { 0.f, height });
	if (!item.m_visible)
		return;
	const auto& box = item.m_bounds;
	const float x = (box.m_left + box.m_right) * .5f, y = box.m_top + .39f * height;
	const float span = (std::min)(static_cast<float>(box.width()) * .47f, height * 2.f);
	reflection(s_rectf::from_edges(x - span, box.m_top, x + span, box.m_bottom), s_color::from_rgba8(188, 47, 45, 58));

	// Fold a thin triangular mesh under the mark, letting the outer edges disappear.
	const auto point = [&](float u, float v) {
		const float wave = .1f + .24f * std::cos(5.5f * u + .48f * v) + (.085f - .08f * u) * v;
		return s_pointf{ x + u * span + v * height * .08f, y + wave * height };
	};
	for (int i = -14; i < 14; ++i) {
		const float u = static_cast<float>(i) / 14.f, next = static_cast<float>(i + 1) / 14.f;
		auto wire = blend(vermilion, ember, .5f + .5f * u);
		const float strength = 1.f - u * u;
		for (int j = -2; j <= 2; ++j) {
			const float v = static_cast<float>(j) * .5f;
			const auto a = point(u, v), b = point(next, v);
			wire.m_a = strength * (j == 2 ? .58f : .24f);
			m_renderer.draw_line_desc({ a, b, wire, 1.f });
			if (j < 2) {
				const auto c = point(u, v + .5f);
				wire.m_a = strength * .18f;
				m_renderer.draw_line_desc({ a, c, wire, 1.f });
				m_renderer.draw_line_desc({ b, c, wire, 1.f });
			}
		}
	}

	const float r = height * .26f;
	const s_pointf north{ x, y - r }, south{ x, y + r }, near_tip{ x - .16f * r, y + .23f * r }, far_tip{ x + .16f * r, y - .39f * r };
	const auto pearl = s_color::from_rgba8(255, 231, 209);
	for (const float sign : { -1.f, 1.f }) {
		const s_pointf side{ x + sign * .82f * r, y - .08f * r };
		const auto edge = sign < 0.f ? vermilion : ember;
		auto facet = edge;
		facet.m_a = sign < 0.f ? .38f : .15f;
		m_renderer.draw_triangle_desc({ north, side, near_tip, facet });
		facet.m_a = .33f;
		m_renderer.draw_line_desc({ side, far_tip, facet, 1.f });
		m_renderer.draw_line_desc({ north, side, edge, 1.5f });
		m_renderer.draw_line_desc({ side, south, vermilion, 1.3f });
		m_renderer.draw_line_desc({ side, near_tip, edge, 1.2f });
	}
	m_renderer.draw_line_desc({ north, near_tip, pearl, 1.4f });
	m_renderer.draw_line_desc({ near_tip, south, ember, 1.3f });
	for (const auto vertex : { north, near_tip, south }) {
		const float d = 2.f;
		m_renderer.draw_quad_desc({ s_rectf::from_edges(vertex.m_x - d, vertex.m_y - d, vertex.m_x + d, vertex.m_y + d), pearl, .78539816f });
	}
}

void c_widgets::character_heading(std::string_view text) {
	const auto item = m_ui->item("character title", ui_role::none, { 0.f, m_ui->metrics().m_row });
	if (!item.m_visible)
		return;
	auto box = item.m_bounds;
	const float x = box.m_left + 15.f, y = (box.m_top + box.m_bottom) * .5f;
	reflection(s_rectf::from_edges(box.m_left - 4.f, y - 17.f, x + 35.f, y + 17.f), s_color::from_rgba8(225, 55, 58, 144));
	const auto pearl = s_color::from_rgba8(255, 241, 229);
	const s_pointf north{ x, y - 11.f }, south{ x, y + 11.f };
	for (const float sign : { -1.f, 1.f }) {
		const s_pointf ray{ x + 11.f * sign, y }, facet{ x + 3.f * sign, y - 3.f };
		m_renderer.draw_triangle_desc({ north, facet, { x, y + 2.f }, sign < 0.f ? pearl : ember });
		m_renderer.draw_triangle_desc({ ray, facet, { x, y + 2.f }, sign < 0.f ? ember : vermilion });
		m_renderer.draw_triangle_desc({ ray, { x, y + 2.f }, { x + 3.f * sign, y + 3.f }, vermilion });
		m_renderer.draw_line_desc({ { x + 4.f * sign, y + 4.f }, south, m_ui->color(ui_color::accent), 1.3f });
		m_renderer.draw_line_desc({ { x + 6.f * sign, y - 5.f }, { x + 8.f * sign, y - 7.f }, ember, 1.4f });
	}
	box.m_left += 34.f;
	const auto size = m_ui->override_metric(&s_ui_metrics::m_text, scaled(box.width() < 132. ? 17.f : 19.f));
	const auto ink = m_ui->override_color(ui_color::text_primary, pearl);
	draw_text(box, text, { .m_color = item.m_enabled ? ui_color::text_primary : ui_color::text_disabled, .m_semibold = true }, item.m_hovered);
}

void c_widgets::parts_rule() {
	const auto item = m_ui->item("parts rule", ui_role::none, { 0.f, 5.f });
	if (!item.m_visible)
		return;
	const auto& box = item.m_bounds;
	const float x = box.m_left + 3.f, y = box.m_top + 2.f;
	m_renderer.draw_quad_desc({ s_rectf::from_edges(x, y, x + 20.f, y + 1.f), vermilion, 0.f, pixel_snap::nearest });
	for (const float d : { 24.f, 29.f })
		m_renderer.draw_line_desc({ { x + d - 1.f, y + 2.f }, { x + d + 1.f, y - 1.f }, d < 29.f ? ember : vermilion, 1.6f });
	reflection(s_rectf::from_edges(x + 33.f, y, box.m_right, y + 1.f), vermilion, true);
}

void c_widgets::section_heading(std::string_view text) {
	const auto item = m_ui->item("section title", ui_role::none, { 0.f, m_ui->metrics().m_row });
	if (!item.m_visible)
		return;
	auto box = item.m_bounds;
	const float x = box.m_left + 4.f, y = (box.m_top + box.m_bottom) * .5f;
	m_renderer.draw_line_desc({ { x - 2.f, y + 5.f }, { x + 2.f, y - 5.f }, vermilion, 2.5f });
	m_renderer.draw_line_desc({ { x + 3.f, y + 5.f }, { x + 5.f, y }, ember, 1.5f });
	box.m_left += 16.f;
	const auto size = m_ui->override_metric(&s_ui_metrics::m_text, box.width() < 74. ? 15.f : m_ui->metrics().m_text_title);
	draw_text(box, text, { .m_color = item.m_enabled ? ui_color::text_primary : ui_color::text_disabled, .m_semibold = true }, item.m_hovered);
}

void c_widgets::studio_heading(std::string_view text) {
	const auto size = m_ui->override_metric(&s_ui_metrics::m_text, m_ui->metrics().m_text_title);
	label(text, { .m_semibold = true });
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
	auto& room = m_rooms.try_emplace(std::string(text), scaled(320.f)).first->second;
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
	const float after = m_cards.end_frame() || m_again ? 0.f : -1.f;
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
	const float tip_padding_x = scaled(10.f), tip_padding_y = scaled(7.f), tip_gap = scaled(4.f);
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
				draw_text(inside(m_item, metrics.m_panel_padding), text, ink);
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

void c_widgets::plate(const s_rectf& bounds, ui_color border, float width, float hover, float press) {
	s_rounded_quad_desc plate;
	plate.m_bounds = bounds;
	plate.m_radii = m_ui->metrics().m_radius_control;
	plate.m_color = blend(blend(m_ui->color(ui_color::surface_control_top), m_ui->color(ui_color::border_button), hover), m_ui->color(ui_color::surface_control_down), press);
	plate.m_bottom_color = m_ui->color(ui_color::surface_inset);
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
	picture.m_tint.m_a = enabled ? 1.f : .45f;
	picture.m_sampling = image_sampling::linear;
	picture.m_snap = pixel_snap::nearest;
	m_ui->renderer().draw_image_desc(picture);
}

s_rectf c_widgets::library_portrait(const s_ui_item& item, const rt_meshtool::s_model_row& row, bool selected) {
	using namespace rt_meshtool;
	const auto& model = row.m_model;
	const auto& manifest = model.m_manifest;
	const auto& box = item.m_bounds;
	const auto color = [this](ui_color role) { return m_ui->color(role); };
	const auto ink = [&](ui_color role) { return item.m_enabled ? role : ui_color::text_disabled; };
	const float hover = item.m_enabled ? item.m_hover : 0.f, press = item.m_enabled ? item.m_press : 0.f;
	s_rounded_quad_desc panel;
	panel.m_bounds = box;
	panel.m_radii = m_ui->metrics().m_radius_container;
	panel.m_snap = pixel_snap::nearest;
	panel.m_color = blend(color(ui_color::surface_control_top), color(ui_color::surface_control_hot_top), hover);
	panel.m_bottom_color = blend(blend(color(ui_color::surface_panel), color(ui_color::surface_control_hot_bottom), hover), color(ui_color::surface_control_down), press);
	panel.m_color = blend(panel.m_color, color(ui_color::surface_control_down), press);
	panel.m_border_color = selected ? color(ink(ui_color::accent)) : blend(color(ui_color::border_control), color(ui_color::border_strong), hover);
	panel.m_border_width = selected ? scaled(2.f) : m_ui->metrics().m_border;
	m_renderer.draw_rounded_quad_desc(panel);

	const float inset = scaled(8.f), portrait_side = scaled(128.f);
	const float height = static_cast<float>(box.height()) - 2.f * inset;
	const float width = std::clamp(static_cast<float>(box.width()) - scaled(168.f), scaled(48.f), scaled(68.f));
	const auto frame = s_rectf::from_extent({ box.m_left + inset, box.m_top + inset }, { width, height });
	const auto preview = std::find_if(manifest.m_files.begin(), manifest.m_files.end(), [](const auto& file) { return file.m_name == card_name; });
	image_handle image{};
	if (preview != manifest.m_files.end() && !preview->m_sha256.empty())
		image = m_cards.get(model.m_folder / "card.png", preview->m_sha256, portrait_side);
	s_rounded_quad_desc mount;
	mount.m_bounds = frame;
	mount.m_radii = m_ui->metrics().m_radius_control;
	mount.m_color = color(image ? ui_color::surface_control_top : ui_color::surface_control_bottom);
	mount.m_bottom_color = color(ui_color::surface_inset);
	mount.m_snap = pixel_snap::nearest;
	m_renderer.draw_rounded_quad_desc(mount);
	if (image) {
		// Portrait from the top half of the square preview; keep the decoder size stable while resizing the rail.
		const auto pixels = m_renderer.image_size(image);
		const float half = pixels.m_x * width / (2.f * portrait_side);
		s_image_desc portrait;
		portrait.m_image = image;
		portrait.m_bounds = frame;
		portrait.m_source = s_rectf::from_edges(pixels.m_x * .5f - half, 0.f, pixels.m_x * .5f + half, pixels.m_y * (height / portrait_side));
		portrait.m_sampling = image_sampling::linear;
		portrait.m_snap = pixel_snap::nearest;
		portrait.m_tint.m_a = item.m_enabled ? 1.f : .45f;
		m_renderer.draw_image_desc(portrait);
	} else {
		const float x = (frame.m_left + frame.m_right) * .5f, y = frame.m_top + height * .5f;
		const auto shade = color(ink(ui_color::text_muted));
		m_renderer.draw_circle_desc({ s_rectf::from_extent({ x - scaled(7.f), y - scaled(14.f) }, { scaled(14.f), scaled(14.f) }), shade });
		mount.m_bounds = s_rectf::from_extent({ x - scaled(13.f), y + scaled(3.f) }, { scaled(26.f), scaled(11.f) });
		mount.m_color = shade;
		mount.m_bottom_color.reset();
		mount.m_radii = { scaled(10.f), scaled(10.f), scaled(2.f), scaled(2.f) };
		m_renderer.draw_rounded_quad_desc(mount);
	}
	return frame;
}

static rt_meshtool::s_message card_status(const rt_meshtool::s_model_row& row) {
	using namespace rt_meshtool;
	if (row.m_model.m_damaged)
		return { message_level::warning, "Damaged" };
	if (row.m_model.m_manifest.m_game_id != game_id::silver_palace)
		return row.m_update ? s_message{ message_level::warning, "Update available" } : s_message{};

	const auto& install = row.m_install;
	if (install.m_presence == sp::presence::partial || install.m_presence == sp::presence::foreign)
		return { message_level::warning, presence_text(install) };
	if (install.m_fit == sp::fit::changed || install.m_fit == sp::fit::unavailable)
		return { message_level::warning, fit_text(install) };
	if (install.m_folder.empty())
		return {};
	return { message_level::note, install.m_presence == sp::presence::absent ? fit_text(install) : presence_text(install) };
}

bool c_widgets::library_card(c_ui_key key, const rt_meshtool::s_model_row& row, bool selected) {
	const auto item = m_ui->item(key, ui_role::button, { 0.f, scaled(84.f) });
	const bool picked = m_ui->button_behavior(item).m_activated;
	if (!item.m_visible)
		return picked;

	const auto& manifest = row.m_model.m_manifest;
	const auto& name = manifest.m_name;
	const auto& character = manifest.m_character.empty() ? manifest.m_character_id : manifest.m_character;
	auto status = card_status(row);
	const auto& box = item.m_bounds;
	const auto frame = library_portrait(item, row, selected);
	const auto ink = [&](ui_color role) { return item.m_enabled ? role : ui_color::text_disabled; };
	const float left = frame.m_right + scaled(8.f), right = box.m_right - scaled(10.f);
	const float room = right - left;
	const auto line = [&](float y, float extra = 0.f) { return s_rectf::from_edges(left, y - scaled(8.5f), right, y + extra + scaled(8.5f)); };
	const auto pointed = [&](const s_rectf& bounds) { return item.m_hovered && bounds.contains(m_renderer.logical_mouse_position()); };
	const s_ui_label_desc title{ .m_color = ink(ui_color::text_primary), .m_semibold = true };
	const s_ui_label_desc detail{ .m_color = ink(ui_color::text_secondary), .m_small = true };

	// Let DirectWrite break long names at cluster boundaries without growing the card.
	const s_text_picture* picture = nullptr;
	const auto style = describe(title);
	s_text_metrics metrics;
	if (room > 0.f && (!is_plain(name) || m_ui->measure(name, title).m_x > room) && m_renderer.get_text_metrics(style, metrics))
		picture = &m_texts.get_lines(name, style, room, 2);
	const float extra = picture && picture->m_image ? (std::max)(picture->m_height - metrics.m_line_height, 0.f) : 0.f;
	const float byline = character.empty() ? 0.f : scaled(18.f);
	const float note = status.m_text.empty() ? 0.f : scaled(17.f);
	const float y = (box.m_top + box.m_bottom - extra - byline - note) * .5f;
	if (picture && picture->m_image) {
		const float top = y + metrics.m_cap_height * .5f - metrics.m_ascent;
		draw_picture(m_renderer, *picture, { snapped(left), snapped(top) }, style.m_color);
		const auto bounds = line(y, extra);
		if (picture->m_cut && ((item.m_show_focus && !item.m_hovered) || pointed(bounds)))
			tip(bounds, name);
	} else {
		draw_text(line(y), name, title, item.m_show_focus || pointed(line(y)));
	}
	if (!character.empty()) {
		const auto bounds = line(y + extra + byline);
		draw_text(bounds, character, detail, pointed(bounds));
	}
	if (!status.m_text.empty()) {
		const auto bounds = line(y + extra + byline + note);
		auto text = detail;
		if (status.m_level == rt_meshtool::message_level::warning) {
			text.m_color = ink(ui_color::status_warning);
			text.m_semibold = true;
			status.m_text.insert(0, "!  ");
		}
		draw_text(bounds, status.m_text, text, pointed(bounds) || (item.m_show_focus && !item.m_hovered && (!picture || !picture->m_cut)));
	}
	if (item.m_show_focus) {
		s_ui_paint ring;
		ring.m_part = ui_part::focus;
		// Leave the selection frame visible even while the focus is on this card.
		const float inset = scaled(3.f);
		ring.m_bounds = s_rectf::from_edges(box.m_left + inset, box.m_top + inset, box.m_right - inset, box.m_bottom - inset);
		m_ui->paint(ring);
	}
	return picked;
}

bool c_widgets::card(c_ui_key key, const std::filesystem::path& file, const std::string& content, std::string_view name, float side) {
	const auto item = m_ui->item(key, ui_role::button, { side, side });
	const bool clicked = m_ui->button_behavior(item).m_activated;
	m_ui->tooltip("Open preview");
	if (!item.m_visible)
		return clicked;

	const auto image = content.empty() ? image_handle() : m_cards.get(file, content, side - 2.f * m_ui->metrics().m_border);
	plate(item.m_bounds, item.m_hovered ? ui_color::accent : ui_color::border_control, m_ui->metrics().m_border, item.m_hover, item.m_press);
	if (image) {
		image_in(item.m_bounds, image, m_ui->metrics().m_border, item.m_enabled);
	} else if (!name.empty()) {
		s_ui_label_desc letter;
		letter.m_align = ui_align::center;
		letter.m_semibold = true;
		letter.m_color = ui_color::text_muted;
		size_t end = 1;
		while (end < name.size() && (static_cast<unsigned char>(name[end]) & 0xc0) == 0x80)
			++end;
		draw_text(item.m_bounds, name.substr(0, end), letter);
	}
	if (item.m_show_focus) {
		s_ui_paint ring;
		ring.m_part = ui_part::focus;
		ring.m_bounds = item.m_bounds;
		m_ui->paint(ring);
	}
	return clicked;
}

void c_widgets::thumbnail(const s_ui_item& item, image_handle image, bool waiting, std::string_view why, const s_rectf* crop) {
	const float border = m_ui->metrics().m_border;
	const auto& bounds = crop ? *crop : item.m_bounds;
	plate(bounds, item.m_hovered ? ui_color::border_strong : ui_color::border_control, border, item.m_hover, item.m_press);
	if (image) {
		if (crop)
			m_renderer.push_clip_rect_f(s_rectf::from_edges(bounds.m_left + border, bounds.m_top + border, bounds.m_right - border, bounds.m_bottom - border));
		image_in(item.m_bounds, image, border, item.m_enabled);
		if (crop)
			m_renderer.pop_clip_rect();
	} else {
		const s_ui_label_desc text{ .m_color = ui_color::text_secondary, .m_align = ui_align::center, .m_small = true };
		const auto caption = waiting ? "Loading" : "No image";
		if (m_ui->measure(caption, text).m_x + 2.f * border <= bounds.width())
			draw_text(bounds, caption, text);
		else if (!waiting)
			draw_text(bounds, "!", text);
	}
	if (!why.empty())
		m_ui->tooltip(why);
}

float c_widgets::option_card_height(float width) const {
	return width + m_ui->metrics().m_row - scaled(3.f);
}

bool c_widgets::option_card(const s_ui_item& item, const s_option_card& card, float width) {
	const auto& metrics = m_ui->metrics();
	const bool picked = m_ui->button_behavior(item).m_activated;
	if (!item.m_visible)
		return picked;
	s_ui_label_desc name;
	name.m_small = true;
	name.m_align = ui_align::center;
	name.m_semibold = card.m_chosen;

	const auto square = s_rectf::from_extent({ item.m_bounds.m_left, item.m_bounds.m_top }, { width, width });
	const auto rim = card.m_chosen ? ui_color::accent : item.m_hovered ? ui_color::border_strong : ui_color::border_control;
	plate(square, rim, card.m_chosen ? scaled(2.f) : metrics.m_border, item.m_hover, item.m_press);
	image_in(square, card.m_image, scaled(4.f), item.m_enabled);
	if (item.m_show_focus) {
		s_ui_paint ring;
		ring.m_part = ui_part::focus;
		const float inset = scaled(3.f);
		ring.m_bounds = s_rectf::from_edges(square.m_left + inset, square.m_top + inset, square.m_right - inset, square.m_bottom - inset);
		m_ui->paint(ring);
	}

	auto line = item.m_bounds;
	line.m_top = square.m_bottom + scaled(3.f);
	name.m_color = !item.m_enabled ? ui_color::text_disabled : card.m_chosen ? ui_color::text_primary : ui_color::text_secondary;
	const bool point = item.m_hovered || item.m_show_focus;
	const bool explain = point && card.m_failed && !card.m_why.empty();
	draw_text(line, card.m_name, name, point && !explain);
	if (explain) {
		const float room = static_cast<float>(line.width());
		const bool cut = is_plain(card.m_name) ? m_ui->measure(card.m_name, name).m_x > room : m_texts.get(card.m_name, describe(name), room, false).m_cut;
		if (cut)
			tip(item.m_bounds, std::string(card.m_name) + ". " + std::string(card.m_why));
		else
			tip(item.m_bounds, card.m_why);
	}
	return picked;
}

void c_widgets::picture_plate(const s_rectf& bounds, image_handle image, bool waiting, std::string_view why, float zoom, s_pointf offset, bool fitted) {
	if (bounds.empty())
		return;
	auto& renderer = m_ui->renderer();
	renderer.push_clip_rect_f(s_rectf::from_edges(snapped(bounds.m_left), snapped(bounds.m_top), snapped(bounds.m_right), snapped(bounds.m_bottom)));
	if (image) {
		// Match the target size requested by draw_canvas. GPU views already fade at resolve.
		const float extent = static_cast<float>((std::min)(bounds.width(), bounds.height()));
		const float side = snapped((std::max)(extent - 8.f, 0.f) * zoom);
		const float left = snapped((bounds.m_left + bounds.m_right - side) * .5f + offset.m_x * extent);
		const float top = snapped((bounds.m_top + bounds.m_bottom - side) * .5f + offset.m_y * extent);
		const auto frame = s_rectf::from_extent({ left, top }, { side, side });
		if (fitted && m_studio && side > 0.f) {
			// The camera fits 94% of the target. Keep the penumbra inside the remaining air.
			s_image_desc shadow;
			shadow.m_image = m_studio;
			shadow.m_tint = s_color::from_rgba8(0, 0, 0);
			shadow.m_source = s_rectf::from_edges(0.f, studio_height, studio_width, studio_height + shadow_height);
			shadow.m_bounds = s_rectf::from_extent({ left + .24f * side, top + .936f * side }, { .52f * side, .064f * side });
			shadow.m_sampling = image_sampling::linear;
			renderer.draw_image_desc(shadow);
		}
		image_in(frame, image, 0.f, true);
		if (zoom != 1.f || offset.m_x != 0.f || offset.m_y != 0.f)
			feather(bounds, frame);
		renderer.pop_clip_rect();
		return;
	}

	s_ui_label_desc text;
	text.m_small = true;
	text.m_align = ui_align::center;
	text.m_color = ui_color::text_primary;
	const std::string_view shown = waiting || m_cards.loading_large() ? "Drawing the preview..." : why.empty() ? "No preview available" : why;
	const float padding = scaled(12.f);
	const float room = static_cast<float>(bounds.width()) - 2.f * padding;
	if (!is_plain(shown)) {
		const auto style = describe(text);
		const auto& picture = m_texts.get(shown, style, room, true);
		draw_picture(renderer, picture, { snapped((bounds.m_left + bounds.m_right - picture.m_width) * .5f),
			snapped((bounds.m_top + bounds.m_bottom - picture.m_height) * .5f) }, style.m_color);
		renderer.pop_clip_rect();
		return;
	}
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
	const float height = m_ui->metrics().m_text_small + scaled(6.f);
	float top = (bounds.m_top + bounds.m_bottom - height * static_cast<float>(lines.size())) * 0.5f;
	for (const auto& line : lines) {
		draw_text(s_rectf::from_edges(bounds.m_left + padding, top, bounds.m_right - padding, top + height), line, text);
		top += height;
	}
	renderer.pop_clip_rect();
}
