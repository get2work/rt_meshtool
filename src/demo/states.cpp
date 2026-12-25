// SPDX-License-Identifier: GPL-3.0-or-later
#include "demo/states.h"

#include <algorithm>

#include "session/texts.h"

using namespace rt_meshtool;

// no drive letter with a folder behind it may stand in this repository, not even an invented one
static std::filesystem::path on_drive(const wchar_t* path) { return std::wstring(L"D:") + path; }

static constexpr uint64_t megabyte = 1024 * 1024;

void ready_state(s_status& status, s_form& form, const std::vector<s_model>& models) {
	status = {};
	form = {};
	status.m_scripts = { on_drive(L"\\Programs\\Perception\\scripts"), folder_state::good };
	status.m_games = { { on_drive(L"\\Games\\HoYoPlay\\games\\Genshin Impact game"), game_edition::global, "7.3.0" },
		{ on_drive(L"\\Games\\China\\Genshin Impact Game"), game_edition::china, "7.3.0" } };
	status.m_game = 0;
	status.m_game_state = game_state::found;

	status.m_mod = on_drive(L"\\Downloads\\Crimson Frost.zip");
	status.m_mod_state = mod_state::ready;
	auto& found = status.m_inspection;
	found.m_character_id = "shenhe";
	found.m_character = "Shenhe";
	found.m_outfit_id = "default";
	found.m_outfit = "Default";
	found.m_variants = { { "Jacket", { "On", "Off" }, 0 } };
	form.m_name = "Crimson Frost";
	form.m_options = { 0 };
	status.m_mod_folder = on_drive(L"\\Downloads\\Crimson Frost");
	status.m_mod_serial = 1;

	uint64_t bytes = 32;
	for (const auto& model : models) {
		s_model_row row{ model };
		row.m_model.m_bytes = bytes++ * megabyte;
		row.m_update = model.m_manifest.m_version != "7.3.0";
		status.m_models.push_back(std::move(row));
	}
}

static void no_mod(s_status& status, s_form& form) {
	status.m_mod.clear();
	status.m_mod_state = mod_state::none;
	status.m_inspection = {};
	form = {};
	status.m_convert_off = "Choose a mod first";
}

static void no_scripts(s_status& status, folder_state state) {
	status.m_scripts.m_state = state;
	status.m_models.clear();
	status.m_convert_off = "Choose the scripts folder first";
}

static void refuse(s_status& status, s_message message) {
	status.m_mod_state = mod_state::refused;
	status.m_mod_message = std::move(message);
	status.m_convert_off = "This mod cannot be converted";
}

static void refuse(s_status& status, const s_problem& problem) {
	refuse(status, mod_message(problem));
	status.m_mod_place = place_text(problem);
	status.m_details = details_text({ problem }, "Global 7.3.0");
}

static void fail(s_status& status, const s_problem& problem) {
	status.m_convert_state = convert_state::failed;
	status.m_convert_message = convert_message(problem, "D:");
	status.m_details = details_text({ problem }, "Global 7.3.0");
}

static void choices(s_status& status, s_form& form) {
	status.m_mod = on_drive(L"\\Downloads\\CrimsonAbyssAether");
	status.m_mod_folder = on_drive(L"\\Downloads\\choices");
	status.m_mod_serial = 2;
	status.m_inspection.m_character = "PlayerBoy";
	status.m_inspection.m_variants = { { "Version", { "Aether", "Maskless", "Normal eyes", "Normal eyes, maskless" }, 0 }, { "Elemental", { "Pyro", "Hydro", "Electro", "Cryo" }, 0 },
		{ "Hair", { "Long", "Short" }, 0 } };
	form.m_name = "Aether Abyss";
	form.m_options = { 1, 2, 0 };
}

static void run(s_status& status, convert_stage stage, float fraction) {
	status.m_convert_state = convert_state::running;
	status.m_progress = { stage, fraction };
}

