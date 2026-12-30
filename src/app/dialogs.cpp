// SPDX-License-Identifier: GPL-3.0-or-later
// the questions of the page, and what it says about itself
#include "app/page.h"

#include <algorithm>

#include "app/resource.h"
#include "app/shell.h"
#include "core/version.h"
#include "session/texts.h"

using namespace fgui;
using namespace rt_meshtool;

static constexpr float question_width = 456.f;

void c_page::draw_dialogs() {
	const auto& status = *m_status;
	if (status.m_ask_replace && m_open != dialog::replace)
		m_wanted = dialog::replace;

	static constexpr const char* keys[] = { "", "about", "replace", "remove", "close" };
	if (m_wanted != dialog::none && m_open == dialog::none) {
		m_open = std::exchange(m_wanted, dialog::none);
		m_ui->open_popup(keys[static_cast<size_t>(m_open)]);
	}
	if (m_open == dialog::none)
		return;

	s_ui_popup_desc desc;
	desc.m_modal = true;
	const float wide = m_open == dialog::about ? 680.f : question_width;
	desc.m_width = (std::min)(wide, m_ui->renderer().target_size().m_x - 32.f);
	const auto padding = m_ui->override_metric(&s_ui_metrics::m_panel_padding, 16.f);
	const auto popup = m_ui->popup(keys[static_cast<size_t>(m_open)], desc);
	const auto was = m_open;
	if (!popup) { // closed, also by Escape. an answer was given in the frame before
		m_open = dialog::none;
		if (was == dialog::replace && status.m_ask_replace)
			answer(action::keep);
		return;
	}

	switch (was) {
	case dialog::about:
		draw_about();
		break;
	case dialog::replace:
		if (!status.m_ask_replace)
			m_ui->close_popup();
		draw_question("\"" + m_form->m_name + "\" already exists. Replace it?", "Cancel", "Replace", action::keep, { action::replace });
		break;
	case dialog::remove: {
		// the list can have changed meanwhile
		const auto& models = status.m_models;
		const auto model = std::find_if(models.begin(), models.end(), [this](const s_model_row& row) { return row.m_model.m_folder == m_removing; });
		if (model == models.end() || revision(model->m_model) != m_removing_revision) {
			m_ui->close_popup();
			break;
		}
		draw_question("Remove \"" + model->m_model.m_manifest.m_name + "\"? Your mod file stays.", "Cancel", "Remove", action::none,
			{ action::remove, static_cast<int>(model - models.begin()) });
		break;
	}
	case dialog::close:
		if (!status.locked())
			m_ui->close_popup(); // it has ended on its own
		draw_question("A model is being converted. Stop and close?", "Keep going", "Stop and close", action::stay, { action::stop_and_close }, true);
		break;
	default:
		break;
	}
}

void c_page::draw_question(const std::string& text, const char* no, const char* yes, action answer_no, s_action answer_yes, bool suggest_no) {
	s_ui_label_desc question;
	question.m_wrap = true;
	m_widgets->label(text, question);
	m_ui->space(8.f); // the answers are no more of the text
	const auto row = m_ui->row("answers", { s_ui_track::flex(), s_ui_track::content(84.f), s_ui_track::content(84.f) });
	m_ui->space(0.f);
	if (button("no", no, answer_no, suggest_no))
		m_ui->close_popup();
	if (button("yes", yes, action::none, !suggest_no)) {
		m_answer = answer_yes;
		m_ui->close_popup();
	}
}

void c_page::draw_about() {
	m_ui->tabs("tabs", m_about_tab, { "About", "Licence", "Credits" });
	const float height = std::clamp(m_ui->renderer().target_size().m_y - 200.f, 120.f, 340.f);
	if (const auto area = m_ui->scroll_area(m_about_tab, height)) {
		s_ui_label_desc text, small_text;
		text.m_wrap = small_text.m_wrap = true;
		small_text.m_small = true;
		small_text.m_color = text.m_color = ui_color::text_secondary;
		if (m_about_tab == 0) {
			s_ui_label_desc title;
			title.m_semibold = true;
			m_ui->label("rt_meshtool " + std::string(version()) + (commit().empty() ? "" : ", " + std::string(commit())), title);
			m_ui->label("Converts Genshin Impact character mods into models for your scripts. For Silver Palace, inspect Zen (.uasset), GLB or FBX files offline. For packaged mods, choose a folder or ZIP with matching .utoc and .ucas files. A matching .pak is optional. Cooked mesh previews require supported, self-contained LOD0 data stored inline.", text);
			m_ui->label("Source: https://github.com/get2work/rt_meshtool", text);
			m_ui->label("GPL-3.0, no warranty. You may use, share and change this program under the terms of that licence.", text);
			m_ui->label("Game files and source mods are read only. This app has no Silver Palace converter or game loader.", text);
			m_ui->label("Not affiliated with HoYoverse.", text);
		} else if (m_about_tab == 1) {
			m_ui->label(text_resource(resource_licence), small_text);
		} else {
			if (m_credits.empty())
				m_credits = credits_text(text_resource(resource_credits));
			m_widgets->label(m_credits, small_text);
		}
	}
	m_ui->space(8.f);
	const auto row = m_ui->row("answers", { s_ui_track::flex(), s_ui_track::fixed(84.f) });
	m_ui->space(0.f);
	if (button("close", "Close", action::none))
		m_ui->close_popup();
}
