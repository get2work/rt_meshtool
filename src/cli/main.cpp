// SPDX-License-Identifier: GPL-3.0-or-later
#include <Windows.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/convert.h"
#include "core/image/card.h"
#include "core/json.h"
#include "core/manifest.h"
#include "core/sp/archive_cipher.h"
#include "core/sp/sp.h"
#include "core/version.h"
#include "session/texts.h"
#include "system/files.h"
#include "system/game_folder.h"
#include "system/library.h"
#include "system/model_store.h"
#include "system/no_boxes.h"
#include "system/scripts_folder.h"
#include "system/sp_import.h"
#include "system/sp_install.h"
#include "system/sp_package.h"
#include "system/wardrobe_store.h"
#include "system/archive.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

static constexpr char usage[] =
	"usage: rt_meshtool_cli --version | --help\n"
	"Genshin Impact:\n"
	"       rt_meshtool_cli inspect MOD --game FOLDER [--unpack FOLDER]\n"
	"       rt_meshtool_cli convert MOD --game FOLDER --out FOLDER [--name TEXT] [--option INDEX].. [--unpack FOLDER] [--progress]\n"
	"       rt_meshtool_cli preview MOD --game FOLDER --out FOLDER [--size PIXELS] [--yaw DEGREES] [--unpack FOLDER]\n"
	"       rt_meshtool_cli library --scripts FOLDER --game FOLDER [--progress]\n"
	"\n"
	"Silver Palace:\n"
	"       rt_meshtool_cli inspect MOD --game FOLDER [--scripts FOLDER]\n"
	"       rt_meshtool_cli preview MOD --game FOLDER --scripts FOLDER [--out FOLDER] [--size PIXELS] [--yaw DEGREES]\n"
	"       rt_meshtool_cli convert MODEL.glb --game FOLDER --scripts FOLDER [--name TEXT] [--progress]\n"
	"       rt_meshtool_cli library --scripts FOLDER --game FOLDER [--progress]\n"
	"       rt_meshtool_cli add MOD --game FOLDER --scripts FOLDER [--set PATH.utoc] [--name TEXT]\n"
	"       rt_meshtool_cli status [MODEL] --game FOLDER --scripts FOLDER\n"
	"       rt_meshtool_cli install MODEL [--switch] --game FOLDER --scripts FOLDER (unavailable)\n"
	"       rt_meshtool_cli remove MODEL --game FOLDER --scripts FOLDER\n"
	"       rt_meshtool_cli remove --all --game FOLDER --scripts FOLDER\n"
	"convert makes rt_sp/assets/models/CHARACTER/NAME from one rigged .glb. The game does not load added models yet.\n"
	"add stores a finished set in the library without installing it. Give a .utoc or a single-set folder or archive.\n"
	"For several sets, use --set with one relative .utoc path from inspect's mods list. The game version is unknown.\n"
	"MODEL is CHARACTER/NAME relative to rt_sp/assets/models, as returned in folder. status without MODEL lists all.\n"
	"The service refuses install and --switch until the game supports loading added models.\n"
	"Close the game first. remove and remove --all delete only files Mesh Tool placed in the game folder, not library files.\n"
	"library compares the files of all converted models with their manifests and writes nothing.\n"
	"Keys of the game's archives are read from rt_sp/archive_keys.txt in the scripts folder, or from the file named by RT_MESHTOOL_SP_KEYS.\n"
	"Silver Palace inspection takes .utoc/.ucas sets in a folder or archive, or loose .glb, .fbx or .uasset meshes.\n"
	"A .zip, .7z or .rar needs --scripts for temporary files.\n"
	"Use a scripts folder containing rt_sp. Archives unpack under rt_sp/assets/models; previews go in its _preview folder\n"
	"or another new or empty direct subfolder of rt_sp/assets/models given by --out. Reserved folders are refused.\n"
	"\n"
	"MOD is a folder, .zip, .7z or .rar, or one of the files listed above for Silver Palace.\n"
	"The answer is json on the standard output. Exit code 0: it worked, 1: it did not, 2: usage on standard error.\n"
	"--out      a new or empty folder. preview writes up to 64 pictures, defaults first\n"
	"           With dependent choices: each look's defaults, then single changes. Inactive labels are null.\n"
	"--option   one per choice in inspect order, including inactive choices. Without it: the defaults\n"
	"           parent_index is zero-based; bit N of parent_mask enables the choice for parent option N.\n"
	"--unpack   Genshin only: an existing folder where the files of an archive can lie for a moment\n"
	"--scripts  the scripts folder. Genshin library rebuilds the one file the script opens from rt_genshin/models\n"
	"--progress lines on the standard error\n";