const std::vector<s_demo_state>& demo_states() {
	static const std::vector<s_demo_state> states{
		{ "empty", [](s_status& status, s_form& form) {
			no_mod(status, form);
			no_scripts(status, folder_state::empty);
			status.m_scripts.m_path.clear();
			status.m_outside = true;
		} },
		{ "no mod", [](s_status& status, s_form& form) { no_mod(status, form); status.m_models.clear(); } },
		{ "ready", [](s_status&, s_form&) {} },

		{ "scripts wrong", [](s_status& status, s_form&) { no_scripts(status, folder_state::wrong); } },
		{ "scripts gone", [](s_status& status, s_form&) { no_scripts(status, folder_state::gone); } },
		{ "scripts no access", [](s_status& status, s_form&) { no_scripts(status, folder_state::no_access); } },
		{ "scripts network", [](s_status& status, s_form&) { no_scripts(status, folder_state::network); } },

		{ "game not found", [](s_status& status, s_form&) {
			status.m_games.clear();
			status.m_game = -1;
			status.m_game_state = game_state::not_found;
			status.m_convert_off = "Genshin was not found";
		} },
		{ "game wrong folder", [](s_status& status, s_form&) { status.m_game_state = game_state::wrong_folder; } },
		{ "game unknown version", [](s_status& status, s_form&) {
			status.m_games[0].m_version = "7.4.0";
			status.m_game_state = game_state::unknown_version;
			status.m_convert_off = "This app does not know this version of Genshin yet";
		} },
		{ "game unreadable", [](s_status& status, s_form&) {
			status.m_games[0].m_version.clear();
			status.m_game_state = game_state::unreadable;
			status.m_convert_off = "Genshin's files could not be read";
		} },

		{ "mod reading", [](s_status& status, s_form&) { status.m_mod_state = mod_state::reading; status.m_convert_off = "The mod is still being read"; } },
		{ "mod several", [](s_status& status, s_form& form) {
			status.m_mod_state = mod_state::several;
			status.m_mods = { "Outfit", "Face", "Hair" };
			form.m_mod = -1;
			status.m_convert_off = "Choose a mod first";
		} },
		{ "mod variants", [](s_status& status, s_form& form) {
			status.m_mods = { "Outfit", "Face", "Hair" };
			form.m_mod = 0;
			status.m_inspection.m_variants = { { "Jacket", { "On", "Off" }, 0 }, { "Hair", { "Long", "Short", "Braid" }, 0 }, { "Gloves", { "Black", "White", "Off" }, 0 } };
			form.m_options = { 0, 2, 1 };
		} },
		{ "choices", [](s_status& status, s_form& form) { choices(status, form); } },
		{ "choices, notes", [](s_status& status, s_form& form) {
			choices(status, form);
			status.m_convert_state = convert_state::done;
			status.m_convert_message = { message_level::good, "Aether Abyss is ready. Open the Models tab in the script." };
			status.m_details = "invented by the demo";
			status.m_notes = { "The cape moves stiffly, its bones are not in the game's model.", "The normal map of the hair is left out, the game's character has none there.",
				"At a large distance the original is shown.", "The glow of the eyes is left out.", "Two textures were made smaller to fit." };
		} },
		{ "no choices", [](s_status& status, s_form& form) {
			status.m_inspection.m_variants.clear();
			form.m_options.clear();
			status.m_mod_folder.replace_filename("plain");
			status.m_mod_serial = 3;
		} },
		{ "long option names", [](s_status& status, s_form& form) {
			status.m_inspection.m_variants = { { "A choice with a long name", { "An option whose name is much too long for its card", "\xe7\xba\xa2\xe9\x9c\x9c \xe6\x9c\x80\xe6\x96\xb0\xe7\x89\x88\xe6\x9c\xac",
				"Two", "Three", "Four", "Five", "Six", "Seven" }, 1 } };
			form.m_options = { 1 };
			status.m_mod_folder.replace_filename("long names");
			status.m_mod_serial = 4;
		} },
		{ "mod other archive", [](s_status& status, s_form&) {
			status.m_mod.replace_extension(".7z");
			refuse(status, { message_level::warning, "This app opens folders and .zip files. Extract this file first, then drop the folder." });
		} },
		{ "mod password", [](s_status& status, s_form&) { refuse(status, mod_message(unpack_status::password)); } },
		{ "mod none found", [](s_status& status, s_form&) { refuse(status, mod_message(s_problem{ problem_kind::no_mod })); } },
		{ "mod unknown character", [](s_status& status, s_form&) { refuse(status, mod_message(s_problem{ problem_kind::unknown_character })); } },
		{ "mod not supported", [](s_status& status, s_form&) { refuse(status, { problem_kind::not_supported, "mod.ini", 42, "it changes the shape while the game runs" }); } },
		{ "mod incomplete", [](s_status& status, s_form&) { refuse(status, { problem_kind::file_missing, "ShenheBodyDiffuse.dds" }); } },

		{ "converter missing", [](s_status& status, s_form&) { status.m_mod_state = mod_state::unread; status.m_convert_off = cannot_convert_yet; } },
		{ "name exists", [](s_status& status, s_form&) { status.m_ask_replace = true; } },
		{ "converting", [](s_status& status, s_form&) { run(status, convert_stage::textures, 0.62f); } },
		{ "converting, longest text", [](s_status& status, s_form&) { run(status, convert_stage::reading_game, 1.f); } },
		{ "stopping", [](s_status& status, s_form&) { run(status, convert_stage::textures, 0.62f); status.m_convert_state = convert_state::stopping; } },
		{ "cancelled", [](s_status& status, s_form&) {
			status.m_convert_state = convert_state::cancelled;
			status.m_convert_message = { message_level::note, "Cancelled. Nothing was saved." };
		} },
		{ "done", [](s_status& status, s_form&) {
			status.m_convert_state = convert_state::done;
			status.m_convert_message = { message_level::good, "Crimson Frost is ready. Open the Models tab in the script." };
		} },
		{ "disk full", [](s_status& status, s_form&) { fail(status, { problem_kind::disk_full, "70 MB" }); status.m_details.clear(); } },
		{ "in use", [](s_status& status, s_form&) {
			status.m_convert_state = convert_state::blocked;
			status.m_convert_message = { message_level::warning, std::string(in_use_text) };
		} },
		{ "error", [](s_status& status, s_form&) { fail(status, { problem_kind::internal, "model.blk", 0, "invented by the demo" }); } },

		{ "models none", [](s_status& status, s_form&) { status.m_models.clear(); } },
		{ "models convert again", [](s_status& status, s_form&) {
			for (auto& row : status.m_models)
				row.m_has_source = true;
		} },
		{ "models damaged", [](s_status& status, s_form&) {
			if (!status.m_models.empty())
				status.m_models[0].m_model.m_damaged = true;
		} },
		{ "models in use", [](s_status& status, s_form&) {
			status.m_models_message = { message_level::error, std::string(in_use_text) };
			status.m_remove_blocked = true;
		} },

		{ "long and chinese names", [](s_status& status, s_form& form) {
			status.m_scripts.m_path = on_drive(L"\\\u6e38\u620f\\\u5de5\u5177\\Perception\\a folder with a long name\\another one in it\\\u811a\u672c scripts");
			status.m_games[0].m_folder = on_drive(L"\\\u6e38\u620f\\miHoYo Launcher and its games\\installed\\\u539f\u795e\\Genshin Impact game");
			status.m_mod = on_drive(L"\\\u4e0b\u8f7d\\\u7533\u9e64 \u7ea2\u971c \u6700\u65b0\u7248\u672c.zip");
			status.m_inspection.m_variants = { { "\xe5\xa4\x96\xe5\xa5\x97", { "\xe5\xbc\x80", "\xe5\x85\xb3" }, 0 }, { "Jacket", { "On", "Off" }, 0 } };
			form.m_options = { 0, 0 };
			form.m_name = "\xe7\x94\xb3\xe9\xb9\xa4 \xe7\xba\xa2\xe9\x9c\x9c Crimson Frost";
			status.m_convert_state = convert_state::done;
			status.m_convert_message = { message_level::good, form.m_name + " is ready. Open the Models tab in the script." };
		} },
		{ "chinese name exists", [](s_status& status, s_form& form) {
			form.m_name = "\xe7\x94\xb3\xe9\xb9\xa4 \xe7\xba\xa2\xe9\x9c\x9c Crimson Frost \xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82";
			status.m_ask_replace = true;
		} },
	};
	return states;
}
