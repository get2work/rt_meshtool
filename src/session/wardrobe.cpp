// SPDX-License-Identifier: GPL-3.0-or-later
#include "session/session.h"

#include <Windows.h>
#include <algorithm>
#include <system_error>
#include <utility>

#include "core/game/hash.h"
#include "session/texts.h"
#include "system/files.h"
#include "system/wardrobe_catalog.h"
#include "system/wardrobe_plans.h"
#include "system/wardrobe_restore.h"
#include "system/wardrobe_store.h"

namespace fs = std::filesystem;

namespace rt_meshtool {
	namespace {
		bool wardrobe_rows(const s_inspection& found) {
			constexpr size_t counts[]{ 10, 6, 4, 4, 2, 2, 4, 3, 2, 8, 2 };
			if (found.m_variants.size() != std::size(counts) || found.m_variants.front().m_name != "Wardrobe" ||
				!found.m_parts.empty() || !is_id(found.m_character_id) || !is_id(found.m_outfit_id) || found.m_character_id.size() > 64 || found.m_outfit_id.size() > 64)
				return false;
			for (size_t i = 0; i < std::size(counts); ++i) {
				const auto& row = found.m_variants[i];
				if (row.m_options.size() != counts[i] || row.m_default >= counts[i])
					return false;
			}
			return true;
		}

		std::string preset_id(std::string_view name, const std::vector<s_preset_choice>& presets) {
			std::string result;
			for (char c : name) {
				if (result.size() == 64)
					break;
				if (c >= 'A' && c <= 'Z')
					c = static_cast<char>(c + 'a' - 'A');
				if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
					result += c;
				else if (!result.empty() && result.back() != '_')
					result += '_';
			}
			if (!result.empty() && result.back() == '_')
				result.pop_back();
			if (result.empty())
				result = "preset";
			const auto base = result;
			for (int i = 2; std::ranges::find(presets, result, &s_preset_choice::m_id) != presets.end(); ++i) {
				const auto suffix = "_" + std::to_string(i);
				result = base.substr(0, 64 - suffix.size()) + suffix;
			}
			return result;
		}

		bool valid_label(std::string_view name) {
			return name.size() <= 200 && name.find_first_not_of(' ') != name.npos && to_utf8(from_utf8(name)) == name &&
				std::ranges::none_of(name, [](unsigned char c) { return c < 0x20 || c == 0x7f || c == '/' || c == '\\'; });
		}

		s_wardrobe_plan new_wardrobe(const s_inspection& found) {
			if (found.m_character_id == "anastasya" && found.m_outfit_id == "default")
				return { "anastasya_layers", "Anastasya Layers", found.m_character_id, found.m_outfit_id };

			// ':' cannot occur in either id
			const auto key = found.m_character_id + ":" + found.m_outfit_id;
			const auto digest = sha256(byte_view(reinterpret_cast<const uint8_t*>(key.data()), key.size()));
			auto name = found.m_character + " Layers";
			if (found.m_character.empty() || !valid_label(name))
				name = found.m_character_id + " Layers";
			return { "wd_" + digest.substr(0, 60), std::move(name), found.m_character_id, found.m_outfit_id };
		}

		bool needs_transformation(const s_preset_choice& preset) {
			return preset.has_context("honor") || (!preset.m_options.empty() && wardrobe_context(preset.m_options.front()) == "honor");
		}

		constexpr const char* contexts[]{ "everyday", "combat", "swimming", "honor" };

		int preset_state(const s_preset_choice& preset) {
			for (size_t i = 0; i < std::size(contexts); ++i)
				if (preset.has_context(contexts[i]))
					return static_cast<int>(i);
			return -1;
		}

		const s_preset_choice* starting_preset(const s_wardrobe_plan& plan, std::string_view member) {
			const auto normal = plan.m_defaults.find("everyday");
			const bool transforms = !wardrobe_transformation(plan.m_character_id).empty();
			const s_preset_choice* first = nullptr;
			const s_preset_choice* everyday = nullptr;
			for (const auto& choice : plan.m_presets) {
				if (!is_id(choice.m_id) || std::ranges::count(plan.m_presets, choice.m_id, &s_preset_choice::m_id) != 1 ||
					!valid_wardrobe_options(choice.m_options) || preset_state(choice) < 0 || (!transforms && needs_transformation(choice)))
					continue;
				if (!member.empty()) {
					if (choice.m_id == member)
						return &choice;
					continue;
				}
				if (!first || (!first->m_selected && choice.m_selected))
					first = &choice;
				if (!choice.has_context("everyday"))
					continue;
				const bool pinned = normal != plan.m_defaults.end() && normal->second == choice.m_id;
				if (pinned && choice.m_selected)
					return &choice;
				if (!everyday || (!everyday->m_selected && (choice.m_selected || pinned)))
					everyday = &choice;
			}
			return everyday ? everyday : first;
		}