namespace {
	struct s_command {
		bool m_convert = false;
		bool m_preview = false;
		bool m_library = false;
		bool m_add = false;
		std::optional<sp::install_action> m_action;
		fs::path m_set;
		uint32_t m_size = 256;
		float m_yaw = 0.f;
		fs::path m_mod, m_game, m_out, m_unpack, m_scripts;
		std::optional<std::string> m_name;
		std::vector<uint32_t> m_options;
		bool m_progress = false;
		bool m_invalid_sp_output = false;
	};
}

// No repeated flags, implicit paths or options borrowed from other commands when managing installations.
static std::optional<s_command> parse_sp(int count, wchar_t** words, std::wstring_view kind) {
	using action = sp::install_action;
	s_command command;
	if (kind == L"status")
		command.m_action = action::status;
	else if (kind == L"install")
		command.m_action = action::install;
	else if (kind == L"remove")
		command.m_action = action::remove;
	else if (kind == L"add")
		command.m_add = true;
	else
		return std::nullopt;

	for (int i = 2; i < count; ++i) {
		const std::wstring_view word = words[i];
		if (word.empty())
			return std::nullopt;
		if (!word.starts_with(L'-')) {
			if (!command.m_mod.empty())
				return std::nullopt;
			command.m_mod = word;
		} else if (word == L"--all" && command.m_action == action::remove) {
			command.m_action = action::remove_all;
		} else if (word == L"--switch" && command.m_action == action::install) {
			command.m_action = action::switch_model;
		} else {
			if (++i == count || !*words[i] || words[i][0] == L'-')
				return std::nullopt;
			if (word == L"--game" && command.m_game.empty())
				command.m_game = words[i];
			else if (word == L"--scripts" && command.m_scripts.empty())
				command.m_scripts = words[i];
			else if (word == L"--set" && command.m_add && command.m_set.empty())
				command.m_set = words[i];
			else if (word == L"--name" && command.m_add && !command.m_name)
				command.m_name = to_utf8(words[i]);
			else
				return std::nullopt;
		}
	}
	if (command.m_game.empty() || command.m_scripts.empty())
		return std::nullopt;
	if (command.m_action == action::remove_all) {
		if (!command.m_mod.empty())
			return std::nullopt;
	} else if (command.m_action != action::status && command.m_mod.empty()) {
		return std::nullopt;
	}
	return command;
}

static std::optional<s_command> parse(int count, wchar_t** words) {
	if (count < 3)
		return std::nullopt;
	s_command command;
	const std::wstring_view kind = words[1];
	command.m_convert = kind == L"convert";
	command.m_preview = kind == L"preview";
	command.m_library = kind == L"library";
	if (!command.m_convert && !command.m_preview && !command.m_library && kind != L"inspect")
		return parse_sp(count, words, kind);
	for (int i = 2; i < count; ++i) {
		const std::wstring_view word = words[i];
		if (!word.starts_with(L"--")) {
			if (command.m_library || !std::exchange(command.m_mod, word).empty())
				return std::nullopt;
			continue;
		}
		if ((command.m_convert || command.m_library) && word == L"--progress") {
			command.m_progress = true;
			continue;
		}
		if (++i == count)
			return std::nullopt;
		if (word == L"--game") {
			command.m_game = words[i];
		} else if (word == L"--scripts") {
			if (!command.m_library && (!*words[i] || !command.m_scripts.empty()))
				return std::nullopt;
			command.m_scripts = words[i];
		} else if (word == L"--unpack") {
			command.m_invalid_sp_output = true;
			command.m_unpack = words[i];
		} else if (command.m_preview && word == L"--size") {
			wchar_t* end = nullptr;
			command.m_size = static_cast<uint32_t>(std::wcstoul(words[i], &end, 10));
			if (*end || command.m_size < 16 || command.m_size > 1024)
				return std::nullopt;
		} else if (command.m_preview && word == L"--yaw") {
			wchar_t* end = nullptr;
			command.m_yaw = std::wcstof(words[i], &end);
			if (end == words[i] || *end || !(std::abs(command.m_yaw) <= 360.f))
				return std::nullopt;
		} else if ((command.m_convert || command.m_preview) && word == L"--out") {
			if (!*words[i] || !command.m_out.empty())
				command.m_invalid_sp_output = true;
			command.m_out = words[i];
		} else if (command.m_convert && word == L"--name") {
			command.m_name = to_utf8(words[i]);
		} else if (command.m_convert && word == L"--option") {
			wchar_t* end = nullptr;
			const unsigned long option = std::wcstoul(words[i], &end, 10);
			if (words[i][0] < L'0' || words[i][0] > L'9' || *end || option > 1000)
				return std::nullopt;
			command.m_options.push_back(option);
		} else {
			return std::nullopt;
		}
	}
	if (command.m_library)
		return command.m_scripts.empty() || command.m_game.empty() ? std::nullopt : std::optional(command);
	const bool needs_out = (command.m_convert || command.m_preview) && command.m_scripts.empty();
	return command.m_mod.empty() || command.m_game.empty() || (needs_out && command.m_out.empty()) ? std::nullopt : std::optional(command);
}

