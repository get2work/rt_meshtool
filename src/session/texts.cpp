// SPDX-License-Identifier: GPL-3.0-or-later
#include "session/texts.h"

#include <algorithm>
#include <regex>

#include "core/build/guard.h"
#include "core/sp/sp.h"
#include "core/version.h"

namespace rt_meshtool {
	static s_message warning(std::string text) { return { message_level::warning, std::move(text) }; }
	static s_message error(std::string text) { return { message_level::error, std::move(text) }; }

	s_message scripts_message(folder_state state) {
		switch (state) {
		case folder_state::empty: return { message_level::note, "Choose the Perception folder your scripts are in." };
		case folder_state::good: return { message_level::good, "Found. Models are saved in rt_genshin\\models." };
		case folder_state::wrong: return warning("There is no rt_genshin folder in here. Choose the folder that contains it.");
		case folder_state::gone: return warning("This folder is no longer there. Choose it again.");
		case folder_state::no_access: return error("Windows does not allow writing here. Move the scripts folder, or allow this app in Windows Security under \"Controlled folder access\".");
		case folder_state::network: return warning("The scripts folder must be on a drive of this PC.");
		}
		return {};
	}

	s_message scripts_message(folder_state state, game_id id) {
		if (id == game_id::silver_palace) {
			switch (state) {
			case folder_state::good: return { message_level::good, "Found. Models are saved in rt_sp\\assets\\models." };
			case folder_state::wrong: return warning("There is no rt_sp folder in here. Choose the folder that contains it.");
			case folder_state::no_access: return error("This folder cannot be written to, or it lies inside the game. Choose another scripts folder.");
			default: break;
			}
		}
		return scripts_message(state);
	}

	s_message keys_message(key_state state) {
		switch (state) {
		case key_state::found: return {};
		case key_state::missing: return warning("Missing. Converting needs your own archive_keys.txt in the rt_sp folder of the scripts folder.");
		case key_state::wrong_setting: return warning("The file named in RT_MESHTOOL_SP_KEYS is not there. Correct or remove that variable, then start the app again.");
		}
		return {};
	}

	s_message game_message(game_state state, std::string_view version, game_id id) {
		const bool sp = id == game_id::silver_palace;
		switch (state) {
		case game_state::found: return {};
		case game_state::not_found:
			return sp
				? warning("Silver Palace was not found. Choose the install root that contains Binaries\\Win64.")
				: warning("Genshin was not found. Choose the folder that contains GenshinImpact.exe.");
		case game_state::wrong_folder:
			return sp
				? warning("SilverPalaceClient-Win64-Shipping.exe is not in this folder.")
				: warning("GenshinImpact.exe is not in this folder.");
		case game_state::unreadable:
			return sp
				? warning("Silver Palace's files could not be read. Let the launcher finish its update, then try again.")
				: warning("Genshin's version could not be read from config.ini.");
		case game_state::unknown_version: {
			const auto known = version.substr(0, version.find('.', version.find('.') + 1)); // people say 7.3, not 7.3.0
			const auto title = sp ? "Silver Palace " : "Genshin ";
			return warning("This app does not know " + std::string(title) + std::string(known) + " yet. Get the newest version of the app.");
		}
		}
		return {};
	}

	s_message game_message(game_state state, std::string_view version) {
		return game_message(state, version, game_id::genshin);
	}

	std::string stage_text(convert_stage stage) {
		switch (stage) {
		case convert_stage::reading_game: return "Reading the game's files";
		case convert_stage::building_model: return "Building the model";
		case convert_stage::textures: return "Textures";
		case convert_stage::picture: return "Picture";
		case convert_stage::saving: return "Saving";
		}
		return {};
	}

	std::string size_text(uint64_t bytes) {
		constexpr uint64_t megabyte = 1024 * 1024;
		return bytes < megabyte ? "< 1 MB" : std::to_string((bytes + megabyte / 2) / megabyte) + " MB";
	}

	static std::string subject_or(const s_problem& problem, std::string_view otherwise) {
		return problem.m_subject.empty() ? std::string(otherwise) : problem.m_subject;
	}

	static std::string sentence(std::string text) {
		if (!text.empty() && text.back() != '.')
			text += '.';
		return text;
	}

	std::string note_text(const s_problem& problem) {
		auto text = problem.m_text.empty() ? problem.m_detail : problem.m_text;
		if (text.empty())
			text = "Something of the mod was left out";
		if (text.front() >= 'a' && text.front() <= 'z')
			text.front() = static_cast<char>(text.front() - 'a' + 'A');
		return sentence(std::move(text));
	}

