// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/wardrobe_plans.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <memory>
#include <set>
#include <stdexcept>
#include <string_view>

#include "core/game/hash.h"
#include "core/json.h"
#include "core/manifest.h"
#include "system/files.h"
#include "system/scripts_folder.h"
#include "system/wardrobe_catalog.h"

namespace fs = std::filesystem;

namespace rt_meshtool {
	static constexpr std::array<uint32_t, 11> option_counts{ 10, 6, 4, 4, 2, 2, 4, 3, 2, 8, 2 };

	std::string wardrobe_context(uint32_t outfit) {
		if (outfit < 4)
			return "everyday";
		if (outfit < 6)
			return "swimming";
		return outfit < option_counts.front() ? "honor" : "";
	}

	std::string_view wardrobe_transformation(std::string_view character_id) {
		return character_id == "anastasya" ? "Blessing of Honor" : "";
	}

	static constexpr size_t most_contexts = 4;

	static bool valid_contexts(std::span<const std::string> contexts) {
		if (contexts.empty() || contexts.size() > most_contexts)
			return false;
		for (const auto& context : contexts)
			if (!valid_wardrobe_context(context) || std::ranges::count(contexts, context) != 1)
				return false;
		return true;
	}

	bool set_preset_context(s_wardrobe_plan& plan, size_t index, std::string_view context, bool enabled) {
		if (index >= plan.m_presets.size() || !valid_wardrobe_context(context))
			return false;
		auto& preset = plan.m_presets[index];
		auto& contexts = preset.m_contexts;
		if (!contexts.empty() && !valid_contexts(contexts))
			return false;
		const auto assigned = std::ranges::find(contexts, context);
		if (enabled) {
			if (assigned != contexts.end() || (context == "honor" && wardrobe_transformation(plan.m_character_id).empty()))
				return false;
			contexts.emplace_back(context);
		} else {
			if (assigned == contexts.end() || contexts.size() == 1)
				return false;
			const auto chosen = plan.m_defaults.find(*assigned);
			if (chosen != plan.m_defaults.end() && chosen->second == preset.m_id)
				plan.m_defaults.erase(chosen);
			contexts.erase(assigned);
		}
		return true;
	}

	bool valid_wardrobe_options(std::span<const uint32_t> options) {
		if (options.size() != option_counts.size())
			return false;
		for (size_t i = 0; i < options.size(); ++i)
			if (options[i] >= option_counts[i])
				return false;
		return true;
	}

	namespace {
		constexpr size_t largest_draft = 64 * 1024;
		constexpr uint64_t current_format = 2;

		bool draft_id(std::string_view text) {
			return text.size() <= 64 && is_id(text);
		}

		bool label(std::string_view text) {
			return text.size() <= 200 && text.find_first_not_of(' ') != text.npos && text.find_first_of("/\\") == text.npos &&
				std::ranges::none_of(text, [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; }) &&
				MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0) > 0;
		}

		// the same indices must still mean the same choices, including rows hidden by the current outfit
		std::string schema_digest(const s_inspection& found) {
			const auto& rows = found.m_variants;
			if (!draft_id(found.m_character_id) || found.m_character_id.front() == '_' || !is_plain_name(found.m_character_id) ||
				!draft_id(found.m_outfit_id) || !found.m_parts.empty() ||
				rows.size() != option_counts.size() || rows.front().m_name != "Wardrobe")
				return {};
			c_writer schema;
			const auto add = [&](std::string_view text) {
				schema.write(static_cast<uint32_t>(text.size()));
				schema.add(text);
			};
			for (size_t i = 0; i < rows.size(); ++i) {
				const auto& row = rows[i];
				if (!label(row.m_name) || row.m_options.size() != option_counts[i] || row.m_default >= option_counts[i] ||
					row.m_parent_distance != (row.m_parent_mask ? i : 0) || (row.m_parent_mask && (i == 0 || row.m_parent_mask >= (1u << option_counts.front()))))
					return {};
				add(row.m_name);
				schema.write(option_counts[i]);
				schema.write(row.m_default);
				schema.write(row.m_parent_distance);
				schema.write(row.m_parent_mask);
				for (const auto& option : row.m_options) {
					if (!label(option))
						return {};
					add(option);
				}
			}
			return sha256(schema.take());
		}

		bool valid_plan(const s_wardrobe_plan& plan, const s_inspection& found) {
			if (!draft_id(plan.m_id) || !label(plan.m_name) || plan.m_character_id != found.m_character_id ||
				plan.m_outfit_id != found.m_outfit_id || plan.m_presets.size() > wardrobe_max_presets || plan.m_defaults.size() > most_contexts)
				return false;
			std::set<std::string_view> ids;
			for (const auto& preset : plan.m_presets) {
				if (!draft_id(preset.m_id) || !ids.insert(preset.m_id).second || !label(preset.m_name) ||
					!valid_wardrobe_options(preset.m_options) || !valid_contexts(preset.m_contexts))
					return false;
			}
			for (const auto& [context, id] : plan.m_defaults) {
				if (context == "honor" && id == "@original")
					continue;
				const auto preset = std::ranges::find(plan.m_presets, id, &s_preset_choice::m_id);
				if (preset == plan.m_presets.end() || !preset->has_context(context))
					return false;
			}
			return true;
		}