		bool name_taken(const s_wardrobe_plan& plan, const s_preset_choice& choice, bool selected_only = false) {
			const auto name = from_utf8(choice.m_name);
			for (const auto& other : plan.m_presets) {
				if (other.m_id == choice.m_id || (selected_only && !other.m_selected))
					continue;
				if (std::ranges::any_of(choice.m_contexts, [&](const auto& context) { return other.has_context(context); }) &&
					CompareStringOrdinal(name.c_str(), -1, from_utf8(other.m_name).c_str(), -1, TRUE) == CSTR_EQUAL)
					return true;
			}
			return false;
		}

		void default_notes(const s_wardrobe_plan& plan, std::vector<std::string>& notes) {
			const auto add = [&](const char* context, const char* title) {
				const auto first = std::ranges::find_if(plan.m_presets, [&](const auto& preset) {
					return preset.m_selected && preset.has_context(context);
				});
				if (first == plan.m_presets.end())
					return;
				const auto chosen = plan.m_defaults.find(context);
				if (chosen == plan.m_defaults.end() || chosen->second == "@original")
					return;
				const auto preset = std::ranges::find(plan.m_presets, chosen->second, &s_preset_choice::m_id);
				if (preset != plan.m_presets.end() && !preset->m_selected) {
					const std::string fallback = std::string_view(context) == "honor" ? "the original outfit" : first->m_name;
					notes.push_back(std::string(title) + ": the chosen default is unchecked. Export default: " + fallback + ".");
				}
			};
			add("everyday", "Normal");
			add("combat", "Combat");
			add("swimming", "Swimming");
			if (!wardrobe_transformation(plan.m_character_id).empty())
				add("honor", "Transformation");
		}

		void reset_message(s_status& status) {
			status.m_progress = {};
			status.m_convert_message = {};
			status.m_wardrobe_step = wardrobe_step::none;
			status.m_convert_state = convert_state::idle;
			status.m_details.clear();
			status.m_notes.clear();
			status.m_wardrobe_bytes = 0;
			status.m_wardrobe_notes.clear();
			status.m_wardrobe_removal_count = 0;
		}

		void failed(s_status& status, std::string text) {
			status.m_wardrobe_step = wardrobe_step::none;
			status.m_convert_state = convert_state::failed;
			status.m_convert_message = { message_level::error, std::move(text) };
		}

		std::string problem_text(const s_problem& problem) {
			if (!problem.m_text.empty())
				return problem.m_text;
			return problem.m_detail.empty() ? std::string(kind_name(problem.m_kind)) : without_paths(problem.m_detail);
		}
	}

	void c_session::clear_wardrobe() {
		m_review.reset();
		m_status.m_wardrobe_review = false;
		m_status.m_wardrobe_step = wardrobe_step::none;
		m_status.m_wardrobe_available = false;
		m_status.m_draft_dirty = false;
		m_unsaved_export.reset();
		m_status.m_editing_group = false;
		m_status.m_wardrobe_bytes = 0;
		m_status.m_wardrobe_notes.clear();
		m_status.m_wardrobe_removal_count = 0;
		m_clean_wardrobe = {};
		m_restore_failed = false;
		m_recovered_wardrobe = false;
		m_draft_root.clear();
		m_emptied_wardrobe = false;
		m_form.m_wardrobe = {};
		m_form.m_preset_name.clear();
	}

	bool c_session::dirty_wardrobe() const {
		return m_status.m_wardrobe_available && (m_emptied_wardrobe || m_form.m_wardrobe != m_clean_wardrobe);
	}

