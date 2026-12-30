// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/mod/ini.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <utility>

namespace rt_meshtool {
	static constexpr std::string_view blanks = " \t\v\f\r\n";
	static constexpr int deepest_if = 32, deepest_expression = 64;
	static constexpr size_t most_sections = 20'000, longest_expression = 4096;

	std::string lower_case(std::string_view text) {
		std::string result(text);
		for (char& each : result)
			if (each >= 'A' && each <= 'Z')
				each += 'a' - 'A';
		return result;
	}

	std::string_view trimmed(std::string_view text) {
		const size_t first = text.find_first_not_of(blanks);
		return first == text.npos ? std::string_view() : text.substr(first, text.find_last_not_of(blanks) - first + 1);
	}

	std::optional<double> number_in(std::string_view text) {
		text = trimmed(text);
		if (text.starts_with('+'))
			text.remove_prefix(1);
		double value = 0.;
		const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
		if (text.empty() || result.ec != std::errc{} || result.ptr != text.data() + text.size() || !std::isfinite(value))
			return std::nullopt;
		return value;
	}

	std::optional<uint32_t> whole_number_in(std::string_view text) {
		text = trimmed(text);
		uint32_t value = 0;
		const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
		if (text.empty() || result.ec != std::errc{} || result.ptr != text.data() + text.size())
			return std::nullopt;
		return value;
	}

	std::string shortened(std::string_view text, size_t most) {
		if (text.size() <= most)
			return std::string(text);
		size_t end = most;
		while (end && (static_cast<uint8_t>(text[end]) & 0xc0) == 0x80)
			--end;
		return std::string(text.substr(0, end)) + "...";
	}

	// how many bytes the letter at the start has. 0: that is no utf-8
	static size_t letter_size(std::string_view text) {
		const auto byte = [&](size_t i) { return i < text.size() ? static_cast<uint8_t>(text[i]) : uint8_t{ 0 }; };
		const uint8_t first = byte(0), second = byte(1);
		if (first < 0x80)
			return first >= 0x20 || first == '\t' || first == '\r' || first == '\n' ? 1 : 0;
		const size_t size = first >= 0xc2 && first < 0xe0 ? 2 : first >= 0xe0 && first < 0xf0 ? 3 : first >= 0xf0 && first < 0xf5 ? 4 : 0;
		if ((first == 0xe0 && second < 0xa0) || (first == 0xed && second >= 0xa0) || (first == 0xf0 && second < 0x90) || (first == 0xf4 && second >= 0x90))
			return 0;
		for (size_t i = 1; i < size; ++i)
			if ((byte(i) & 0xc0) != 0x80)
				return 0;
		return size;
	}

	static std::string clean_text(std::string_view text) {
		std::string result;
		result.reserve(text.size());
		while (!text.empty()) {
			const size_t size = letter_size(text);
			result += size ? text.substr(0, size) : std::string_view("\xef\xbf\xbd");
			text.remove_prefix((std::max)(size, size_t{ 1 }));
		}
		return result;
	}

	static bool is_name_letter(char letter) {
		return (letter >= 'a' && letter <= 'z') || (letter >= 'A' && letter <= 'Z') || (letter >= '0' && letter <= '9') || letter == '_' || static_cast<uint8_t>(letter) >= 0x80;
	}

	const s_ini_section* s_ini::find(std::string_view lower_name) const {
		const auto found = m_by_name.find(lower_name);
		return found == m_by_name.end() ? nullptr : &m_sections[found->second];
	}

	namespace {
		class c_ini_parser {
		public:
			c_ini_parser(std::string_view name, s_problem& problem) : m_name(name), m_problem(problem) {}

			// text has to stay until the end
			bool parse(std::string_view text) {
				while (!text.empty()) {
					const size_t end = (std::min)(text.find_first_of("\r\n"), text.size());
					++m_line;
					if (!read_line(trimmed(text.substr(0, end))))
						return false;
					text.remove_prefix(end);
					if (text.starts_with("\r\n"))
						text.remove_prefix(1);
					if (!text.empty())
						text.remove_prefix(1);
				}
				return m_open.empty() || refuse(m_open.back().m_line, "this if has no endif");
			}

			s_ini take() { return std::move(m_ini); }

		private:
			struct s_open_if {
				uint32_t m_line = 0;
				s_ini_item m_item; // moved to its place at the endif, until then nothing points into a growing list
				bool m_has_else = false;
			};

			bool refuse(uint32_t line, std::string detail) {
				m_problem = { problem_kind::not_supported, std::string(m_name), line, std::move(detail) };
				return false;
			}

			std::vector<s_ini_item>* body() {
				if (!m_open.empty())
					return &m_open.back().m_item.m_branches.back().m_body;
				return m_section < m_ini.m_sections.size() ? &m_ini.m_sections[m_section].m_body : nullptr;
			}