		std::string draft_text(const s_wardrobe_plan& plan, const std::string& digest, uint64_t format) {
			std::string text = "{\n  \"format\": " + std::to_string(format) + ", \"schema_sha256\": " + json_text(digest) +
				",\n  \"character_id\": " + json_text(plan.m_character_id) + ", \"outfit_id\": " + json_text(plan.m_outfit_id) +
				",\n  \"id\": " + json_text(plan.m_id) + ", \"name\": " + json_text(plan.m_name) + ",\n  \"presets\": [";
			for (const auto& preset : plan.m_presets) {
				if (text.back() != '[')
					text += ',';
				text += "\n    { \"id\": " + json_text(preset.m_id) + ", \"name\": " + json_text(preset.m_name);
				if (format == 1) {
					text += ", \"context\": " + json_text(preset.m_contexts.front());
				} else {
					text += ", \"contexts\": [";
					for (const auto& context : preset.m_contexts) {
						if (text.back() != '[')
							text += ", ";
						text += json_text(context);
					}
					text += ']';
				}
				text += preset.m_selected ? ", \"selected\": true" : ", \"selected\": false";
				text += ", \"options\": [";
				for (const auto index : preset.m_options) {
					if (text.back() != '[')
						text += ", ";
					text += std::to_string(index);
				}
				text += "] }";
			}
			text += "\n  ],\n  \"defaults\": {";
			for (const auto& [context, id] : plan.m_defaults) {
				if (text.back() != '{')
					text += ", ";
				text += json_text(context) + ": " + json_text(id);
			}
			return text + "}\n}\n";
		}

		std::optional<s_wardrobe_plan> parse_draft(std::string_view text, const s_inspection& found, const std::string& digest) {
			const auto parsed = parse_json(text);
			if (!parsed || (*parsed)["presets"].m_list.size() > wardrobe_max_presets)
				return std::nullopt;
			const auto format = (*parsed)["format"].whole();
			if ((format != 1 && format != current_format) || (*parsed)["defaults"].m_members.size() > (format == 1 ? 3 : most_contexts))
				return std::nullopt;
			s_wardrobe_plan plan;
			plan.m_id = (*parsed)["id"].m_text;
			plan.m_name = (*parsed)["name"].m_text;
			plan.m_character_id = (*parsed)["character_id"].m_text;
			plan.m_outfit_id = (*parsed)["outfit_id"].m_text;
			for (const auto& item : (*parsed)["presets"].m_list) {
				const auto& options = item["options"].m_list;
				if (options.size() != option_counts.size())
					return std::nullopt;
				auto& preset = plan.m_presets.emplace_back();
				preset.m_id = item["id"].m_text;
				preset.m_name = item["name"].m_text;
				preset.m_selected = item["selected"].m_boolean;
				for (const auto& option : options) {
					const auto index = option.whole();
					if (!index || *index >= option_counts[preset.m_options.size()])
						return std::nullopt;
					preset.m_options.push_back(static_cast<uint32_t>(*index));
				}
				if (format == 1) {
					// only the old format required the assignment to match the outfit
					if (item["context"].m_text != wardrobe_context(preset.m_options.front()))
						return std::nullopt;
					preset.m_contexts.push_back(item["context"].m_text);
				} else {
					const auto& contexts = item["contexts"].m_list;
					if (contexts.size() > most_contexts)
						return std::nullopt;
					for (const auto& context : contexts)
						preset.m_contexts.push_back(context.m_text);
				}
			}
			for (const auto& [context, id] : (*parsed)["defaults"].m_members)
				plan.m_defaults.emplace(context, id.m_text);
			// private format: require our exact encoding, including version, digest, types, unique keys and unrounded integers
			if (!valid_plan(plan, found) || draft_text(plan, digest, *format) != text)
				return std::nullopt;
			return plan;
		}

		bool failed(s_problem& problem, problem_kind kind, const char* message) {
			problem = { kind, {}, 0, message, true, message };
			return false;
		}

