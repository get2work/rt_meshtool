// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/mod/wardrobe.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <span>
#include <utility>

namespace rt_meshtool {
	namespace {
		constexpr const char* slots[] = {
			"Everyday: Custom", "Everyday: Frostveil", "Everyday: Sapphire", "Everyday: Aurora",
			"Swim: Frostveil", "Swim: Sapphire",
			"Honor: Custom", "Honor: Frostveil", "Honor: Sapphire", "Honor: Aurora"
		};
		constexpr uint32_t custom = 0x041, sapphire = 0x124, editable = 0x1f7;

		struct s_option {
			uint32_t m_value;
			const char* m_name;
		};
		struct s_row {
			const char* m_name;
			const char* m_field;
			uint32_t m_mask;
			std::span<const s_option> m_options;
		};
		constexpr s_option upper[] = { { 0, "Full outfit" }, { 1, "Fur and sleeves off" }, { 2, "Cape off" }, { 3, "Sash off" }, { 7, "Bikini top" }, { 6, "Off" } };
		constexpr s_option skirt[] = { { 0, "Full" }, { 1, "Narrow train" }, { 2, "Short" }, { 3, "Off" } };
		constexpr s_option underwear[] = { { 3, "Original" }, { 5, "Ice Star" }, { 6, "Sapphire bottom" }, { 4, "Off" } };
		constexpr s_option sapphire_top[] = { { 7, "On" }, { 6, "Off" } };
		constexpr s_option sapphire_bottom[] = { { 6, "On" }, { 4, "Off" } };
		constexpr s_option arms[] = { { 0, "Gloves and wraps" }, { 1, "Gloves only" }, { 2, "Wraps only" }, { 3, "Bare arms" } };
		constexpr s_option stockings[] = { { 0, "With trim" }, { 1, "Plain" }, { 2, "Off" } };
		constexpr s_option on_off[] = { { 1, "On" }, { 0, "Off" } };
		constexpr s_option accessories[] = {
			{ 0, "All" }, { 1, "Bow and jewelry" }, { 2, "Jewelry" }, { 3, "None" },
			{ 4, "Bow" }, { 5, "Crown and bow" }, { 6, "Crown" }, { 7, "Crown and jewelry" }
		};
		constexpr s_row rows[] = {
			{ "Upper", "top", custom, upper },
			{ "Skirt", "skirt", custom, skirt },
			{ "Underwear", "bottom", custom, underwear },
			{ "Sapphire top", "top", sapphire, sapphire_top },
			{ "Sapphire bottom", "bottom", sapphire, sapphire_bottom },
			{ "Arms & gloves", "arms", editable, arms },
			{ "Stockings", "stock", editable, stockings },
			{ "Shoes", "shoes", editable, on_off },
			{ "Accessories", "access", editable, accessories },
			{ "Ears", "$ears", 0, on_off }
		};

		using domains = std::map<std::string, std::set<uint32_t>, std::less<>>;

		// one variable can have several cycles, for example with and without the sash
		bool key_domains(const s_ini& ini, domains& keys) {
			for (const auto& section : ini.m_sections) {
				if (!lower_case(section.m_name).starts_with("key"))
					continue;
				const auto type = std::ranges::find(section.m_body, "type", &s_ini_item::m_key);
				if (type == section.m_body.end() || lower_case(type->m_value) != "cycle")
					continue;
				for (const auto& item : section.m_body) {
					const auto key = keys.find(item.m_key);
					if (key == keys.end())
						continue;
					std::string_view rest = item.m_value;
					for (;;) {
						const size_t comma = rest.find(',');
						const auto value = whole_number_in(rest.substr(0, comma));
						if (!value || *value > 11)
							return false;
						key->second.insert(*value);
						if (comma == rest.npos)
							break;
						rest.remove_prefix(comma + 1);
					}
				}
			}
			return true;
		}

		std::vector<std::string> names_of(const s_row& row) {
			if (!row.m_mask)
				return { row.m_field };
			std::vector<std::string> names;
			for (size_t i = 0; i < std::size(slots); ++i)
				if (row.m_mask & (1u << i))
					names.push_back("$w" + std::to_string(i + 1) + row.m_field);
			return names;
		}

		// the labels describe just this schema. a missing key or a different domain leaves ordinary toggle discovery in charge
		bool profile_keys(const s_ini& ini, const ini_variables& defaults, domains& keys) {
			domains expected{ { "$dayslot", { 1, 2, 3, 4 } }, { "$swimslot", { 5, 6 } }, { "$honorslot", { 7, 8, 9, 10, 11 } } };
			for (const auto& row : rows)
				for (const auto& name : names_of(row))
					for (const auto& option : row.m_options)
						expected[name].insert(option.m_value);
			for (const auto& [name, values] : expected) {
				const auto found = defaults.find(name);
				if (found == defaults.end() || std::ranges::find(values, found->second) == values.end())
					return false;
				keys.try_emplace(name);
			}
			return key_domains(ini, keys) && keys == expected;
		}