			bool start_section(std::string_view line) {
				if (!m_open.empty())
					return refuse(m_line, "a section starts inside of an if");
				const size_t end = line.find(']');
				if (end == line.npos)
					return refuse(m_line, "the name of this section has no ]");
				const auto name = line.substr(1, end - 1);
				const auto [place, is_new] = m_ini.m_by_name.try_emplace(lower_case(name), m_ini.m_sections.size());
				if (is_new && m_ini.m_sections.size() == most_sections)
					return refuse(m_line, "it has too many sections");
				if (is_new)
					m_ini.m_sections.push_back({ std::string(name), m_line, {} });
				else if (place->first.starts_with("textureoverride") || place->first.starts_with("resource") || place->first.starts_with("commandlist"))
					return refuse(m_line, "[" + shortened(name) + "] is there twice");
				m_section = place->second;
				return true;
			}

			// 1: an if, 2: an else if. rest: the condition
			static int if_kind(std::string_view line, std::string_view& rest) {
				const auto lower = lower_case(line.substr(0, 16));
				size_t at = 0;
				int kind = 1;
				if (lower.starts_with("elif")) {
					kind = 2;
					at = 4;
				} else {
					if (lower.starts_with("else")) {
						kind = 2;
						at = (std::min)(line.find_first_not_of(blanks, 4), line.size());
						if (lower_case(line.substr(at, 2)) != "if")
							return 0;
					} else if (!lower.starts_with("if")) {
						return 0;
					}
					at += 2;
				}
				if (at < line.size() && is_name_letter(line[at]))
					return 0;
				rest = trimmed(line.substr(at));
				return kind;
			}

			bool read_line(std::string_view line) {
				if (line.empty())
					return true;
				if (line[0] == ';' || line[0] == '#') {
					m_comment = trimmed(line.substr(1));
					return true;
				}
				const std::string comment(std::exchange(m_comment, {}));
				if (line[0] == '[')
					return start_section(line);

				std::string_view condition;
				if (const int kind = if_kind(line, condition)) {
					if (kind == 1) {
						if (!body())
							return refuse(m_line, "an if stands before the first section");
						if (m_open.size() >= deepest_if)
							return refuse(m_line, "too many ifs inside of each other");
						m_open.push_back({ m_line, {}, false });
						m_open.back().m_item.m_line = m_line;
					} else if (m_open.empty() || m_open.back().m_has_else) {
						return refuse(m_line, "this else has no if");
					}
					m_open.back().m_item.m_branches.push_back({ m_line, std::string(condition), {} });
					return true;
				}

				const auto lower = lower_case(line);
				if (lower == "else" || lower == "endif") {
					if (m_open.empty() || (lower == "else" && m_open.back().m_has_else))
						return refuse(m_line, "this " + lower + " has no if");
					if (lower == "else") {
						m_open.back().m_has_else = true;
						m_open.back().m_item.m_branches.push_back({ m_line, std::nullopt, {} });
						return true;
					}
					auto closed = std::move(m_open.back().m_item);
					m_open.pop_back();
					body()->push_back(std::move(closed));
					return true;
				}

				auto* const place = body();
				if (!place)
					return lower.starts_with("namespace") || refuse(m_line, "'" + shortened(line) + "' stands before the first section");
				const size_t equals = line.find('=');
				s_ini_item item{ m_line, {}, {}, comment, {} };
				if (equals == line.npos) {
					item.m_key = lower;
				} else {
					item.m_value = trimmed(line.substr(equals + 1));
					for (const char each : trimmed(std::string_view(lower).substr(0, equals))) {
						const bool blank = blanks.find(each) != blanks.npos;
						if (!blank || !item.m_key.ends_with(' '))
							item.m_key += blank ? ' ' : each;
					}
				}
				place->push_back(std::move(item));
				return true;
			}

			std::string_view m_name;
			s_problem& m_problem;
			s_ini m_ini;
			size_t m_section = ~size_t{};
			std::vector<s_open_if> m_open;
			std::string_view m_comment;
			uint32_t m_line = 0;
		};

		class c_expression {
		public:
			c_expression(std::string_view text, const ini_variables& variables, std::string& error) : m_text(text), m_variables(variables), m_error(error) {}

			std::optional<double> read_all() {
				double value = 0.;
				if (m_text.size() > longest_expression) {
					unreadable();
					return std::nullopt;
				}
				if (!read(value, 0, 0))
					return std::nullopt;
				skip_blanks();
				if (m_at != m_text.size()) {
					unreadable();
					return std::nullopt;
				}
				return value;
			}

		private:
			struct s_operator {
				std::string_view m_text;
				int m_rank;
			};
			// longer ones first
			static constexpr s_operator operators[] = {
				{ "&&", 2 }, { "||", 1 }, { "==", 3 }, { "!=", 3 }, { "<=", 4 }, { ">=", 4 }, { "<", 4 }, { ">", 4 }, { "+", 5 }, { "-", 5 }, { "*", 6 }, { "/", 6 }, { "%", 6 },
			};