	void c_session::load_wardrobe(std::string_view group) {
		const auto& found = m_status.m_inspection;
		if (selected_game_id() != game_id::genshin || !game() || m_status.m_mod_state != mod_state::ready || !wardrobe_rows(found))
			return;
		const bool pending = dirty_wardrobe();
		reset_message(m_status);
		m_status.m_wardrobe_available = true;
		const auto root = m_status.m_scripts.m_state == folder_state::good ? models() : fs::path();
		s_problem problem;
		auto saved = root.empty() ? std::nullopt : load_wardrobe_plan(root, found, problem);
		// drafts share a character/outfit slot, but published wardrobes have independent IDs
		const bool recovering = !root.empty() && (!saved || (!group.empty() && saved->m_id != group)) &&
			problem.m_text.empty() && problem.m_detail.empty();
		if (recovering)
			saved = restore_wardrobe(root, found, problem, group);
		// never replace a published wardrobe with a partial recovery or an unrelated unsaved draft
		m_restore_failed = !problem.m_text.empty() || !problem.m_detail.empty();
		if (pending) {
			if (saved && *saved != m_form.m_wardrobe && (root != m_draft_root || *saved != m_clean_wardrobe)) {
				m_restore_failed = recovering;
				m_status.m_convert_message = { message_level::warning, "Kept your unsaved presets. This folder has a different wardrobe. Save in a different folder or reopen the mod to load it." };
			} else
				m_status.m_convert_message = { message_level::note, "Kept your unsaved presets. Choose Save draft to keep them in this folder." };
		} else {
			try {
				m_recovered_wardrobe = recovering && saved.has_value();
				m_clean_wardrobe = saved ? std::move(*saved) : new_wardrobe(found);
			} catch (const c_data_error&) {
				return failed(m_status, "Could not create a wardrobe ID. Reopen the mod to try again.");
			}
			m_draft_root = root;
			m_form.m_wardrobe = m_clean_wardrobe;
		}
		if (!problem.m_text.empty() || !problem.m_detail.empty())
			failed(m_status, problem_text(problem));
	}

	std::string c_session::save_draft(const s_wardrobe_plan& plan) {
		const auto root = models();
		const c_library_lock writer(root);
		if (!writer)
			return "The models folder is busy or inaccessible. Try Save draft again later.";
		const auto& found = m_status.m_inspection;
		s_problem problem;
		const auto saved = load_wardrobe_plan(root, found, problem);
		if (!problem.m_text.empty() || !problem.m_detail.empty())
			return problem_text(problem);
		if (saved && *saved != plan && (saved->m_id != plan.m_id || root != m_draft_root || *saved != m_clean_wardrobe))
			return "This folder has a different draft. Nothing was overwritten. Save in a different folder or reopen the mod to load the saved draft.";
		if (!save_wardrobe_plan(root, plan, found, problem))
			return problem_text(problem);
		m_draft_root = root;
		m_clean_wardrobe = plan;
		m_status.m_draft_dirty = false;
		m_recovered_wardrobe = false;
		m_emptied_wardrobe = false;
		return {};
	}

	void c_session::finish_edit(bool restore) {
		if (restore) {
			m_form.m_mod = m_edit->m_before.m_mod;
			m_form.m_name = std::move(m_edit->m_before.m_name);
			m_form.m_preset_name = std::move(m_edit->m_before.m_preset_name);
			m_form.m_options = std::move(m_edit->m_before.m_options);
			m_form.m_wardrobe_state = m_edit->m_before.m_wardrobe_state;
		}
		m_edit.reset();
		m_status.m_editing_preset.clear();
		m_status.m_editing_model.clear();
	}

