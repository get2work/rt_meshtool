// SPDX-License-Identifier: GPL-3.0-or-later
#include "session/session.h"

#include <Windows.h>

#include <algorithm>
#include <system_error>

#include "core/sp/archive_cipher.h"
#include "core/sp/sp.h"
#include "core/version.h"
#include "session/texts.h"
#include "system/files.h"
#include "system/sp_package.h"
#include "system/sp_target.h"
#include "system/wardrobe_plans.h"
#include "system/wardrobe_restore.h"
#include "system/wardrobe_store.h"

namespace fs = std::filesystem;

namespace rt_meshtool {
	static bool same_folder(const fs::path& a, const fs::path& b) {
		std::error_code ignored;
		return a == b || fs::equivalent(a, b, ignored);
	}

	static std::string lower_extension(const fs::path& path) {
		auto extension = to_utf8(path.extension().native());
		std::transform(extension.begin(), extension.end(), extension.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 'a' - 'A') : c; });
		return extension;
	}

	static const s_problem* first_blocking(const std::vector<s_problem>& problems) {
		const auto found = std::find_if(problems.begin(), problems.end(), [](const s_problem& problem) { return problem.m_blocks; });
		return found == problems.end() ? nullptr : &*found;
	}

	// only whether the file is there. whether its keys fit is known when an archive is opened
	static key_state find_keys(const fs::path& scripts) {
		constexpr auto variable = L"RT_MESHTOOL_SP_KEYS";
		std::error_code ignored;
		std::wstring chosen(GetEnvironmentVariableW(variable, nullptr, 0), L'\0');
		chosen.resize(GetEnvironmentVariableW(variable, chosen.data(), static_cast<DWORD>(chosen.size())));
		if (!chosen.empty())
			return fs::is_regular_file(chosen, ignored) ? key_state::found : key_state::wrong_setting;
		return fs::is_regular_file(sp::key_file(scripts), ignored) ? key_state::found : key_state::missing;
	}

	c_session::c_session(s_converter converter, const fs::path& start, bool self_update, std::string_view updated, std::optional<game_id> initial_game)
		: m_converter(std::move(converter)), m_self_update(self_update) {
		take_games();
		m_status.m_outside = !find_scripts_folder(start, selected_game_id()) && !find_scripts_folder(start);
		if (!m_status.m_outside)
			take_scripts(start, initial_game);
		find_reason();
		if (m_self_update) {
			m_status.m_update_shown = true;
			if (!updated.empty())
				m_status.m_update_message = updated_text(updated);
			else if (m_status.m_update_check)
				m_check = check_state::pending; // first frame, after the window has installed its wake callback
		}
	}

	c_session::~c_session() {
		set_wake({});
		m_worker.cancel();
		m_models_worker.cancel();
		stop_update();
		m_check = check_state::closing;
		while (m_worker.busy() && !m_worker.poll())
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		while (m_models_worker.busy() && !m_models_worker.poll())
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		while (m_update_worker.busy() && !m_update_worker.poll())
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		drop_blocked();
	}

	static void clear_export_result(s_status& status) {
		if (status.m_wardrobe_step != wardrobe_step::complete)
			return;
		status.m_wardrobe_step = wardrobe_step::none;
		status.m_convert_state = convert_state::idle;
		status.m_convert_message = {};
		status.m_details.clear();
		status.m_wardrobe_notes.clear();
		status.m_wardrobe_bytes = 0;
	}

	static void keep_draft(s_status& status) {
		clear_export_result(status);
		status.m_draft_dirty = true;
		status.m_convert_message = { message_level::warning, "Choose Save draft or Discard edits before switching games or opening a mod." };
	}

	void c_session::update() {
		m_worker.poll();
		m_models_worker.poll();
		check_models();
		if (m_review && !current_wardrobe(*m_review))
			discard_wardrobe(true);
		m_update_worker.poll();
		if (m_check == check_state::pending && !m_update_worker.busy())
			start_update();
		if (m_status.m_convert_state == convert_state::running)
			m_status.m_progress = m_worker.progress();
		if (m_refresh_pending && !m_worker.busy() && !m_status.locked() && !m_edit)
			refresh();
		if (!m_next_mod.empty() && !m_worker.busy())
			open_mod(std::exchange(m_next_mod, {}));
		find_reason();
		m_status.m_draft_dirty = dirty_wardrobe();
		if (m_status.m_wardrobe_step == wardrobe_step::complete &&
			(m_unsaved_export ? m_form.m_wardrobe != *m_unsaved_export : m_status.m_draft_dirty))
			clear_export_result(m_status);
		if (m_status.m_wardrobe_step != wardrobe_step::complete)
			m_unsaved_export.reset();
		// a running conversion or an open question is not interrupted for an update
		if (m_check == check_state::idle && m_staged.m_state == update_state::ready && m_status.m_update_check && !m_status.m_update_restart &&
			!busy() && !m_status.locked() && !m_status.m_ask_replace && !m_edit && !m_relink && !m_status.m_draft_dirty)
			apply_update();
	}

	// folders ---------------------------------------------------------------------------------------------------------

	void c_session::check_scripts(const fs::path& folder) {
		const auto id = selected_game_id();
		if (id == game_id::silver_palace && !folder.empty() && !is_remote(folder)) {
			const auto root = find_scripts_folder(folder, id);
			if (root && !is_sp_output(models_folder(*root, id), game()->m_folder)) {
				m_status.m_scripts = { *root, folder_state::no_access };
				return;
			}
		}
		const auto previous = m_status.m_scripts;
		m_status.m_scripts = open_scripts_folder(folder, id);
		if (id == game_id::silver_palace && m_status.m_scripts.m_state == folder_state::good) {
			sp::use_key_file(sp::key_file(m_status.m_scripts.m_path));
			m_status.m_keys = find_keys(m_status.m_scripts.m_path);
		}
		if (previous.m_path != m_status.m_scripts.m_path || m_status.m_scripts.m_state != folder_state::good) {
			clear_export_result(m_status);
			m_status.m_editing_group = false;
		}
		if (m_status.m_wardrobe_available && m_status.m_scripts.m_state == folder_state::good &&
			(previous.m_state != folder_state::good || previous.m_path != m_status.m_scripts.m_path))
			load_wardrobe();
	}

	void c_session::recall_game(const fs::path& scripts) {
		if (m_added_game || scripts.empty() || is_remote(scripts))
			return;
		const auto root = find_scripts_folder(scripts, game_id::silver_palace);
		m_added_game = root ? remembered_game(*root) : std::nullopt;
		if (m_added_game)
			take_games();
	}

	void c_session::note_game() {
		if (selected_game_id() != game_id::silver_palace || !m_added_game || !same_folder(m_added_game->m_folder, game()->m_folder) ||
			m_status.m_scripts.m_state != folder_state::good)
			return;
		if (std::ranges::none_of(find_games(), [&](const s_game& each) { return same_folder(each.m_folder, game()->m_folder); }))
			remember_game(m_status.m_scripts.m_path, *game());
	}

	void c_session::take_scripts(const fs::path& folder, std::optional<game_id> initial_game) {
		m_scripts_start = folder;
		recall_game(folder);
		if (initial_game && *initial_game != selected_game_id()) {
			const auto found = std::ranges::find(m_status.m_games, *initial_game, &s_game::m_id);
			if (found != m_status.m_games.end()) {
				m_status.m_game = static_cast<int>(found - m_status.m_games.begin());
				check_game();
			}
		}
		check_scripts(m_scripts_start);
		m_status.m_ask_replace = false;
		m_status.m_models_message = {};
		tidy();
		m_status.m_remove_blocked = false;
		m_status.m_library_message = {};
		list();
		if (m_self_update && m_status.m_scripts.m_state != folder_state::network)
			set_check(update_enabled(m_status.m_scripts.m_path));
	}

	void c_session::tidy() {
		const auto id = selected_game_id();
		if (m_status.m_scripts.m_state != folder_state::good || (id != game_id::genshin && !m_converter.for_game(id).m_convert))
			return;
		if (id == game_id::silver_palace)
			if (const auto left = move_models(earlier_models_folder(m_status.m_scripts.m_path), models(), id))
				m_status.m_models_message = { message_level::warning, left_models_text(left) };
		tidy_models(models(), id);
		tidy_unpacked(models());
	}

	void c_session::choose_scripts(const fs::path& folder) {
		if (m_status.locked() || m_worker.busy() || m_edit)
			return;
		take_scripts(folder);
		if (m_status.m_scripts.m_state == folder_state::good)
			++m_status.m_scripts_serial;
		note_game();
		read_waiting_mod();
	}

	const s_game* c_session::game() const {
		return m_status.m_game >= 0 && m_status.m_game < static_cast<int>(m_status.m_games.size()) ? &m_status.m_games[m_status.m_game] : nullptr;
	}

	void c_session::take_games(const s_game* preferred) {
		const auto before = game() ? game()->m_folder : fs::path();
		const auto before_id = selected_game_id();
		const bool wrong_folder = !preferred && m_status.m_game_state == game_state::wrong_folder;
		const auto before_version = game() ? game()->m_version : std::string();
		const auto pending = game() && dirty_wardrobe() ? std::optional{ *game() } : std::nullopt;
		m_status.m_games = find_games();
		if (m_added_game) {
			m_added_game = read_game(m_added_game->m_folder);
			if (m_added_game) {
				const auto known = [&](const s_game& each) {
					return each.m_id == m_added_game->m_id && same_folder(each.m_folder, m_added_game->m_folder);
				};
				if (std::none_of(m_status.m_games.begin(), m_status.m_games.end(), known))
					m_status.m_games.push_back(*m_added_game);
			}
		}
		m_status.m_game = m_status.m_games.empty() ? -1 : 0;
		const auto& folder = preferred ? preferred->m_folder : before;
		const auto id = preferred ? preferred->m_id : before_id;
		for (size_t i = 0; i < m_status.m_games.size(); ++i)
			if (!folder.empty() && m_status.m_games[i].m_id == id && same_folder(m_status.m_games[i].m_folder, folder))
				m_status.m_game = static_cast<int>(i);
		if (pending && (!game() || selected_game_id() != before_id || !same_folder(game()->m_folder, before))) {
			// keep the missing installation selectable for draft recovery, never for conversion
			m_added_game = pending;
			m_added_game->m_version.clear();
			m_status.m_game = static_cast<int>(m_status.m_games.size());
			m_status.m_games.push_back(*m_added_game);
			keep_draft(m_status);
		}
		check_game();
		if (before_id != selected_game_id() || (!before.empty() && (!game() || !same_folder(game()->m_folder, before))) ||
			(before_id == game_id::silver_palace && game() && game()->m_version != before_version)) {
			auto waiting = before.empty() ? std::move(m_unread) : fs::path();
			invalidate_on_game_switch();
			m_unread = std::move(waiting);
		} else if (wrong_folder && !before.empty() && m_status.m_game_state == game_state::found && game()->m_version == before_version) {
			// returning from the folder picker can itself cause a focus refresh
			m_status.m_game_state = game_state::wrong_folder;
		}
	}

	void c_session::check_game() {
		const auto* const chosen = game();
		const auto converter = m_converter.for_game(selected_game_id());
		const auto& versions = converter.m_versions;
		m_status.m_game_state = !chosen ? game_state::not_found
			: chosen->m_version.empty() ? game_state::unreadable
			: chosen->m_id == game_id::silver_palace && sp::build_fingerprint(chosen->m_version).empty() ? game_state::unreadable
			: !versions.empty() && std::find(versions.begin(), versions.end(), chosen->m_version) == versions.end() ? game_state::unknown_version
			: game_state::found;
	}

	void c_session::choose_game(const fs::path& folder) {
		if (m_status.locked() || m_worker.busy() || m_edit)
			return;
		const auto chosen = read_game(folder);
		if (dirty_wardrobe() && (!chosen || !game() || chosen->m_id != selected_game_id() || !same_folder(chosen->m_folder, game()->m_folder)))
			return keep_draft(m_status);
		if (!chosen) {
			m_status.m_game_state = game_state::wrong_folder;
			return;
		}
		m_added_game = chosen;
		take_games(&*chosen);
		refresh_folders(selected_game_id() == game_id::silver_palace);
		note_game();
	}

	void c_session::select_game(int index) {
		if (m_status.locked() || m_worker.busy() || m_edit || index < 0 || index >= static_cast<int>(m_status.m_games.size()))
			return;
		if (m_status.m_game == index)
			return;
		if (dirty_wardrobe())
			return keep_draft(m_status);
		m_status.m_game = index;
		invalidate_on_game_switch();
		check_game();
		refresh_folders(selected_game_id() == game_id::silver_palace);
	}

	std::string c_session::drive() const {
		return to_text(m_status.m_scripts.m_path.root_name());
	}

	// models ----------------------------------------------------------------------------------------------------------

	void c_session::list() {
		m_models_worker.cancel();
		++m_models_serial;
		if (std::exchange(m_models_notice, false))
			m_status.m_models_message = {};
		m_status.m_refreshing_models = selected_game_id() == game_id::silver_palace && m_converter.m_sp.m_manage &&
			m_status.m_scripts.m_state == folder_state::good && m_check != check_state::closing;
		if (m_status.m_refreshing_models) {
			if (!m_status.m_models.empty() && m_status.m_models.front().m_model.m_folder.parent_path().parent_path() != models())
				m_status.m_models.clear();
			return check_models();
		}
		m_status.m_models.clear();
		m_status.m_model_groups.clear();
		if (m_status.m_scripts.m_state != folder_state::good)
			return;
		const auto chosen_id = selected_game_id();
		const auto fingerprint = chosen_id == game_id::silver_palace ? sp::build_fingerprint(game()->m_version) : std::string();
		for (auto& model : list_models(models())) {
			if (model.m_manifest.m_game_id != chosen_id)
				continue;
			s_model_row row;
			const auto& manifest = model.m_manifest;
			if (chosen_id == game_id::silver_palace) {
				row.m_update = !fingerprint.empty() && manifest.m_build_fingerprint != fingerprint;
			} else {
				// a model of an edition that is not installed here is not old, nobody knows
				for (const auto& installed : m_status.m_games)
					if (installed.m_id == game_id::genshin && installed.m_edition == manifest.m_edition && !installed.m_version.empty())
						row.m_update |= installed.m_version != manifest.m_version;
			}
			std::error_code ignored;
			const auto source = m_sources.find(model.m_folder);
			row.m_has_source = source != m_sources.end() && fs::exists(source->second.m_mod, ignored);
			row.m_model = std::move(model);
			m_status.m_models.push_back(std::move(row));
		}
		if (chosen_id == game_id::genshin)
			m_status.m_model_groups = wardrobe_groups(models(), m_status.m_models);
		if (m_status.m_editing_group && std::ranges::find(m_status.m_model_groups, m_form.m_wardrobe.m_id, &s_model_group::m_id) == m_status.m_model_groups.end())
			m_status.m_editing_group = false;
	}

	void c_session::check_models() {
		if (!m_status.m_refreshing_models || m_models_worker.busy() || m_worker.busy() || m_check == check_state::closing)
			return;
		const auto take = [this, serial = m_models_serial](std::vector<s_model_row> rows, s_message message) {
			if (serial != m_models_serial || m_check == check_state::closing)
				return;
			m_status.m_refreshing_models = false;
			m_status.m_models = std::move(rows);
			if (!message.m_text.empty() && (m_status.m_models_message.m_text.empty() || m_status.m_models_message.m_level != message_level::error)) {
				m_status.m_models_message = std::move(message);
				m_models_notice = true;
			}
		};
		const auto failed = [take] { take({}, { message_level::warning, "Could not check the models. Choose Refresh to try again." }); };
		try {
			m_models_worker.start([take, installed = *game(), scripts = m_status.m_scripts.m_path, sources = m_sources,
				manage = m_converter.m_sp.m_manage](std::stop_token cancel) -> c_worker::finish {
				// Keep the manifest and its installation status in the same library snapshot.
				const auto root = models_folder(scripts, game_id::silver_palace);
				const c_library_lock library(root);
				if (!library)
					return [take] { take({}, { message_level::warning, "The library is busy. Choose Refresh to try again." }); };
				auto result = manage(sp::install_action::status, scripts, installed, {}, cancel);
				if (cancel.stop_requested())
					return {};
				s_message message;
				if (!result.m_ok)
					message = { message_level::warning, result.m_message.empty() ? "Could not check the game folder." : result.m_message };
				std::vector<s_model_row> rows;
				for (auto& model : list_models(root)) {
					if (cancel.stop_requested())
						return {};
					if (model.m_manifest.m_game_id != game_id::silver_palace)
						continue;
					s_model_row row;
					const auto found = std::ranges::find(result.m_rows, model.m_folder, &sp::s_install_row::m_folder);
					if (result.m_ok && found != result.m_rows.end()) {
						row.m_install = std::move(*found);
						row.m_update = row.m_install.m_fit == sp::fit::changed;
					}
					std::error_code ignored;
					const auto source = sources.find(model.m_folder);
					row.m_has_source = source != sources.end() && fs::exists(source->second.m_mod, ignored);
					row.m_model = std::move(model);
					rows.push_back(std::move(row));
				}
				return [take, rows = std::move(rows), message]() mutable { take(std::move(rows), message); };
			}, failed);
		} catch (const std::system_error&) {
			failed();
		}
	}

	void c_session::refresh_models() {
		if (selected_game_id() != game_id::silver_palace || !m_converter.m_sp.m_manage || m_check == check_state::closing ||
			m_status.m_update_restart || m_status.locked() || m_status.m_ask_replace || m_status.m_managing)
			return;
		m_status.m_models_message = {};
		list();
	}

	void c_session::make_preview(int index) {
		const auto make = m_converter.m_sp.m_make_preview;
		if (!make || selected_game_id() != game_id::silver_palace || m_status.m_scripts.m_state != folder_state::good ||
			m_status.m_game_state != game_state::found || m_check == check_state::closing || m_status.m_update_restart ||
			m_status.locked() || m_status.m_ask_replace || m_status.m_refreshing_models || m_status.m_managing || busy() ||
			index < 0 || static_cast<size_t>(index) >= m_status.m_models.size())
			return;
		const auto& model = m_status.m_models[index].m_model;
		if (model.m_damaged || model.m_manifest.m_game_id != game_id::silver_palace || model.m_folder.empty() ||
			model.m_folder.parent_path().parent_path() != models())
			return;

		const auto take = [this, serial = m_models_serial](const s_convert_result& result) {
			m_status.m_managing = false;
			if (m_check == check_state::closing || serial != m_models_serial)
				return;
			m_status.m_models_message = {};
			if (result.m_status == convert_status::done) {
				if (!m_refresh_pending)
					list(); // the saved preview changes the model revision
			} else if (result.m_status == convert_status::failed) {
				const auto problem = first_blocking(result.m_problems);
				m_status.m_models_message = problem && !problem->m_text.empty() ? convert_message(*problem, drive(), game_id::silver_palace)
					: s_message{ message_level::error, "Could not make the 3D preview." };
			}
		};
		const auto failed = [take] { take({ convert_status::failed }); };
		m_models_notice = false;
		m_status.m_models_message = {};
		m_status.m_remove_blocked = false;
		try {
			m_status.m_managing = m_worker.start([make, take, model, scripts = m_status.m_scripts.m_path, installed = *game()](std::stop_token cancel) -> c_worker::finish {
				// A model can be replaced under the same name while its card is on screen.
				const auto root = models_folder(scripts, game_id::silver_palace);
				const c_library_lock writer(root);
				if (!writer)
					return [take] { take({ convert_status::failed, { { problem_kind::no_access, {}, 0, {}, true, "The library is busy." } } }); };
				const auto current = list_models(root);
				const auto found = std::ranges::find(current, model.m_folder, &s_model::m_folder);
				if (found == current.end() || found->m_damaged || found->m_bytes != model.m_bytes || manifest_text(found->m_manifest) != manifest_text(model.m_manifest))
					return [take] { take({ convert_status::failed, { { problem_kind::no_access, {}, 0, {}, true, "The model changed. Refresh the library." } } }); };
				if (cancel.stop_requested())
					return [take] { take({ convert_status::cancelled }); };
				auto result = make(scripts, installed, model.m_folder, cancel);
				return [take, result = std::move(result)] { take(result); };
			}, failed);
		} catch (const std::system_error&) {
			failed();
		}
	}

	void c_session::install(int index, bool switch_model) {
		if constexpr (sp::install_available)
			manage_model(switch_model ? sp::install_action::switch_model : sp::install_action::install, index);
	}

	void c_session::uninstall(int index) {
		manage_model(sp::install_action::remove, index);
	}

	void c_session::uninstall_all() {
		manage_model(sp::install_action::remove_all, -1);
	}

	static bool same_installation(const std::vector<s_model_row>& shown, const fs::path& root, const sp::s_install_result& checked) {
		if (!checked.m_ok || checked.m_rows.size() != shown.size())
			return false;
		size_t index = 0;
		for (const auto& model : list_models(root)) {
			if (model.m_manifest.m_game_id != game_id::silver_palace)
				continue;
			if (index >= shown.size())
				return false;
			const auto& row = shown[index++];
			const auto& before = row.m_install;
			const auto now = std::ranges::find(checked.m_rows, model.m_folder, &sp::s_install_row::m_folder);
			if (model.m_folder != row.m_model.m_folder || model.m_damaged != row.m_model.m_damaged || model.m_bytes != row.m_model.m_bytes ||
				manifest_text(model.m_manifest) != manifest_text(row.m_model.m_manifest) || now == checked.m_rows.end() ||
				now->m_folder != before.m_folder || now->m_target != before.m_target || now->m_presence != before.m_presence || now->m_fit != before.m_fit ||
				now->m_can_install != before.m_can_install || now->m_can_remove != before.m_can_remove || now->m_switch != before.m_switch ||
				now->m_can_replace != before.m_can_replace || now->m_reason != before.m_reason)
				return false;
		}
		return index == shown.size();
	}

	void c_session::manage_model(sp::install_action kind, int index) {
		const auto manage = m_converter.m_sp.m_manage;
		if (!manage || selected_game_id() != game_id::silver_palace || m_status.m_scripts.m_state != folder_state::good ||
			m_status.m_game_state != game_state::found || m_check == check_state::closing || m_status.m_update_restart ||
			m_status.locked() || m_status.m_ask_replace || m_status.m_refreshing_models || m_status.m_managing)
			return;
		if (m_worker.busy()) {
			m_status.m_models_message = { message_level::note, "Wait for the current task to finish." };
			m_models_notice = true;
			return;
		}
		fs::path folder;
		if (kind != sp::install_action::remove_all) {
			if (index < 0 || static_cast<size_t>(index) >= m_status.m_models.size())
				return;
			const auto& row = m_status.m_models[index];
			folder = row.m_model.m_folder;
			if (folder.empty() || row.m_install.m_folder != folder || row.m_model.m_manifest.m_game_id != game_id::silver_palace)
				return;
			if (kind == sp::install_action::remove && !row.m_install.m_can_remove)
				return;
			if (kind == sp::install_action::install || kind == sp::install_action::switch_model) {
				if (row.m_model.m_damaged || row.m_install.m_fit == sp::fit::changed || row.m_install.m_switch != (kind == sp::install_action::switch_model) ||
					(!row.m_install.m_switch && !row.m_install.m_can_install))
					return;
			}
		}
		const auto take = [this, kind, folder](const sp::s_install_result& result) {
			m_status.m_managing = false;
			if (m_check == check_state::closing)
				return;
			m_status.m_models_message = { result.m_ok ? message_level::good : message_level::error, result.m_message };
			if (result.m_ok && kind == sp::install_action::erase) {
				forget_model(folder);
				m_status.m_library_message = {};
			}
			list();
		};
		const auto failed = [take] { take({ false, "Could not remove the model files." }); };
		m_models_notice = false;
		m_status.m_models_message = {};
		m_status.m_remove_blocked = false;
		try {
			m_status.m_managing = m_worker.start([manage, kind, folder, scripts = m_status.m_scripts.m_path, installed = *game(),
				shown = m_status.m_models, take](std::stop_token cancel) -> c_worker::finish {
				// Switch and Remove all can affect more than the selected folder. Keep both locks through the change.
				const auto root = models_folder(scripts, game_id::silver_palace);
				const c_library_lock library(root), installation(installed.m_folder);
				if (!library || !installation)
					return [take] { take({ false, "The library or game folder is busy. Choose Refresh to try again." }); };
				const auto checked = manage(sp::install_action::status, scripts, installed, {}, cancel);
				if (!same_installation(shown, root, checked) || cancel.stop_requested())
					return [take] { take({ false, "The library or game folder changed. Refresh the library." }); };
				auto result = manage(kind, scripts, installed, folder, cancel);
				return [take, result = std::move(result)] { take(result); };
			}, failed);
		} catch (const std::system_error&) {
			failed();
		}
	}

	void c_session::forget_model(const fs::path& folder) {
		m_sources.erase(folder);
		if (m_status.m_done_folder == folder) {
			m_status.m_done_folder.clear();
			m_status.m_convert_state = convert_state::idle;
			m_status.m_convert_message = {};
			m_status.m_details.clear();
			m_status.m_notes.clear();
		}
	}

	void c_session::remove(int index) {
		if (m_status.locked() || m_edit || m_status.m_editing_group || index < 0 || index >= static_cast<int>(m_status.m_models.size()))
			return;
		if (selected_game_id() == game_id::silver_palace && m_converter.m_sp.m_manage)
			return manage_model(sp::install_action::erase, index);
		start_removing(m_status.m_models[index].m_model.m_folder);
	}

	void c_session::remove_again() {
		if (m_status.m_remove_blocked && !m_status.locked() && !m_edit && !m_status.m_editing_group)
			start_removing(m_removing);
	}

	// A second installation might still link here. Without a manager, accept only non-installable legacy models.
	static bool unlinked_model(const fs::path& folder, std::vector<std::string>* legacy = nullptr) {
		const auto text = read_file(folder / manifest_name, 16 * 1024 * 1024);
		const auto manifest = text ? parse_manifest(*text) : std::nullopt;
		if (!manifest || manifest->m_game_id != game_id::silver_palace)
			return false;
		for (const auto& file : manifest->m_files) {
			const auto path = folder / from_utf8(file.m_name);
			const auto ext = lower_extension(path);
			std::error_code error;
			if (file.m_name == saved_preview_name && !fs::exists(path, error) && !error)
				continue;
			if ((legacy && (ext == ".pak" || ext == ".utoc")) || fs::hard_link_count(path, error) != 1 || error)
				return false;
			if (legacy && ext == ".ucas")
				legacy->push_back(file.m_name);
		}
		return true;
	}

	void c_session::start_removing(const fs::path& folder) {
		const auto id = selected_game_id();
		if (id == game_id::silver_palace && (m_converter.m_sp.m_manage || !m_converter.m_sp.m_convert || m_check == check_state::closing))
			return;
		const auto done = [this](store_result result, bool copied = false) {
			m_status.m_models_message = { message_level::error, removed_text(result) };
			m_status.m_remove_blocked = result == store_result::in_use;
			if (result == store_result::done) {
				forget_model(m_removing);
				if (copied)
					m_status.m_models_message = { message_level::warning, std::string(sp_copy_text) };
			}
			list();
			if (result == store_result::done)
				start_library(true);
		};
		const bool started = m_worker.start([models = models(), folder, done, id, installed = game() ? *game() : s_game{}](std::stop_token) -> c_worker::finish {
			std::optional<c_library_lock> writer;
			bool copied = false;
			if (id == game_id::silver_palace) {
				if (!writer.emplace(models))
					return [done] { done(store_result::in_use); };
				std::vector<std::string> copies;
				if (!unlinked_model(folder, &copies))
					return [done] { done(store_result::refused); };
				copied = !copies.empty() && in_packages(installed, copies);
			}
			const auto result = remove_model(models, folder, usual_patience, id);
			return [done, result, copied] { done(result, copied); };
		}, [done] { done(store_result::no_access); });
		if (!started)
			return;
		clear_export_result(m_status);
		m_removing = folder;
		m_status.m_models_message = {};
		m_status.m_remove_blocked = false;
	}

	void c_session::start_library(bool removed) {
		const auto id = selected_game_id();
		if (m_status.m_scripts.m_state != folder_state::good || !game() || m_worker.busy() || m_check == check_state::closing)
			return;
		const auto library = m_converter.for_game(id).m_library;
		if (!library)
			return;
		s_library_request request;
		request.m_scripts = m_status.m_scripts.m_path;
		request.m_game = game()->m_folder;
		request.m_game_running = game_running(id);
		const auto take = [this, removed, id](const s_library_result& result) {
			m_verifying_import = false;
			m_status.m_library_message = library_message(result, id);
			if (!removed || result.m_status != convert_status::done)
				return;
			// only the rebuilt catalog knows which members remain in each group
			list();
			if (!m_recovered_wardrobe)
				return;
			if (!dirty_wardrobe())
				return load_wardrobe(m_clean_wardrobe.m_id);
			auto& plan = m_form.m_wardrobe;
			for (auto& preset : plan.m_presets) {
				if (m_removing == models() / plan.m_character_id / wardrobe_model_id(plan.m_id, preset.m_id)) {
					preset.m_selected = false;
					m_status.m_convert_message = { message_level::warning, "Kept your unsaved draft. The removed preset is unchecked for export." };
					break;
				}
			}
		};
		const bool started = m_worker.start([this, request, take, library](std::stop_token cancel) -> c_worker::finish {
			const auto result = library(request, [this](const s_progress& progress) { m_worker.report(progress); }, cancel);
			return [take, result] { take(result); };
		}, [take] {
			s_library_result result;
			result.m_problems.push_back({ problem_kind::internal, {}, 0, "stopped by an exception" });
			take(result);
		});
		m_verifying_import = started && !removed && importing();
	}

	void c_session::convert_again(int index) {
		if (m_status.locked() || m_edit || m_status.m_editing_group || index < 0 || index >= static_cast<int>(m_status.m_models.size()))
			return;
		for (const auto& group : m_status.m_model_groups)
			if (std::ranges::find(group.m_indices, index) != group.m_indices.end())
				return edit_model(index);
		const auto source = m_sources.find(m_status.m_models[index].m_model.m_folder);
		if (source == m_sources.end() || m_worker.busy())
			return;
		if (dirty_wardrobe())
			return keep_draft(m_status);
		const auto manifest = m_status.m_models[index].m_model.m_manifest;
		const auto [mod, inner] = source->second;
		open_mod(mod);
		m_again = manifest;
		m_again_inner = inner;
	}

	// mod -------------------------------------------------------------------------------------------------------------

	void c_session::edit_model(int index, const fs::path& source) {
		begin_edit(index, source, {});
	}

	void c_session::edit_group(int index, const fs::path& source, int member) {
		if (index < 0 || static_cast<size_t>(index) >= m_status.m_model_groups.size())
			return;
		const auto& group = m_status.m_model_groups[index];
		if (group.m_id.empty() || group.m_indices.empty() ||
			(member != -1 && std::ranges::find(group.m_indices, member) == group.m_indices.end()))
			return;
		// one member can supply the source, but the entire published group has to match it
		int supplier = group.m_indices.front();
		for (const int row : group.m_indices) {
			if (row < 0 || static_cast<size_t>(row) >= m_status.m_models.size())
				return;
			const auto& model = m_status.m_models[row];
			if (model.m_model.m_manifest.m_character_id != group.m_character_id || model.m_model.m_manifest.m_outfit_id != group.m_outfit_id)
				return;
			if (model.m_has_source)
				supplier = row;
		}
		begin_edit(supplier, source, group.m_id, member == -1 ? fs::path{} : m_status.m_models[member].m_model.m_folder);
	}

	void c_session::begin_edit(int index, const fs::path& source, std::string group, fs::path member) {
		if (m_check == check_state::closing || m_status.m_update_restart || m_worker.busy() || m_status.locked() ||
			m_status.m_ask_replace || m_edit || m_status.m_editing_group || index < 0 || static_cast<size_t>(index) >= m_status.m_models.size() ||
			selected_game_id() != game_id::genshin || !game() || m_status.m_scripts.m_state != folder_state::good)
			return;
		const auto model = std::make_shared<s_model>(m_status.m_models[index].m_model);
		if (model->m_manifest.m_game_id != game_id::genshin)
			return;
		m_status.m_models_message = {};
		m_status.m_remove_blocked = false;
		if (source.empty() && m_status.m_mod_state == mod_state::ready &&
			linked_options(model->m_manifest, m_status.m_inspection)) {
			if (!group.empty() && !dirty_wardrobe())
				load_wardrobe(group);
			return take_edit({ model, std::move(group), std::move(member) });
		}

		const auto known = m_sources.find(model->m_folder);
		if (source.empty() && known == m_sources.end()) {
			m_status.m_models_message = { message_level::warning, "Choose the original mod folder or archive to edit this model." };
			return;
		}
		if (dirty_wardrobe())
			return keep_draft(m_status);
		const auto input = source.empty() ? known->second.m_mod : source;
		open_mod(input);
		if (m_status.m_mod_state == mod_state::reading) {
			m_relink = s_relink{ model, std::move(group), std::move(member) };
			if (known != m_sources.end() && known->second.m_mod == input)
				m_again_inner = known->second.m_inner;
		}
	}

	void c_session::refuse_mod(s_message message) {
		m_relink.reset();
		m_status.m_mod_state = mod_state::refused;
		m_status.m_mod_message = std::move(message);
	}

	bool c_session::accepts_source(const fs::path& path) const {
		if (selected_game_id() == game_id::silver_palace || (!game() && m_converter.m_sp.m_inspect))
			return is_local_sp_source(path);
		return true;
	}

	void c_session::drop(const std::vector<fs::path>& paths) {
		if (paths.empty() || m_status.locked() || m_edit)
			return;
		if (paths.size() == 1) {
			const auto& path = paths.front();
			std::error_code ignored;
			if (accepts_source(path) && (fs::is_directory(path / "rt_genshin", ignored) || fs::is_directory(path / "rt_sp", ignored)))
				choose_scripts(path);
			else
				open_mod(path);
			return;
		}
		if (dirty_wardrobe())
			return keep_draft(m_status);
		clear_mod({});
		refuse_mod({ message_level::warning, "Drop one file or folder at a time." });
	}

	void c_session::clear_mod(const fs::path& mod) {
		++m_mod_serial;
		clear_wardrobe();
		m_form = {};
		m_folder.clear();
		m_unpacked.reset();
		m_next_mod.clear();
		m_unread.clear();
		m_again.reset();
		m_again_inner.clear();
		m_relink.reset();
		finish_edit(false);
		m_status.m_ask_replace = false;
		m_status.m_progress = {};
		m_status.m_mod_serial = 0;
		m_status.m_mod = mod;
		m_status.m_mod_state = mod_state::none;
		m_status.m_mod_message = {};
		m_status.m_mod_place.clear();
		m_status.m_mods.clear();
		m_status.m_inspection = {};
		m_status.m_mod_folder.clear();
		m_status.m_mod_keep.reset();
		m_status.m_convert_state = convert_state::idle;
		m_status.m_convert_message = {};
		m_status.m_details.clear();
		m_status.m_notes.clear();
		m_status.m_done_folder.clear();
	}

	void c_session::open_mod(const fs::path& mod) {
		if (mod.empty() || m_status.locked() || m_edit)
			return;
		if (dirty_wardrobe())
			return keep_draft(m_status);
		if (m_worker.busy()) {
			m_next_mod = mod;
			if (m_status.m_mod_state == mod_state::reading)
				m_worker.cancel(); // nobody wants to know any more
			return;
		}

		clear_mod(mod);
		const auto id = selected_game_id();
		const auto converter = m_converter.for_game(id);
		if (id == game_id::silver_palace && !converter.m_inspect)
			return refuse_mod({ message_level::warning, "Silver Palace inspection is unavailable in this version." });
		if (id == game_id::silver_palace && sp::build_fingerprint(game()->m_version).empty())
			return refuse_mod(game_message(game_state::unreadable, game()->m_version, id));
		if (!accepts_source(mod))
			return refuse_mod({ message_level::warning, "Choose a local file or folder without redirects." });
		std::error_code error;
		const auto kind = fs::status(mod, error).type();
		if (kind == fs::file_type::not_found)
			return refuse_mod({ message_level::warning, "This mod is no longer there. Choose it again." });
		const bool directory = kind == fs::file_type::directory;
		if (!directory && kind != fs::file_type::regular)
			return refuse_mod(mod_message(s_problem{ problem_kind::no_access }));

		const auto extension = directory ? std::string() : lower_extension(mod);
		const bool mesh = extension == ".glb" || extension == ".fbx" || extension == ".uasset" || extension == ".utoc" || extension == ".ucas" || extension == ".pak";
		const bool packed = !directory && is_archive(mod);
		if (!game() && (converter.m_inspect || m_converter.m_sp.m_inspect) &&
			(directory || packed || extension == ".ini" || (mesh && m_converter.m_sp.m_inspect))) {
			m_unread = mod;
			return refuse_mod({ message_level::warning, "Choose the game folder above to inspect this mod." });
		}
		if (directory)
			return read_mod(mod);
		if (mesh) {
			if (id == game_id::silver_palace)
				return read_mod(mod);
			if (m_converter.m_sp.m_inspect)
				return refuse_mod({ message_level::warning, "Choose the Silver Palace game folder first, then open this file again." });
		}
		if (id == game_id::genshin && extension == ".ini")
			return read_mod(mod.parent_path());
		if (id == game_id::silver_palace && !packed)
			return refuse_mod({ message_level::warning, "Choose a .glb, .fbx, .uasset, folder, .zip, .7z or .rar to inspect." });
		if (!packed)
			return refuse_mod({ message_level::warning, "This app opens folders, .zip, .7z and .rar files. Extract this file first, then drop the folder." });
		if (!converter.m_inspect) {
			m_status.m_mod_state = mod_state::unread;
			return;
		}
		if (!converter.m_unpack)
			return refuse_mod({ message_level::warning, "This version cannot open archives yet. Extract it first, then drop the folder." });
		if (m_status.m_scripts.m_state != folder_state::good)
			return refuse_mod({ message_level::warning, "Choose the scripts folder first, then this archive again." });

		m_status.m_mod_state = mod_state::reading;
		const auto take = [this, serial = m_mod_serial](const s_unpacked& unpacked) {
			if (m_check == check_state::closing)
				return;
			// recheck the game between unpacking and starting the inspector
			if (m_refresh_pending)
				refresh();
			if (serial != m_mod_serial || !m_next_mod.empty())
				return;
			if (unpacked.m_status != unpack_status::done)
				return refuse_mod(mod_message(unpacked.m_status));
			m_unpacked = unpacked.m_keep;
			read_mod(unpacked.m_folder);
		};
		const auto installed = game() ? game()->m_folder : fs::path();
		m_worker.start([mod, models = models(), take, id, installed, unpack = converter.m_unpack](std::stop_token cancel) -> c_worker::finish {
			if (id == game_id::silver_palace && (!is_local_sp_source(mod) || !is_sp_output(models, installed)))
				return [take] { take({ unpack_status::no_access }); };
			const auto unpacked = unpack(mod, models, cancel);
			return [take, unpacked] { take(unpacked); };
		}, [take] { take({}); });
	}

	void c_session::read_mod(const fs::path& folder) {
		const auto inspect_mod = m_converter.for_game(selected_game_id()).m_inspect;
		if (!inspect_mod || !game()) {
			m_status.m_mod_state = mod_state::unread;
			return;
		}
		if (folder != m_status.m_mod && !accepts_source(folder))
			return refuse_mod(mod_message(s_problem{ problem_kind::no_access }));
		m_status.m_mod_state = mod_state::reading;
		m_status.m_mod_message = {};
		// Back can release the session's archive before inspection finishes.
		const auto take = [this, folder, serial = m_mod_serial, keep = m_unpacked](const s_inspection& inspection) {
			if (serial == m_mod_serial && m_next_mod.empty() && m_check != check_state::closing)
				take_inspection(folder, inspection);
		};
		m_worker.start([inspect_mod, folder, take, installed = game()->m_folder](std::stop_token cancel) -> c_worker::finish {
			const auto inspection = inspect_mod(folder, installed, cancel);
			return [take, inspection] { take(inspection); };
		}, [take] {
			s_inspection nothing;
			nothing.m_problems.push_back({ problem_kind::internal, {}, 0, "stopped by an exception" });
			take(nothing);
		});
	}

	void c_session::read_waiting_mod() {
		if (!m_unread.empty() && game() && !m_worker.busy())
			open_mod(std::exchange(m_unread, {}));
	}

	void c_session::take_inspection(const fs::path& folder, s_inspection inspection) {
		if (!inspection.m_mods.empty()) {
			m_status.m_mods.clear();
			for (size_t i = 0; i < inspection.m_mods.size(); ++i) {
				if (i < inspection.m_finished.size()) {
					m_status.m_mods.push_back(finished_set_text(inspection.m_finished[i]));
					continue;
				}
				const auto& mod = inspection.m_mods[i];
				const auto below = mod.lexically_relative(folder);
				m_status.m_mods.push_back(to_text(below.empty() ? mod.filename() : below));
			}
			m_folder.clear();
			m_form = {};
			if (!inspection.m_finished.empty()) { // all sets together can be looked at before one is chosen
				m_status.m_mod_folder = folder;
				m_status.m_mod_serial = m_mod_serial;
				m_status.m_mod_keep = m_unpacked;
			}
			m_status.m_inspection = std::move(inspection);
			m_status.m_mod_state = mod_state::several;
			if ((m_again || m_relink) && !m_again_inner.empty()) {
				const auto inner = std::ranges::find(m_status.m_mods, std::exchange(m_again_inner, {}));
				if (inner != m_status.m_mods.end())
					choose_mod(static_cast<int>(inner - m_status.m_mods.begin()));
			}
			return;
		}

		// of several mods the list stays, the user can choose another one
		const auto mods = std::move(m_status.m_inspection.m_mods);
		m_folder = folder;
		m_status.m_inspection = std::move(inspection);
		m_status.m_inspection.m_mods = mods;
		const auto& found = m_status.m_inspection;
		m_form.m_name = found.m_name.empty() ? to_text(folder.filename()) : found.m_name;
		m_form.m_options.clear();
		m_form.m_wardrobe_state = 0;
		for (const auto& variant : found.m_variants)
			m_form.m_options.push_back(static_cast<int>(variant.m_default));
		if (m_again) {
			m_form.m_name = m_again->m_name;
			for (size_t i = 0; i < found.m_variants.size(); ++i)
				for (const auto& [name, chosen] : m_again->m_variants) {
					const auto& options = found.m_variants[i].m_options;
					const auto option = std::find(options.begin(), options.end(), chosen);
					if (name == found.m_variants[i].m_name && option != options.end())
						m_form.m_options[i] = static_cast<int>(option - options.begin());
				}
			m_again.reset();
		}

		const auto* const problem = first_blocking(found.m_problems);
		const bool silver_palace = selected_game_id() == game_id::silver_palace;
		if (!problem && (!found.m_character_id.empty() || (silver_palace && (!found.m_parts.empty() || importing())))) {
			m_status.m_mod_state = mod_state::ready;
			m_status.m_mod_folder = folder;
			m_status.m_mod_serial = m_mod_serial;
			m_status.m_mod_keep = m_unpacked;
			load_wardrobe(m_relink ? std::string_view(m_relink->m_group) : std::string_view{});
			if (m_relink)
				take_edit(std::exchange(m_relink, {}).value());
			return;
		}
		const s_problem unknown{ problem_kind::unknown_character };
		if (silver_palace)
			refuse_mod({ message_level::warning, problem && !problem->m_text.empty() ? problem->m_text : "No supported Silver Palace mesh was found." });
		else
			refuse_mod(mod_message(problem ? *problem : unknown));
		if (problem) {
			m_status.m_mod_place = place_text(*problem);
			m_status.m_details = details_text(found.m_problems, {}, selected_game_id());
		}
	}

	void c_session::choose_mod(int index) {
		const auto& mods = m_status.m_inspection.m_mods;
		if (m_status.locked() || m_worker.busy() || m_edit || index < 0 || index >= static_cast<int>(mods.size()))
			return;
		if (dirty_wardrobe()) {
			const auto current = std::ranges::find(mods, m_folder);
			m_form.m_mod = current == mods.end() ? -1 : static_cast<int>(current - mods.begin());
			keep_draft(m_status);
			return;
		}
		clear_wardrobe();
		if (selected_game_id() == game_id::silver_palace) {
			m_status.m_ask_replace = false;
			m_status.m_done_folder.clear();
		}
		m_form.m_mod = index;
		++m_mod_serial; // the pictures of the one before are no good any more
		m_status.m_mod_folder.clear();
		m_status.m_mod_message = {};
		m_status.m_mod_place.clear();
		m_status.m_details.clear();
		m_status.m_notes.clear();
		m_status.m_convert_state = convert_state::idle;
		m_status.m_convert_message = {};
		read_mod(fs::path(mods[index]));
	}

	// conversion ------------------------------------------------------------------------------------------------------

	bool c_session::importing() const {
		return selected_game_id() == game_id::silver_palace && m_converter.m_sp.m_import && m_status.m_inspection.m_finished.size() == 1;
	}

	void c_session::find_reason() {
		auto& reason = m_status.m_convert_off;
		const auto id = selected_game_id();
		const bool sp = id == game_id::silver_palace;
		if (sp && !m_converter.m_sp.m_inspect)
			reason = "Silver Palace inspection is unavailable in this version";
		else if (m_status.m_wardrobe_review)
			reason = "Finish the wardrobe review or go back first";
		else if (!m_converter.for_game(id).ready() && !importing())
			reason = cannot_convert_yet;
		else if (m_status.m_scripts.m_state != folder_state::good)
			reason = "Choose the scripts folder first";
		else if (m_status.m_game_state == game_state::unknown_version)
			reason = "This app does not know this version of Genshin yet";
		else if (m_status.m_game_state == game_state::unreadable)
			reason = sp ? "Silver Palace's files could not be read" : "Genshin's files could not be read";
		else if (m_status.m_game_state != game_state::found && (!game() || (sp && m_converter.m_sp.m_manage)))
			reason = "Choose the game folder first";
		else if (m_status.m_mod_state == mod_state::reading)
			reason = sp ? "The model is still being read" : "The mod is still being read";
		else if (m_status.m_mod_state == mod_state::refused)
			reason = sp ? "This file cannot be converted" : "This mod cannot be converted";
		else if (m_status.m_mod_state == mod_state::several && !m_status.m_inspection.m_finished.empty())
			reason = sp && m_converter.m_sp.m_import ? "Choose one finished set first" : preview_only_text(m_status.m_inspection);
		else if (m_status.m_mod_state != mod_state::ready)
			reason = sp ? "Choose a .glb model first" : "Choose a mod first";
		else if (sp && !importing() && (!m_status.m_inspection.m_finished.empty() || !m_status.m_inspection.m_convertible))
			reason = preview_only_text(m_status.m_inspection);
		else if (sp && !importing() && m_status.m_keys != key_state::found)
			reason = "The archive keys are missing, see above";
		else if (m_form.m_name.find_first_not_of(' ') == std::string::npos)
			reason = "Give the model a name first";
		else if (m_worker.busy())
			reason = "Wait until the other task is done";
		else
			reason.clear();
	}

	static bool edit_destination(const fs::path& root, const s_model& original, const std::string& name, const s_model_place& place) {
		const bool replace = name == original.m_manifest.m_name;
		if (place.m_folder.empty() || place.m_taken != replace || (place.m_folder == original.m_folder) != replace)
			return false;
		const auto catalog = model_wardrobes(root);
		if (!catalog || wardrobe_destination(original.m_folder, *catalog) || wardrobe_destination(place.m_folder, *catalog))
			return false;
		bool found = false;
		for (const auto& model : list_models(root)) {
			if (model.m_folder == original.m_folder) {
				if (model.m_damaged != original.m_damaged || model.m_bytes != original.m_bytes || manifest_text(model.m_manifest) != manifest_text(original.m_manifest))
					return false;
				found = true;
			} else if (model.m_folder.parent_path() == original.m_folder.parent_path() && model.m_manifest.m_game_id == game_id::genshin &&
				model.m_manifest.m_name == name && !wardrobe_destination(model.m_folder, *catalog)) {
				return false;
			}
		}
		return found;
	}

	static store_result store_conversion(const fs::path& root, const fs::path& work, const fs::path& place,
		const std::shared_ptr<const s_model>& original, const std::string& name, game_id id) {
		if (!original)
			return place_model(root, work, place, usual_patience, id);
		// keep the destination check and placement under the same recursive writer lock, including retries
		const c_library_lock writer(root);
		if (!writer)
			return store_result::in_use;
		const auto current = find_place(root, original->m_manifest.m_character_id, name);
		if (place != current.m_folder || !edit_destination(root, *original, name, current))
			return store_result::refused;
		return place_model(root, work, place);
	}

	static bool matches_edit(const s_convert_request& request, const s_inspection& found) {
		const auto installed = read_game(request.m_game);
		if (!installed || installed->m_id != game_id::genshin || installed->m_version != request.m_game_version || installed->m_edition != request.m_edition)
			return false;
		const auto text = read_file(request.m_output / manifest_name, 16 * 1024 * 1024);
		const auto manifest = text ? parse_manifest(*text) : std::nullopt;
		if (!manifest || manifest->m_game_id != game_id::genshin || manifest->m_name != request.m_name)
			return false;
		const auto options = linked_options(*manifest, found);
		if (!options || options->size() != request.m_options.size())
			return false;
		for (size_t i = 0; i < options->size(); ++i) {
			const auto& row = found.m_variants[i];
			if ((!row.m_parent_distance || row.applies_to(request.m_options[i - row.m_parent_distance])) &&
				static_cast<uint32_t>((*options)[i]) != request.m_options[i])
				return false;
		}
		return true;
	}

	void c_session::convert() {
		if (!m_edit && !m_status.m_editing_group && !m_status.m_ask_replace)
			request_conversion();
	}

	void c_session::request_conversion() {
		find_reason();
		if (m_status.locked() || !m_status.m_convert_off.empty() || m_check == check_state::closing || m_status.m_update_restart)
			return;
		clear_export_result(m_status);
		auto& name = m_form.m_name;
		name.erase(0, name.find_first_not_of(' '));
		name.erase(name.find_last_not_of(' ') + 1);

		const auto place = find_place(models(), importing() ? "finished" : m_status.m_inspection.m_character_id, name, selected_game_id());
		if (m_edit) {
			if (!edit_destination(models(), *m_edit->m_model, name, place)) {
				m_status.m_convert_state = convert_state::failed;
				m_status.m_convert_message = { message_level::error, "The model changed or the name is taken. Choose a new name or reopen the model." };
				return;
			}
			m_edit->m_confirmed = m_form.m_options;
		}
		m_place = place.m_folder;
		m_replacing = place.m_taken;
		m_status.m_ask_replace = place.m_taken;
		if (!place.m_taken)
			start_conversion();
	}

	void c_session::answer_replace(bool replace) {
		if (!std::exchange(m_status.m_ask_replace, false) || !replace || m_check == check_state::closing)
			return;
		if (m_edit) {
			const auto& original = *m_edit->m_model;
			const auto place = find_place(models(), original.m_manifest.m_character_id, m_form.m_name);
			if (m_form.m_name != original.m_manifest.m_name || m_edit->m_serial != m_mod_serial || m_form.m_mod != m_edit->m_before.m_mod ||
				m_form.m_options != m_edit->m_confirmed || m_place != place.m_folder || !edit_destination(models(), original, m_form.m_name, place)) {
				m_status.m_convert_state = convert_state::failed;
				m_status.m_convert_message = { message_level::error, "The model or choices changed. Check them before applying again." };
				return;
			}
		}
		start_conversion();
	}

	void c_session::start_conversion() {
		const auto id = selected_game_id();
		if (!game() || m_worker.busy())
			return;
		const bool finished = importing();
		const auto convert_mod = finished ? m_converter.m_sp.m_import : m_converter.for_game(id).m_convert;
		if (!convert_mod)
			return;
		m_status.m_convert_message = {};
		m_status.m_details.clear();
		m_status.m_notes.clear();
		m_status.m_done_folder.clear();
		m_status.m_progress = {};
		m_status.m_wardrobe_notes.clear();
		m_status.m_wardrobe_bytes = 0;
		if (m_status.m_wardrobe_available && !m_form.m_options.empty() && wardrobe_transformation(m_status.m_inspection.m_character_id).empty() &&
			wardrobe_context(static_cast<uint32_t>(m_form.m_options.front())) == "honor") {
			m_status.m_convert_state = convert_state::failed;
			m_status.m_convert_message = { message_level::error, "Transformation is unavailable for this character. Choose a Normal or Swimming look instead." };
			return;
		}
		m_running_name = m_form.m_name;
		m_work = make_work_folder(models());
		if (m_work.empty()) {
			const s_problem problem{ problem_kind::no_access };
			m_status.m_convert_state = convert_state::failed;
			m_status.m_convert_message = convert_message(problem, drive());
			return;
		}

		s_convert_request request;
		request.m_mod = m_folder;
		std::error_code ignored;
		if (finished && (lower_extension(m_folder) == ".pak" || lower_extension(m_folder) == ".ucas") && fs::is_regular_file(m_folder, ignored))
			request.m_mod.replace_extension(".utoc");
		request.m_game = game()->m_folder;
		request.m_edition = game()->m_edition;
		request.m_game_version = game()->m_version;
		request.m_output = m_work;
		request.m_name = m_form.m_name;
		// An outfit in a finished set is a preview choice; the whole set goes into the library.
		if (!finished) {
			for (const int option : m_form.m_options)
				request.m_options.push_back(static_cast<uint32_t>(option));
		}

		m_status.m_convert_state = convert_state::running;
		const auto original = m_edit ? m_edit->m_model : nullptr;
		const bool replaces = m_replacing;
		m_worker.start([this, request, models = models(), place = m_place, original, convert_mod, id, replaces](std::stop_token cancel) -> c_worker::finish {
			const auto refuse = [&](const char* text) -> c_worker::finish {
				const s_convert_result result{ convert_status::failed, { { problem_kind::no_access, {}, 0, {}, true, text } } };
				return [this, result] { end_conversion(result, store_result::refused); };
			};
			std::optional<c_library_lock> writer;
			if (id == game_id::silver_palace) {
				if (!wait_for_lock(writer, models, std::chrono::minutes(1), cancel)) {
					if (cancel.stop_requested())
						return [this] { end_conversion({ convert_status::cancelled }, store_result::refused); };
					return refuse("Another program is converting a model. Try again when it is done.");
				}
				std::error_code error;
				if (!replaces && fs::exists(place, error))
					return refuse("Another program has just made a model with this name. Choose another name.");
			}
			auto result = convert_mod(request, [this](const s_progress& progress) { m_worker.report(progress); }, cancel);
			auto stored = store_result::refused;
			if (result.m_status == convert_status::done) {
				if (cancel.stop_requested())
					result.m_status = convert_status::cancelled;
				else if (original && !matches_edit(request, m_status.m_inspection)) {
					result.m_status = convert_status::failed;
					result.m_problems.push_back({ problem_kind::not_supported, {}, 0, {}, true, "The game or mod choices changed. Reopen the original mod before editing." });
				} else if (id == game_id::silver_palace)
					stored = store_sp(result, cancel);
				else
					stored = store_conversion(models, request.m_output, place, original, request.m_name, id);
			}
			return [this, result, stored] { end_conversion(result, stored); };
		}, [this] {
			s_convert_result result;
			result.m_problems.push_back({ problem_kind::internal, {}, 0, "stopped by an exception" });
			end_conversion(result, store_result::refused);
		});
	}

	store_result c_session::store_sp(s_convert_result& result, std::stop_token cancel) const {
		const auto refuse = [&](const char* text) {
			result.m_status = convert_status::failed;
			result.m_problems.push_back({ problem_kind::no_access, {}, 0, {}, true, text });
			return store_result::refused;
		};
		const auto root = models();
		// Recursive during conversion; save_again starts on a fresh thread.
		const c_library_lock writer(root);
		if (!writer)
			return store_result::in_use;
		const auto character = importing() ? "finished" : m_status.m_inspection.m_character_id;
		const auto place = find_place(root, character, m_running_name, game_id::silver_palace);
		if (m_place.empty() || m_place != place.m_folder || place.m_taken != m_replacing)
			return refuse("The destination changed. Choose the model again.");
		if (m_replacing) {
			if (const auto manage = m_converter.m_sp.m_manage) {
				const auto checked = manage(sp::install_action::status, m_status.m_scripts.m_path, *game(), {}, cancel);
				if (cancel.stop_requested()) {
					result.m_status = convert_status::cancelled;
					return store_result::refused;
				}
				const auto row = std::ranges::find(checked.m_rows, m_place, &sp::s_install_row::m_folder);
				if (!checked.m_ok || row == checked.m_rows.end())
					return refuse("Could not check the game folder. Refresh the library before replacing this model.");
				if (row->m_presence != sp::presence::absent || !unlinked_model(m_place))
					return refuse("Remove this model from the game folder before replacing it, or choose another name.");
				if (!row->m_can_replace)
					return refuse("Cannot verify this model for replacement. Choose another name.");
			} else {
				std::vector<std::string> copies;
				if (!unlinked_model(m_place, &copies))
					return refuse("Could not check the model files. Choose another name.");
			}
		}
		if (cancel.stop_requested()) {
			result.m_status = convert_status::cancelled;
			return store_result::refused;
		}
		return place_model(root, m_work, m_place, usual_patience, game_id::silver_palace, m_replacing);
	}

	void c_session::end_conversion(const s_convert_result& result, store_result stored) {
		auto& status = m_status;
		const auto id = selected_game_id();
		if (result.m_status == convert_status::done && stored == store_result::in_use) {
			status.m_convert_state = convert_state::blocked;
			status.m_convert_message = { message_level::warning, std::string(in_use_text) };
			m_left_out = result.m_problems;
			return; // the finished model waits
		}

		if (result.m_status == convert_status::done && stored == store_result::done) {
			status.m_convert_state = convert_state::done;
			status.m_convert_message = { message_level::good, m_running_name + " is ready. Open the Models tab in the script." };
			auto notes = result.m_problems;
			if (id == game_id::silver_palace) {
				status.m_convert_message.m_text = m_running_name + (importing() ? " was added to the library." : " is ready.");
				status.m_done_folder = m_place;
				// the page says this itself, always in sight
				std::erase_if(notes, [](const s_problem& problem) { return problem.m_note == problem_note::unproven; });
			}
			if (!notes.empty()) {
				status.m_details = details_text(notes, game() ? game_name(*game()) : std::string(), id);
				for (const auto& problem : notes) {
					const auto text = note_text(problem);
					if (std::find(status.m_notes.begin(), status.m_notes.end(), text) == status.m_notes.end())
						status.m_notes.push_back(text);
				}
			}
			m_sources[m_place] = { status.m_mod, m_form.m_mod >= 0 && m_form.m_mod < static_cast<int>(status.m_mods.size()) ? status.m_mods[static_cast<size_t>(m_form.m_mod)] : std::string() };
			m_work.clear();
			finish_edit(false);
			if (id == game_id::silver_palace && m_converter.m_sp.m_manage) {
				start_library();
				list();
			} else {
				list();
				start_library();
			}
			return;
		}

		drop_blocked();
		if (result.m_status == convert_status::cancelled) {
			status.m_convert_state = convert_state::cancelled;
			status.m_convert_message = { message_level::note, "Cancelled. Nothing was saved." };
			return;
		}
		auto problems = result.m_problems;
		if (!first_blocking(problems))
			problems.push_back(stored == store_result::no_access ? s_problem{ problem_kind::no_access } :
				s_problem{ problem_kind::internal, {}, 0, result.m_status == convert_status::done ? "the finished model was not accepted" : "no reason was given" });
		status.m_convert_state = convert_state::failed;
		if (id == game_id::silver_palace && m_converter.m_sp.m_manage && m_replacing && m_check != check_state::closing)
			list();
		status.m_convert_message = convert_message(*first_blocking(problems), drive(), id);
		status.m_details = details_text(problems, game() ? game_name(*game()) : std::string(), id);
	}

	void c_session::save_again() {
		const auto id = selected_game_id();
		if (m_status.m_convert_state != convert_state::blocked || m_check == check_state::closing)
			return;
		const auto done = [this](store_result stored) {
			end_conversion({ convert_status::done, std::exchange(m_left_out, {}) }, stored);
		};
		const auto original = m_edit ? m_edit->m_model : nullptr;
		if (m_worker.start([this, models = models(), work = m_work, place = m_place, done, original, name = m_running_name, id](std::stop_token cancel) -> c_worker::finish {
			if (id == game_id::silver_palace) {
				s_convert_result result{ convert_status::done, m_left_out };
				const auto stored = store_sp(result, cancel);
				return [this, result, stored] {
					m_left_out.clear();
					end_conversion(result, stored);
				};
			}
			const auto stored = store_conversion(models, work, place, original, name, id);
			return [done, stored] { done(stored); };
		}, [done] { done(store_result::no_access); }))
			m_status.m_convert_state = convert_state::saving;
	}

	void c_session::drop_blocked() {
		if (m_work.empty())
			return;
		const auto work = std::exchange(m_work, {});
		if (selected_game_id() == game_id::silver_palace)
			drop_sp_work_folder(work);
		else
			drop_work_folder(work);
	}

	void c_session::cancel_for_close() {
		stop_update();
		m_check = check_state::closing;
		m_refresh_pending = false;
		m_models_worker.cancel();
		m_status.m_refreshing_models = false;
		if (m_status.m_managing || m_verifying_import)
			m_worker.cancel();
		m_next_mod.clear();
		cancel();
	}

	void c_session::cancel() {
		if (m_status.m_wardrobe_review)
			discard_wardrobe(false);
		else if (m_status.m_convert_state == convert_state::running) {
			m_status.m_convert_state = convert_state::stopping;
			m_worker.cancel();
		} else if (m_status.m_convert_state == convert_state::blocked) {
			drop_blocked();
			m_status.m_convert_state = convert_state::cancelled;
			m_status.m_convert_message = { message_level::note, "Cancelled. Nothing was saved." };
		} else if (m_status.m_mod_state == mod_state::reading) {
			m_worker.cancel();
			if (m_relink && m_next_mod.empty())
				clear_mod({}); // invalidate even a successful result waiting for poll
			else
				m_relink.reset();
		} else if (m_relink) {
			m_relink.reset();
		}
	}

	void c_session::invalidate_on_game_switch() {
		// the selected game just changed: drop everything tied to the old one.
		// callers already refused when m_worker.busy(), so nothing in flight to cancel.
		clear_mod({});
		m_status.m_models.clear();
		m_status.m_model_groups.clear();
		m_status.m_models_message = {};
		m_status.m_library_message = {};
		m_status.m_remove_blocked = false;
		m_removing.clear();
		m_place.clear();
		m_running_name.clear();
		m_left_out.clear();
		m_sources.clear();
	}

	game_id c_session::selected_game_id() const {
		const auto* const g = game();
		return g ? g->m_id : game_id::genshin;
	}

	void c_session::refresh_folders(bool tidied) {
		check_scripts(m_scripts_start);
		if (tidied)
			tidy();
		list();
		read_waiting_mod();
		find_reason();
	}

	void c_session::refresh() {
		if (m_check == check_state::closing)
			return;
		m_refresh_pending = m_status.locked() || m_worker.busy() || m_edit.has_value();
		if (m_refresh_pending)
			return;
		take_games();
		refresh_folders();
	}

	// update ----------------------------------------------------------------------------------------------------------

	void c_session::set_check(bool enabled) {
		if (m_check == check_state::closing || enabled == m_status.m_update_check)
			return;
		m_status.m_update_check = enabled;
		if (!enabled)
			stop_update();
		else if (m_self_update && !m_status.m_update_restart)
			m_check = check_state::pending;
	}

	void c_session::stop_update() {
		m_check = check_state::idle;
		m_update_worker.cancel();
		if (m_staged.m_state == update_state::ready) {
			DeleteFileW(m_staged.m_file.c_str());
			m_staged = {};
		}
		m_status.m_update_message = {};
	}

	void c_session::start_update() {
		m_check = check_state::running;
		m_status.m_update_message = { message_level::note, "Checking for updates..." };
		try {
			m_update_worker.start([this](std::stop_token cancel) -> c_worker::finish {
				const auto exe = program_path();
				// an earlier process may still be releasing the old exe
				for (int i = 0; i < 8 && !exe.empty() && !cancel.stop_requested(); ++i) {
					tidy_program(exe);
					std::error_code ignored;
					if (!fs::exists(old_program(exe), ignored) && !fs::exists(new_program(exe), ignored))
						break;
					std::this_thread::sleep_for(std::chrono::milliseconds(250));
				}
				auto result = fetch_update(exe, version(), cancel);
				return [this, result = std::move(result)]() mutable { finish_update(std::move(result)); };
			}, [this] { finish_update({}); });
		} catch (const std::system_error&) {
			finish_update({}); // could not start the thread
		}
	}

	void c_session::finish_update(s_update result) {
		// off then on while the old job was finishing: discard that result, keep the pending check
		if (m_check != check_state::running) {
			if (result.m_state == update_state::ready)
				DeleteFileW(result.m_file.c_str());
			return;
		}
		m_check = check_state::idle;
		switch (result.m_state) {
		case update_state::check_failed:
			m_status.m_update_message = { message_level::warning, "Could not check for updates." };
			break;
		case update_state::current:
			m_status.m_update_message = { message_level::good, "Mesh Tool is up to date." };
			break;
		case update_state::download_failed:
			m_status.m_update_message = { message_level::error, "Could not download, verify or save the update." };
			break;
		case update_state::ready:
			m_status.m_update_message = updating_text(result.m_tag);
			m_staged = std::move(result);
			break;
		}
	}

	void c_session::apply_update() {
		const auto staged = std::exchange(m_staged, {});
		install_result result = install_result::failed;
		try {
			auto args = relaunch_arguments(GetCommandLineW());
			if (!args.empty())
				args += L' ';
			args += L"--updated " + from_utf8(staged.m_tag);
			result = install_update(program_path(), staged, args);
		} catch (...) {
			// staging and verification can fail without stopping the session
		}
		if (result == install_result::launched) {
			m_status.m_update_restart = true;
			return;
		}
		DeleteFileW(staged.m_file.c_str());
		m_status.m_update_message = { message_level::error, result == install_result::restore_failed
			? "Update failed. Restore the .old file before restarting."
			: "Could not install or start the update." };
	}

	void c_session::toggle_update() {
		if (m_check == check_state::closing)
			return;
		set_check(!m_status.m_update_check);
		if (m_status.m_scripts.m_state == folder_state::good && (selected_game_id() != game_id::silver_palace || is_sp_output(models(), game()->m_folder)))
			set_update_enabled(m_status.m_scripts.m_path, m_status.m_update_check);
	}
}