	std::string preview_only_text(const s_inspection& found) {
		if (!found.m_finished.empty())
			return std::string(sp::finished_text);
		if (!found.m_preview_only.empty())
			return "This model can only be previewed: " + sentence(found.m_preview_only);
		return "Only a single rigged .glb can be converted for Silver Palace. This can only be previewed.";
	}

	std::string finished_set_text(const s_finished_set& set) {
		return set.m_name + ", " + size_text(set.m_bytes) + (set.m_replaces.empty() ? "" : ", replaces " + set.m_replaces);
	}

	static s_message access_message(s_problem problem, const char* fallback) {
		if (problem.m_text == "File access failed.")
			problem.m_text.clear();
		if (problem.m_text.empty() && problem.m_detail.empty() && problem.m_subject.empty() && !problem.m_line)
			return error(fallback);
		explain(problem);
		return error(std::move(problem.m_text));
	}

	s_message mod_message(const s_problem& problem) {
		switch (problem.m_kind) {
		case problem_kind::no_mod: return warning("No mod was found here. Choose the folder that contains the .ini file.");
		case problem_kind::unknown_character: return error("This mod's character was not recognised.");
		case problem_kind::not_supported:
			return error(problem.m_detail.empty() ? "This mod cannot be converted." : sentence("This mod cannot be converted: " + problem.m_detail));
		case problem_kind::file_missing: return error("The mod is incomplete: " + subject_or(problem, "a file") + " is missing.");
		case problem_kind::file_damaged: return error("The mod is damaged: " + subject_or(problem, "a file") + " could not be read.");
		case problem_kind::no_access: return access_message(problem, "Windows does not allow reading this mod.");
		case problem_kind::game_unknown:
		case problem_kind::game_unreadable: return convert_message(problem, {});
		default: return error("The mod could not be read.");
		}
	}

	s_message mod_message(unpack_status status) {
		switch (status) {
		case unpack_status::password: return warning("This archive needs a password. Extract it first, then drop the folder.");
		case unpack_status::parts: return warning("This archive is split into several files. Extract it first, then drop the folder.");
		case unpack_status::disk_full: return error("Not enough space to extract this archive.");
		case unpack_status::too_large: return error("This archive is too large to be a mod.");
		case unpack_status::not_supported: return error("This app cannot extract this kind of archive, or a name in it. Extract it first, then drop the folder.");
		case unpack_status::no_access: return error("Windows does not allow extracting this archive into the scripts folder.");
		default: return error("This archive could not be opened. Extract it first, then drop the folder.");
		}
	}

	std::string place_text(const s_problem& problem) {
		if (problem.m_kind == problem_kind::game_unreadable || problem.m_kind == problem_kind::no_access)
			return {}; // already in the message
		return problem.m_subject.empty() || !problem.m_line ? std::string() : problem.m_subject + ", line " + std::to_string(problem.m_line);
	}

	s_message convert_message(const s_problem& problem, std::string_view drive) {
		switch (problem.m_kind) {
		case problem_kind::disk_full:
			return error("Not enough space on " + std::string(drive) + (problem.m_subject.empty() ? "" : " " + problem.m_subject + " are needed."));
		case problem_kind::game_unknown: return warning("This app does not know this version of Genshin yet. Get the newest version of the app.");
		case problem_kind::no_access: return access_message(problem, "Windows does not allow writing into the scripts folder.");
		case problem_kind::game_unreadable: {
			auto shown = problem;
			explain(shown);
			return warning(std::move(shown.m_text));
		}
		case problem_kind::internal: return error("The model could not be converted.");
		default: return mod_message(problem);
		}
	}

	s_message convert_message(const s_problem& problem, std::string_view drive, game_id id) {
		if (id != game_id::silver_palace || problem.m_kind == problem_kind::disk_full || problem.m_text.empty())
			return convert_message(problem, drive);
		return error(without_paths(note_text(problem)));
	}

	std::string presence_text(const sp::s_install_row& row) {
		if (row.m_folder.empty())
			return {};
		switch (row.m_presence) {
		case sp::presence::absent: return {};
		case sp::presence::linked: return "Linked in the game folder";
		case sp::presence::copied: return "Copied to the game folder";
		case sp::presence::partial: return "Incomplete set in the game folder";
		case sp::presence::foreign: return "Other files in the game folder";
		}
		return {};
	}

	std::string fit_text(const sp::s_install_row& row) {
		switch (row.m_fit) {
		case sp::fit::unchecked: return "Not checked";
		case sp::fit::matches: return "Up to date";
		case sp::fit::changed: return "Convert again";
		case sp::fit::unavailable: return "Cannot check game files";
		case sp::fit::finished: return "Finished mod: game version unknown";
		}
		return {};
	}