	void c_session::take_edit(s_relink link) {
		const auto& model = link.m_model;
		const auto& manifest = model->m_manifest;
		const auto& found = m_status.m_inspection;
		auto options = linked_options(manifest, found);
		if (!options || !found.m_parts.empty())
			return failed(m_status, "This mod does not match the saved character, outfit or choices. Choose the original mod to edit this model.");
		const auto root = models();
		const auto catalog = model_wardrobes(root);
		if (!catalog || model->m_folder.parent_path() != root / manifest.m_character_id)
			return failed(m_status, "Could not verify the model folder or wardrobe catalog. Refresh the list and try again.");
		const auto folder = to_text(model->m_folder.filename());
		for (const auto& wardrobe : catalog->m_wardrobes) {
			if (wardrobe.m_character_id != manifest.m_character_id)
				continue;
			for (const auto& ref : wardrobe.m_presets) {
				if (_stricmp(ref.m_model.c_str(), folder.c_str()) != 0)
					continue;
				const auto& plan = m_form.m_wardrobe;
				if (!link.m_group.empty()) {
					s_problem problem;
					const auto published = restore_wardrobe(root, found, problem, link.m_group);
					if (!published)
						return failed(m_status, problem.m_text.empty() ? "The published wardrobe changed. Refresh the list and try again." : problem_text(problem));
					if (!m_status.m_wardrobe_available || m_restore_failed || link.m_group != wardrobe.m_id || published->m_id != link.m_group ||
						plan.m_id != link.m_group || plan.m_character_id != published->m_character_id || plan.m_outfit_id != published->m_outfit_id ||
						ref.m_name != manifest.m_name || ref.m_model != folder)
						return failed(m_status, "This draft does not match the published wardrobe. Check the saved draft and reopen the mod.");
					std::string_view member;
					if (!link.m_member.empty()) {
						const auto selected = std::ranges::find_if(wardrobe.m_presets, [&](const auto& item) {
							return model->m_folder.parent_path() / item.m_model == link.m_member;
						});
						if (selected == wardrobe.m_presets.end() ||
							std::ranges::find(published->m_presets, selected->m_id, &s_preset_choice::m_id) == published->m_presets.end())
							return failed(m_status, "The selected model changed. Refresh the list and try again.");
						member = selected->m_id;
					}
					const auto* choice = starting_preset(plan, member);
					if (!choice)
						return failed(m_status, "No matching preset is available in this draft. Check the wardrobe before editing.");
					reset_message(m_status);
					m_form.m_options.assign(choice->m_options.begin(), choice->m_options.end());
					m_form.m_wardrobe_state = preset_state(*choice);
					m_status.m_editing_group = true;
					return;
				}
				const auto preset = std::ranges::find(plan.m_presets, ref.m_id, &s_preset_choice::m_id);
				if (!m_status.m_wardrobe_available || m_restore_failed || wardrobe.m_id != plan.m_id ||
					wardrobe.m_outfit_id != manifest.m_outfit_id || ref.m_name != manifest.m_name || ref.m_model != folder ||
					folder != wardrobe_model_id(wardrobe.m_id, ref.m_id) || preset == plan.m_presets.end())
					return failed(m_status, "This published preset does not match the current draft. Check the wardrobe before editing.");
				return wardrobe_action(action::preset_edit, static_cast<int>(preset - plan.m_presets.begin()));
			}
		}
		if (!link.m_group.empty())
			return failed(m_status, "This wardrobe is no longer in the catalog. Refresh the list and try again.");
		// find_place also reserves deterministic wardrobe folders with a missing catalog.
		const auto place = find_place(root, manifest.m_character_id, manifest.m_name);
		if (!place.m_taken || place.m_folder != model->m_folder)
			return failed(m_status, "This model is reserved, missing or ambiguous. Check its wardrobe and refresh the list.");
		reset_message(m_status);
		m_edit = s_edit{ m_form, m_mod_serial, model };
		m_status.m_editing_model = model->m_folder;
		m_form.m_options = std::move(*options);
		m_form.m_name = manifest.m_name;
		if (m_status.m_wardrobe_available && !m_form.m_options.empty()) {
			const auto context = wardrobe_context(static_cast<uint32_t>(m_form.m_options.front()));
			m_form.m_wardrobe_state = context == "swimming" ? 2 : context == "honor" ? 3 : 0;
		}
	}