		fs::path draft_path(const fs::path& models, const s_inspection& found, bool saving, s_problem& problem) {
			const auto folder = models / "_wardrobes";
			const auto allowed = [](const fs::path& part) {
				return _wcsicmp(part.c_str(), L"_live") != 0 && _wcsicmp(part.c_str(), L"rt_sp") != 0;
			};
			if (_wcsicmp(models.filename().c_str(), L"models") || _wcsicmp(models.parent_path().filename().c_str(), L"rt_genshin") ||
				!std::ranges::all_of(models, allowed) || check_directory(models) != folder_state::good) {
				failed(problem, problem_kind::no_access, "Choose a local Genshin scripts folder without links.");
				return {};
			}
			auto state = check_directory(folder);
			if (state == folder_state::gone) {
				if (!saving)
					return {};
				CreateDirectoryW(folder.c_str(), nullptr);
				state = check_directory(folder);
			}
			if (state != folder_state::good) {
				failed(problem, problem_kind::no_access, "The wardrobe drafts folder is inaccessible or redirected.");
				return {};
			}
			// neither id can contain a hyphen, and the prefix rules out device names
			return folder / ("draft-" + found.m_character_id + "-" + found.m_outfit_id + ".json");
		}

		using file_handle = std::unique_ptr<void, decltype(&CloseHandle)>;

		bool ordinary_file(HANDLE file) {
			BY_HANDLE_FILE_INFORMATION info{};
			return GetFileType(file) == FILE_TYPE_DISK && GetFileInformationByHandle(file, &info) && info.nNumberOfLinks == 1 &&
				!(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY));
		}

		bool replace_draft(const fs::path& path, std::string_view text) {
			const auto temp = path.parent_path() / ("_new-" + random_name() + ".tmp");
			const HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (file == INVALID_HANDLE_VALUE)
				return false;
			DWORD written = 0;
			const bool complete = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) && written == text.size() && FlushFileBuffers(file);
			if (CloseHandle(file) && complete) {
				const HANDLE old = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
					nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
				const bool present = old != INVALID_HANDLE_VALUE;
				const bool safe = present ? ordinary_file(old) : GetLastError() == ERROR_FILE_NOT_FOUND;
				if (present)
					CloseHandle(old);
				if (safe && MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH | (present ? MOVEFILE_REPLACE_EXISTING : 0)))
					return true;
			}
			DeleteFileW(temp.c_str());
			return false;
		}
	}

	bool save_wardrobe_plan(const fs::path& models, const s_wardrobe_plan& plan, const s_inspection& inspection, s_problem& problem) try {
		problem = {};
		const auto digest = schema_digest(inspection);
		if (digest.empty() || !valid_plan(plan, inspection))
			return failed(problem, problem_kind::not_supported, "Check the wardrobe, preset names, choices and defaults before saving.");
		const auto text = draft_text(plan, digest, current_format);
		const auto path = draft_path(models, inspection, true, problem);
		if (path.empty())
			return false;
		if (text.size() > largest_draft || !replace_draft(path, text))
			return failed(problem, problem_kind::no_access, "The wardrobe draft could not be saved. Check folder access and free space.");
		return true;
	} catch (const std::runtime_error&) {
		return failed(problem, problem_kind::internal, "Windows could not save the wardrobe draft.");
	}

	std::optional<s_wardrobe_plan> load_wardrobe_plan(const fs::path& models, const s_inspection& inspection, s_problem& problem) try {
		problem = {};
		const auto digest = schema_digest(inspection);
		if (digest.empty()) {
			failed(problem, problem_kind::not_supported, "These choices are not a supported wardrobe.");
			return std::nullopt;
		}
		const auto path = draft_path(models, inspection, false, problem);
		if (path.empty())
			return std::nullopt;
		const HANDLE opened = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
		if (opened == INVALID_HANDLE_VALUE) {
			if (GetLastError() != ERROR_FILE_NOT_FOUND)
				failed(problem, problem_kind::no_access, "The wardrobe draft could not be opened.");
			return std::nullopt;
		}
		const file_handle file(opened, &CloseHandle);
		LARGE_INTEGER size{};
		if (!ordinary_file(opened) || !GetFileSizeEx(opened, &size) || static_cast<uint64_t>(size.QuadPart) > largest_draft) {
			failed(problem, problem_kind::file_damaged, "The wardrobe draft is too large, inaccessible or redirected.");
			return std::nullopt;
		}
		std::string text(static_cast<size_t>(size.QuadPart), '\0');
		DWORD read = 0;
		if (!ReadFile(opened, text.data(), static_cast<DWORD>(text.size()), &read, nullptr) || read != text.size()) {
			failed(problem, problem_kind::no_access, "The wardrobe draft could not be read.");
			return std::nullopt;
		}
		auto plan = parse_draft(text, inspection, digest);
		if (!plan)
			failed(problem, problem_kind::file_damaged, "The saved draft is damaged or no longer matches these wardrobe choices.");
		return plan;
	} catch (const std::runtime_error&) {
		failed(problem, problem_kind::internal, "Windows could not load the wardrobe draft.");
		return std::nullopt;
	}
}
