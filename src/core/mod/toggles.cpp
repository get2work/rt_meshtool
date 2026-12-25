// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/mod/toggles.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <utility>

namespace rt_meshtool {
	static constexpr size_t most_options = 32, most_toggles = 64, most_ifs = 2000;
	static constexpr uint64_t most_effort = 50'000'000; // letters of conditions, only for the names of the options

	bool is_own_list(const s_ini& ini, const s_ini_item& item) {
		if (item.m_key != "run")
			return false;
		const auto name = lower_case(item.m_value);
		return name.starts_with("commandlist") && ini.find(name);
	}

	ini_variables default_variables(const s_ini& ini) {
		ini_variables variables;
		const auto* const constants = ini.find("constants");
		if (!constants)
			return variables;
		for (const auto& item : constants->m_body) {
			const size_t dollar = item.m_key.find('$');
			if (dollar == item.m_key.npos)
				continue;
			if (item.m_value.empty())
				variables[item.m_key.substr(dollar)] = 0.; // only declared
			else if (const auto value = number_in(item.m_value))
				variables[item.m_key.substr(dollar)] = *value;
		}
		return variables;
	}

	namespace {
		struct s_key_line {
			std::string m_variable;
			std::vector<double> m_values;
		};
		struct s_key {
			std::string m_name; // of the section, without "Key"
			bool m_cycles = false;
			std::vector<s_key_line> m_lines;
		};

		bool is_letter(char each) { return (each >= 'a' && each <= 'z') || (each >= 'A' && each <= 'Z'); }
		bool is_upper(char each) { return each >= 'A' && each <= 'Z'; }
		bool is_digit(char each) { return each >= '0' && each <= '9'; }

		// "skirtLong_2" to "Skirt long 2"
		std::string readable(std::string_view name) {
			constexpr size_t most = 40;
			std::string text;
			for (size_t i = 0; i < name.size() && text.size() < most; ++i) {
				char each = name[i];
				if (each == '_' || each == '.' || each == '-')
					each = ' ';
				const bool new_word = i && is_upper(each) && name[i - 1] >= 'a' && name[i - 1] <= 'z';
				if ((new_word || each == ' ') && (text.empty() || text.back() != ' '))
					text += ' ';
				if (each == ' ')
					continue;
				const bool alone = i + 1 >= name.size() || !(name[i + 1] >= 'a' && name[i + 1] <= 'z');
				text += new_word && !alone ? static_cast<char>(each + ('a' - 'A')) : each;
			}
			while (!text.empty() && (static_cast<uint8_t>(text.back()) >= 0x80) && text.size() >= most)
				text.pop_back(); // perhaps half of a letter
			text = trimmed(text);
			if (!text.empty() && text[0] >= 'a' && text[0] <= 'z')
				text[0] -= 'a' - 'A';
			return text;
		}

		// "2 - AetherNormalEye" to "Aether Normal Eye": the folder of a part of a merged mod
		std::string spaced(std::string_view name) {
			while (!name.empty() && (is_digit(name[0]) || name[0] == ' '))
				name.remove_prefix(1);
			if (name.starts_with('-') || name.starts_with('.') || name.starts_with('_'))
				name.remove_prefix(1);
			std::string text;
			for (size_t i = 0; i < name.size(); ++i) {
				const char each = name[i] == '_' ? ' ' : name[i];
				const bool new_word = i && is_upper(each) && (name[i - 1] >= 'a' && name[i - 1] <= 'z');
				if (new_word && !text.empty() && text.back() != ' ')
					text += ' ';
				if (each != ' ' || (!text.empty() && text.back() != ' '))
					text += each;
			}
			return std::string(trimmed(text));
		}

		// names that say nothing, also with a number behind them
		bool is_generic(std::string_view name) {
			static constexpr std::string_view words[] = { "", "swap", "swapvar", "swapkey", "key", "toggle", "togglevar", "var", "cycle", "switch", "option", "variant", "state", "mode", "part", "obj", "object" };
			auto lower = lower_case(name);
			std::erase_if(lower, [](char each) { return is_digit(each) || each == ' ' || each == '_' || each == '$'; });
			return std::ranges::find(words, std::string_view(lower)) != std::end(words);
		}

		class c_toggle_finder {
		public:
			c_toggle_finder(const s_ini& ini, const ini_variables& defaults, const std::function<bool(const std::string&)>& used) : m_ini(ini), m_defaults(defaults), m_used(used) {}

			std::vector<s_toggle> find() {
				for (const auto& section : m_ini.m_sections) {
					const auto name = lower_case(section.m_name);
					if (m_used(name))
						collect_conditions(section.m_body, 0);
					if (name != "constants" && !name.starts_with("key"))
						find_animated(section.m_body);
				}
				read_keys();

				std::map<std::string, size_t> keys_of;
				for (const auto& key : m_keys)
					for (const auto& line : key.m_lines)
						++keys_of[line.m_variable];

				std::vector<s_toggle> toggles;
				std::set<std::string> done;
				for (const auto& key : m_keys) {
					const bool together = key.m_cycles && key.m_lines.size() > 1 && std::ranges::all_of(key.m_lines, [&](const s_key_line& line) {
						return keys_of[line.m_variable] == 1 && line.m_values.size() == key.m_lines[0].m_values.size();
					});
					if (together) {
						add(toggles, key, key.m_lines);
						continue;
					}
					for (const auto& line : key.m_lines)
						if (done.insert(line.m_variable).second)
							add(toggles, key, { { line.m_variable, all_values(line.m_variable) } });
				}
				number_equal_names(toggles);
				return toggles;
			}