	void c_session::wardrobe_action(action kind, int index) {
		if (m_check == check_state::closing || m_status.m_update_restart || m_status.m_ask_replace || m_worker.busy())
			return;
		if (m_review) {
			if (kind == action::wardrobe_discard)
				discard_wardrobe(false);
			else if (!current_wardrobe(*m_review))
				discard_wardrobe(true);
			else if (kind == action::wardrobe_publish)
				start_wardrobe(true);
			return;
		}
		if (m_status.locked() || selected_game_id() != game_id::genshin || !game() || m_status.m_mod_state != mod_state::ready)
			return;
		if (kind == action::wardrobe_discard_draft) {
			if (m_edit || !dirty_wardrobe())
				return;
			m_form.m_wardrobe = m_clean_wardrobe;
			m_emptied_wardrobe = false;
			m_status.m_draft_dirty = false;
			reset_message(m_status);
			m_status.m_convert_message = { message_level::note, "Unsaved draft changes discarded. The library has not changed." };
			return;
		}
		if (kind == action::edit_cancel && !m_edit && m_status.m_editing_group) {
			m_status.m_editing_group = false;
			return;
		}
		const bool applying = kind == action::edit_apply;
		if (m_edit) {
			if (kind == action::edit_cancel) {
				finish_edit(true);
				return reset_message(m_status);
			}
			if (!applying)
				return;
			reset_message(m_status);
			if (m_edit->m_serial != m_mod_serial || m_form.m_mod != m_edit->m_before.m_mod)
				return failed(m_status, "The mod changed. Cancel this edit and open it again.");
			if (m_edit->m_model) {
				if (!valid_label(m_form.m_name))
					return failed(m_status, "Enter a model name of up to 200 bytes without slashes or control characters.");
				const auto& rows = m_status.m_inspection.m_variants;
				if (rows.size() != m_form.m_options.size())
					return failed(m_status, "Choose a valid option in every row.");
				for (size_t i = 0; i < rows.size(); ++i)
					if (m_form.m_options[i] < 0 || static_cast<size_t>(m_form.m_options[i]) >= rows[i].m_options.size())
						return failed(m_status, "Choose a valid option in every row.");
				return request_conversion();
			}
			const auto& plan = m_form.m_wardrobe;
			const auto& id = m_status.m_editing_preset;
			if (plan.m_id != m_edit->m_before.m_wardrobe.m_id || std::ranges::count(plan.m_presets, id, &s_preset_choice::m_id) != 1)
				return failed(m_status, "The preset changed. Cancel this edit and choose the preset again.");
			const auto& before = m_edit->m_before.m_wardrobe.m_presets;
			const auto original = std::ranges::find(before, id, &s_preset_choice::m_id);
			const auto target = std::ranges::find(plan.m_presets, id, &s_preset_choice::m_id);
			if (original == before.end() || original->m_name != target->m_name || original->m_options != target->m_options)
				return failed(m_status, "The preset changed. Cancel this edit and choose the preset again.");
			index = static_cast<int>(target - plan.m_presets.begin());
			kind = action::preset_update;
		}
		if (m_restore_failed)
			return failed(m_status, "Could not safely load this wardrobe. Check the draft and published models, then reopen the mod or choose another scripts folder.");
		if (!m_status.m_wardrobe_available)
			return;

		auto& plan = m_form.m_wardrobe;
		auto& presets = plan.m_presets;
		switch (kind) {
		case action::preset_update:
		case action::preset_preview:
		case action::preset_edit:
		case action::preset_remove:
			if (index < 0 || static_cast<size_t>(index) >= presets.size())
				return;
			break;
		case action::preset_save:
		case action::wardrobe_save:
		case action::wardrobe_prepare: break;
		default: return;
		}
		reset_message(m_status);
		const auto& found = m_status.m_inspection;
		if (plan.m_character_id != found.m_character_id || plan.m_outfit_id != found.m_outfit_id ||
			(m_status.m_editing_group && plan.m_id != m_clean_wardrobe.m_id))
			return failed(m_status, "These presets do not belong to this mod. Open it again.");
		const bool transformation = !wardrobe_transformation(found.m_character_id).empty();
		if (kind == action::wardrobe_save || kind == action::wardrobe_prepare) {
			if (m_status.m_scripts.m_state != folder_state::good)
				return failed(m_status, "Choose the scripts folder first.");
			if (!valid_label(plan.m_name))
				return failed(m_status, "Enter a wardrobe name of up to 200 bytes without slashes or control characters.");
			if (presets.size() > wardrobe_max_presets)
				return failed(m_status, "A wardrobe can have up to 64 presets.");
			const bool preparing = kind == action::wardrobe_prepare;
			for (const auto& preset : presets) {
				if (preparing && !preset.m_selected)
					continue;
				if (preparing && !transformation && needs_transformation(preset))
					return failed(m_status, preset.m_name + ": Transformation is unavailable for this character. Uncheck Export or remove this preset.");
				if (name_taken(plan, preset, preparing))
					return failed(m_status, preset.m_name + ": choose different names for presets that share a context.");
			}
			if (preparing)
				return start_wardrobe(false);
			if (auto error = save_draft(plan); !error.empty())
				return failed(m_status, std::move(error));
			m_status.m_convert_message = { message_level::good, "Draft saved. No models were published." };
			return;
		}
		if (kind == action::preset_remove) {
			std::erase_if(plan.m_defaults, [&](const auto& entry) { return entry.second == presets[index].m_id; });
			presets.erase(presets.begin() + index);
			m_emptied_wardrobe = presets.empty();
			m_status.m_draft_dirty = dirty_wardrobe();
			m_status.m_convert_message = { message_level::note, "Preset removed from the draft." };
			return;
		}
		const bool editing = kind == action::preset_update;
		const bool preview = kind == action::preset_preview || kind == action::preset_edit;
		if ((editing || preview) && !transformation && needs_transformation(presets[index]))
			return failed(m_status, "Transformation is unavailable for this character. Uncheck Export or remove this preset.");
		if (preview) {
			const auto& choice = presets[index];
			const int state = preset_state(choice);
			if (state < 0 || !valid_wardrobe_options(choice.m_options))
				return failed(m_status, "This preset has invalid options.");
			if (kind == action::preset_edit) {
				if (!is_id(choice.m_id) || std::ranges::count(presets, choice.m_id, &s_preset_choice::m_id) != 1)
					return failed(m_status, "This preset needs a unique ID.");
				m_edit = s_edit{ m_form, m_mod_serial };
				m_status.m_editing_preset = choice.m_id;
			}
			m_form.m_options.assign(choice.m_options.begin(), choice.m_options.end());
			m_form.m_wardrobe_state = state;
			m_form.m_preset_name = choice.m_name;
			return;
		}

		auto choice = editing ? presets[index] : s_preset_choice{};
		choice.m_name = m_form.m_preset_name;
		choice.m_name.erase(0, choice.m_name.find_first_not_of(' '));
		choice.m_name.erase(choice.m_name.find_last_not_of(' ') + 1);
		if (editing && !applying && choice.m_name.empty())
			choice.m_name = presets[index].m_name;
		if (!valid_label(choice.m_name))
			return failed(m_status, "Enter a preset name of up to 200 bytes without slashes or control characters.");
		choice.m_options.assign(m_form.m_options.begin(), m_form.m_options.end());
		if (!valid_wardrobe_options(choice.m_options))
			return failed(m_status, "Choose a valid option in every row.");
		const auto suggested = wardrobe_context(choice.m_options.front());
		if (!transformation && suggested == "honor")
			return failed(m_status, "Transformation is unavailable for this character. Choose a Normal or Swimming look instead.");
		if (!editing) {
			const int state = m_form.m_wardrobe_state;
			// Restored tabs can use a source slot normally suggested for another context.
			const bool assigned = state >= 0 && static_cast<size_t>(state) < std::size(contexts) && (state != 3 || transformation) &&
				(m_status.m_editing_group || std::ranges::any_of(presets, [&](const auto& preset) {
					return preset.has_context(contexts[state]) && !preset.m_options.empty() && preset.m_options.front() == choice.m_options.front();
				}));
			choice.m_contexts.push_back(assigned || (state == 1 && suggested == "everyday") ? contexts[state] : suggested);
		}
		if (name_taken(plan, choice))
			return failed(m_status, "A preset in this context already has that name. Update it or choose another name.");
		if (editing) {
			presets[index] = std::move(choice);
			if (applying)
				finish_edit(false);
		} else {
			if (presets.size() >= wardrobe_max_presets)
				return failed(m_status, "A wardrobe can have up to 64 presets.");
			choice.m_id = preset_id(choice.m_name, presets);
			presets.push_back(std::move(choice));
			m_emptied_wardrobe = false;
		}
		m_form.m_preset_name.clear();
		m_status.m_draft_dirty = dirty_wardrobe();
		m_status.m_convert_message = { message_level::note, "Draft changed. Choose Save draft to keep it." };
	}