			bool unreadable() {
				m_error = "cannot read the condition '" + shortened(m_text) + "'";
				return false;
			}

			void skip_blanks() {
				m_at = (std::min)(m_text.find_first_not_of(blanks, m_at), m_text.size());
			}

			bool read_value(double& value, int depth) {
				skip_blanks();
				if (depth > deepest_expression || m_at == m_text.size())
					return unreadable();
				const char letter = m_text[m_at];
				if (letter == '!' || letter == '-' || letter == '+') {
					++m_at;
					if (!read_value(value, depth + 1))
						return false;
					value = letter == '!' ? (value == 0. ? 1. : 0.) : letter == '-' ? -value : value;
					return true;
				}
				if (letter == '(') {
					++m_at;
					if (!read(value, 0, depth + 1))
						return false;
					skip_blanks();
					if (m_at == m_text.size() || m_text[m_at] != ')')
						return unreadable();
					++m_at;
					return true;
				}
				const bool filter = (letter == 'p' || letter == 'P') && lower_case(m_text.substr(m_at, 4)) == "ps-t";
				if (letter == '$' || filter) {
					const size_t start = m_at;
					const size_t prefix = filter ? 4 : 1;
					m_at += prefix;
					while (m_at < m_text.size() && is_name_letter(m_text[m_at]))
						++m_at;
					const auto name = lower_case(m_text.substr(start, m_at - start));
					if (name.size() == prefix)
						return unreadable();
					if (filter) {
						const auto digits = std::string_view(name).substr(prefix);
						const auto slot = whole_number_in(digits);
						if (!slot || *slot > 127 || (digits.size() > 1 && digits.front() == '0'))
							return unreadable();
					}
					const auto found = m_variables.find(name);
					if (found == m_variables.end()) {
						m_error = "the value of " + shortened(name) + " is not known here";
						return false;
					}
					value = found->second;
					return true;
				}
				if ((letter < '0' || letter > '9') && letter != '.')
					return unreadable();
				const auto result = std::from_chars(m_text.data() + m_at, m_text.data() + m_text.size(), value);
				m_at = static_cast<size_t>(result.ptr - m_text.data());
				return (result.ec == std::errc{} && (m_at == m_text.size() || !is_name_letter(m_text[m_at]))) || unreadable();
			}

			static double apply(std::string_view name, double a, double b) {
				if (name == "&&") return a != 0. && b != 0.;
				if (name == "||") return a != 0. || b != 0.;
				if (name == "==") return a == b;
				if (name == "!=") return a != b;
				if (name == "<=") return a <= b;
				if (name == ">=") return a >= b;
				if (name == "<") return a < b;
				if (name == ">") return a > b;
				if (name == "+") return a + b;
				if (name == "-") return a - b;
				if (name == "*") return a * b;
				if (name == "/") return b != 0. ? a / b : 0.;
				return b != 0. ? std::fmod(a, b) : 0.;
			}

			bool read(double& value, int rank, int depth) {
				if (!read_value(value, depth))
					return false;
				for (;;) {
					skip_blanks();
					const auto rest = m_text.substr(m_at);
					const auto* const found = std::ranges::find_if(operators, [&](const s_operator& each) { return rest.starts_with(each.m_text); });
					if (found == std::end(operators) || found->m_rank <= rank)
						return true;
					m_at += found->m_text.size();
					double right = 0.;
					if (!read(right, found->m_rank, depth + 1))
						return false;
					value = apply(found->m_text, value, right);
				}
			}

			std::string_view m_text;
			const ini_variables& m_variables;
			std::string& m_error;
			size_t m_at = 0;
		};
	}

	std::optional<s_ini> parse_ini(std::string_view text, std::string_view name, s_problem& problem) {
		if (text.starts_with("\xef\xbb\xbf"))
			text.remove_prefix(3);
		if (text.find('\0') != text.npos) {
			problem = { problem_kind::not_supported, std::string(name), 0, "it is not saved as UTF-8 text" };
			return std::nullopt;
		}
		const auto clean = clean_text(text);
		c_ini_parser parser(name, problem);
		if (!parser.parse(clean))
			return std::nullopt;
		return parser.take();
	}

	std::optional<double> evaluate(std::string_view expression, const ini_variables& variables, std::string& error) {
		return c_expression(expression, variables, error).read_all();
	}

	std::vector<std::string> variables_in(std::string_view expression) {
		std::vector<std::string> names;
		for (size_t at = expression.find('$'); at != expression.npos; at = expression.find('$', at)) {
			const size_t start = at++;
			while (at < expression.size() && is_name_letter(expression[at]))
				++at;
			if (at - start > 1)
				names.emplace_back(expression.substr(start, at - start));
		}
		return names;
	}
}