	std::string left_models_text(size_t count) {
		return (count == 1 ? "A model is" : std::to_string(count) + " models are") + std::string(" still in rt_sp\\models: damaged, in use, with other files beside it, or its place is taken. "
			"Models belong in rt_sp\\assets\\models now.");
	}

	std::string removed_text(store_result result) {
		switch (result) {
		case store_result::done: return {};
		case store_result::in_use: return std::string(in_use_text);
		case store_result::no_access: return "Windows does not allow removing this model.";
		case store_result::refused: return "This model was changed by another program and was left as it is.";
		}
		return {};
	}

	s_message library_message(const s_library_result& result) {
		if (result.m_status == convert_status::cancelled)
			return {};
		if (result.m_status == convert_status::failed) {
			const auto found = std::find_if(result.m_problems.begin(), result.m_problems.end(), [](const s_problem& problem) { return problem.m_blocks; });
			return { message_level::error, found != result.m_problems.end() && !found->m_text.empty() ? found->m_text : "The library could not be updated." };
		}
		std::string text = !result.m_changed ? "The library is up to date."
			: result.m_restart ? "New models are in the library. Restart the game to use them."
			: "The library was updated.";
		for (const auto& problem : result.m_problems)
			if (!problem.m_blocks && !problem.m_text.empty())
				text += " " + problem.m_text;
		return { result.m_changed ? message_level::good : message_level::note, text };
	}

	s_message library_message(const s_library_result& result, game_id id) {
		if (id != game_id::silver_palace)
			return library_message(result);
		std::string text;
		for (const auto& problem : result.m_problems)
			if (!problem.m_text.empty())
				text += (text.empty() ? "" : " ") + problem.m_text;
		return { message_level::warning, text };
	}

	s_message updating_text(std::string_view tag) {
		return { message_level::note, "Updating to " + std::string(tag) + ".." };
	}

	s_message updated_text(std::string_view tag) {
		return { message_level::good, "Updated to " + std::string(tag) + "." };
	}

	std::string_view kind_name(problem_kind kind) {
		switch (kind) {
		case problem_kind::no_mod: return "no mod";
		case problem_kind::unknown_character: return "unknown character";
		case problem_kind::not_supported: return "not supported";
		case problem_kind::file_missing: return "file missing";
		case problem_kind::file_damaged: return "file damaged";
		case problem_kind::game_unknown: return "game unknown";
		case problem_kind::game_unreadable: return "game unreadable";
		case problem_kind::no_access: return "no access";
		case problem_kind::disk_full: return "disk full";
		case problem_kind::internal: return "internal";
		}
		return "";
	}

	std::string details_text(const std::vector<s_problem>& problems, std::string_view game, game_id id) {
		std::string text = "rt_meshtool " + std::string(version());
		if (!game.empty())
			text += (id == game_id::silver_palace ? "\n" : "\nGenshin ") + std::string(game);
		for (const auto& problem : problems) {
			text += "\n" + std::string(problem.m_blocks ? "error: " : "warning: ") + std::string(kind_name(problem.m_kind));
			if (!problem.m_subject.empty())
				text += ", " + without_paths(problem.m_subject);
			if (problem.m_line)
				text += ", line " + std::to_string(problem.m_line);
			if (!problem.m_detail.empty())
				text += "\n  " + problem.m_detail;
		}
		return without_paths(text);
	}

	std::string credits_text(std::string_view markdown) {
		static const std::regex link(R"re(\[([^\]]*)\]\([^)]*\))re");
		std::string result;
		bool planned = false, table = false;
		for (size_t at = 0; at < markdown.size();) {
			const size_t end = (std::min)(markdown.find('\n', at), markdown.size());
			auto line = markdown.substr(at, end - at);
			at = end + 1;
			if (line.ends_with('\r'))
				line.remove_suffix(1);
			if (line.starts_with("#")) {
				planned = line.find("Planned") != line.npos;
				line.remove_prefix((std::min)(line.find_first_not_of("# "), line.size()));
			}
			if (planned || line.starts_with("```") || line.starts_with("|---"))
				continue;

			// the first line of a table names its columns
			const bool heading = line.starts_with("|") && !table;
			table = line.starts_with("|");
			if (heading)
				continue;
			auto text = std::regex_replace(std::string(line), link, "$1");
			if (table) {
				text = text.substr(1, text.find_last_not_of("| "));
				for (size_t bar = text.find(" | "); bar != text.npos; bar = text.find(" | "))
					text.replace(bar, 3, ". ");
				text = sentence(text.substr((std::min)(text.find_first_not_of(' '), text.size())));
			}
			if (!text.empty() || !result.ends_with("\n\n"))
				result += text + "\n";
		}
		return result;
	}
}