template <typename list, typename fn>
static std::string json_list(const list& items, fn&& write) {
	std::string text;
	for (const auto& item : items)
		text += (text.empty() ? "" : ", ") + write(item);
	return "[" + text + "]";
}

static std::string json_problems(const std::vector<s_problem>& problems) {
	return json_list(problems, [](const s_problem& problem) {
		return "{ \"kind\": " + json_text(kind_name(problem.m_kind)) + ", \"blocks\": " + (problem.m_blocks ? "true" : "false") + ", \"subject\": " + json_text(problem.m_subject) +
			", \"line\": " + std::to_string(problem.m_line) + ", \"detail\": " + json_text(problem.m_detail) + ", \"text\": " + json_text(problem.m_text) + " }";
	});
}

static int answer(bool good, const std::string& members) {
	std::printf("{ \"ok\": %s, %s }\n", good ? "true" : "false", members.c_str());
	return good ? 0 : 1;
}

static int refuse(problem_kind kind, std::string detail) {
	return answer(false, "\"problems\": " + json_problems({ { kind, {}, 0, std::move(detail) } }));
}

static bool blocked(const std::vector<s_problem>& problems) {
	for (const auto& problem : problems)
		if (problem.m_blocks)
			return true;
	return false;
}

static s_inspection inspect_mod(const s_command& command, const s_game& game) {
	if (game.m_id != game_id::silver_palace)
		return inspect(command.m_mod, game.m_folder, {});
	auto found = sp::inspect(command.m_mod, game.m_folder, {});
	if (found.m_character_id.empty() && !found.m_parts.empty() && found.m_problems.empty())
		found.m_problems.push_back({ problem_kind::unknown_character, {}, 0, "no character match", false, "No character matched this geometry." });
	return found;
}

static bool can_preview(const s_inspection& found, const s_game& game) {
	return !blocked(found.m_problems) && (!found.m_character_id.empty() || (game.m_id == game_id::silver_palace && !found.m_parts.empty()));
}

static std::string json_parts(const s_inspection& found, const s_game& game) {
	if (game.m_id != game_id::silver_palace)
		return {};
	return ", \"parts\": " + json_list(found.m_parts, [](const s_inspected_part& part) {
		const auto rig = part.m_rig == rig_match::compatible ? "compatible" : part.m_rig == rig_match::incompatible ? "incompatible" : "unknown";
		return "{ \"name\": " + json_text(part.m_name) + ", \"asset_path\": " + json_text(part.m_asset_path) + ", \"skeleton\": " + json_text(part.m_skeleton) +
			", \"outfit\": " + json_text(part.m_outfit) + ", \"materials\": " + json_list(part.m_materials, json_text) +
			", \"matched\": " + (part.m_matched ? "true" : "false") + ", \"rig_match\": " + json_text(rig) +
			", \"bones\": " + std::to_string(part.m_bones) + ", \"target_bones\": " + std::to_string(part.m_target_bones) +
			", \"material_slots\": " + json_list(part.m_material_slots, json_text) + " }";
	});
}

static int run_inspect(const s_command& command, const s_game& game) {
	const auto found = inspect_mod(command, game);
	size_t next = 0;
	const auto variants = json_list(found.m_variants, [&](const s_variant& variant) {
		const size_t i = next++;
		std::string parent;
		if (variant.m_parent_distance && variant.m_parent_distance <= i)
			parent = ", \"parent_index\": " + std::to_string(i - variant.m_parent_distance) + ", \"parent_mask\": " + std::to_string(variant.m_parent_mask);
		return "{ \"name\": " + json_text(variant.m_name) + ", \"options\": " + json_list(variant.m_options, [](const std::string& option) { return json_text(option); }) +
			", \"default\": " + std::to_string(variant.m_default) + parent + " }";
	});
	const auto mods = json_list(found.m_mods, [&](const fs::path& mod) { return json_text(to_text(mod.lexically_relative(command.m_mod))); });
	const auto metadata = game.m_id == game_id::silver_palace ?
		", \"game_id\": \"silver_palace\", \"build_fingerprint\": " + json_text(sp::build_fingerprint(game.m_version)) + ", \"convertible\": " + (found.m_convertible ? "true" : "false") + ", \"finished_sets\": " + json_list(found.m_finished, [](const s_finished_set& set) {
			return "{\"name\": " + json_text(set.m_name) + ", \"bytes\": " + std::to_string(set.m_bytes) + ", \"replaces\": " + json_text(set.m_replaces) + "}";
		}) : std::string();
	return answer(can_preview(found, game), "\"character_id\": " + json_text(found.m_character_id) + ", \"character\": " + json_text(found.m_character) +
		", \"outfit_id\": " + json_text(found.m_outfit_id) + ", \"outfit\": " + json_text(found.m_outfit) + ", \"name\": " + json_text(found.m_name) +
		", \"variants\": " + variants + ", \"mods\": " + mods + metadata + json_parts(found, game) + ", \"problems\": " + json_problems(found.m_problems));
}