		private:
			void collect_conditions(const std::vector<s_ini_item>& body, int depth) {
				if (depth > 8)
					return;
				for (const auto& item : body) {
					if (!item.m_branches.empty() && m_ifs.size() < most_ifs)
						m_ifs.push_back(&item);
					for (const auto& branch : item.m_branches) {
						if (branch.m_condition)
							for (const auto& name : variables_in(*branch.m_condition))
								m_tested.insert(lower_case(name));
						collect_conditions(branch.m_body, depth);
					}
					if (is_own_list(m_ini, item) && m_lists.insert(lower_case(item.m_value)).second)
						collect_conditions(m_ini.find(lower_case(item.m_value))->m_body, depth + 1);
				}
			}

			// a variable that changes by itself, with the time or from its own value, is no choice
			void find_animated(const std::vector<s_ini_item>& body) {
				for (const auto& item : body) {
					for (const auto& branch : item.m_branches)
						find_animated(branch.m_body);
					std::string_view key = item.m_key;
					for (const std::string_view word : { "pre ", "post ", "local " })
						if (key.starts_with(word))
							key.remove_prefix(word.size());
					const auto value = lower_case(item.m_value);
					if (key.starts_with('$') && (value.find('$') != value.npos || value.find("time") != value.npos))
						m_animated.insert(std::string(trimmed(key)));
				}
			}

			void read_keys() {
				for (const auto& section : m_ini.m_sections) {
					if (!lower_case(section.m_name.substr(0, 3)).starts_with("key"))
						continue;
					s_key key;
					key.m_name = section.m_name.substr(3);
					for (const auto& item : section.m_body) {
						if (item.m_key == "type")
							key.m_cycles = lower_case(item.m_value) == "cycle";
						if (!m_tested.contains(item.m_key) || !m_defaults.contains(item.m_key) || m_animated.contains(item.m_key))
							continue;
						s_key_line line{ item.m_key, {} };
						for (std::string_view rest = item.m_value; !rest.empty() && line.m_values.size() < most_options;) {
							const size_t comma = (std::min)(rest.find(','), rest.size());
							if (const auto value = number_in(rest.substr(0, comma)))
								line.m_values.push_back(*value);
							rest.remove_prefix((std::min)(comma + 1, rest.size()));
						}
						if (!line.m_values.empty())
							key.m_lines.push_back(std::move(line));
					}
					if (!key.m_lines.empty())
						m_keys.push_back(std::move(key));
				}
			}

			std::vector<double> all_values(const std::string& variable) const {
				std::vector<double> values{ m_defaults.find(variable)->second };
				for (const auto& key : m_keys)
					for (const auto& line : key.m_lines)
						if (line.m_variable == variable)
							values.insert(values.end(), line.m_values.begin(), line.m_values.end());
				std::ranges::sort(values);
				values.erase(std::unique(values.begin(), values.end()), values.end());
				return values;
			}

			// what an author wrote above the first draw that a choice switches on
			std::string label_of(const std::vector<s_ini_item>& body) const {
				for (const auto& item : body) {
					if (!item.m_key.starts_with("drawindexed"))
						continue;
					std::string_view text = item.m_comment;
					if (const size_t open = text.rfind('('); open != text.npos && text.ends_with(')'))
						text = text.substr(0, open); // the number of vertices
					text = trimmed(text);
					while (text.starts_with('#') || text.starts_with('-'))
						text = trimmed(text.substr(1));
					const bool talks = text.size() <= 40 && text.find_first_of("=\\/$[") == text.npos && text.find(".txt") == text.npos && std::ranges::any_of(text, [](char each) { return is_letter(each) || static_cast<uint8_t>(each) >= 0x80; });
					return talks && !m_ini.find("textureoverride" + lower_case(text)) ? readable(text) : std::string();
				}
				return {};
			}

			struct s_effect {
				bool m_any = false;
				std::string m_label;
			};
			s_effect effect_of(const std::vector<std::string>& names, const std::vector<double>& values) const {
				auto variables = m_defaults;
				for (size_t i = 0; i < names.size(); ++i)
					variables[names[i]] = values[i];
				s_effect effect;
				for (const auto* const item : m_ifs) {
					if (m_effort > most_effort)
						break;
					bool asks = false;
					for (const auto& branch : item->m_branches) {
						m_effort += branch.m_condition ? branch.m_condition->size() + 32 : 32;
						if (branch.m_condition)
							for (const auto& name : variables_in(*branch.m_condition))
								asks |= std::ranges::find(names, lower_case(name)) != names.end();
						std::string error;
						const auto holds = branch.m_condition ? evaluate(*branch.m_condition, variables, error) : std::optional(1.);
						if (!holds || *holds == 0.)
							continue;
						if (asks && !branch.m_body.empty()) {
							effect.m_any = true;
							if (effect.m_label.empty())
								effect.m_label = label_of(branch.m_body);
						}
						break;
					}
				}
				return effect;
			}

