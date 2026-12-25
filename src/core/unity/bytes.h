// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "core/convert.h"

// how the files of the game are read and written in memory. all numbers are little-endian
namespace rt_meshtool {
	static_assert(std::endian::native == std::endian::little);

	using byte_buffer = std::vector<uint8_t>;
	using byte_view = std::span<const uint8_t>;

	/*
	* @brief What everything in core/unity and core/game throws for data it does not accept. inspect and convert catch it.
	* what() is english, for s_problem::m_detail, and never holds a full path.
	*/
	class c_data_error : public std::runtime_error {
	public:
		c_data_error(problem_kind kind, const std::string& detail) : std::runtime_error(detail), m_kind(kind) {}
		problem_kind kind() const { return m_kind; }

	private:
		problem_kind m_kind;
	};

	[[noreturn]] void refuse_data(const char* detail, problem_kind kind = problem_kind::game_unreadable);

	inline void require_data(bool accepted, const char* detail) {
		if (!accepted)
			refuse_data(detail);
	}

	/*
	* @brief Reads on from a position. Every read is checked against the end and throws c_data_error.
	*/
	class c_reader {
	public:
		explicit c_reader(byte_view data, size_t position = 0);

		size_t position() const { return m_position; }
		size_t left() const { return m_data.size() - m_position; }

		byte_view view(size_t count) {
			require_data(count <= left(), "a file ends too early");
			m_position += count;
			return m_data.subspan(m_position - count, count);
		}
		void skip(size_t count) { view(count); }
		void align(size_t to); // counts from the start of the data. the skipped bytes have to be zero

		template <typename type> type read() {
			static_assert(std::is_trivially_copyable_v<type>);
			type value;
			std::memcpy(&value, view(sizeof(type)).data(), sizeof(type));
			return value;
		}

		// the count is checked against what is left before anything is allocated
		template <typename type> std::vector<type> list(size_t count) {
			static_assert(std::is_trivially_copyable_v<type>);
			require_data(count <= left() / sizeof(type), "a list is longer than its file");
			std::vector<type> values(count);
			if (count)
				std::memcpy(values.data(), view(count * sizeof(type)).data(), count * sizeof(type));
			return values;
		}
		template <typename type> std::vector<type> counted_list() { return list<type>(read<uint32_t>()); }

		std::string text_to_zero(); // the zero is read too, but not returned

	private:
		byte_view m_data;
		size_t m_position = 0;
	};

	class c_writer {
	public:
		size_t size() const { return m_data.size(); }
		void reserve(size_t count) { m_data.reserve(count); }

		void add(byte_view data) { m_data.insert(m_data.end(), data.begin(), data.end()); }
		void add(std::string_view text) { m_data.insert(m_data.end(), text.begin(), text.end()); }
		void align(size_t to) { m_data.resize((m_data.size() + to - 1) / to * to); }
		void zeros(size_t count) { m_data.resize(m_data.size() + count); }

		template <typename type> void write(const type& value) {
			static_assert(std::is_trivially_copyable_v<type>);
			const auto* first = reinterpret_cast<const uint8_t*>(&value);
			m_data.insert(m_data.end(), first, first + sizeof(type));
		}
		template <typename type> void list(std::span<const type> values) {
			static_assert(std::is_trivially_copyable_v<type>);
			add(byte_view(reinterpret_cast<const uint8_t*>(values.data()), values.size_bytes()));
		}

		byte_buffer take() { return std::move(m_data); }

	private:
		byte_buffer m_data;
	};
}