static bool write_sp_picture(const fs::path& file, const fs::path& game, const std::vector<uint8_t>& png) {
	if (!is_sp_output(file.parent_path(), game) || png.empty() || png.size() > MAXDWORD)
		return false;
	const HANDLE opened = CreateFileW(file.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (opened == INVALID_HANDLE_VALUE)
		return false;
	DWORD written = 0;
	const bool good = WriteFile(opened, png.data(), static_cast<DWORD>(png.size()), &written, nullptr) && written == png.size();
	if (!good) {
		FILE_DISPOSITION_INFO discard{ TRUE };
		SetFileInformationByHandle(opened, FileDispositionInfo, &discard, sizeof(discard));
	}
	return CloseHandle(opened) && good;
}

static bool applies(const s_variant& variant, size_t i, const std::vector<uint32_t>& options) {
	const size_t distance = variant.m_parent_distance;
	return !distance || (distance <= i && variant.applies_to(options[i - distance]));
}

static std::vector<std::vector<uint32_t>> preview_options(const std::vector<s_variant>& variants) {
	constexpr size_t limit = 64;
	std::vector<std::vector<uint32_t>> all{ {} };
	size_t parent = variants.size();
	for (size_t i = 0; i < variants.size(); ++i) {
		all[0].push_back(variants[i].m_default);
		const size_t distance = variants[i].m_parent_distance;
		if (distance && distance <= i && parent == variants.size())
			parent = i - distance;
	}
	if (parent != variants.size()) {
		// one wardrobe row controls the whole set, including looks with no extra choices
		for (uint32_t option = 0; option < variants[parent].m_options.size() && all.size() < limit; ++option) {
			if (option == variants[parent].m_default)
				continue;
			all.push_back(all.front());
			all.back()[parent] = option;
		}
		// try each row on one applicable look before repeating it on other looks
		const size_t looks = all.size();
		std::vector<size_t> next(variants.size());
		for (size_t pass = 0; pass < looks && all.size() < limit; ++pass) {
			for (size_t i = 0; i < variants.size() && all.size() < limit; ++i) {
				if (i == parent)
					continue;
				auto& look = next[i];
				while (look < looks && !applies(variants[i], i, all[look]))
					++look;
				if (look == looks)
					continue;
				auto each = all[look++];
				for (uint32_t option = 0; option < variants[i].m_options.size() && all.size() < limit; ++option) {
					if (option == variants[i].m_default)
						continue;
					each[i] = option;
					all.push_back(each);
				}
			}
		}
		return all;
	}

	std::vector<uint32_t> each(variants.size());
	for (bool more = !each.empty(); more && all.size() < limit;) {
		if (each != all[0])
			all.push_back(each);
		more = false;
		for (size_t i = 0; i < each.size() && !more; ++i) {
			more = ++each[i] < variants[i].m_options.size();
			if (!more)
				each[i] = 0;
		}
	}
	return all;
}

static int run_preview(const s_command& command, const s_game& game) {
	const auto found = inspect_mod(command, game);
	const bool together = found.m_finished.size() > 1; // several sets, drawn as one mod
	if (!together && !can_preview(found, game))
		return answer(false, "\"problems\": " + json_problems(found.m_problems) + json_parts(found, game));
	const bool silver_palace = game.m_id == game_id::silver_palace;
	if (silver_palace && !is_sp_output(command.m_out, game.m_folder))
		return refuse(problem_kind::no_access, "the preview folder is not safe");
	std::error_code error;
	fs::create_directories(command.m_out, error);
	if (error)
		return refuse(problem_kind::no_access, "the output folder cannot be made");

	const auto all = preview_options(found.m_variants);
	const auto source = silver_palace ? sp::open_preview(command.m_mod, game.m_folder) : open_card_preview(command.m_mod, game.m_folder);
	std::string pictures;
	bool good = true;
	for (const auto& options : all) {
		const auto start = std::chrono::steady_clock::now();
		const auto picture = source->draw(options, command.m_size, command.m_yaw, 0.f, {});
		const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		std::string name, chosen;
		for (size_t i = 0; i < options.size(); ++i) {
			name += (i ? "_" : "") + std::to_string(options[i]);
			chosen += (i ? ", " : "") + (applies(found.m_variants[i], i, options) ? json_text(found.m_variants[i].m_options[options[i]]) : "null");
		}
		const auto file = command.m_out / ((name.empty() ? std::string("default") : name) + ".png");
		if (picture.m_width) {
			s_image image{ picture.m_width, picture.m_height, std::vector<std::array<uint8_t, 4>>(size_t{ picture.m_width } * picture.m_height) };
			std::memcpy(image.m_pixels.data(), picture.m_rgba.data(), picture.m_rgba.size());
			const auto png = write_png(image);
			if (silver_palace) {
				if (!write_sp_picture(file, game.m_folder, png))
					return refuse(problem_kind::no_access, "the preview file cannot be created");
			} else {
				std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
			}
		}
		good &= picture.m_width != 0;
		char time[32];
		std::snprintf(time, sizeof(time), "%.1f", ms);
		pictures += std::string(pictures.empty() ? "" : ", ") + "{ \"file\": " + json_text(to_text(file.filename())) + ", \"options\": [" + chosen + "], \"ms\": " + time +
			(picture.m_partial_warning.empty() ? std::string() : ", \"note\": " + json_text(picture.m_partial_warning)) +
			", \"problems\": " + json_problems(picture.m_problems) + " }";
	}
	const auto problems = silver_palace ? ", \"problems\": " + json_problems(found.m_problems) : std::string();
	return answer(good, "\"pictures\": [" + pictures + "]" + json_parts(found, game) + problems);
}

static int run_library(const s_command& command, const s_game& game) {
	s_library_request request;
	request.m_scripts = fs::absolute(command.m_scripts);
	request.m_game = game.m_folder;
	request.m_game_running = game_running(game.m_id);
	const auto start = std::chrono::steady_clock::now();
	const auto library = game.m_id == game_id::silver_palace ? sp::package_library : rebuild_library;
	const auto result = library(request, [&](const s_progress& progress) {
		if (command.m_progress)
			std::fprintf(stderr, "%3.0f %%  %s\n", progress.m_fraction * 100.f, stage_text(progress.m_stage).c_str());
	}, {});
	const bool good = result.m_status == convert_status::done;
	char time[32];
	std::snprintf(time, sizeof(time), "%.2f", std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
	return answer(good, std::string("\"seconds\": ") + time + ", \"changed\": " + (result.m_changed ? "true" : "false") + ", \"restart\": " + (result.m_restart ? "true" : "false") +
		", \"file\": " + json_text(result.m_file) + ", \"bytes\": " + std::to_string(result.m_bytes) + ", \"problems\": " + json_problems(result.m_problems));
}

static int run_convert(const s_command& command, const s_game& game) {
	std::error_code error;
	const bool made = fs::create_directories(command.m_out, error);
	if (error)
		return refuse(problem_kind::no_access, "the output folder cannot be made");

	s_convert_request request;
	request.m_mod = command.m_mod;
	request.m_game = game.m_folder;
	request.m_edition = game.m_edition;
	request.m_game_version = game.m_version;
	request.m_output = command.m_out;
	request.m_name = command.m_name.value_or(to_utf8(command.m_mod.filename().native()));
	request.m_options = command.m_options;
	const auto start = std::chrono::steady_clock::now();
	const auto seconds = [start] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
	const auto result = convert(request, [&](const s_progress& progress) {
		if (command.m_progress)
			std::fprintf(stderr, "%6.2f s  %3.0f %%  %s\n", seconds(), progress.m_fraction * 100.f, stage_text(progress.m_stage).c_str());
	}, {});
	const bool good = result.m_status == convert_status::done;
	if (!good && made)
		fs::remove(command.m_out, error); // refuses a folder with files in it
	char time[32];
	std::snprintf(time, sizeof(time), "%.2f", seconds());
	return answer(good, std::string("\"seconds\": ") + time + ", \"problems\": " + json_problems(result.m_problems));
}

// reject traversal before normalizing relative arguments
static fs::path sp_destination(const fs::path& path) {
	if (path.empty() || (path.has_root_path() && !path.is_absolute()))
		return {};
	for (const auto& part : path)
		if (part == L"..")
			return {};
	auto folder = path.is_absolute() ? path : fs::current_path() / path;
	folder = folder.lexically_normal();
	return folder.has_filename() ? folder : folder.parent_path();
}

static bool sp_paths(s_command& command, const s_game& game) {
	const auto scripts = sp_destination(command.m_scripts);
	if (scripts.empty())
		return false;
	const auto models = models_folder(scripts, game.m_id);
	if (!is_sp_output(models, game.m_folder) || !is_sp_output(models, fs::absolute(command.m_game)))
		return false;
	// check the long names too, not only the spelling of --scripts
	std::error_code error;
	const auto root = fs::canonical(scripts, error);
	if (error)
		return false;
	for (const auto& part : root)
		if (_wcsicmp(part.c_str(), L"rt_genshin") == 0 || _wcsicmp(part.c_str(), L"rt_sp") == 0 || _wcsicmp(part.c_str(), L"_live") == 0)
			return false;
	command.m_unpack = models;
	if (!command.m_preview)
		return true;

	// direct children only: never put pictures inside an existing model or the library
	command.m_out = command.m_out.empty() ? models / L"_preview" : sp_destination(command.m_out);
	if (command.m_out.parent_path() != models || !is_sp_output(command.m_out, game.m_folder))
		return false;
	const auto name = command.m_out.filename();
	if (_wcsicmp(name.c_str(), L"_live") == 0 || _wcsicmp(name.c_str(), L"rt_sp") == 0)
		return false;
	for (const auto* prefix : { L"_new-", L"_old-", L"_zip-" })
		if (_wcsnicmp(name.c_str(), prefix, std::wcslen(prefix)) == 0)
			return false;
	const bool exists = fs::exists(command.m_out, error);
	return !error && (!exists || fs::is_empty(command.m_out, error));
}

static bool model_path(const fs::path& path) {
	const auto& text = path.native();
	const auto split = text.find_first_of(L"/\\");
	if (split == text.npos)
		return false;
	const auto valid = [](std::wstring_view part) {
		const auto id = to_utf8(part);
		return is_id(id) && !id.starts_with('_') && is_plain_name(id);
	};
	const std::wstring_view name = text;
	return valid(name.substr(0, split)) && valid(name.substr(split + 1));
}

static std::string_view presence_name(sp::presence state) {
	switch (state) {
	case sp::presence::absent: return "absent";
	case sp::presence::linked: return "linked";
	case sp::presence::copied: return "copied";
	case sp::presence::partial: return "partial";
	case sp::presence::foreign: return "foreign";
	}
	return "unknown";
}

static std::string_view fit_name(sp::fit state) {
	switch (state) {
	case sp::fit::unchecked: return "unchecked";
	case sp::fit::matches: return "matches";
	case sp::fit::changed: return "changed";
	case sp::fit::unavailable: return "unavailable";
	case sp::fit::finished: return "finished";
	}
	return "unknown";
}

static int manage_sp(const s_command& command, const s_game& game) {
	const auto& models = command.m_unpack;
	fs::path folder;
	if (!command.m_mod.empty()) {
		if (!model_path(command.m_mod))
			return refuse(problem_kind::no_access, "expected CHARACTER/NAME from the Silver Palace library");
		folder = models / command.m_mod;
		folder.make_preferred();
		if (check_directory(folder) != folder_state::good)
			return refuse(problem_kind::no_access, "the model folder is missing or not safe");
	}
	auto result = sp::manage(*command.m_action, command.m_scripts, game, folder);
	if (result.m_ok && *command.m_action == sp::install_action::status && !folder.empty()) {
		std::erase_if(result.m_rows, [&](const auto& row) { return row.m_folder != folder; });
		if (result.m_rows.size() != 1)
			return refuse(problem_kind::file_missing, "no unique Silver Palace model in this folder");
	}
	const auto rows = json_list(result.m_rows, [&](const sp::s_install_row& row) {
		return "{ \"folder\": " + json_text(to_text(row.m_folder.lexically_relative(models))) + ", \"target\": " + json_text(to_text(row.m_target)) +
			", \"presence\": " + json_text(presence_name(row.m_presence)) + ", \"fit\": " + json_text(fit_name(row.m_fit)) +
			", \"can_install\": " + (row.m_can_install ? "true" : "false") + ", \"can_remove\": " + (row.m_can_remove ? "true" : "false") +
			", \"switch\": " + (row.m_switch ? "true" : "false") + ", \"reason\": " + json_text(row.m_reason) + " }";
	});
	return answer(result.m_ok, "\"game_id\": \"silver_palace\", \"message\": " + json_text(result.m_message) +
		", \"in_game_loading_proven\": false, \"models\": " + rows);
}

// Both conversion and import publish a complete new model under the same writer lock.
static int store_sp(const s_command& command, const s_game& game, std::string_view character, const std::string& name, convert_function& write) {
	const auto& models = command.m_unpack;
	std::error_code error;
	fs::create_directories(models, error);
	if (error || !is_sp_output(models, game.m_folder))
		return refuse(problem_kind::no_access, "the output folder cannot be made");
	std::optional<c_library_lock> writer;
	if (!wait_for_lock(writer, models, std::chrono::minutes(2), {}))
		return refuse(problem_kind::no_access, "another program is converting a model, try again when it is done");
	if (!is_id(character) || !is_sp_output(models / character, game.m_folder))
		return refuse(problem_kind::no_access, "the character folder is not safe");
	const auto place = find_place(models, character, name, game.m_id);
	if (place.m_folder.empty() || place.m_taken)
		return refuse(problem_kind::no_access, "a model with this name is there already, give another --name");
	const auto work = make_work_folder(models);
	if (work.empty())
		return refuse(problem_kind::no_access, "the output folder cannot be made");

	s_convert_request request;
	request.m_mod = command.m_mod;
	request.m_game = game.m_folder;
	request.m_game_version = game.m_version;
	request.m_output = work;
	request.m_name = name;
	const auto start = std::chrono::steady_clock::now();
	const auto result = write(request, [&](const s_progress& progress) {
		if (command.m_progress)
			std::fprintf(stderr, "%3.0f %%  %s\n", progress.m_fraction * 100.f, stage_text(progress.m_stage).c_str());
	}, {});
	char time[32];
	std::snprintf(time, sizeof(time), "%.2f", std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
	const bool good = result.m_status == convert_status::done && check_directory(place.m_folder) == folder_state::gone &&
		place_model(models, work, place.m_folder, usual_patience, game.m_id, false) == store_result::done;
	if (!good) {
		drop_sp_work_folder(work);
		if (result.m_status == convert_status::done)
			return refuse(problem_kind::no_access, "the finished model cannot be moved to its place");
	}
	const auto folder = good ? ", \"folder\": " + json_text(to_text(place.m_folder.lexically_relative(models))) : std::string();
	return answer(good, std::string("\"seconds\": ") + time + folder + ", \"in_game_loading_proven\": false, \"problems\": " + json_problems(result.m_problems));
}

static int convert_sp(const s_command& command, const s_game& game) {
	const auto info = sp::inspect(command.m_mod, game.m_folder, {});
	if (!info.m_convertible || blocked(info.m_problems))
		return answer(false, "\"problems\": " + json_problems(info.m_problems));
	return store_sp(command, game, info.m_character_id, command.m_name.value_or(info.m_name), sp::convert);
}

static int add_sp(s_command& command, const s_game& game) {
	auto& mod = command.m_mod;
	if (!mod.has_filename())
		mod = mod.parent_path();
	if (!command.m_set.empty()) {
		const auto& set = command.m_set.make_preferred();
		if (!fs::is_directory(mod) || set.has_root_path() || _wcsicmp(set.extension().c_str(), L".utoc") != 0 || !is_local_sp_source(mod / set))
			return refuse(problem_kind::no_access, "--set needs a relative .utoc path inside the folder or archive");
		const auto selected = mod / set;
		if (!fs::is_regular_file(selected) || fs::canonical(selected).lexically_relative(fs::canonical(mod)) != set)
			return refuse(problem_kind::file_missing, "use the exact .utoc path shown by inspect");
		mod = selected;
	}
	const bool directory = fs::is_directory(mod);
	if (directory && _wcsicmp(mod.extension().c_str(), L".utoc") == 0)
		return refuse(problem_kind::not_supported, "choose a .utoc file inside this folder with --set");
	const auto leaf = directory ? mod.filename() : mod.stem();
	return store_sp(command, game, "finished", command.m_name.value_or(to_text(leaf)), sp::import_finished);
}

static int run_sp(s_command& command, s_game game) {
	if (sp::build_fingerprint(game.m_version).empty())
		return refuse(problem_kind::game_unreadable, "the Silver Palace build could not be identified");
	if (command.m_invalid_sp_output)
		return refuse(problem_kind::no_access, "use --scripts and at most one --out for Silver Palace previews, not --unpack");
	if (game.m_folder.empty())
		return refuse(problem_kind::game_unknown, "the install folder is missing");
	if (command.m_convert && (!command.m_options.empty() || !command.m_out.empty()))
		return refuse(problem_kind::not_supported, "Silver Palace models have no options and go below rt_sp/assets/models, leave out --option and --out");
	const auto scripts = command.m_scripts.empty() ? find_scripts_folder(program_folder(), game.m_id).value_or(fs::path()) : fs::absolute(command.m_scripts);
	if (command.m_action) {
		if (!sp_paths(command, game))
			return refuse(problem_kind::no_access, "choose a separate scripts folder containing rt_sp");
		sp::use_key_file(sp::key_file(scripts));
		return manage_sp(command, game);
	}
	if (!scripts.empty() && !command.m_add)
		sp::use_key_file(sp::key_file(scripts.lexically_normal()));
	if (command.m_library)
		return run_library(command, game);
	if (!command.m_mod.empty() && !command.m_mod.has_root_path()) {
		// allow .\file without normalizing away traversal or a trailing separator
		std::wstring_view relative = command.m_mod.make_preferred().native();
		while (relative.starts_with(L".\\"))
			relative.remove_prefix(2);
		auto source = fs::current_path() / L"";
		if (relative != L".")
			source += relative;
		command.m_mod = std::move(source);
	}
	if (!is_local_sp_source(command.m_mod))
		return refuse(problem_kind::no_access, "choose a local file or folder without links or redirects");
	game.m_folder = fs::absolute(game.m_folder);
	std::error_code error;
	const bool file = fs::is_regular_file(command.m_mod, error);
	const auto extension = command.m_mod.extension();
	const bool packed = file && is_archive(command.m_mod);
	if (error || (!file && !fs::is_directory(command.m_mod, error)))
		return refuse(problem_kind::file_missing, "the input file or folder is not available");
	const auto is = [&](const wchar_t* each) { return _wcsicmp(extension.c_str(), each) == 0; };
	if (command.m_add && file && !packed && (!is(L".utoc") || !command.m_set.empty()))
		return refuse(problem_kind::not_supported, "give one .utoc, a folder or an archive; --set is for folders and archives");
	if (file && !packed && std::ranges::none_of(std::array{ L".glb", L".fbx", L".uasset", L".utoc", L".ucas", L".pak" }, is))
		return refuse(problem_kind::not_supported, "expected a folder, .zip, .7z, .rar, .glb, .fbx, .uasset or .utoc");
	if ((packed || command.m_preview || command.m_convert || !command.m_scripts.empty()) && !sp_paths(command, game))
		return refuse(problem_kind::no_access, command.m_add ? "choose a separate scripts folder containing rt_sp" :
			"use --scripts with rt_sp and a new or empty preview folder directly under rt_sp/assets/models");

	s_unpacked unpacked;
	if (packed) {
		fs::create_directories(command.m_unpack, error);
		if (error || !is_sp_output(command.m_unpack, game.m_folder))
			return refuse(problem_kind::no_access, "the temporary folder is not available");
		unpacked = unpack_archive(command.m_mod, command.m_unpack, {});
		if (unpacked.m_status != unpack_status::done)
			return refuse(problem_kind::file_damaged, mod_message(unpacked.m_status).m_text);
		command.m_mod = unpacked.m_folder;
	}
	if (command.m_add)
		return add_sp(command, game);
	return command.m_preview ? run_preview(command, game) : command.m_convert ? convert_sp(command, game) : run_inspect(command, game);
}

static int run(s_command command) {
	if (command.m_action || command.m_add) {
		command.m_game = sp_destination(command.m_game);
		command.m_scripts = sp_destination(command.m_scripts);
		if (!is_local_sp_source(command.m_game) || command.m_scripts.empty() || !is_local_sp_source(command.m_scripts / L"rt_sp"))
			return refuse(problem_kind::no_access, "choose local game and scripts folders without links or redirects");
	}
	const auto game = read_game(command.m_game);
	if (game && game->m_id == game_id::silver_palace)
		return run_sp(command, *game);
	if (command.m_action || command.m_add)
		return refuse(problem_kind::game_unknown, "this command requires a Silver Palace game folder");
	if (!command.m_library && !command.m_scripts.empty()) {
		std::fputs(usage, stderr);
		return 2;
	}
	if (!game)
		return refuse(problem_kind::game_unknown, "the folder holds no game");
	if (command.m_library)
		return run_library(command, *game);
	command.m_mod = fs::absolute(command.m_mod);
	s_unpacked unpacked;
	std::error_code error;
	if (fs::is_regular_file(command.m_mod, error)) {
		if (command.m_unpack.empty())
			return refuse(problem_kind::internal, "an archive needs --unpack");
		unpacked = unpack_archive(command.m_mod, command.m_unpack, {});
		if (unpacked.m_status != unpack_status::done)
			return refuse(problem_kind::file_damaged, mod_message(unpacked.m_status).m_text);
		command.m_mod = unpacked.m_folder;
	}
	return command.m_preview ? run_preview(command, *game) : command.m_convert ? run_convert(command, *game) : run_inspect(command, *game);
}

int wmain(int count, wchar_t** words) {
	open_no_boxes();
	const std::wstring_view option = count == 2 ? words[1] : L"";
	if (option == L"--version") {
		const auto number = version();
		std::printf("rt_meshtool %.*s\n", static_cast<int>(number.size()), number.data());
		return 0;
	}
	if (option == L"--help") {
		std::fputs(usage, stdout);
		return 0;
	}
	try {
		const auto command = parse(count, words);
		if (!command) {
			std::fputs(usage, stderr);
			return 2;
		}
		return run(*command);
	} catch (const std::exception&) {
		return refuse(problem_kind::internal, "stopped by an exception");
	}
}
