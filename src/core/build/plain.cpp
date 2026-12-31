// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/build/guard.h"

#include <array>
#include <algorithm>
#include <functional>
#include <regex>
#include <string_view>

namespace rt_meshtool {
	std::string without_paths(std::string_view text) {
		// Match a closing single quote only for quoted paths. Apostrophes can belong to a name.
		static const std::regex path(R"re(('?)(?:\b[A-Za-z]:[\\/]|\\\\|//|/home/|/[Uu]sers/))re"
			R"re((?:[^"<>|\r\n]*\1(?=, (?:Windows )?error [0-9]+[.!?]?(?:[\r\n]|$))|[^"<>|\r\n]*\1(?![\w\\/])))re");
		return std::regex_replace(std::string(text), path, "$1(path)$1");
	}

	namespace {
		std::string sentence(std::string text) {
			if (!text.empty() && text[0] >= 'a' && text[0] <= 'z')
				text[0] = static_cast<char>(text[0] - 'a' + 'A');
			if (!text.empty() && text.back() != '.' && text.back() != '!' && text.back() != '?')
				text += '.';
			return text;
		}

		std::string file_problem(const s_problem& problem) {
			const auto detail = without_paths(problem.m_detail);
			auto subject = problem.m_subject.substr(problem.m_subject.find_last_of("/\\") + 1);
			if (subject.find('.') == subject.npos && without_paths(problem.m_subject) != problem.m_subject)
				subject.clear();
			if (detail.starts_with(subject + " ") || detail.starts_with(subject + ":") || detail == subject)
				subject.clear();
			if (problem.m_line)
				subject += (subject.empty() ? "line " : ", line ") + std::to_string(problem.m_line);
			std::string text = problem.m_kind == problem_kind::game_unreadable
				? (detail.empty() ? "Genshin's files could not be read" : "Genshin")
				: "File access failed";
			if (!subject.empty())
				text += " (" + subject + ")";
			if (!detail.empty())
				text += ": " + detail;
			return sentence(text);
		}

		bool is_file(std::string_view subject) {
			const size_t dot = subject.rfind('.');
			return dot != subject.npos && subject.size() - dot <= 5;
		}

		std::string place(const s_problem& problem) {
			if (!is_file(problem.m_subject))
				return {};
			return " (" + problem.m_subject + (problem.m_line ? ", line " + std::to_string(problem.m_line) : std::string()) + ")";
		}

		std::string between(std::string_view text, std::string_view before, std::string_view after) {
			const size_t start = text.find(before);
			if (start == text.npos)
				return {};
			const auto rest = text.substr(start + before.size());
			return std::string(rest.substr(0, rest.find(after)));
		}

		struct s_rule {
			std::string_view m_part; // of the detail
			std::function<std::string(const s_problem&)> m_text;
		};

		// the notes that come often, in the words of a player
		const std::array<s_rule, 21>& rules() {
			static const std::array<s_rule, 21> all{ {
				{ "the light map of the face is left out", [](const s_problem&) { return std::string("The face's own light map is left out: the look differs slightly."); } },
				{ "it changes shapes while the game runs", [](const s_problem&) { return std::string("The mod changes the face while the game runs, for example its mouth or eyes. That is left out, the face keeps the game's shape."); } },
				{ "it replaces single textures", [](const s_problem&) { return std::string("The mod swaps some textures in a way this app does not carry over. Those keep the game's look."); } },
				{ "the game's has expressions that the mod does not bring", [](const s_problem& problem) { return "The mod's " + between(problem.m_detail, "the new ", " is left out") + " is left out: the game's one can make faces, the mod's cannot. The game's own is shown."; } },
				{ "at a large distance the original is shown", [](const s_problem&) { return std::string("From far away the game shows its own model, because its simpler far versions are built in another way."); } },
				{ "brings no diffuse texture", [](const s_problem& problem) { return between(problem.m_detail, "", " brings no") + " brings no texture of its own, the game's is used."; } },
				{ "vertices hang on no bone, they move with", [](const s_problem& problem) { return between(problem.m_detail, ": ", " vertices") + " points of the mod's shape were not attached to the skeleton. They now move with the nearest attached point."; } },
				{ "is left out, it does not change the shape", [](const s_problem& problem) { return "A command the converted model has no use for is left out" + place(problem) + ". The shape is not affected."; } },
				{ "it draws more triangles than its index file has", [](const s_problem& problem) { return "The mod asks for more triangles than its file has" + place(problem) + ". The missing ones are left out, as the game does."; } },
				{ "it was scaled to", [](const s_problem& problem) { return problem.m_subject + " is " + between(problem.m_detail, "is ", ",") + " pixels, which the game cannot use. It was scaled down to " + between(problem.m_detail, "scaled to ", ".") + "."; } },
				{ "are scaled down to fit into the one texture", [](const s_problem& problem) { return "The pictures of " + between(problem.m_detail, "the pictures of ", " are scaled down") + " are less sharp than in the mod: the game has one texture for " + between(problem.m_detail, "that the game has for ", "\n") + ", and there is no room for their full size."; } },
				{ "normal map of", [](const s_problem& problem) { return "The normal map of " + between(problem.m_detail, "normal map of ", " is left out") + " is left out: the game's character has none there. Light falls a little differently."; } },
				{ "the mod has new vertices for it but no triangles", [](const s_problem& problem) { return between(problem.m_detail, "", " stays the game's") + " stays the game's own: the mod changes it only in part, and that part does not fit the installed Genshin."; } },
				{ "it replaces the vertices of the body but has no section for its triangles", [](const s_problem&) { return std::string("This mod is incomplete: it changes the points of the body, but the part that says how the body is drawn is missing. Download it again or ask its author."); } },
				{ "does not belong to", [](const s_problem& problem) { return between(problem.m_detail, "", " is left out") + " is left out: it belongs to another character."; } },
				{ "its values were converted so that the look stays", [](const s_problem& problem) { return problem.m_subject + " was saved in another colour format than the game uses. It was converted, so it looks as with the mod loader."; } },
				{ "unreadable normal map", [](const s_problem& problem) { return "The normal map " + problem.m_subject + " cannot be read and is left out. Light falls a little differently."; } },
				{ "both sides must be a power of two", [](const s_problem& problem) { return problem.m_subject + " has a size the game cannot use."; } },
				{ "made for another model or version of the game", [](const s_problem&) { return std::string("This mod was made for another version of the character's model. It does not fit the installed Genshin."); } },
				{ "several mods for the same character", [](const s_problem&) { return std::string("This folder holds several mods for the same character. Choose one of them."); } },
				{ "material slots for", [](const s_problem& problem) { return sentence(problem.m_detail); } },
			} };
			return all;
		}
	}