	struct c_session::s_wardrobe_job {
		s_wardrobe_request m_request;
		s_wardrobe_review m_staged;
		s_library_result m_published;
		std::shared_ptr<void> m_keep;
		fs::path m_input;
		std::vector<int> m_options;
		int m_index = -1;
		uint32_t m_serial = 0;

		// Refresh is deferred while the confirmation is open. Check the files on the worker instead.
		using file_times = std::map<fs::path, std::pair<uintmax_t, fs::file_time_type>>;
		file_times m_files;

		bool check_source(bool publish, std::stop_token cancel) {
			const auto& source = m_request.m_source;
			const auto installed = read_game(source.m_game);
			if (!installed || installed->m_id != game_id::genshin || installed->m_version != source.m_game_version || installed->m_edition != source.m_edition)
				return false;
			file_times files;
			std::error_code error;
			const auto add = [&](const fs::path& path) {
				const auto size = fs::file_size(path, error);
				if (error)
					return false;
				files.emplace(path, std::pair{ size, fs::last_write_time(path, error) });
				return !error;
			};
			if (m_keep && (check_directory(m_input.parent_path()) != folder_state::good ||
				fs::symlink_status(m_input, error).type() != fs::file_type::regular || !add(m_input)))
				return false;
			if (check_directory(source.m_mod) != folder_state::good)
				return false;
			size_t entries = 0;
			for (fs::recursive_directory_iterator it(source.m_mod, error), end; it != end; it.increment(error)) {
				if (error || cancel.stop_requested() || ++entries > 200'000 || it.depth() > 16)
					return false;
				const auto type = it->symlink_status(error).type();
				if (type != fs::file_type::directory && (type != fs::file_type::regular || !add(it->path())))
					return false;
			}
			if (error || cancel.stop_requested())
				return false;
			if (publish)
				return m_files == files && (m_request.m_library.m_game_running || !game_running(game_id::genshin));
			m_files = std::move(files);
			return true;
		}
	};

