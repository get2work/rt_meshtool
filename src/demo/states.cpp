// SPDX-License-Identifier: GPL-3.0-or-later
#include "demo/states.h"

#include <algorithm>

#include "session/texts.h"
#include "system/scripts_folder.h"
#include "system/sp_target.h"

using namespace rt_meshtool;

// no drive letter with a folder behind it may stand in this repository, not even an invented one
static std::filesystem::path on_drive(const wchar_t* path) { return std::wstring(L"D:") + path; }

static constexpr uint64_t megabyte = 1024 * 1024;

static s_model sample(const char* folder, const char* name, const char* character, const char* id, const char* version) {
	static const auto cards = program_folder() / "demo_cards";
	s_model model;
	model.m_folder = cards / folder;
	model.m_bytes = 32 * megabyte;
	auto& manifest = model.m_manifest;
	manifest.m_name = name;
	manifest.m_character = character;
	manifest.m_character_id = id;
	manifest.m_version = version;
	manifest.m_outfit = "Default";
	manifest.m_outfit_id = "default";
	manifest.m_files = { { "card.png", 0, folder } };
	return model;
}

std::vector<s_model> demo_models() {
	return { sample("ember", "Crimson Abyss", "Aether", "aether", "7.3.0"),
		sample("frost", "Crimson Forest", "Shenhe", "shenhe", "7.3.0"),
		sample("rose", "Twilight Blossom", "Shenhe", "shenhe", "7.2.0") };
}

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
	status.m_mod_folder.clear();
	status.m_mod_serial = 0;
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

static const s_problem sp_statement{ problem_kind::not_supported, {}, 0, {}, false, "This conversion targets Susan's default body. Her own face and hair stay." };

static void sp_ready(s_status& status, s_form& form) {
	status.m_games = { { on_drive(L"\\Games\\Silver Palace\\SilverPalace"), game_edition::global, "12345678_ABCDEF01", game_id::silver_palace } };
	status.m_mod = status.m_mod_folder = on_drive(L"\\Downloads\\Silver Knight.glb");
	status.m_mod_serial = 5;
	status.m_inspection = {};
	auto& found = status.m_inspection;
	found.m_character_id = "susan";
	found.m_character = "Susan";
	found.m_outfit_id = "default";
	found.m_outfit = "Default";
	found.m_convertible = true;
	found.m_problems = { sp_statement };
	form = {};
	form.m_name = "Silver Knight";

	if (status.m_models.size() > 1)
		status.m_models.resize(1);
	for (auto& row : status.m_models) {
		auto& manifest = row.m_model.m_manifest;
		manifest.m_game_id = game_id::silver_palace;
		manifest.m_version = "12345678_ABCDEF01";
		manifest.m_character_id = "susan";
		manifest.m_character = "Susan";
		manifest.m_name = "Blue coat";
		row.m_update = false;
	}
}

static void studio_sp(s_status& status, s_form& form) {
	sp_ready(status, form);
	no_mod(status, form);
	status.m_models.clear();
	const auto& game = status.m_games.front();
	const auto add = [&](const char* folder, const char* name, const char* character, const char* id, const char* package,
		sp::presence presence, sp::fit fit) {
		auto& row = status.m_models.emplace_back();
		row.m_model = sample(folder, name, character, id, game.m_version.c_str());
		row.m_model.m_manifest.m_game_id = game.m_id;
		row.m_update = fit == sp::fit::changed;
		auto& install = row.m_install;
		install.m_folder = row.m_model.m_folder;
		install.m_target = sp::target_folder(game.m_folder) / (sp::pack_stem(package) + ".pak");
		install.m_presence = presence;
		install.m_fit = fit;
		install.m_can_remove = presence != sp::presence::absent;
	};
	add("dawn", "Daybreak", "Arthur", "arthur", "Daybreak_01a67d4f", sp::presence::absent, sp::fit::matches);
	add("frost", "Frostveil", "Susan", "susan", "Frostveil_fea432df", sp::presence::linked, sp::fit::matches);
	add("ember", "Ember Knight", "Arthur", "arthur", "Ember_654cb17e", sp::presence::absent, sp::fit::changed);
	add("rose", "Rosewater", "Eva", "eva", "Rosewater_a64ced30", sp::presence::copied, sp::fit::matches);
	add("tide", "Tidefall", "Susan", "susan", "Tidefall_ffe3eeca", sp::presence::absent, sp::fit::matches);
}

static void studio_genshin(s_status& status, s_form& form) {
	no_mod(status, form);
	status.m_games.resize(1);
	for (auto& row : status.m_models)
		row.m_has_source = true;
}