	void explain(s_problem& problem) {
		const bool file_failure = problem.m_kind == problem_kind::game_unreadable || problem.m_kind == problem_kind::no_access;
		if (!problem.m_text.empty()) {
			if (file_failure)
				problem.m_text = without_paths(problem.m_text);
			return;
		}
		if (!file_failure) {
			for (const auto& rule : rules())
				if (problem.m_detail.find(rule.m_part) != std::string::npos) {
					problem.m_text = rule.m_text(problem);
					return;
				}
		}
		const auto detail = sentence(problem.m_detail);
		const auto where = place(problem);
		switch (problem.m_kind) {
		case problem_kind::no_mod: problem.m_text = "No mod was found here: no .ini file in this folder replaces a character's model."; break;
		case problem_kind::unknown_character: problem.m_text = "No character of the installed Genshin has the model this mod replaces. It may be made for an older or a newer version of the game."; break;
		case problem_kind::file_missing: problem.m_text = "The mod needs " + problem.m_subject + ", but the file is not there."; break;
		case problem_kind::file_damaged: problem.m_text = (is_file(problem.m_subject) ? problem.m_subject + " is damaged: " : std::string("A file of the mod is damaged: ")) + detail; break;
		case problem_kind::game_unknown: problem.m_text = "This version of Genshin is not known to this app, or the folder holds no Genshin."; break;
		case problem_kind::game_unreadable:
			problem.m_text = problem.m_detail == "the game was updated meanwhile"
				? "Genshin was updated while this app was open. Choose the mod again." : file_problem(problem);
			break;
		case problem_kind::no_access: problem.m_text = file_problem(problem); break;
		case problem_kind::disk_full: problem.m_text = "There is not enough free space on the drive" + (problem.m_subject.empty() ? std::string() : ", " + problem.m_subject + " are needed") + "."; break;
		case problem_kind::internal: problem.m_text = "Something went wrong inside this app: " + detail; break;
		case problem_kind::not_supported: problem.m_text = problem.m_blocks ? "This mod cannot be converted" + where + ": " + detail : detail.substr(0, detail.size() - 1) + where + "."; break;
		}
	}

	void explain(std::vector<s_problem>& problems) {
		std::vector<s_problem> once;
		for (auto& problem : problems) {
			explain(problem);
			if (std::ranges::none_of(once, [&](const s_problem& each) { return each.m_text == problem.m_text && each.m_subject == problem.m_subject; }))
				once.push_back(std::move(problem));
		}
		problems = std::move(once);
	}

	static bool says_nothing(const std::wstring& name) {
		std::wstring lower;
		for (const wchar_t each : name)
			lower += each >= L'A' && each <= L'Z' ? static_cast<wchar_t>(each + L'a' - L'A') : each;
		static constexpr std::wstring_view words[] = { L"", L"source", L"mod", L"mods", L"files", L"merged", L"new folder", L"download", L"downloads" };
		const bool number = lower.find_first_not_of(L"0123456" L"789 ._-") == lower.npos;
		return number || lower.starts_with(L"_zip-") || std::ranges::find(words, lower) != std::end(words);
	}

	std::string proposed_name(const std::filesystem::path& mod, const std::filesystem::path& ini) {
		std::wstring name;
		for (auto folder = mod.lexically_normal(); folder.has_filename() && name.empty(); folder = folder.parent_path()) {
			if (!says_nothing(folder.filename().native()))
				name = folder.filename().native();
			if (folder.parent_path() == folder)
				break;
			if (folder.filename().native().starts_with(L"_zip-"))
				break; // the folder of the zip was the last that could have a name
		}
		if (name.empty() && !says_nothing(ini.stem().native()))
			name = ini.stem().native();
		std::wstring shown;
		for (wchar_t each : name) {
			if (each == L'_')
				each = L' ';
			if (each != L' ' || (!shown.empty() && shown.back() != L' '))
				shown += each;
		}
		while (!shown.empty() && shown.back() == L' ')
			shown.pop_back();
		const auto text = std::filesystem::path(shown.empty() ? L"Model" : shown).u8string();
		return { text.begin(), text.end() };
	}
}
