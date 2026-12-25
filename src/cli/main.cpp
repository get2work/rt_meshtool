// SPDX-License-Identifier: GPL-3.0-or-later
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/convert.h"
#include "core/image/card.h"
#include "core/json.h"
#include "core/version.h"
#include "session/texts.h"
#include "system/files.h"
#include "system/game_folder.h"
#include "system/library.h"
#include "system/no_boxes.h"
#include "system/zip.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

static constexpr char usage[] =
	"usage: rt_meshtool_cli --version | --help\n"
	"       rt_meshtool_cli inspect MOD --game FOLDER [--unpack FOLDER]\n"
	"       rt_meshtool_cli convert MOD --game FOLDER --out FOLDER [--name TEXT] [--option INDEX].. [--unpack FOLDER] [--progress]\n"
	"       rt_meshtool_cli preview MOD --game FOLDER --out FOLDER [--size PIXELS] [--unpack FOLDER]\n"
	"       rt_meshtool_cli library --scripts FOLDER --game FOLDER [--progress]\n"
	"\n"
	"MOD is a folder or a .zip. The answer is json on the standard output. Exit code 0: it worked, 1: it did not.\n"
	"--out      a new or empty folder. preview writes one picture for each combination of options there, the defaults first\n"
	"--option   one for each choice of the mod, in the order of inspect. Without it: the defaults\n"
	"--unpack   an existing folder where the files of a .zip can lie for a moment\n"
	"--scripts  the scripts folder (with rt_genshin in it). library rebuilds the one file the script opens from its models\n"
	"--progress lines on the standard error\n";

namespace {
	struct s_command {
		bool m_convert = false;
		bool m_preview = false;
		bool m_library = false;
		uint32_t m_size = 256;
		fs::path m_mod, m_game, m_out, m_unpack, m_scripts;
		std::optional<std::string> m_name;
		std::vector<uint32_t> m_options;
		bool m_progress = false;
	};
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
		return std::nullopt;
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
		} else if (command.m_library && word == L"--scripts") {
			command.m_scripts = words[i];
		} else if (word == L"--unpack") {
			command.m_unpack = words[i];
		} else if (command.m_preview && word == L"--size") {
			wchar_t* end = nullptr;
			command.m_size = static_cast<uint32_t>(std::wcstoul(words[i], &end, 10));
			if (*end || command.m_size < 16 || command.m_size > 1024)
				return std::nullopt;
		} else if ((command.m_convert || command.m_preview) && word == L"--out") {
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
	return command.m_mod.empty() || command.m_game.empty() || ((command.m_convert || command.m_preview) && command.m_out.empty()) ? std::nullopt : std::optional(command);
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

static int run_inspect(const s_command& command, const s_game& game) {
	const auto found = inspect(command.m_mod, game.m_folder, {});
	const auto variants = json_list(found.m_variants, [](const s_variant& variant) {
		return "{ \"name\": " + json_text(variant.m_name) + ", \"options\": " + json_list(variant.m_options, [](const std::string& option) { return json_text(option); }) +
			", \"default\": " + std::to_string(variant.m_default) + " }";
	});
	const auto mods = json_list(found.m_mods, [&](const fs::path& mod) { return json_text(to_text(mod.lexically_relative(command.m_mod))); });
	return answer(!blocked(found.m_problems) && !found.m_character_id.empty(), "\"character_id\": " + json_text(found.m_character_id) + ", \"character\": " + json_text(found.m_character) +
		", \"outfit_id\": " + json_text(found.m_outfit_id) + ", \"outfit\": " + json_text(found.m_outfit) + ", \"name\": " + json_text(found.m_name) +
		", \"variants\": " + variants + ", \"mods\": " + mods + ", \"problems\": " + json_problems(found.m_problems));
}

static int run_preview(const s_command& command, const s_game& game) {
	const auto found = inspect(command.m_mod, game.m_folder, {});
	if (blocked(found.m_problems) || found.m_character_id.empty())
		return answer(false, "\"problems\": " + json_problems(found.m_problems));
	std::error_code error;
	fs::create_directories(command.m_out, error);
	if (error)
		return refuse(problem_kind::no_access, "the output folder cannot be made");

	// the defaults first, then every other combination, 64 at most
	std::vector<std::vector<uint32_t>> all{ {} };
	for (const auto& variant : found.m_variants)
		all[0].push_back(variant.m_default);
	std::vector<uint32_t> each(found.m_variants.size());
	for (bool more = !each.empty(); more && all.size() < 64;) {
		if (each != all[0])
			all.push_back(each);
		more = false;
		for (size_t i = 0; i < each.size() && !more; ++i) {
			more = ++each[i] < found.m_variants[i].m_options.size();
			if (!more)
				each[i] = 0;
		}
	}
	const auto source = open_preview(command.m_mod, game.m_folder);
	std::string pictures;
	bool good = true;
	for (const auto& options : all) {
		const auto start = std::chrono::steady_clock::now();
		const auto picture = source->draw(options, command.m_size, {});
		const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		std::string name, chosen;
		for (size_t i = 0; i < options.size(); ++i) {
			name += (i ? "_" : "") + std::to_string(options[i]);
			chosen += (i ? ", " : "") + json_text(found.m_variants[i].m_options[options[i]]);
		}
		const auto file = command.m_out / ((name.empty() ? std::string("default") : name) + ".png");
		if (picture.m_width) {
			s_image image{ picture.m_width, picture.m_height, std::vector<std::array<uint8_t, 4>>(size_t{ picture.m_width } * picture.m_height) };
			std::memcpy(image.m_pixels.data(), picture.m_rgba.data(), picture.m_rgba.size());
			const auto png = write_png(image);
			std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
		}
		good &= picture.m_width != 0;
		char time[32];
		std::snprintf(time, sizeof(time), "%.1f", ms);
		pictures += std::string(pictures.empty() ? "" : ", ") + "{ \"file\": " + json_text(to_text(file.filename())) + ", \"options\": [" + chosen + "], \"ms\": " + time +
			", \"problems\": " + json_problems(picture.m_problems) + " }";
	}
	return answer(good, "\"pictures\": [" + pictures + "]");
}

static int run_library(const s_command& command, const s_game& game) {
	s_library_request request;
	request.m_scripts = fs::absolute(command.m_scripts);
	request.m_game = game.m_folder;
	request.m_game_running = game_running();
	const auto start = std::chrono::steady_clock::now();
	const auto result = rebuild_library(request, [&](const s_progress& progress) {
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

static int run(s_command command) {
	const auto game = read_game(command.m_game);
	if (!game)
		return refuse(problem_kind::game_unknown, "the folder holds no game");
	if (command.m_library)
		return run_library(command, *game);
	command.m_mod = fs::absolute(command.m_mod);
	s_unpacked unpacked;
	std::error_code error;
	if (fs::is_regular_file(command.m_mod, error)) {
		if (command.m_unpack.empty())
			return refuse(problem_kind::internal, "a zip needs --unpack");
		unpacked = unpack_zip(command.m_mod, command.m_unpack, {});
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
	const auto command = parse(count, words);
	if (!command) {
		std::fputs(usage, stderr);
		return 2;
	}
	try {
		return run(*command);
	} catch (const std::exception&) {
		return refuse(problem_kind::internal, "stopped by an exception");
	}
}