static void sp_empty(s_status& status, s_form& form) {
	sp_ready(status, form);
	no_mod(status, form);
	status.m_models.clear();
	status.m_convert_off = "Choose a .glb model first";
}

void sample_state(s_status& status, s_form& form, const std::vector<s_model>& models, sample_view view) {
	ready_state(status, form, {});
	const auto& first = models.front().m_manifest;
	const bool silver = first.m_game_id == game_id::silver_palace;
	if (silver)
		sp_empty(status, form);
	else
		studio_genshin(status, form);
	auto& game = status.m_games.front();
	game.m_version = first.m_version;
	game.m_edition = first.m_edition;
	if (view == sample_view::empty)
		return;

	const size_t count = view == sample_view::fifty ? 50 : view == sample_view::library ? (std::min)(models.size(), size_t{ 30 }) : 1;
	status.m_models.reserve(count);
	for (size_t i = 0; i < count; ++i) {
		auto& row = status.m_models.emplace_back();
		row.m_model = models[i % models.size()];
		if (i >= models.size()) {
			// Studio keys cards by folder. A dot gives a copy its own key but reads the same staged files.
			const auto& previous = status.m_models[i - models.size()].m_model.m_folder;
			row.m_model.m_folder = previous.parent_path() / "." / previous.filename();
			row.m_model.m_manifest.m_name = "Copy " + std::to_string(i + 1) + ": " + row.m_model.m_manifest.m_name;
		}
		row.m_update = i == 3;
		if (silver) {
			auto& install = row.m_install;
			install.m_folder = row.m_model.m_folder;
			install.m_fit = row.m_update ? sp::fit::changed : sp::fit::matches;
			if (i == 1 || i == 2) {
				install.m_presence = i == 1 ? sp::presence::linked : sp::presence::copied;
				install.m_can_remove = true;
				install.m_target = sp::target_folder(game.m_folder) / (sp::pack_stem(i == 1 ? "Frostveil_fea432df" : "Rosewater_a64ced30") + ".pak");
			}
		}
	}
	auto& model = status.m_models.front().m_model;
	auto& manifest = model.m_manifest;
	if (view == sample_view::long_name) {
		manifest.m_name += " - Midnight garden collection with embroidered silver leaves and a long winter cloak";
	} else if (view == sample_view::chinese) {
		manifest.m_name = "\u7ea2\u971c\u4e0e\u767d\u96ea \u51ac\u65e5\u9650\u5b9a\u670d\u88c5";
	} else if (view == sample_view::missing) {
		model.m_folder /= "_missing";
		std::erase_if(manifest.m_files, [](const auto& file) { return file.m_name == card_name || file.m_name == saved_preview_name; });
		if (silver)
			status.m_models.front().m_install.m_folder = model.m_folder;
	} else if (view == sample_view::converting) {
		form.m_name = manifest.m_name;
		run(status, convert_stage::textures, 0.62f);
	} else if (view == sample_view::error) {
		status.m_done_folder = model.m_folder;
		status.m_convert_state = convert_state::failed;
		status.m_convert_message = convert_message({ problem_kind::internal }, {}, game.m_id);
		status.m_models_message = status.m_convert_message; // the saved model page shows library errors
	}
}

