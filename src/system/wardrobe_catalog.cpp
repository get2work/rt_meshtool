// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/wardrobe_catalog.h"

#include <Windows.h>
#include <algorithm>
#include <iterator>
#include <map>
#include <set>
#include <utility>

#include "core/json.h"
#include "core/manifest.h"

namespace rt_meshtool {
	namespace {
		constexpr std::string_view original = "@original";
		constexpr std::string_view context_ids[] = { "everyday", "combat", "swimming", "honor" };
		constexpr size_t digest_bytes = 64;
		using ids = std::set<std::string_view>;
		using model_key = std::pair<std::string_view, std::string>;

		// outfits share a character's folder; aliases collide even though references must match exactly
		model_key location(std::string_view character, std::string model) {
			for (auto& c : model)
				if (c >= 'A' && c <= 'Z')
					c += 'a' - 'A';
			return { character, std::move(model) };
		}

		bool valid_digest(std::string_view text) {
			return text.size() == digest_bytes && std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
		}

		bool valid_name(std::string_view text) {
			if (text.empty() || text.size() > 200 || text.find_first_not_of(' ') == text.npos)
				return false;
			return std::none_of(text.begin(), text.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; }) &&
				MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0) > 0;
		}

		bool has_preset(const s_wardrobe_context& context) {
			return std::ranges::any_of(context.m_presets, [](const auto& choice) { return choice != original; });
		}

		bool valid_wardrobes(std::span<const s_wardrobe_entry> wardrobes) {
			if (wardrobes.size() > wardrobe_max_entries)
				return false;
			ids entries;
			std::set<model_key> models;
			for (const auto& entry : wardrobes) {
				if (!is_id(entry.m_id) || !entries.insert(entry.m_id).second || !valid_name(entry.m_name) ||
					!is_id(entry.m_character_id) || !is_id(entry.m_outfit_id) || entry.m_presets.empty() || entry.m_presets.size() > wardrobe_max_presets ||
					entry.m_contexts.empty() || entry.m_contexts.size() > std::size(context_ids))
					return false;
				ids presets, contexts, used;
				for (const auto& preset : entry.m_presets) {
					if (!is_id(preset.m_id) || !presets.insert(preset.m_id).second || !valid_name(preset.m_name))
						return false;
					if (!is_id(preset.m_model) || !is_plain_name(preset.m_model) || preset.m_model.starts_with('_') ||
						!models.insert(location(entry.m_character_id, preset.m_model)).second)
						return false;
				}
				for (const auto& context : entry.m_contexts) {
					if (!valid_wardrobe_context(context.m_id) || context.m_presets.size() > entry.m_presets.size() + 1)
						return false;
					if (!contexts.insert(context.m_id).second || !has_preset(context))
						return false;
					ids choices;
					for (const auto& choice : context.m_presets) {
						if (!choices.insert(choice).second)
							return false;
						if (choice != original) {
							if (!presets.contains(choice))
								return false;
							used.insert(choice);
						}
					}
					if (!choices.contains(context.m_default))
						return false;
				}
				if (used.size() != presets.size())
					return false;
			}
			return true;
		}

		// parse_json converts numbers to double, losing leading zeroes and rounding near-integers
		bool exact_numbers(std::string_view text) {
			constexpr std::string_view separators = " \t\r\n{}[],:";
			for (size_t i = 0; (i = text.find_first_not_of(separators, i)) != text.npos;) {
				if (text[i] == '"') {
					++i;
					while (i < text.size() && text[i] != '"')
						i += text[i] == '\\' ? 2 : 1;
					++i;
				} else {
					const auto end = text.find_first_of(separators, i);
					const auto number = text.substr(i, end - i);
					if (number != "1" && number != "5000")
						return false;
					i = end;
				}
			}
			return true;
		}

		// every field is required and nonempty, so counting members also excludes duplicates
		bool read_entry(const s_json& value, s_wardrobe_entry& entry) {
			if (value.m_members.size() != 6 || value["presets"].m_list.size() > wardrobe_max_presets ||
				value["contexts"].m_list.size() > std::size(context_ids))
				return false;
			entry.m_id = value["id"].m_text;
			entry.m_name = value["name"].m_text;
			entry.m_character_id = value["character_id"].m_text;
			entry.m_outfit_id = value["outfit_id"].m_text;
			for (const auto& context : value["contexts"].m_list) {
				auto& item = entry.m_contexts.emplace_back();
				item.m_id = context["id"].m_text;
				item.m_default = context["default"].m_text;
				if (item.m_id == "swimming") {
					if (context.m_members.size() != 4 || context["return_delay_ms"].whole() != 5000)
						return false;
				} else if (context.m_members.size() != 3) {
					return false;
				}
				if (context["presets"].m_list.size() > value["presets"].m_list.size() + 1)
					return false;
				for (const auto& choice : context["presets"].m_list)
					item.m_presets.push_back(choice.m_text);
			}
			for (const auto& preset : value["presets"].m_list) {
				if (preset.m_members.size() != 3)
					return false;
				entry.m_presets.push_back({ preset["id"].m_text, preset["name"].m_text, preset["model"].m_text });
			}
			return true;
		}

		template <typename list, typename fn>
		std::string joined(const list& items, fn write) {
			std::string text;
			for (const auto& item : items)
				text += (text.empty() ? "" : ", ") + write(item);
			return "[" + text + "]";
		}

		std::string entry_text(const s_wardrobe_entry& entry) {
			const auto contexts = joined(entry.m_contexts, [](const s_wardrobe_context& context) {
				return "{ \"id\": " + json_text(context.m_id) + ", \"default\": " + json_text(context.m_default) +
					", \"presets\": " + joined(context.m_presets, json_text) + (context.m_id == "swimming" ? ", \"return_delay_ms\": 5000" : "") + " }";
			});
			const auto presets = joined(entry.m_presets, [](const s_wardrobe_reference& preset) {
				return "{ \"id\": " + json_text(preset.m_id) + ", \"name\": " + json_text(preset.m_name) + ", \"model\": " + json_text(preset.m_model) + " }";
			});
			return "{ \"id\": " + json_text(entry.m_id) + ", \"name\": " + json_text(entry.m_name) + ", \"character_id\": " + json_text(entry.m_character_id) +
				", \"outfit_id\": " + json_text(entry.m_outfit_id) + ", \"contexts\": " + contexts + ", \"presets\": " + presets + " }";
		}

		// reconciliation needs the exact wire size before the library digest is available
		bool encode_catalog(std::span<const s_wardrobe_entry> entries, std::string_view digest = {}, std::string* output = nullptr) {
			if (!valid_wardrobes(entries))
				return false;
			constexpr std::string_view prefix = "{ \"format\": 1, \"library_sha256\": \"", middle = "\", \"wardrobes\": [", end = "] }";
			size_t bytes = prefix.size() + digest_bytes + middle.size() + end.size();
			if (output)
				output->append(prefix).append(digest).append(middle);
			std::string_view separator;
			for (const auto& entry : entries) {
				const auto item = entry_text(entry);
				bytes += separator.size() + item.size();
				if (bytes > wardrobe_catalog_max_bytes)
					return false;
				if (output)
					output->append(separator).append(item);
				separator = ", ";
			}
			if (output)
				output->append(end);
			return true;
		}
	}

	bool valid_wardrobe_context(std::string_view id) {
		return std::ranges::find(context_ids, id) != std::end(context_ids);
	}

	std::optional<s_wardrobe_catalog> parse_wardrobe_catalog(std::string_view text) {
		if (text.size() > wardrobe_catalog_max_bytes)
			return std::nullopt;
		const auto parsed = parse_json(text);
		if (!parsed || parsed->m_members.size() != 3 || (*parsed)["format"].whole() != 1 || !exact_numbers(text))
			return std::nullopt;
		s_wardrobe_catalog result;
		result.m_library_sha256 = (*parsed)["library_sha256"].m_text;
		const auto& wardrobes = (*parsed)["wardrobes"];
		if (!valid_digest(result.m_library_sha256) || wardrobes.m_kind != s_json::kind::list || wardrobes.m_list.size() > wardrobe_max_entries)
			return std::nullopt;
		for (const auto& value : wardrobes.m_list)
			if (!read_entry(value, result.m_wardrobes.emplace_back()))
				return std::nullopt;
		if (!valid_wardrobes(result.m_wardrobes))
			return std::nullopt;
		return result;
	}

	std::string wardrobe_catalog_text(const s_wardrobe_catalog& catalog) {
		std::string text;
		if (!valid_digest(catalog.m_library_sha256) || !encode_catalog(catalog.m_wardrobes, catalog.m_library_sha256, &text))
			return {};
		return text;
	}

	bool reconcile_wardrobes(s_wardrobe_catalog& catalog, std::span<const s_wardrobe_model> models, const s_wardrobe_entry* replacement) {
		if ((!catalog.m_library_sha256.empty() && !valid_digest(catalog.m_library_sha256)) || !encode_catalog(catalog.m_wardrobes))
			return false;
		if (replacement && !valid_wardrobes({ replacement, 1 }))
			return false;

		auto entries = catalog.m_wardrobes;
		if (replacement) {
			const auto found = std::ranges::find(entries, replacement->m_id, &s_wardrobe_entry::m_id);
			if (found == entries.end()) {
				entries.push_back(*replacement);
			} else {
				if (found->m_character_id != replacement->m_character_id || found->m_outfit_id != replacement->m_outfit_id)
					return false;
				*found = *replacement;
			}
			// check ownership before pruning, even when another wardrobe's model has disappeared
			if (!encode_catalog(entries))
				return false;
		}

		std::map<model_key, const s_wardrobe_model*> included;
		for (const auto& model : models)
			if (!included.emplace(location(model.m_character_id, model.m_model), &model).second)
				return false;

		bool pruned = false;
		for (auto& entry : entries) {
			ids kept;
			const auto removed = std::erase_if(entry.m_presets, [&](const s_wardrobe_reference& preset) {
				const auto found = included.find(location(entry.m_character_id, preset.m_model));
				return found == included.end() || found->second->m_outfit_id != entry.m_outfit_id || found->second->m_model != preset.m_model;
			});
			if (!removed)
				continue;
			pruned = true;
			if (replacement && entry.m_id == replacement->m_id)
				return false;
			for (const auto& preset : entry.m_presets)
				kept.insert(preset.m_id);
			kept.insert(original);
			for (auto& context : entry.m_contexts) {
				std::erase_if(context.m_presets, [&](const auto& choice) { return !kept.contains(choice); });
				if (!context.m_presets.empty() && !kept.contains(context.m_default))
					context.m_default = context.m_presets.front();
			}
			std::erase_if(entry.m_contexts, [](const auto& context) { return !has_preset(context); });
		}
		std::erase_if(entries, [](const auto& entry) { return entry.m_presets.empty(); });
		// repairing a default can replace a short id with a longer one in several contexts
		if (pruned && !encode_catalog(entries))
			return false;
		catalog.m_wardrobes = std::move(entries);
		return true;
	}
}