			void add(std::vector<s_toggle>& toggles, const s_key& key, const std::vector<s_key_line>& lines) const {
				s_toggle toggle;
				std::vector<double> now;
				for (const auto& line : lines) {
					toggle.m_variables.push_back(line.m_variable);
					now.push_back(m_defaults.find(line.m_variable)->second);
				}
				for (size_t i = 0; i < lines[0].m_values.size(); ++i) {
					std::vector<double> option;
					for (const auto& line : lines)
						option.push_back(line.m_values[i]);
					if (std::ranges::find(toggle.m_options, option) == toggle.m_options.end())
						toggle.m_options.push_back(std::move(option));
				}
				if (std::ranges::find(toggle.m_options, now) == toggle.m_options.end())
					toggle.m_options.insert(toggle.m_options.begin(), now);
				if (toggle.m_options.size() < 2 || toggle.m_options.size() > most_options || toggles.size() == most_toggles)
					return;

				auto& shown = toggle.m_shown;
				shown.m_default = static_cast<uint32_t>(std::ranges::find(toggle.m_options, now) - toggle.m_options.begin());
				std::vector<s_effect> effects;
				for (const auto& option : toggle.m_options)
					effects.push_back(effect_of(toggle.m_variables, option));
				// two options of which only one draws a piece with a name: that piece is on or off
				const bool one_named = effects.size() == 2 && effects[0].m_label.empty() != effects[1].m_label.empty();
				if (one_named)
					for (auto& effect : effects)
						effect.m_any = !effect.m_label.empty();
				const bool on_and_off = effects.size() == 2 && effects[0].m_any != effects[1].m_any;
				std::set<std::string> taken;
				for (size_t i = 0; i < effects.size(); ++i) {
					auto name = on_and_off ? std::string(effects[i].m_any ? "On" : "Off") : effects[i].m_label;
					if (name.empty() || !taken.insert(name).second)
						name = "Option " + std::to_string(i + 1);
					shown.m_options.push_back(std::move(name));
				}

				const std::string_view variable = std::string_view(toggle.m_variables[0]).substr(1);
				if (lines.size() == 1 && !is_generic(variable))
					shown.m_name = readable(spelled(variable));
				else if (!is_generic(key.m_name))
					shown.m_name = readable(key.m_name);
				else if (on_and_off)
					shown.m_name = effects[effects[0].m_any ? 0 : 1].m_label;
				if (shown.m_name.empty())
					shown.m_name = "Variant";
				name_merged_parts(toggle);
				toggles.push_back(std::move(toggle));
			}

			// $swapvar of a merged mod picks one of its folders
			void name_merged_parts(s_toggle& toggle) const {
				const auto& folders = m_ini.m_merged;
				if (toggle.m_variables != std::vector<std::string>{ "$swapvar" } || folders.size() < 2)
					return;
				std::vector<std::string> names;
				for (const auto& option : toggle.m_options) {
					const double value = option[0];
					if (!(value >= 0. && value < static_cast<double>(folders.size())) || value != std::floor(value))
						return;
					names.push_back(spaced(folders[static_cast<size_t>(value)]));
					if (names.back().empty() || std::ranges::count(names, names.back()) > 1)
						return;
				}
				toggle.m_shown.m_options = std::move(names);
				toggle.m_shown.m_name = "Version";
			}

			// with the capital letters of the ini
			std::string spelled(std::string_view variable) const {
				for (const auto* const item : m_ifs)
					for (const auto& branch : item->m_branches)
						if (branch.m_condition)
							for (const auto& name : variables_in(*branch.m_condition))
								if (lower_case(name).substr(1) == variable)
									return name.substr(1);
				return std::string(variable);
			}

			static void number_equal_names(std::vector<s_toggle>& toggles) {
				std::map<std::string, int> count;
				for (auto& toggle : toggles)
					if (const int number = ++count[toggle.m_shown.m_name]; number > 1)
						toggle.m_shown.m_name += " " + std::to_string(number);
			}

			const s_ini& m_ini;
			const ini_variables& m_defaults;
			const std::function<bool(const std::string&)>& m_used;
			std::vector<const s_ini_item*> m_ifs;
			std::set<std::string, std::less<>> m_tested;
			std::set<std::string> m_lists;
			std::set<std::string, std::less<>> m_animated;
			std::vector<s_key> m_keys;
			mutable uint64_t m_effort = 0;
		};
	}

	std::vector<s_toggle> find_toggles(const s_ini& ini, const ini_variables& defaults, const std::function<bool(const std::string& lower_name)>& used) {
		return c_toggle_finder(ini, defaults, used).find();
	}
}