		void add_choices(const ini_variables& defaults, const domains& keys, std::vector<s_toggle>& toggles) {
			s_toggle outfits;
			outfits.m_shown.m_name = "Wardrobe";
			outfits.m_variables = { "$dayslot", "$swimslot", "$honorslot", "$seen", "$powerseen", "$swimming" };
			const double day = defaults.at("$dayslot"), swim = defaults.at("$swimslot"), honor = defaults.at("$honorslot");
			outfits.m_shown.m_default = static_cast<uint32_t>(day) - 1;
			for (size_t i = 0; i < 3; ++i) {
				for (const auto slot : keys.at(outfits.m_variables[i])) {
					if (slot > std::size(slots)) // the original uses the game transformation
						continue;
					outfits.m_shown.m_options.emplace_back(slots[slot - 1]);
					std::vector<double> values{ day, swim, honor, 1., i == 2 ? 1. : 0., i == 1 ? 1. : 0. };
					values[i] = slot;
					outfits.m_options.push_back(std::move(values));
				}
			}
			toggles.push_back(std::move(outfits));
			for (const auto& row : rows) {
				s_toggle toggle;
				toggle.m_variables = names_of(row);
				auto& shown = toggle.m_shown;
				shown.m_name = row.m_name;
				shown.m_parent_mask = row.m_mask;
				shown.m_parent_distance = row.m_mask ? static_cast<uint32_t>(toggles.size()) : 0;
				const auto& first = toggle.m_variables.front();
				const auto name = row.m_mask && shown.applies_to(toggles.front().m_shown.m_default) ? "$w" + std::to_string(static_cast<uint32_t>(day)) + row.m_field : first;
				for (const auto& option : row.m_options) {
					if (defaults.at(name) == option.m_value)
						shown.m_default = static_cast<uint32_t>(shown.m_options.size());
					shown.m_options.emplace_back(option.m_name);
					toggle.m_options.emplace_back(toggle.m_variables.size(), option.m_value);
				}
				toggles.push_back(std::move(toggle));
			}
		}

		using body = std::span<const s_ini_item>;

		// validate every branch, even those the default outfit never visits
		struct s_schema {
			const ini_variables& m_defaults;
			std::set<std::string> m_reads, m_writes;
			size_t m_steps = 0;

			bool expression(std::string_view text) {
				std::string error;
				if (++m_steps > 512 || text.size() > 512 || !evaluate(text, m_defaults, error))
					return false;
				for (const auto& name : variables_in(text))
					m_reads.insert(lower_case(name));
				return true;
			}

			bool accepts(body items) {
				static constexpr std::string_view outputs[] = {
					"$powered", "$custompower", "$context", "$slot", "$look", "$aurora", "$torso", "$top", "$bottom", "$stock", "$shoes",
					"$showupper", "$showskirt", "$showbottom", "$showlegs", "$showaccess", "$showarms", "$crown", "$bow", "$jewels", "$skipsash"
				};
				for (const auto& item : items) {
					if (item.m_branches.empty()) {
						if (std::ranges::find(outputs, item.m_key) == std::end(outputs) || !m_defaults.contains(item.m_key) || !expression(item.m_value))
							return false;
						m_writes.insert(item.m_key);
					}
					for (const auto& branch : item.m_branches)
						if ((branch.m_condition && !expression(*branch.m_condition)) || !accepts(branch.m_body))
							return false;
				}
				return true;
			}
		};

		bool resolve(body items, ini_variables& variables) {
			std::string error;
			for (const auto& item : items) {
				if (item.m_branches.empty()) {
					const auto value = evaluate(item.m_value, variables, error);
					if (!value || !std::isfinite(*value))
						return false;
					variables[item.m_key] = *value;
					continue;
				}
				for (const auto& branch : item.m_branches) {
					const auto holds = branch.m_condition ? evaluate(*branch.m_condition, variables, error) : std::optional(1.);
					if (!holds || !std::isfinite(*holds))
						return false;
					if (*holds != 0.) {
						if (!resolve(branch.m_body, variables))
							return false;
						break;
					}
				}
			}
			return true;
		}
	}

	std::optional<s_wardrobe> find_wardrobe(const s_ini& ini, const ini_variables& defaults, std::vector<s_toggle>& toggles) {
		const auto* const present = ini.find("present");
		domains keys;
		if (!present || !defaults.contains("$dayslot") || !profile_keys(ini, defaults, keys))
			return std::nullopt;

		std::optional<s_wardrobe> wardrobe;
		std::set<size_t> visited;
		for (const auto& item : present->m_body) {
			if (!is_own_list(ini, item))
				continue;
			const size_t index = ini.m_by_name.at(lower_case(item.m_value));
			if (!visited.insert(index).second)
				continue;
			const auto& list = ini.m_sections[index].m_body;
			// the clock and upgrades precede the reset; the guide follows the output variables
			const auto first = std::ranges::find(list, "$powered", &s_ini_item::m_key);
			if (first == list.end() || number_in(first->m_value) != 0.)
				continue;
			const auto end = std::find_if(first, list.end(), [](const auto& line) { return line.m_key == "$guidemode"; });
			s_schema schema{ defaults, {}, {} };
			if (wardrobe || !schema.accepts(body(first, end)))
				return std::nullopt;
			for (const auto& key : keys)
				if (key.first != "$ears" && !schema.m_reads.contains(key.first))
					return std::nullopt;
			for (const auto* name : { "$seen", "$powerseen", "$swimming" })
				if (!schema.m_reads.contains(name))
					return std::nullopt;
			for (const auto* name : { "$slot", "$look", "$context" })
				if (!schema.m_writes.contains(name))
					return std::nullopt;
			wardrobe = s_wardrobe{ index, static_cast<size_t>(first - list.begin()), static_cast<size_t>(end - first) };
		}
		if (wardrobe)
			add_choices(defaults, keys, toggles);
		return wardrobe;
	}

	bool apply_wardrobe(const s_ini& ini, const s_wardrobe& wardrobe, ini_variables& variables) {
		const body list = ini.m_sections[wardrobe.m_section].m_body;
		return resolve(list.subspan(wardrobe.m_first, wardrobe.m_count), variables);
	}
}