	bool c_session::current_wardrobe(const s_wardrobe_job& job) const {
		const auto& source = job.m_request.m_source;
		return selected_game_id() == game_id::genshin && game() && game()->m_folder == source.m_game && game()->m_version == source.m_game_version &&
			game()->m_edition == source.m_edition && m_status.m_scripts.m_path == job.m_request.m_library.m_scripts &&
			m_status.m_scripts.m_state == folder_state::good && m_status.m_mod_state == mod_state::ready && m_mod_serial == job.m_serial &&
			m_status.m_mod == job.m_input && m_folder == source.m_mod && m_form.m_mod == job.m_index && m_form.m_name == source.m_name &&
			m_form.m_wardrobe == job.m_request.m_plan && m_form.m_options == job.m_options;
	}

	void c_session::discard_wardrobe(bool changed) {
		m_review.reset();
		m_status.m_wardrobe_review = false;
		reset_message(m_status);
		if (changed)
			return failed(m_status, "The presets or source changed. Check the mod and review the export again.");
		m_status.m_convert_state = convert_state::cancelled;
		m_status.m_convert_message = { message_level::note, "Nothing was published. Your selection is unchanged." };
	}

	void c_session::start_wardrobe(bool publish) {
		auto job = std::exchange(m_review, {});
		m_status.m_wardrobe_review = false;
		m_status.m_wardrobe_removal_count = 0;
		if (!publish) {
			if (!m_converter.ready() || !m_converter.m_library)
				return failed(m_status, "This version cannot export wardrobe presets.");
			if (m_status.m_game_state != game_state::found)
				return failed(m_status, "Choose a supported Genshin installation first.");
			if (std::ranges::none_of(m_form.m_wardrobe.m_presets, &s_preset_choice::m_selected))
				return failed(m_status, "Select at least one preset to export.");
			job = std::make_shared<s_wardrobe_job>();
			job->m_keep = m_unpacked;
			job->m_input = m_status.m_mod;
			job->m_index = m_form.m_mod;
			job->m_serial = m_mod_serial;
			auto& request = job->m_request;
			request.m_plan = m_form.m_wardrobe;
			request.m_source.m_mod = m_folder;
			request.m_source.m_game = game()->m_folder;
			request.m_source.m_edition = game()->m_edition;
			request.m_source.m_game_version = game()->m_version;
			request.m_source.m_name = m_form.m_name;
			job->m_options = m_form.m_options;
			request.m_library.m_scripts = m_status.m_scripts.m_path;
			request.m_library.m_game = game()->m_folder;
			request.m_library.m_game_running = game_running(game_id::genshin);
			request.m_convert = m_converter.m_convert;
			request.m_rebuild = m_converter.m_library;
		}

		const auto take = [this, job, publish] {
			const auto& result = job->m_published;
			const auto& review = job->m_staged;
			const bool cancelled = m_status.m_convert_state == convert_state::stopping || m_check == check_state::closing;
			if (publish ? result.m_status == convert_status::cancelled : cancelled || (!review.m_batch && review.m_problems.empty()))
				return discard_wardrobe(false);
			if (!publish && !current_wardrobe(*job))
				return discard_wardrobe(true);
			m_status.m_wardrobe_bytes = publish ? 0 : review.m_bytes;
			const auto& problems = publish ? result.m_problems : review.m_problems;
			auto warnings = review.m_problems; // named removals come first, before conversion and inspection warnings
			const auto& inspection = m_status.m_inspection.m_problems;
			warnings.insert(warnings.end(), inspection.begin(), inspection.end());
			warnings.insert(warnings.end(), result.m_problems.begin(), result.m_problems.end());
			if (!warnings.empty())
				m_status.m_details = details_text(warnings, game_name(*game()));
			auto& notes = m_status.m_wardrobe_notes;
			notes.clear();
			for (const auto& problem : warnings)
				if (!problem.m_blocks)
					notes.push_back(problem_text(problem));
			if (review.m_batch)
				default_notes(job->m_request.m_plan, notes);
			if (publish) {
				m_status.m_library_message = library_message(result);
				if (result.m_status == convert_status::done) {
					const auto& plan = job->m_request.m_plan;
					const auto root = models() / plan.m_character_id;
					const auto inner = job->m_index >= 0 && static_cast<size_t>(job->m_index) < m_status.m_mods.size() ? m_status.m_mods[job->m_index] : std::string();
					for (const auto& preset : plan.m_presets)
						if (preset.m_selected)
							m_sources[root / wardrobe_model_id(plan.m_id, preset.m_id)] = { job->m_input, inner };
				}
				list(); // publication already rebuilt the library
			}
			const auto blocked = std::ranges::find(problems, true, &s_problem::m_blocks);
			if (blocked != problems.end())
				return failed(m_status, problem_text(*blocked));
			if (publish) {
				if (result.m_status != convert_status::done)
					return failed(m_status, "The wardrobe could not be published.");
				m_status.m_wardrobe_bytes = result.m_bytes;
				m_status.m_convert_state = convert_state::done;
				m_status.m_wardrobe_step = wardrobe_step::complete;
				m_status.m_editing_group = false;
				m_status.m_convert_message = { message_level::good, result.m_restart
					? "Wardrobe exported. The library is updated. Restart the game to use it."
					: "Wardrobe exported. The library is updated. Reload the character to use it." };
				m_unsaved_export.reset();
				if (auto error = save_draft(job->m_request.m_plan); !error.empty()) {
					m_unsaved_export = std::move(job->m_request.m_plan);
					m_status.m_convert_message.m_level = message_level::warning;
					m_status.m_convert_message.m_text += " The editable draft was not saved. " + error;
					notes.push_back(std::move(error));
				}
			} else {
				if (!review.m_batch)
					return failed(m_status, "The wardrobe could not be prepared.");
				m_review = job;
				m_status.m_wardrobe_step = wardrobe_step::none;
				m_status.m_wardrobe_review = true;
				m_status.m_wardrobe_removal_count = review.m_removal_count;
				m_status.m_convert_state = convert_state::idle;
				m_status.m_convert_message = { message_level::note, "Review the selected presets before exporting. The library has not changed." };
			}
		};
		const auto stopped = [this] {
			reset_message(m_status);
			failed(m_status, "The wardrobe task stopped unexpectedly.");
		};
		m_status.m_progress = {};
		m_status.m_wardrobe_bytes = 0;
		m_status.m_library_message = {};
		m_status.m_wardrobe_step = publish ? wardrobe_step::publishing : wardrobe_step::preparing;
		m_status.m_convert_state = convert_state::running;
		m_status.m_convert_message = { message_level::note, publish ? "Exporting wardrobe and updating the library..." : "Preparing presets for review..." };
		try {
			if (!m_worker.start([this, job, publish, take](std::stop_token cancel) -> c_worker::finish {
				if (!job->check_source(publish, cancel))
					return [this] { discard_wardrobe(m_status.m_convert_state != convert_state::stopping); };
				const auto progress = [this](const s_progress& step) { m_worker.report(step); };
				if (publish)
					job->m_published = publish_wardrobe(*job->m_staged.m_batch, progress, cancel);
				else
					job->m_staged = prepare_wardrobe(job->m_request, progress, cancel);
				return take;
			}, stopped))
				stopped();
		} catch (const std::system_error&) {
			stopped();
		}
	}
}
