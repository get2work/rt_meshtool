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

	static constexpr const char* keys[] = { "", "about", "replace", "remove", "close", "source", "remove preset", "publish", "discard", "discard draft", "uninstall all" };
	if (m_wanted != dialog::none && m_open == dialog::none) {
		m_open = std::exchange(m_wanted, dialog::none);
		if (m_open == dialog::remove)
			m_pending_installation = installation_revision();
		m_ui->open_popup(keys[static_cast<size_t>(m_open)]);
	}
	if (m_open == dialog::none)
		return;

	s_ui_popup_desc desc;
	desc.m_modal = true;
	const float wide = m_open == dialog::about ? 680.f : (std::max)(question_width, m_widgets->scaled(question_width));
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
	case dialog::uninstall_all: {
		if (!silver_palace() || status.m_game_state != game_state::found || status.locked() || status.m_ask_replace || status.m_managing || status.m_refreshing_models ||
			installation_revision() != m_pending_installation) {
			m_ui->close_popup();
			break;
		}
		const auto off = m_ui->disabled(!m_focused || m_covered);
		draw_question("Remove all model files placed by Mesh Tool in the game folder? Your library stays intact.",
			"Cancel", "Remove all", action::none, { action::uninstall_all }, true);
		break;
	}
	case dialog::source:
	case dialog::remove: {
		// the list can have changed meanwhile
		const auto& models = status.m_models;
		const auto model = std::find_if(models.begin(), models.end(), [this](const s_model_row& row) { return row.m_model.m_folder == m_pending_model; });
		if (model == models.end() || revision(model->m_model) != m_pending_revision) {
			m_ui->close_popup();
			break;
		}
		int index = static_cast<int>(model - models.begin());
		const auto& manifest = model->m_model.m_manifest;
		if (was == dialog::remove) {
			const bool sp_model = manifest.m_game_id == game_id::silver_palace;
			if (status.locked() || status.m_ask_replace || status.m_managing || status.m_refreshing_models || sp_model != silver_palace() ||
				(sp_model && (status.m_game_state != game_state::found || installation_revision() != m_pending_installation))) {
				m_ui->close_popup();
				break;
			}
			const auto off = m_ui->disabled(!m_focused || m_covered);
			const auto detail = !sp_model ? " Your source mod stays." : model->m_install.m_can_remove ?
				" Mesh Tool will remove its files from the game folder first." : "";
			draw_question("Delete \"" + manifest.m_name + "\" from the library?" + detail,
				"Cancel", "Delete from library", action::none, { action::remove, index }, true);
			break;
		}
		if (status.locked() || status.m_ask_replace || !m_game || silver_palace() || manifest.m_game_id != game_id::genshin) {
			m_ui->close_popup();
			break;
		}
		const bool grouped = !m_pending_group.empty();
		const auto& groups = status.m_model_groups;
		const auto group = std::find_if(groups.begin(), groups.end(), [&](const s_model_group& item) {
			return std::find(item.m_indices.begin(), item.m_indices.end(), index) != item.m_indices.end();
		});
		if (grouped != (group != groups.end()) || (grouped && (group->m_id != m_pending_group || (!m_pending_member && group->m_indices.front() != index)))) {
			m_ui->close_popup();
			break;
		}
		const int member = grouped && m_pending_member ? index : -1;
		if (grouped)
			index = static_cast<int>(group - groups.begin());
		s_ui_label_desc question;
		question.m_wrap = true;
		m_widgets->label("To edit \"" + (grouped ? group->m_name : manifest.m_name) + "\", choose the original mod archive or folder.", question);
		m_ui->space(8.f);
		const auto off = m_ui->disabled(!m_focused || m_covered);
		const auto row = m_ui->row("answers", { s_ui_track::flex(), s_ui_track::content(84.f), s_ui_track::content(84.f), s_ui_track::content(100.f) });
		m_ui->space(0.f);
		if (button("cancel", "Cancel", action::none))
			m_ui->close_popup();
		if (button("folder", "Mod folder", action::none)) {
			answer(grouped ? action::edit_group_folder : action::edit_model_folder, index, member);
			m_ui->close_popup();
		}
		if (button("zip", "Choose archive", action::none, true)) {
			answer(grouped ? action::edit_group_zip : action::edit_model_zip, index, member);
			m_ui->close_popup();
		}
		break;
	}
	case dialog::remove_preset: {
		const auto& presets = m_form->m_wardrobe.m_presets;
		const auto it = std::find_if(presets.begin(), presets.end(), [this](const auto& preset) { return preset.m_id == m_pending_preset; });
		if (status.locked() || !status.m_wardrobe_available || m_pending_serial != m_mod_serial || it == presets.end()) {
			m_ui->close_popup();
			break;
		}
		const auto target = "#" + std::to_string(it - presets.begin() + 1) + " \"" + it->m_name + "\"";
		draw_question("Remove " + target + " from the draft and all its contexts? The library will not change until you publish.",
			"Cancel", "Remove", action::none, { action::preset_remove, static_cast<int>(it - presets.begin()) }, true);
		break;
	}
	case dialog::discard_draft: {
		if (!can_discard_draft() || m_pending_serial != m_mod_serial || m_pending_page_serial != m_page_serial) {
			m_ui->close_popup();
			break;
		}
		const auto off = m_ui->disabled(!m_focused || m_covered);
		draw_question("Discard all unsaved wardrobe edits? This restores the previous draft without changing the library.",
			"Cancel", "Discard edits", action::none, { action::wardrobe_discard_draft }, true);
		break;
	}
	case dialog::publish:
	case dialog::discard: {
		if (!m_reviewing) {
			m_ui->close_popup();
			break;
		}
		const bool publish = was == dialog::publish;
		const auto removals = status.m_wardrobe_removal_count;
		const auto question = publish ? "Publishing \"" + m_form->m_wardrobe.m_name + "\" will remove " + std::to_string(removals) +
			" previously exported " + (removals == 1 ? "model" : "models") + " from the library." :
			"Discard this staged export? The library will not change.";
		draw_question(question, "Back to review", publish ? "Publish & remove" : "Discard", action::none,
			{ publish ? action::wardrobe_publish : action::wardrobe_discard }, true);
		break;
	}
	case dialog::close:
		if (!status.locked())
			m_ui->close_popup(); // it has ended on its own
		if (m_reviewing)
			draw_question("Discard this staged export and close?", "Keep reviewing", "Discard and close", action::stay, { action::stop_and_close }, true);
		else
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
	const float height = std::clamp(m_ui->renderer().target_size().m_y - 100.f - m_ui->metrics().m_tab_bar - control_pitch(), 120.f, 340.f);
	if (const auto area = m_ui->scroll_area(m_about_tab, height)) {
		s_ui_label_desc text, small_text;
		text.m_wrap = small_text.m_wrap = true;
		small_text.m_small = true;
		small_text.m_color = text.m_color = ui_color::text_secondary;
		if (m_about_tab == 0) {
			s_ui_label_desc title;
			title.m_semibold = true;
			m_ui->label("rt_meshtool " + std::string(version()) + (commit().empty() ? "" : ", " + std::string(commit())), title);
			m_ui->label("Converts Genshin Impact character mods and rigged Silver Palace .glb models. Add finished Silver Palace sets directly, or preview .uasset and .fbx files. Open a folder or a .zip, .7z or .rar archive.", text);
			m_ui->label("Source: https://github.com/get2work/rt_meshtool", text);
			m_ui->label("GPL-3.0, no warranty. You may use, share and change this program under the terms of that licence.", text);
			m_ui->label(sp_unproven_text, text);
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
