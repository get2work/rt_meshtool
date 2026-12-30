// SPDX-License-Identifier: GPL-3.0-or-later
#include "session/session.h"

#include <Windows.h>

#include <algorithm>
#include <system_error>

#include "core/sp/sp.h"
#include "core/version.h"
#include "session/texts.h"
#include "system/files.h"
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

	c_session::c_session(s_converter converter, const fs::path& start, bool self_update, std::string_view updated)
		: m_converter(std::move(converter)), m_self_update(self_update) {
		take_games();
		m_status.m_outside = !find_scripts_folder(start, selected_game_id()) && !find_scripts_folder(start);
		if (!m_status.m_outside)
			take_scripts(start);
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
		stop_update();
		m_check = check_state::closing;
		while (m_worker.busy() && !m_worker.poll())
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
			!m_worker.busy() && !m_status.locked() && !m_status.m_ask_replace && !m_edit && !m_relink && !m_status.m_draft_dirty)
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
		if (previous.m_path != m_status.m_scripts.m_path || m_status.m_scripts.m_state != folder_state::good) {
			clear_export_result(m_status);
			m_status.m_editing_group = false;
		}
		if (m_status.m_wardrobe_available && m_status.m_scripts.m_state == folder_state::good &&
			(previous.m_state != folder_state::good || previous.m_path != m_status.m_scripts.m_path))
			load_wardrobe();
	}

	void c_session::take_scripts(const fs::path& folder) {
		m_scripts_start = folder;
		check_scripts(m_scripts_start);
		m_status.m_ask_replace = false;
		if (m_status.m_scripts.m_state == folder_state::good && selected_game_id() == game_id::genshin) {
			tidy_models(models(), selected_game_id());
			tidy_unpacked(models());
		}
		m_status.m_models_message = {};
		m_status.m_remove_blocked = false;
		m_status.m_library_message = {};
		list();
		if (m_self_update && m_status.m_scripts.m_state != folder_state::network)
			set_check(update_enabled(m_status.m_scripts.m_path));
	}

	void c_session::choose_scripts(const fs::path& folder) {
		if (!m_status.locked() && !m_worker.busy() && !m_edit)
			take_scripts(folder);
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
		refresh_folders();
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
		refresh_folders();
	}

	std::string c_session::drive() const {
		return to_text(m_status.m_scripts.m_path.root_name());
	}

	// models ----------------------------------------------------------------------------------------------------------

	void c_session::list() {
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

	void c_session::remove(int index) {
		if (m_status.locked() || m_edit || m_status.m_editing_group || index < 0 || index >= static_cast<int>(m_status.m_models.size()))
			return;
		start_removing(m_status.m_models[index].m_model.m_folder);
	}

	void c_session::remove_again() {
		if (m_status.m_remove_blocked && !m_status.locked() && !m_edit && !m_status.m_editing_group)
			start_removing(m_removing);
	}

	void c_session::start_removing(const fs::path& folder) {
		const auto id = selected_game_id();
		if (id != game_id::genshin)
			return;
		const auto done = [this](store_result result) {
			m_status.m_models_message = { message_level::error, removed_text(result) };
			m_status.m_remove_blocked = result == store_result::in_use;
			if (result == store_result::done)
				m_sources.erase(m_removing);
			list();
			if (result == store_result::done)
				start_library(true);
		};
		const bool started = m_worker.start([models = models(), folder, done, id](std::stop_token) -> c_worker::finish {
			const auto result = remove_model(models, folder, usual_patience, id);
			return [done, result] { done(result); };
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
		if (id != game_id::genshin || m_status.m_scripts.m_state != folder_state::good || !game() || m_worker.busy())
			return;
		const auto library = m_converter.for_game(id).m_library;
		if (!library)
			return;
		s_library_request request;
		request.m_scripts = m_status.m_scripts.m_path;
		request.m_game = game()->m_folder;
		request.m_game_running = game_running(id);
		const auto take = [this, removed](const s_library_result& result) {
			m_status.m_library_message = library_message(result);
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
		m_worker.start([this, request, take, library](std::stop_token cancel) -> c_worker::finish {
			const auto result = library(request, [this](const s_progress& progress) { m_worker.report(progress); }, cancel);
			return [take, result] { take(result); };
		}, [take] {
			s_library_result result;
			result.m_problems.push_back({ problem_kind::internal, {}, 0, "stopped by an exception" });
			take(result);
		});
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

	void c_session::edit_group(int index, const fs::path& source) {
		if (index < 0 || static_cast<size_t>(index) >= m_status.m_model_groups.size())
			return;
		const auto& group = m_status.m_model_groups[index];
		if (group.m_id.empty() || group.m_indices.empty())
			return;
		// one member can supply the source, but the entire published group has to match it
		int member = group.m_indices.front();
		for (const int row : group.m_indices) {
			if (row < 0 || static_cast<size_t>(row) >= m_status.m_models.size())
				return;
			const auto& model = m_status.m_models[row];
			if (model.m_model.m_manifest.m_character_id != group.m_character_id || model.m_model.m_manifest.m_outfit_id != group.m_outfit_id)
				return;
			if (model.m_has_source)
				member = row;
		}
		begin_edit(member, source, group.m_id);
	}

	void c_session::begin_edit(int index, const fs::path& source, std::string group) {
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
			return take_edit({ model, std::move(group) });
		}

		const auto known = m_sources.find(model->m_folder);
		if (source.empty() && known == m_sources.end()) {
			m_status.m_models_message = { message_level::warning, "Choose the original mod folder or ZIP to edit this model." };
			return;
		}
		if (dirty_wardrobe())
			return keep_draft(m_status);
		const auto input = source.empty() ? known->second.m_mod : source;
		open_mod(input);
		if (m_status.m_mod_state == mod_state::reading) {
			m_relink = s_relink{ model, std::move(group) };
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
		const bool mesh = extension == ".glb" || extension == ".fbx" || extension == ".uasset";
		if (!game() && (converter.m_inspect || m_converter.m_sp.m_inspect) &&
			(directory || extension == ".zip" || extension == ".ini" || (mesh && m_converter.m_sp.m_inspect))) {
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
		if (id == game_id::silver_palace && extension != ".zip")
			return refuse_mod({ message_level::warning, "Choose a .glb, .fbx, .uasset, folder or .zip to inspect." });
		if (extension != ".zip")
			return refuse_mod({ message_level::warning, "This app opens folders and .zip files. Extract this file first, then drop the folder." });
		if (!converter.m_inspect) {
			m_status.m_mod_state = mod_state::unread;
			return;
		}
		if (!converter.m_unpack)
			return refuse_mod({ message_level::warning, "This version cannot open .zip files yet. Extract it first, then drop the folder." });
		if (m_status.m_scripts.m_state != folder_state::good)
			return refuse_mod({ message_level::warning, "Choose the scripts folder first, then this zip again." });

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
		const auto take = [this, folder, serial = m_mod_serial](const s_inspection& inspection) {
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
			for (const auto& mod : inspection.m_mods) {
				const auto below = mod.lexically_relative(folder);
				m_status.m_mods.push_back(to_text(below.empty() ? mod.filename() : below));
			}
			m_folder.clear();
			m_form = {};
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
		if (!problem && (!found.m_character_id.empty() || (silver_palace && !found.m_parts.empty()))) {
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
			m_status.m_details = details_text(found.m_problems, {});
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

	void c_session::find_reason() {
		auto& reason = m_status.m_convert_off;
		if (selected_game_id() == game_id::silver_palace)
			reason = m_converter.m_sp.m_inspect ? "Silver Palace supports offline inspection and preview only" : "Silver Palace inspection is unavailable in this version";
		else if (m_status.m_wardrobe_review)
			reason = "Finish the wardrobe review or go back first";
		else if (!m_converter.ready())
			reason = cannot_convert_yet;
		else if (m_status.m_scripts.m_state != folder_state::good)
			reason = "Choose the scripts folder first";
		else if (m_status.m_game_state == game_state::unknown_version)
			reason = "This app does not know this version of Genshin yet";
		else if (m_status.m_game_state == game_state::unreadable)
			reason = "Genshin's files could not be read";
		else if (m_status.m_game_state != game_state::found && !game())
			reason = "Choose the game folder first";
		else if (m_status.m_mod_state == mod_state::reading)
			reason = "The mod is still being read";
		else if (m_status.m_mod_state == mod_state::refused)
			reason = "This mod cannot be converted";
		else if (m_status.m_mod_state != mod_state::ready)
			reason = "Choose a mod first";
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
		const std::shared_ptr<const s_model>& original, const std::string& name) {
		if (!original)
			return place_model(root, work, place);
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
		if (m_status.locked() || !m_status.m_convert_off.empty())
			return;
		clear_export_result(m_status);
		auto& name = m_form.m_name;
		name.erase(0, name.find_first_not_of(' '));
		name.erase(name.find_last_not_of(' ') + 1);

		const auto place = find_place(models(), m_status.m_inspection.m_character_id, name, selected_game_id());
		if (m_edit) {
			if (!edit_destination(models(), *m_edit->m_model, name, place)) {
				m_status.m_convert_state = convert_state::failed;
				m_status.m_convert_message = { message_level::error, "The model changed or the name is taken. Choose a new name or reopen the model." };
				return;
			}
			m_edit->m_confirmed = m_form.m_options;
		}
		m_place = place.m_folder;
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
		if (id != game_id::genshin || !game() || m_worker.busy())
			return;
		const auto convert_mod = m_converter.for_game(id).m_convert;
		if (!convert_mod)
			return;
		m_status.m_convert_message = {};
		m_status.m_details.clear();
		m_status.m_notes.clear();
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
		request.m_game = game()->m_folder;
		request.m_edition = game()->m_edition;
		request.m_game_version = game()->m_version;
		request.m_output = m_work;
		request.m_name = m_form.m_name;
		for (const int option : m_form.m_options)
			request.m_options.push_back(static_cast<uint32_t>(option));

		m_status.m_convert_state = convert_state::running;
		const auto original = m_edit ? m_edit->m_model : nullptr;
		m_worker.start([this, request, models = models(), place = m_place, original, convert_mod](std::stop_token cancel) -> c_worker::finish {
			auto result = convert_mod(request, [this](const s_progress& progress) { m_worker.report(progress); }, cancel);
			auto stored = store_result::refused;
			if (result.m_status == convert_status::done) {
				if (cancel.stop_requested())
					result.m_status = convert_status::cancelled;
				else if (original && !matches_edit(request, m_status.m_inspection)) {
					result.m_status = convert_status::failed;
					result.m_problems.push_back({ problem_kind::not_supported, {}, 0, {}, true, "The game or mod choices changed. Reopen the original mod before editing." });
				} else
					stored = store_conversion(models, request.m_output, place, original, request.m_name);
			}
			return [this, result, stored] { end_conversion(result, stored); };
		}, [this] {
			s_convert_result result;
			result.m_problems.push_back({ problem_kind::internal, {}, 0, "stopped by an exception" });
			end_conversion(result, store_result::refused);
		});
	}

	void c_session::end_conversion(const s_convert_result& result, store_result stored) {
		auto& status = m_status;
		if (result.m_status == convert_status::done && stored == store_result::in_use) {
			status.m_convert_state = convert_state::blocked;
			status.m_convert_message = { message_level::warning, std::string(in_use_text) };
			m_left_out = result.m_problems;
			return; // the finished model waits
		}

		if (result.m_status == convert_status::done && stored == store_result::done) {
			status.m_convert_state = convert_state::done;
			status.m_convert_message = { message_level::good, m_running_name + " is ready. Open the Models tab in the script." };
			if (!result.m_problems.empty()) {
				status.m_details = details_text(result.m_problems, game() ? game_name(*game()) : std::string());
				for (const auto& problem : result.m_problems) {
					auto text = problem.m_text.empty() ? problem.m_detail : problem.m_text;
					if (text.empty())
						text = "Something of the mod was left out";
					if (text.front() >= 'a' && text.front() <= 'z')
						text.front() = static_cast<char>(text.front() - 'a' + 'A');
					if (text.back() != '.')
						text += '.';
					if (std::find(status.m_notes.begin(), status.m_notes.end(), text) == status.m_notes.end())
						status.m_notes.push_back(text);
				}
			}
			m_sources[m_place] = { status.m_mod, m_form.m_mod >= 0 && m_form.m_mod < static_cast<int>(status.m_mods.size()) ? status.m_mods[static_cast<size_t>(m_form.m_mod)] : std::string() };
			m_work.clear();
			finish_edit(false);
			list();
			start_library();
			return;
		}

		drop_work_folder(std::exchange(m_work, {}));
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
		status.m_convert_message = convert_message(*first_blocking(problems), drive());
		status.m_details = details_text(problems, game() ? game_name(*game()) : std::string());
	}

	void c_session::save_again() {
		const auto id = selected_game_id();
		if (id != game_id::genshin || m_status.m_convert_state != convert_state::blocked)
			return;
		const auto done = [this](store_result stored) {
			end_conversion({ convert_status::done, std::exchange(m_left_out, {}) }, stored);
		};
		const auto original = m_edit ? m_edit->m_model : nullptr;
		if (m_worker.start([models = models(), work = m_work, place = m_place, done, original, name = m_running_name](std::stop_token) -> c_worker::finish {
			const auto stored = store_conversion(models, work, place, original, name);
			return [done, stored] { done(stored); };
		}, [done] { done(store_result::no_access); }))
			m_status.m_convert_state = convert_state::saving;
	}

	void c_session::drop_blocked() {
		if (!m_work.empty())
			drop_work_folder(std::exchange(m_work, {}));
	}

	void c_session::cancel_for_close() {
		stop_update();
		m_check = check_state::closing;
		m_refresh_pending = false;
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
			m_relink.reset();
			m_worker.cancel();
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

	void c_session::refresh_folders() {
		check_scripts(m_scripts_start);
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