static void sp_done(s_status& status, s_form& form) {
	sp_ready(status, form);
	status.m_convert_state = convert_state::done;
	status.m_convert_message = { message_level::good, "Silver Knight is ready." };
	status.m_done_folder = on_drive(L"\\Programs\\Perception\\scripts\\rt_sp\\assets\\models\\susan\\silver_knight");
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
		{ "mod archive in parts", [](s_status& status, s_form&) {
			status.m_mod.replace_extension(".rar");
			refuse(status, mod_message(unpack_status::parts));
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

		{ "studio sp", studio_sp },
		{ "studio genshin", studio_genshin },
		{ "studio warning", [](s_status& status, s_form& form) {
			studio_sp(status, form);
			std::swap(status.m_models[0], status.m_models[1]); // start on the linked model
			auto& old = status.m_models.front();
			old.m_install.m_fit = sp::fit::changed;
			old.m_update = true;
		} },
		{ "sp empty", sp_empty },
		{ "sp no scripts", [](s_status& status, s_form& form) {
			sp_empty(status, form);
			no_scripts(status, folder_state::wrong);
			status.m_outside = true;
		} },
		{ "sp unreadable", [](s_status& status, s_form& form) {
			sp_empty(status, form);
			status.m_games[0].m_version.clear();
			status.m_game_state = game_state::unreadable;
			status.m_convert_off = "Silver Palace's files could not be read";
		} },
		{ "sp no keys", [](s_status& status, s_form& form) {
			sp_ready(status, form);
			status.m_keys = key_state::missing;
			status.m_convert_off = "The archive keys are missing, see above";
		} },
		{ "sp wrong keys setting", [](s_status& status, s_form& form) {
			sp_empty(status, form);
			status.m_keys = key_state::wrong_setting;
		} },
		{ "sp reading", [](s_status& status, s_form& form) {
			sp_ready(status, form);
			status.m_mod_state = mod_state::reading;
			status.m_convert_off = "The model is still being read";
		} },
		{ "sp ready", sp_ready },
		{ "sp ready, notes", [](s_status& status, s_form& form) {
			sp_ready(status, form);
			status.m_inspection.m_problems = { { problem_kind::not_supported, {}, 0, {}, false, "Lace: half-transparent parts are cut out, the game's body material cannot blend" },
				{ problem_kind::not_supported, {}, 0, {}, false, "mesh Lantern hangs on no bone and is left out" }, sp_statement };
		} },
		{ "sp refused", [](s_status& status, s_form& form) {
			sp_ready(status, form);
			refuse(status, { message_level::warning, "Cannot inspect this Silver Palace model: the .glb file is not complete." });
			status.m_convert_off = "This file cannot be converted";
		} },
		{ "sp preview only", [](s_status& status, s_form& form) {
			sp_ready(status, form);
			auto& found = status.m_inspection;
			found.m_character.clear();
			found.m_outfit.clear();
			found.m_convertible = false;
			found.m_parts = { { "source" } };
			found.m_problems = { { problem_kind::not_supported, {}, 0, {}, false, "This model can be previewed but not converted: the model has no skeleton (skin); it must be rigged" } };
			found.m_preview_only = "the model has no skeleton (skin); it must be rigged";
			status.m_convert_off = preview_only_text(found);
		} },
		{ "sp finished mod, sets", [](s_status& status, s_form& form) {
			sp_empty(status, form);
			status.m_mod = on_drive(L"\\Downloads\\Evening Dress.7z");
			status.m_mod_state = mod_state::several;
			auto& found = status.m_inspection;
			found = {};
			found.m_finished = { { "Ada_Dress_100_P", 240 << 20, "Ada, Default: body, hat" }, { "Ada_Dress_Hair_100_P", 3 << 20, "Ada, Default: hair" }, { "Ada_Dress_Shine_100_P", 1 << 10, "Ada, Default: materials or textures only" } };
			for (const auto& set : found.m_finished)
				status.m_mods.push_back(finished_set_text(set));
			status.m_convert_off = preview_only_text(found);
		} },
		{ "sp finished mod", [](s_status& status, s_form& form) {
			sp_ready(status, form);
			auto& found = status.m_inspection;
			found.m_convertible = false;
			found.m_problems.clear();
			found.m_finished = { { "Ada_Dress_100_P", 240 << 20, "Ada, Default: body, hat" } };
			status.m_convert_off = preview_only_text(found);
		} },
		{ "sp converting", [](s_status& status, s_form& form) { sp_ready(status, form); run(status, convert_stage::textures, 0.62f); } },
		{ "sp cancelled", [](s_status& status, s_form& form) {
			sp_ready(status, form);
			status.m_convert_state = convert_state::cancelled;
			status.m_convert_message = { message_level::note, "Cancelled. Nothing was saved." };
		} },
		{ "sp done", sp_done },
		{ "sp done, notes", [](s_status& status, s_form& form) {
			sp_done(status, form);
			status.m_details = "invented by the demo";
			status.m_notes = { "Lace: half-transparent parts are cut out, the game's body material cannot blend.", "Mesh Lantern hangs on no bone and is left out." };
		} },
		{ "sp removed, copy", [](s_status& status, s_form& form) {
			sp_empty(status, form);
			status.m_models_message = { message_level::warning, std::string(sp_copy_text) };
		} },
		{ "sp failed", [](s_status& status, s_form& form) {
			sp_ready(status, form);
			const s_problem problem{ problem_kind::not_supported, {}, 0, "invented by the demo", true,
				"This model cannot be converted: the model has 7 materials, the body has 5 slots: join some of Buttons, Lace, Belt, Boots, Hat, Coat (smallest first)" };
			status.m_convert_state = convert_state::failed;
			status.m_convert_message = convert_message(problem, "D:", game_id::silver_palace);
			status.m_details = details_text({ problem }, "Silver Palace 12345678_ABCDEF01", game_id::silver_palace);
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
