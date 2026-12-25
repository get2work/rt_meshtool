// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/json.h"

#include <charconv>
#include <cmath>
#include <cstdio>

namespace rt_meshtool {
	static constexpr int deepest = 32;

	const s_json& s_json::operator[](std::string_view name) const {
		static const s_json nothing;
		for (const auto& [key, value] : m_members)
			if (key == name)
				return value;
		return nothing;
	}

	std::optional<uint64_t> s_json::whole() const {
		if (m_kind != kind::number || !(m_number >= 0. && m_number <= 0x1p53) || m_number != std::floor(m_number))
			return std::nullopt;
		return static_cast<uint64_t>(m_number);
	}

	namespace {
		class c_reader {
		public:
			explicit c_reader(std::string_view text) : m_text(text) {}

			bool read_all(s_json& value) {
				return read(value, 0) && (skip_blanks(), m_at == m_text.size());
			}

		private:
			void skip_blanks() {
				while (m_at < m_text.size() && std::string_view(" \t\r\n").find(m_text[m_at]) != std::string_view::npos)
					++m_at;
			}

			bool take(std::string_view expected) {
				if (!m_text.substr(m_at).starts_with(expected))
					return false;
				m_at += expected.size();
				return true;
			}

			bool read_hex(uint32_t& code) {
				const auto digits = m_text.substr(m_at, 4);
				const auto result = std::from_chars(digits.data(), digits.data() + digits.size(), code, 16);
				m_at += 4;
				return digits.size() == 4 && result.ec == std::errc{} && result.ptr == digits.data() + 4;
			}

			bool read_escape(std::string& text) {
				static constexpr std::string_view names = "\"\\/bfnrt", values = "\"\\/\b\f\n\r\t";
				const char name = m_at < m_text.size() ? m_text[m_at++] : '\0';
				if (const size_t i = names.find(name); name && i != names.npos) {
					text += values[i];
					return true;
				}
				uint32_t code = 0, second = 0;
				if (name != 'u' || !read_hex(code) || (code >= 0xdc00 && code < 0xe000))
					return false;
				if (code >= 0xd800 && code < 0xdc00) {
					if (!take("\\u") || !read_hex(second) || second < 0xdc00 || second >= 0xe000)
						return false;
					code = 0x10000 + ((code - 0xd800) << 10) + (second - 0xdc00);
				}
				if (code < 0x80) {
					text += static_cast<char>(code);
					return true;
				}
				const int more = code < 0x800 ? 1 : code < 0x10000 ? 2 : 3;
				text += static_cast<char>((0xff00 >> (more + 1) & 0xff) | code >> (6 * more));
				for (int i = more; i-- > 0;)
					text += static_cast<char>(0x80 | (code >> (6 * i) & 0x3f));
				return true;
			}

			bool read_text(std::string& text) {
				if (!take("\""))
					return false;
				while (m_at < m_text.size()) {
					const char c = m_text[m_at++];
					if (c == '"')
						return true;
					if (static_cast<unsigned char>(c) < 0x20 || (c == '\\' && !read_escape(text)))
						return false;
					if (c != '\\')
						text += c;
				}
				return false;
			}

			bool read_number(double& number) {
				const auto rest = m_text.substr(m_at);
				const size_t digit = rest.starts_with('-') ? 1 : 0;
				// from_chars would also take "inf"
				if (digit >= rest.size() || rest[digit] < '0' || rest[digit] > '9')
					return false;
				const auto result = std::from_chars(rest.data(), rest.data() + rest.size(), number);
				m_at += static_cast<size_t>(result.ptr - rest.data());
				return result.ec == std::errc{};
			}

			bool read(s_json& value, int depth) {
				skip_blanks();
				if (depth > deepest || m_at == m_text.size())
					return false;
				switch (m_text[m_at]) {
				case '{':
				case '[':
					return read_items(value, depth);
				case '"':
					value.m_kind = s_json::kind::text;
					return read_text(value.m_text);
				case 't':
				case 'f':
					value.m_kind = s_json::kind::boolean;
					value.m_boolean = m_text[m_at] == 't';
					return take(value.m_boolean ? "true" : "false");
				case 'n':
					return take("null");
				default:
					value.m_kind = s_json::kind::number;
					return read_number(value.m_number);
				}
			}

			bool read_items(s_json& value, int depth) {
				const bool object = m_text[m_at++] == '{';
				const std::string_view end = object ? "}" : "]";
				value.m_kind = object ? s_json::kind::object : s_json::kind::list;
				skip_blanks();
				if (take(end))
					return true;
				do {
					std::string key;
					skip_blanks();
					if (object && (!read_text(key) || (skip_blanks(), !take(":"))))
						return false;
					s_json item;
					if (!read(item, depth + 1))
						return false;
					if (object)
						value.m_members.emplace_back(std::move(key), std::move(item));
					else
						value.m_list.push_back(std::move(item));
					skip_blanks();
				} while (take(","));
				return take(end);
			}

			std::string_view m_text;
			size_t m_at = 0;
		};
	}

	std::optional<s_json> parse_json(std::string_view text) {
		s_json value;
		if (!c_reader(text).read_all(value))
			return std::nullopt;
		return value;
	}

	std::string json_text(std::string_view text) {
		std::string result = "\"";
		for (const char c : text) {
			if (c == '"' || c == '\\') {
				(result += '\\') += c;
			} else if (static_cast<unsigned char>(c) < 0x20) {
				char escape[8];
				std::snprintf(escape, sizeof(escape), "\\u%04x", c);
				result += escape;
			} else {
				result += c;
			}
		}
		return result += '"';
	}
}
