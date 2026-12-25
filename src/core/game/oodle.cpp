// SPDX-License-Identifier: GPL-3.0-or-later
/*
* Unpacks Kraken, Mermaid and Leviathan. After ooz, https://github.com/powzix/ooz, kraken.cpp:
*
* Copyright (C) 2016, Powzix
*
* This program is free software: you can redistribute it and/or modify it under the terms of the GNU General Public License
* as published by the Free Software Foundation, either version 3 of the License, or (at your option) any later version.
* This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty
* of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.
*
* Written anew for rt_meshtool in 2025 and 2026. Unlike ooz it checks everything it reads, so damaged data is refused.
*/
#include "core/game/oodle.h"

#include <algorithm>
#include <array>
#include <bit>
#include <emmintrin.h>
#include <limits>
#include <memory>

namespace rt_meshtool {
	namespace {
		constexpr size_t quantum_size = 0x40000; // each has a header
		constexpr size_t chunk_size = 0x20000;   // half a quantum. matches of all kinds reach back over the whole output
		constexpr size_t half_size = 0x10000;    // mermaid's far distances and commands come in two parts
		constexpr const char* damaged = "a packed block is damaged";

		void require_intact(bool intact) {
			require_data(intact, damaged);
		}

		uint64_t load_64(const uint8_t* from) {
			uint64_t value;
			std::memcpy(&value, from, sizeof(value));
			return value;
		}

		uint32_t read_little(byte_view data, size_t& position, size_t count) {
			require_intact(count <= data.size() - position);
			uint32_t value = 0;
			for (size_t i = 0; i < count; ++i)
				value |= uint32_t{ data[position + i] } << (8 * i);
			position += count;
			return value;
		}

		uint32_t read_big(byte_view data, size_t& position, size_t count) {
			require_intact(count <= data.size() - position);
			uint32_t value = 0;
			for (size_t i = 0; i < count; ++i)
				value = value << 8 | data[position + i];
			position += count;
			return value;
		}

		int32_t zigzag(uint32_t value) {
			return static_cast<int32_t>(value >> 1) ^ -static_cast<int32_t>(value & 1);
		}

		// room for what is unpacked before the matches are resolved. packed data cannot make it grow
		class c_scratch {
		public:
			void clear() { m_used = 0; }

			template <typename type> std::span<type> take(size_t count) {
				m_used = (m_used + 15) / 16 * 16;
				require_intact(count <= (size - m_used) / sizeof(type));
				type* const first = reinterpret_cast<type*>(m_memory.get() + m_used);
				m_used += count * sizeof(type);
				return { first, count };
			}

		private:
			// each list has at most a byte for each byte of a chunk, or four for the distances and lengths made of it
			static constexpr size_t size = 16 * chunk_size;
			std::unique_ptr<uint8_t[]> m_memory = std::make_unique_for_overwrite<uint8_t[]>(size + 16);
			size_t m_used = 0;
		};

		// reads bits from the start, or backwards from the end. behind the last byte there are zeros, the caller checks used()
		template <bool backward, bool high_first> class c_bits {
		public:
			explicit c_bits(byte_view data) : m_data(data) {}

			size_t used() const { return (m_position + 7) / 8; } // bytes
			void skip(size_t count) { m_position += count; }

			// at least 57 bits, the next one is the highest or the lowest
			uint64_t peek() const {
				const size_t at = m_position / 8;
				uint64_t value = 0;
				if (at + 8 <= m_data.size()) {
					value = load_64(m_data.data() + (backward ? m_data.size() - 8 - at : at));
					if constexpr (backward != high_first)
						value = _byteswap_uint64(value);
				} else {
					for (size_t i = 0; at + i < m_data.size(); ++i)
						value |= uint64_t{ m_data[backward ? m_data.size() - 1 - at - i : at + i] } << (high_first ? 56 - 8 * i : 8 * i);
				}
				return high_first ? value << (m_position % 8) : value >> (m_position % 8);
			}

			uint32_t read(size_t count) { // up to 32
				if (!count)
					return 0;
				const uint64_t next = peek();
				m_position += count;
				return static_cast<uint32_t>(high_first ? next >> (64 - count) : next & ((uint64_t{ 1 } << count) - 1));
			}

			size_t zeros() const { // in front of the next 1
				const auto next = static_cast<uint32_t>(peek() >> 32);
				require_intact(next != 0);
				return std::countl_zero(next);
			}

			uint8_t unary() {
				size_t count = 0;
				for (; peek() >> 32 == 0; count += 32) {
					require_intact(used() <= m_data.size());
					skip(32);
				}
				const size_t rest = zeros();
				skip(rest + 1);
				require_intact(count + rest <= 255);
				return static_cast<uint8_t>(count + rest);
			}

			uint32_t distance(uint8_t code) {
				if (code < 0xf0) {
					const size_t count = (code >> 4) + 4;
					return (((1u << count) | read(count)) << 4) + (code & 15) - 248;
				}
				const size_t count = code - 0xf0 + 4;
				const uint32_t high = 8322816 + (((1u << count) | read(count)) << 12);
				return high + read(12);
			}

			uint32_t length() {
				const size_t count = zeros();
				require_intact(count <= 12);
				skip(count);
				return read(count + 7) - 64;
			}

		private:
			byte_view m_data;
			size_t m_position = 0; // in bits
		};
		using forward_bits = c_bits<false, true>;
		using backward_bits = c_bits<true, true>;

		// two readers that take turns, one from each end of the same bytes
		struct s_two_ends {
			forward_bits m_front;
			backward_bits m_back;

			explicit s_two_ends(byte_view data) : m_front(data), m_back(data) {}

			template <typename function> auto turn(size_t index, const function& use) { return index & 1 ? use(m_back) : use(m_front); }
		};

		// symbols are described in runs with a gap before each: how many symbols a run has, and where it starts
		struct s_symbol_run {
			uint32_t m_first = 0;
			uint32_t m_count = 0;
		};
		struct s_symbol_runs {
			std::array<s_symbol_run, 129> m_runs;
			size_t m_count = 0;
		};

		uint32_t read_run_lengths(forward_bits& in, uint32_t symbols) { // how many numbers read_runs needs
			if (symbols == 256)
				return 0;
			const uint32_t range = (std::min)(257 - symbols, symbols) * 2;
			const int bits = std::bit_width(range - 1);
			const auto value = static_cast<uint32_t>(in.peek() >> (64 - bits));
			const uint32_t unused = (1u << bits) - range;
			if (value >> 1 >= unused) {
				in.skip(bits);
				return value - unused;
			}
			in.skip(bits - 1);
			return value >> 1;
		}

		s_symbol_runs read_runs(forward_bits& in, uint32_t symbols, std::span<const uint8_t> lengths) {
			s_symbol_runs runs;
			uint32_t symbol = 0;
			uint32_t used = 0;
			size_t at = 0;
			const auto read_gap = [&] {
				const uint8_t bits = lengths[at++];
				require_intact(bits < 8);
				return in.read(bits + 1) + (2u << bits) - 1;
			};
			if (lengths.size() & 1)
				symbol = read_gap();
			while (at < lengths.size()) {
				const uint8_t bits = lengths[at++];
				require_intact(bits < 9);
				const uint32_t count = in.read(bits) + (1u << bits);
				runs.m_runs[runs.m_count++] = { symbol, count };
				used += count;
				symbol += count + read_gap();
			}
			require_intact(symbol < 256 && used < symbols && symbol + symbols - used <= 256);
			runs.m_runs[runs.m_count++] = { symbol, symbols - used };
			return runs;
		}

		// ---- huffman ----

		constexpr uint32_t longest_code = 11;

		struct s_code {
			uint8_t m_symbol = 0;
			uint8_t m_length = 0; // in bits
		};
		struct s_codes {
			std::array<s_code, 256> m_codes;
			size_t m_count = 0;

			void add(uint32_t symbol, int32_t length) {
				require_intact(m_count < m_codes.size() && symbol < 256 && length >= 1 && length <= static_cast<int32_t>(longest_code));
				m_codes[m_count++] = { static_cast<uint8_t>(symbol), static_cast<uint8_t>(length) };
			}
		};

		uint32_t read_gamma(forward_bits& in) {
			const size_t zeros = in.zeros();
			require_intact(zeros < 8); // more would be over 256
			return in.read(2 * (zeros + 1)) - 1;
		}

		void read_codes_by_gamma(forward_bits& in, s_codes& codes) {
			const uint32_t extra = in.read(2);
			uint32_t symbol = 0;
			int32_t average = 32;
			for (bool gap = in.read(1) == 0;; gap = true) {
				if (gap)
					symbol += read_gamma(in);
				if (symbol >= 256)
					break;
				const uint32_t count = read_gamma(in);
				require_intact(symbol + count <= 256);
				for (uint32_t i = 0; i < count; ++i) {
					const auto zeros = static_cast<int32_t>(in.zeros());
					require_intact(zeros < 16);
					const int32_t value = static_cast<int32_t>(in.read(zeros + extra + 1)) + (zeros - 1) * (1 << extra);
					const int32_t length = zigzag(static_cast<uint32_t>(value)) + ((average + 2) >> 2);
					codes.add(symbol++, length);
					average = length + ((3 * average + 2) >> 2);
				}
				if (symbol == 256)
					break;
			}
			require_intact(symbol == 256);
		}

		void read_codes_one_by_one(forward_bits& in, s_codes& codes) {
			const uint32_t count = in.read(8);
			require_intact(count != 0);
			if (count == 1) {
				codes.add(in.read(8), 1);
				return;
			}
			const uint32_t bits = in.read(3);
			require_intact(bits <= 4);
			for (uint32_t i = 0; i < count; ++i) {
				const uint32_t symbol = in.read(8);
				codes.add(symbol, static_cast<int32_t>(in.read(bits)) + 1);
			}
		}

		void read_codes_in_runs(forward_bits& in, s_codes& codes) {
			const uint32_t extra = in.read(2);
			const uint32_t symbols = in.read(8) + 1;
			const uint32_t run_lengths = read_run_lengths(in, symbols);
			std::array<uint8_t, 512> counts;
			require_intact(symbols + run_lengths <= counts.size());
			for (uint32_t i = 0; i < symbols + run_lengths; ++i)
				counts[i] = in.unary();

			std::array<int32_t, 256> lengths;
			for (uint32_t i = 0; i < symbols; ++i)
				lengths[i] = counts[i] << extra | static_cast<int32_t>(in.read(extra));
			int32_t running = 30;
			for (uint32_t i = 0; i < symbols; ++i) {
				const int32_t change = zigzag(static_cast<uint32_t>(lengths[i]));
				lengths[i] = change + (running >> 2) + 1;
				running += change;
			}
			const auto runs = read_runs(in, symbols, std::span(counts).subspan(symbols, run_lengths));
			size_t at = 0;
			for (const auto& run : std::span(runs.m_runs).first(runs.m_count))
				for (uint32_t i = 0; i < run.m_count; ++i)
					codes.add(run.m_first + i, lengths[at++]);
		}

		// symbol << 8 | length, by the next eleven bits
		using huffman_table = std::array<uint16_t, 1 << longest_code>;

		huffman_table make_table(const s_codes& codes) {
			huffman_table table;
			uint32_t next = 0; // the code, filled up to eleven bits
			for (uint32_t length = 1; length <= longest_code; ++length)
				for (const auto& code : std::span(codes.m_codes).first(codes.m_count)) {
					if (code.m_length != length)
						continue;
					require_intact(next < table.size());
					uint32_t reversed = 0; // the stream has the first bit of a code lowest
					for (uint32_t bit = 0; bit < longest_code; ++bit)
						reversed |= (next >> bit & 1) << (longest_code - 1 - bit);
					for (uint32_t i = reversed; i < table.size(); i += 1u << length)
						table[i] = static_cast<uint16_t>(code.m_symbol << 8 | length);
					next += 1u << (longest_code - length);
				}
			require_intact(next == table.size());
			return table;
		}

		// every third symbol is in the same stream. the first ends at middle, the others begin at both ends of the rest
		void unpack_streams(byte_view packed, size_t middle, const huffman_table& table, std::span<uint8_t> raw) {
			require_intact(middle <= packed.size());
			const uint8_t* const data = packed.data();
			const size_t size = packed.size();
			std::array<size_t, 3> used{}; // bits
			size_t done = 0;

			const size_t rounds = 5; // 55 bits, what one load has for sure
			while (raw.size() - done >= 3 * rounds) {
				const size_t first = used[0] / 8, last = used[1] / 8 + 8, second = middle + used[2] / 8;
				if (first + 8 > size || last > size || second + 8 > size)
					break;
				uint64_t a = load_64(data + first) >> (used[0] % 8);
				uint64_t b = _byteswap_uint64(load_64(data + size - last)) >> (used[1] % 8);
				uint64_t c = load_64(data + second) >> (used[2] % 8);
				uint8_t* const to = raw.data() + done;
				size_t bits_a = 0, bits_b = 0, bits_c = 0;
				const auto round = [&](size_t i) {
					const uint32_t entry_a = table[a % table.size()], entry_b = table[b % table.size()], entry_c = table[c % table.size()];
					to[i] = static_cast<uint8_t>(entry_a >> 8);
					to[i + 1] = static_cast<uint8_t>(entry_b >> 8);
					to[i + 2] = static_cast<uint8_t>(entry_c >> 8);
					a >>= entry_a & 255;
					b >>= entry_b & 255;
					c >>= entry_c & 255;
					bits_a += entry_a & 255;
					bits_b += entry_b & 255;
					bits_c += entry_c & 255;
				};
				round(0);
				round(3);
				round(6);
				round(9);
				round(12);
				used[0] += bits_a;
				used[1] += bits_b;
				used[2] += bits_c;
				done += 3 * rounds;
			}

			c_bits<false, false> first(packed.first(middle)), second(packed.subspan(middle));
			c_bits<true, false> last(packed.subspan(middle));
			first.skip(used[0]);
			last.skip(used[1]);
			second.skip(used[2]);
			const auto next = [&](auto& stream) {
				const uint16_t entry = table[stream.peek() % table.size()];
				stream.skip(entry & 255);
				return static_cast<uint8_t>(entry >> 8);
			};
			for (size_t turn = 0; done < raw.size(); ++done, ++turn)
				raw[done] = turn % 3 == 0 ? next(first) : turn % 3 == 1 ? next(last) : next(second);
			require_intact(first.used() == middle && last.used() + second.used() == size - middle);
		}

		void unpack_huffman(byte_view packed, bool in_halves, std::span<uint8_t> raw) {
			forward_bits in(packed);
			s_codes codes;
			if (in.read(1)) {
				require_intact(in.read(1) == 0);
				read_codes_in_runs(in, codes);
			} else if (in.read(1)) {
				read_codes_by_gamma(in, codes);
			} else {
				read_codes_one_by_one(in, codes);
			}
			if (codes.m_count == 1) {
				std::fill(raw.begin(), raw.end(), codes.m_codes[0].m_symbol);
				return;
			}
			const auto table = make_table(codes);

			size_t at = in.used();
			require_intact(at <= packed.size());
			if (!in_halves) {
				const size_t middle = read_little(packed, at, 2);
				unpack_streams(packed.subspan(at), middle, table, raw);
				return;
			}
			const size_t half = (raw.size() + 1) / 2;
			const size_t first_size = read_little(packed, at, 3);
			require_intact(first_size <= packed.size() - at);
			for (const auto& [part, part_raw] : { std::pair(packed.subspan(at, first_size), raw.first(half)), std::pair(packed.subspan(at + first_size), raw.subspan(half)) }) {
				size_t start = 0;
				const size_t middle = read_little(part, start, 2);
				unpack_streams(part.subspan(start), middle, table, part_raw);
			}
		}

		// ---- tans ----

		struct s_weight {
			uint8_t m_symbol = 0;
			uint32_t m_weight = 0; // how many states it has
		};
		struct s_weights {
			std::array<s_weight, 256> m_weights;
			size_t m_count = 0;
		};

		s_weights read_weights_in_runs(forward_bits& in, uint32_t states) {
			const uint32_t least = in.read(3);
			const uint32_t symbols = in.read(8) + 1;
			require_intact(symbols >= 2);
			const uint32_t run_lengths = read_run_lengths(in, symbols);
			std::array<uint8_t, 512> counts;
			require_intact(symbols + run_lengths <= counts.size());
			for (uint32_t i = 0; i < symbols + run_lengths; ++i)
				counts[i] = in.unary();
			const auto runs = read_runs(in, symbols, std::span(counts).subspan(symbols, run_lengths));

			s_weights weights;
			int32_t average = 6;
			uint32_t total = 0;
			for (const auto& run : std::span(runs.m_runs).first(runs.m_count))
				for (uint32_t i = 0; i < run.m_count; ++i) {
					const uint32_t bits = least + counts[weights.m_count];
					require_intact(bits <= 15);
					int32_t value = static_cast<int32_t>(in.read(bits) + (1u << bits) - (1u << least));
					const int32_t quarter = average >> 2;
					if (value <= 2 * quarter)
						value = quarter + zigzag(static_cast<uint32_t>(value));
					average += (std::min)(2 * quarter, value) - quarter;
					require_intact(value >= 0);
					total += value + 1;
					weights.m_weights[weights.m_count++] = { static_cast<uint8_t>(run.m_first + i), static_cast<uint32_t>(value + 1) };
				}
			require_intact(total == states);
			return weights;
		}

		s_weights read_few_weights(forward_bits& in, uint32_t states) {
			const uint32_t count = in.read(3) + 1;
			const auto state_bits = static_cast<uint32_t>(std::bit_width(states - 1));
			const uint32_t change_bits = in.read(std::bit_width(state_bits));
			require_intact(change_bits && change_bits <= state_bits);

			s_weights weights;
			uint32_t weight = 0;
			uint32_t total = 0;
			for (uint32_t i = 0; i < count; ++i) {
				const uint32_t symbol = in.read(8);
				weight += in.read(change_bits);
				require_intact(weight != 0);
				total += weight;
				weights.m_weights[weights.m_count++] = { static_cast<uint8_t>(symbol), weight };
			}
			require_intact(total < states && states - total >= weight && states - total > 1);
			weights.m_weights[weights.m_count++] = { static_cast<uint8_t>(in.read(8)), states - total };
			const std::span used(weights.m_weights.data(), weights.m_count);
			std::sort(used.begin(), used.end(), [](const s_weight& a, const s_weight& b) { return a.m_symbol < b.m_symbol; });
			require_intact(std::adjacent_find(used.begin(), used.end(), [](const s_weight& a, const s_weight& b) { return a.m_symbol == b.m_symbol; }) == used.end());
			return weights;
		}

		struct s_state {
			uint16_t m_next = 0; // and the bits read are added
			uint8_t m_bits = 0;
			uint8_t m_symbol = 0;
		};

		void make_states(const s_weights& weights, std::span<s_state> states) {
			const auto count = static_cast<uint32_t>(states.size());
			const auto state_bits = static_cast<uint32_t>(std::bit_width(count - 1));
			const std::span used(weights.m_weights.data(), weights.m_count);

			// a symbol with one state gets it at the end, the states of the others are dealt out to four rows
			uint32_t singles = 0;
			for (const auto& each : used)
				singles += each.m_weight == 1;
			const uint32_t rest = count - singles;
			std::array<uint32_t, 4> rows{};
			for (uint32_t i = 1; i < 4; ++i)
				rows[i] = rows[i - 1] + rest / 4 + (rest % 4 >= i);
			const auto place = [&](uint32_t row, uint8_t symbol, uint32_t bits, uint32_t next) {
				require_intact(rows[row] < rest);
				states[rows[row]++] = { static_cast<uint16_t>(next & (count - 1)), static_cast<uint8_t>(bits), symbol };
			};

			uint32_t single = rest;
			uint32_t before = 0; // weights of the symbols so far
			for (const auto& [symbol, weight] : used) {
				if (weight == 1) {
					states[single++] = { 0, static_cast<uint8_t>(state_bits), symbol };
					continue;
				}
				// the first states read one bit more than the others
				uint32_t row = before % 4;
				if (weight <= 4) {
					// in the order of the rows, not of the turns
					std::array<bool, 4> in_row{};
					for (uint32_t i = 0; i < weight; ++i)
						in_row[(row + i) % 4] = true;
					uint32_t number = weight;
					for (uint32_t i = 0; i < 4; ++i)
						if (in_row[i]) {
							const uint32_t bits = state_bits - (std::bit_width(number) - 1);
							place(i, symbol, bits, number << bits);
							++number;
						}
				} else {
					uint32_t number = weight;
					for (uint32_t i = 0; i < 4; ++i) {
						const uint32_t in_this_row = (weight + ((before - i - 1) & 3)) >> 2;
						for (uint32_t j = 0; j < in_this_row; ++j, ++number) {
							const uint32_t bits = state_bits - (std::bit_width(number) - 1);
							place(i, symbol, bits, number << bits);
						}
					}
				}
				before += weight;
			}
		}

		void unpack_tans(byte_view packed, std::span<uint8_t> raw) {
			require_intact(packed.size() >= 8 && raw.size() >= 5);
			forward_bits in(packed);
			require_intact(in.read(1) == 0);
			const uint32_t state_bits = in.read(2) + 8;
			std::array<s_state, 1 << 11> memory;
			const std::span states(memory.data(), size_t{ 1 } << state_bits);
			make_states(in.read(1) ? read_weights_in_runs(in, 1u << state_bits) : read_few_weights(in, 1u << state_bits), states);

			require_intact(in.used() <= packed.size());
			packed = packed.subspan(in.used());
			c_bits<false, false> front(packed);
			c_bits<true, false> back(packed);
			std::array<uint32_t, 5> state;
			state[0] = front.read(state_bits);
			state[1] = back.read(state_bits);
			state[2] = front.read(state_bits);
			state[3] = back.read(state_bits);
			state[4] = front.read(state_bits);

			const size_t mask = states.size() - 1;
			uint8_t* to = raw.data();
			uint8_t* const end = to + raw.size() - 5; // the last five are the states that are left
			const auto five = [&](auto& stream) { // 55 bits at most
				uint64_t bits = stream.peek();
				size_t used = 0;
				const auto one = [&](uint32_t& each) {
					const s_state now = states[each & mask];
					*to++ = now.m_symbol;
					each = now.m_next + static_cast<uint32_t>(bits & ((uint64_t{ 1 } << now.m_bits) - 1));
					bits >>= now.m_bits;
					used += now.m_bits;
				};
				if (end - to >= 5) {
					one(state[0]);
					one(state[1]);
					one(state[2]);
					one(state[3]);
					one(state[4]);
				} else {
					for (size_t i = 0; to < end; ++i)
						one(state[i]);
				}
				stream.skip(used);
			};
			while (to < end) {
				five(front);
				five(back);
			}
			require_intact(front.used() + back.used() == packed.size());
			for (const uint32_t each : state) {
				require_intact(each < 256);
				*to++ = static_cast<uint8_t>(each);
			}
		}

		// ---- lists of bytes ----

		// the lists that literals, commands, distances and lengths are packed in
		class c_lists {
		public:
			explicit c_lists(c_scratch& scratch) : m_scratch(scratch) {}

			/*
			* @param most - a list that is longer is refused.
			* @return The list, in the packed bytes or in the scratch. Position is behind it.
			*/
			byte_view read(byte_view packed, size_t& position, size_t most, uint32_t depth = 0) {
				require_intact(position < packed.size() && depth < deepest);
				const uint8_t start = packed[position];
				const uint32_t kind = start >> 4 & 7;
				if (kind == 0) {
					const size_t count = start & 0x80 ? read_big(packed, position, 2) & 0xfff : read_big(packed, position, 3);
					require_intact(count <= most && count <= packed.size() - position);
					position += count;
					return packed.subspan(position - count, count);
				}

				size_t count = 0;
				size_t raw_count = 0;
				if (start & 0x80) {
					const uint32_t bits = read_big(packed, position, 3);
					count = bits & 0x3ff;
					raw_count = count + (bits >> 10 & 0x3ff) + 1;
				} else {
					++position;
					const uint32_t bits = read_big(packed, position, 4);
					count = bits & 0x3ffff;
					raw_count = ((bits >> 18 | uint32_t{ start } << 14) & 0x3ffff) + 1;
				}
				require_intact(count && count < raw_count && raw_count <= most && count <= packed.size() - position);
				const auto content = packed.subspan(position, count);
				position += count;

				switch (kind) {
				case 1: {
					const auto raw = m_scratch.take<uint8_t>(raw_count);
					unpack_tans(content, raw);
					return raw;
				}
				case 2:
				case 4: {
					const auto raw = m_scratch.take<uint8_t>(raw_count);
					unpack_huffman(content, kind == 4, raw);
					return raw;
				}
				case 3: return read_runs_of_bytes(content, raw_count, depth);
				case 5: return read_joined(content, raw_count, depth);
				default: refuse_data(damaged);
				}
			}

			/*
			* @param lists - filled in. All of them together have most bytes at most.
			* @brief Several lists that are made of pieces of other lists.
			*/
			void read_several(byte_view packed, size_t& position, std::span<byte_view> lists, size_t most, uint32_t depth = 0) {
				const uint32_t flags = read_big(packed, position, 1);
				require_intact((flags & 0x80) != 0);
				const std::span sources(m_sources.at(depth).data(), flags & 0x3f);
				if (sources.empty()) {
					for (auto& each : lists) {
						each = read(packed, position, most, depth + 1);
						most -= each.size();
					}
					return;
				}
				size_t total = 0;
				for (auto& each : sources) {
					each = read(packed, position, most - total, depth + 1);
					total += each.size();
				}

				// each list is a row of pieces that ends with source 0
				const uint32_t info = read_little(packed, position, 2);
				const bool joined = info & 0x8000; // the bits of the length stand beside the source
				const auto pieces = read(packed, position, total + lists.size(), depth + 1);
				const auto length_bits = joined ? byte_view() : read(packed, position, pieces.size(), depth + 1);
				require_intact(joined || length_bits.size() + lists.size() == pieces.size());
				require_intact((info & 0x3fff) <= packed.size() - position);
				s_two_ends in(packed.subspan(position, info & 0x3fff));
				position += info & 0x3fff;

				const auto raw = m_scratch.take<uint8_t>(total);
				size_t done = 0;
				size_t piece = 0;
				size_t length_index = 0;
				const auto next_length = [&]() -> size_t {
					const size_t bits = joined ? pieces[length_index] >> 4 : length_index < length_bits.size() ? length_bits[length_index] : 255;
					require_intact(bits <= 16);
					return in.turn(length_index++, [bits](auto& each) { return each.read(bits); }) | size_t{ 1 } << bits;
				};
				for (auto& each : lists) {
					const size_t start = done;
					while (true) {
						require_intact(piece < pieces.size());
						const size_t source = joined ? pieces[piece++] & 15 : pieces[piece++];
						if (source == 0)
							break;
						const size_t length = next_length();
						require_intact(source <= sources.size() && length <= sources[source - 1].size());
						const auto from = sources[source - 1].first(length);
						std::copy(from.begin(), from.end(), raw.begin() + done);
						sources[source - 1] = sources[source - 1].subspan(length);
						done += length;
					}
					if (joined)
						next_length();
					each = raw.subspan(start, done - start);
				}
				require_intact(piece == pieces.size() && done == total);
				require_intact(joined || length_index == length_bits.size());
			}

		private:
			static constexpr uint32_t deepest = 16; // lists of lists. real data has two or three

			byte_view read_joined(byte_view packed, size_t raw_count, uint32_t depth) {
				size_t position = 0;
				if (packed[0] & 0x80) {
					byte_view list;
					read_several(packed, position, { &list, 1 }, raw_count, depth + 1);
					require_intact(position == packed.size() && list.size() == raw_count);
					return list;
				}
				const auto raw = m_scratch.take<uint8_t>(raw_count);
				size_t done = 0;
				for (uint32_t left = read_big(packed, position, 1); left; --left) {
					const auto part = read(packed, position, raw_count - done, depth + 1);
					std::copy(part.begin(), part.end(), raw.begin() + done);
					done += part.size();
				}
				require_intact(position == packed.size() && done == raw_count);
				return raw;
			}

			// commands are read from the end, the bytes they copy from the start
			byte_view read_runs_of_bytes(byte_view packed, size_t raw_count, uint32_t depth) {
				const auto raw = m_scratch.take<uint8_t>(raw_count);
				if (packed.size() == 1) {
					std::fill(raw.begin(), raw.end(), packed[0]);
					return raw;
				}
				byte_view left = packed.subspan(1);
				if (packed[0]) { // the front is packed once more
					size_t position = 0;
					const auto front = read(packed, position, (std::min)(4 * raw_count + 64, quantum_size), depth + 1);
					const auto rest = packed.subspan(position);
					const auto joined = m_scratch.take<uint8_t>(front.size() + rest.size());
					std::copy(rest.begin(), rest.end(), std::copy(front.begin(), front.end(), joined.begin()));
					left = joined;
				}

				size_t done = 0;
				uint8_t repeated = 0;
				while (!left.empty()) {
					const uint32_t command = left.back();
					size_t copied = 0;
					size_t filled = 0;
					if (command >= 0x30 || command == 0) {
						left = left.first(left.size() - 1);
						copied = ~command & 15;
						filled = command >> 4;
					} else if (command == 1) {
						require_intact(left.size() >= 2);
						repeated = left[0];
						left = left.subspan(1, left.size() - 2);
						continue;
					} else {
						require_intact(left.size() >= 2);
						const uint32_t wide = command << 8 | left[left.size() - 2];
						left = left.first(left.size() - 2);
						if (command >= 0x10) {
							copied = (wide - 0x1000) & 63;
							filled = (wide - 0x1000) >> 6;
						} else if (command >= 9) {
							filled = size_t{ wide - 0x8ff } * 128;
						} else {
							copied = size_t{ wide - 511 } * 64;
						}
					}
					require_intact(copied <= left.size() && copied + filled <= raw.size() - done);
					std::copy_n(left.begin(), copied, raw.begin() + done);
					left = left.subspan(copied);
					done += copied;
					std::fill_n(raw.begin() + done, filled, repeated);
					done += filled;
				}
				require_intact(done == raw.size());
				return raw;
			}

			c_scratch& m_scratch;
			std::array<std::array<byte_view, 63>, deepest + 1> m_sources;
		};

		// ---- matches ----

		// where a chunk is written to. everything before cursor is done
		struct s_window {
			uint8_t* m_start = nullptr; // of all output
			uint8_t* m_cursor = nullptr;
			uint8_t* m_end = nullptr;   // of the chunk
			uint8_t* m_limit = nullptr; // of all output: up to here copies may write too much, it is overwritten later

			size_t left() const { return m_end - m_cursor; }
			bool reaches(size_t distance) const { return distance - 1 < static_cast<size_t>(m_cursor - m_start); } // not for 0

			void copy(byte_view& from, size_t count) {
				require_intact(count <= from.size() && count <= left());
				uint8_t* to = m_cursor;
				const uint8_t* source = from.data();
				m_cursor += count;
				if (from.size() - count >= 16 && m_limit - m_cursor >= 16) {
					do {
						_mm_storeu_si128(reinterpret_cast<__m128i*>(to), _mm_loadu_si128(reinterpret_cast<const __m128i*>(source)));
						to += 16;
						source += 16;
					} while (to < m_cursor);
				} else if (count) {
					std::memcpy(to, source, count);
				}
				from = from.subspan(count);
			}

			// the bytes are differences to those one distance before
			void add(byte_view& from, size_t count, size_t distance) {
				require_intact(count <= from.size() && count <= left() && reaches(distance));
				uint8_t* to = m_cursor;
				const uint8_t* source = from.data();
				m_cursor += count;
				if (distance >= 8 && from.size() - count >= 8 && m_limit - m_cursor >= 8) {
					do {
						const __m128i before = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(to - distance));
						_mm_storel_epi64(reinterpret_cast<__m128i*>(to), _mm_add_epi8(before, _mm_loadl_epi64(reinterpret_cast<const __m128i*>(source))));
						to += 8;
						source += 8;
					} while (to < m_cursor);
				} else {
					for (; to < m_cursor; ++to, ++source)
						*to = static_cast<uint8_t>(*source + *(to - distance));
				}
				from = from.subspan(count);
			}

			void match(size_t distance, size_t count) {
				require_intact(count <= left() && reaches(distance));
				uint8_t* to = m_cursor;
				const uint8_t* source = to - distance;
				m_cursor += count;
				if (distance >= 16 && m_limit - m_cursor >= 16) {
					do {
						_mm_storeu_si128(reinterpret_cast<__m128i*>(to), _mm_loadu_si128(reinterpret_cast<const __m128i*>(source)));
						to += 16;
						source += 16;
					} while (to < m_cursor);
				} else if (distance >= 8 && m_limit - m_cursor >= 8) {
					do {
						const uint64_t value = load_64(source);
						std::memcpy(to, &value, sizeof(value));
						to += 8;
						source += 8;
					} while (to < m_cursor);
				} else {
					while (to < m_cursor) // the match can reach into itself
						*to++ = *source++;
				}
			}
		};

		// the distances used last, the newest first
		template <size_t count> class c_recent {
		public:
			c_recent() { m_distances.fill(8); }

			uint32_t use(size_t index) { // moves it to the front
				const uint32_t distance = m_distances[index];
				return push(distance, index);
			}
			uint32_t push(uint32_t distance, size_t from = count - 1) {
				for (; from; --from)
					m_distances[from] = m_distances[from - 1];
				return m_distances[0] = distance;
			}

		private:
			std::array<uint32_t, count> m_distances;
		};

		struct s_matches {
			std::span<uint32_t> m_distances;
			std::span<uint32_t> m_lengths;
		};

		struct s_packed_distances {
			byte_view m_codes;
			byte_view m_low; // only for a scale above 1
			uint32_t m_scale = 0;
		};

		class c_unpacker {
		public:
			c_unpacker(byte_view packed, std::span<uint8_t> raw) : m_packed(packed), m_raw(raw), m_lists(m_scratch) {}

			void run() {
				size_t position = 0;
				for (size_t done = 0; done < m_raw.size(); done += quantum_size) {
					const uint32_t flags = read_big(m_packed, position, 1);
					require_intact((flags & 0x3f) == 12);
					const uint32_t codec = read_big(m_packed, position, 1);
					const size_t size = (std::min)(quantum_size, m_raw.size() - done);
					if (flags & 0x40) {
						std::copy_n(take(position, size).begin(), size, m_raw.begin() + done);
						continue;
					}
					const uint32_t header = read_big(m_packed, position, 3);
					if ((header & 0x3ffff) == 0x3ffff) {
						require_intact(header >> 18 == 1);
						std::fill_n(m_raw.begin() + done, size, static_cast<uint8_t>(read_big(m_packed, position, 1)));
						continue;
					}
					if (codec & 0x80)
						position += 3; // a checksum, nobody knows of what. take() checks the position
					const size_t packed_size = (header & 0x3ffff) + 1;
					const auto quantum = take(position, packed_size);
					if (packed_size == size)
						std::copy(quantum.begin(), quantum.end(), m_raw.begin() + done);
					else
						unpack_quantum(quantum, codec & 0x7f, done, size);
				}
				require_intact(position == m_packed.size());
			}

		private:
			byte_view take(size_t& position, size_t count) const {
				require_intact(position <= m_packed.size() && count <= m_packed.size() - position);
				position += count;
				return m_packed.subspan(position - count, count);
			}

			void unpack_quantum(byte_view packed, uint32_t codec, size_t done, size_t size) {
				require_intact(packed.size() < size);
				size_t position = 0;
				for (const size_t end = done + size; done < end;) {
					const size_t count = (std::min)(chunk_size, end - done);
					m_scratch.clear();
					size_t behind_header = position;
					const uint32_t header = read_big(packed, behind_header, 3);
					if (!(header & 0x800000)) { // no matches, only a list
						const auto list = m_lists.read(packed, position, count);
						require_intact(list.size() == count);
						std::copy(list.begin(), list.end(), m_raw.begin() + done);
						done += count;
						continue;
					}
					const size_t chunk = header & 0x7ffff;
					const uint32_t mode = header >> 19 & 15;
					require_intact(chunk <= packed.size() - behind_header && chunk <= count);
					const auto content = packed.subspan(behind_header, chunk);
					position = behind_header + chunk;
					if (chunk == count) {
						require_intact(mode == 0);
						std::copy(content.begin(), content.end(), m_raw.begin() + done);
					} else {
						s_window window{ m_raw.data(), m_raw.data() + done, m_raw.data() + done + count, m_raw.data() + m_raw.size() };
						switch (codec) {
						case 6: kraken(content, mode, window); break;
						case 10: mermaid(content, mode, window); break;
						case 12: leviathan(content, mode, window); break;
						default: refuse_data("a block is packed in an unknown way");
						}
					}
					done += count;
				}
				require_intact(position == packed.size());
			}

			// the first eight bytes of all output are not packed, matches have something to refer to then
			static size_t copy_start(byte_view packed, s_window& window) {
				if (window.m_cursor != window.m_start)
					return 0;
				require_intact(packed.size() >= 8 && window.left() >= 8);
				std::memcpy(window.m_cursor, packed.data(), 8);
				window.m_cursor += 8;
				return 8;
			}

			s_packed_distances read_distances(byte_view packed, size_t& position) {
				s_packed_distances distances;
				require_intact(position < packed.size());
				if (packed[position] & 0x80)
					distances.m_scale = packed[position++] - 127;
				distances.m_codes = m_lists.read(packed, position, chunk_size);
				if (distances.m_scale > 1) {
					distances.m_low = m_lists.read(packed, position, chunk_size);
					require_intact(distances.m_low.size() == distances.m_codes.size());
				}
				return distances;
			}

			// all of packed holds the bits that did not fit into the codes
			s_matches unpack_matches(byte_view packed, const s_packed_distances& distances, byte_view lengths) {
				s_two_ends in(packed);
				const size_t zeros = in.m_back.zeros();
				require_intact(zeros <= 18);
				in.m_back.skip(zeros);
				const size_t long_count = size_t{ in.m_back.read(zeros + 1) } - 1;
				std::array<uint32_t, 512> long_lengths; // each is more than 255 bytes of a chunk
				require_intact(long_count <= long_lengths.size());

				s_matches matches{ m_scratch.take<uint32_t>(distances.m_codes.size()), m_scratch.take<uint32_t>(lengths.size()) };
				for (size_t i = 0; i < distances.m_codes.size(); ++i) {
					const uint8_t code = distances.m_codes[i];
					if (distances.m_scale == 0) {
						matches.m_distances[i] = in.turn(i, [code](auto& each) { return each.distance(code); });
						continue;
					}
					const size_t bits = code >> 3;
					require_intact(bits <= 26);
					uint64_t distance = ((8u + (code & 7)) << bits | in.turn(i, [bits](auto& each) { return each.read(bits); })) - 8;
					if (distances.m_scale > 1)
						distance = distance * distances.m_scale + distances.m_low[i];
					require_intact(distance <= (std::numeric_limits<uint32_t>::max)());
					matches.m_distances[i] = static_cast<uint32_t>(distance);
				}
				for (size_t i = 0; i < long_count; ++i)
					long_lengths[i] = in.turn(i, [](auto& each) { return each.length(); });
				require_intact(in.m_front.used() + in.m_back.used() == packed.size());

				size_t next_long = 0;
				for (size_t i = 0; i < lengths.size(); ++i) {
					matches.m_lengths[i] = uint32_t{ lengths[i] } + 3;
					if (lengths[i] == 255) {
						require_intact(next_long < long_count);
						matches.m_lengths[i] += long_lengths[next_long++];
					}
				}
				require_intact(next_long == long_count);
				return matches;
			}

			void kraken(byte_view packed, uint32_t mode, s_window& window) {
				require_intact(mode <= 1);
				size_t position = copy_start(packed, window);
				require_intact(position < packed.size() && !(packed[position] & 0x80));
				byte_view literals = m_lists.read(packed, position, chunk_size);
				const auto commands = m_lists.read(packed, position, chunk_size);
				const auto distances = read_distances(packed, position);
				const auto lengths = m_lists.read(packed, position, chunk_size);
				const auto matches = unpack_matches(packed.subspan(position), distances, lengths);
				if (mode == 1)
					kraken_matches<false>(literals, commands, matches, window);
				else
					kraken_matches<true>(literals, commands, matches, window);
			}

			template <bool differences> static void kraken_matches(byte_view literals, byte_view commands, const s_matches& matches, s_window window) {
				c_recent<3> recent;
				uint32_t distance = 8;
				size_t next_distance = 0;
				size_t next_length = 0;
				const auto take_length = [&] {
					require_intact(next_length < matches.m_lengths.size());
					return size_t{ matches.m_lengths[next_length++] };
				};
				const auto put_literals = [&](size_t count) {
					if constexpr (differences)
						window.add(literals, count, distance);
					else
						window.copy(literals, count);
				};
				for (const uint8_t command : commands) {
					const size_t count = (command & 3) == 3 ? take_length() : command & 3;
					put_literals(count);
					if (command >> 6 == 3) {
						require_intact(next_distance < matches.m_distances.size());
						distance = recent.push(matches.m_distances[next_distance++]);
					} else {
						distance = recent.use(command >> 6);
					}
					const size_t length = command >> 2 & 15;
					window.match(distance, length == 15 ? 14 + take_length() : length + 2);
				}
				require_intact(next_distance == matches.m_distances.size() && next_length == matches.m_lengths.size() && literals.size() == window.left());
				put_literals(literals.size());
			}

			// mermaid keeps its lengths in the packed bytes and its distances in units that need no unpacking
			void mermaid(byte_view packed, uint32_t mode, s_window& window) {
				require_intact(mode <= 1);
				const uint8_t* const chunk = window.m_cursor;
				const size_t size = window.left();
				size_t position = copy_start(packed, window);
				byte_view literals = m_lists.read(packed, position, chunk_size);
				const auto commands = m_lists.read(packed, position, chunk_size);
				const size_t first_commands = size > half_size ? read_little(packed, position, 2) : commands.size();
				require_intact(first_commands <= commands.size());

				const size_t near_count = read_little(packed, position, 2);
				byte_view near_high, near_low; // or both in one
				if (near_count == 0xffff) {
					near_high = m_lists.read(packed, position, chunk_size);
					near_low = m_lists.read(packed, position, chunk_size);
					require_intact(near_high.size() == near_low.size());
				} else {
					near_low = take_from(packed, position, 2 * near_count);
				}
				const bool near_apart = near_count == 0xffff;
				const size_t near_total = near_apart ? near_low.size() : near_count;

				const uint32_t far_counts = read_little(packed, position, 3);
				std::array<size_t, 2> far_count = { far_counts >> 12, far_counts & 0xfff };
				for (size_t& each : far_count)
					if (each == 0xfff)
						each = read_little(packed, position, 2);
				std::array<std::span<uint32_t>, 2> far;
				for (size_t half = 0; half < 2; ++half) {
					const size_t before = chunk - window.m_start + half * half_size;
					far[half] = m_scratch.take<uint32_t>(far_count[half]);
					for (uint32_t& each : far[half]) {
						each = read_little(packed, position, 3);
						if (before >= 0xbfffff && each >= 0xc00000)
							each += read_little(packed, position, 1) << 22;
						require_intact(each <= before);
					}
				}

				uint32_t distance = 8;
				size_t next_near = 0;
				const auto take_near = [&] {
					require_intact(next_near < near_total);
					const size_t at = next_near++;
					return near_apart ? uint32_t{ near_high[at] } << 8 | near_low[at] : uint32_t{ near_low[2 * at + 1] } << 8 | near_low[2 * at];
				};
				const auto take_length = [&] {
					const uint32_t length = read_little(packed, position, 1);
					return size_t{ length > 251 ? length + 4 * read_little(packed, position, 2) : length };
				};
				const auto put_literals = [&](size_t count) {
					if (mode == 0)
						window.add(literals, count, distance);
					else
						window.copy(literals, count);
				};

				uint8_t* const end = window.m_end;
				for (size_t half = 0; half * half_size < size; ++half) {
					const uint8_t* const start = chunk + half * half_size;
					window.m_end = end - (size - (std::min)(size, (half + 1) * half_size));
					size_t next_far = 0;
					for (const uint8_t command : half == 0 ? commands.first(first_commands) : commands.subspan(first_commands)) {
						if (command >= 24) {
							put_literals(command & 7);
							if (command < 0x80)
								distance = take_near();
							window.match(distance, command >> 3 & 15);
						} else if (command == 0) {
							put_literals(take_length() + 64);
						} else if (command == 1) {
							const size_t length = take_length() + 91;
							distance = take_near();
							window.match(distance, length);
						} else {
							const size_t length = command == 2 ? take_length() + 29 : command + 5;
							require_intact(next_far < far[half].size());
							distance = static_cast<uint32_t>(window.m_cursor - start) + far[half][next_far++]; // counts from the start of this half
							window.match(distance, length);
						}
					}
					require_intact(next_far == far[half].size());
					put_literals(window.left());
				}
				require_intact(position == packed.size() && literals.empty() && next_near == near_total);
			}

			static byte_view take_from(byte_view packed, size_t& position, size_t count) {
				require_intact(count <= packed.size() - position);
				position += count;
				return packed.subspan(position - count, count);
			}

			// how the literals of leviathan are stored
			enum class literal_kind : uint32_t { differences, plain, first_apart, by_position_4, by_last_byte, by_position_16, count };

			void leviathan(byte_view packed, uint32_t mode, s_window& window) {
				require_intact(mode < static_cast<uint32_t>(literal_kind::count));
				const auto kind = static_cast<literal_kind>(mode);
				const uint8_t* const chunk = window.m_cursor;
				size_t position = copy_start(packed, window);
				const auto distances = read_distances(packed, position);
				const auto lengths = m_lists.read(packed, position, chunk_size);

				std::array<byte_view, 16> literals;
				if (kind == literal_kind::differences || kind == literal_kind::plain)
					literals[0] = m_lists.read(packed, position, chunk_size);
				else
					m_lists.read_several(packed, position, std::span(literals).first(kind == literal_kind::first_apart ? 2 : kind == literal_kind::by_position_4 ? 4 : 16), chunk_size);

				std::array<byte_view, 8> commands; // one list, or one for each position modulo 8
				require_intact(position < packed.size());
				const bool commands_apart = packed[position] & 0x80;
				if (commands_apart) {
					require_intact(packed[position++] == 0x83);
					m_lists.read_several(packed, position, commands, chunk_size);
				} else {
					commands[0] = m_lists.read(packed, position, chunk_size);
				}
				const auto matches = unpack_matches(packed.subspan(position), distances, lengths);

				const auto run = [&]<literal_kind each>() { leviathan_matches<each>(literals, commands, commands_apart ? 7 : 0, matches, window, chunk); };
				switch (kind) {
				case literal_kind::differences: run.template operator()<literal_kind::differences>(); break;
				case literal_kind::plain: run.template operator()<literal_kind::plain>(); break;
				case literal_kind::first_apart: run.template operator()<literal_kind::first_apart>(); break;
				case literal_kind::by_position_4: run.template operator()<literal_kind::by_position_4>(); break;
				case literal_kind::by_last_byte: run.template operator()<literal_kind::by_last_byte>(); break;
				default: run.template operator()<literal_kind::by_position_16>(); break;
				}
			}

			template <literal_kind kind> static void leviathan_matches(std::array<byte_view, 16>& literals, std::array<byte_view, 8>& commands, size_t command_mask,
				const s_matches& matches, s_window window, const uint8_t* chunk) {
				uint32_t distance = 8;
				const auto put_literals = [&](size_t count) {
					if constexpr (kind == literal_kind::plain) {
						window.copy(literals[0], count);
					} else if constexpr (kind == literal_kind::differences) {
						window.add(literals[0], count, distance);
					} else if constexpr (kind == literal_kind::first_apart) {
						require_intact(count != 0);
						window.add(literals[1], 1, distance);
						window.add(literals[0], count - 1, distance);
					} else {
						require_intact(count <= window.left() && window.reaches(distance));
						const auto next = [&](size_t list) {
							auto& from = literals[list];
							require_intact(!from.empty());
							const uint8_t value = from[0];
							from = from.subspan(1);
							return value;
						};
						for (uint8_t* const end = window.m_cursor + count; window.m_cursor < end; ++window.m_cursor) {
							uint8_t* const to = window.m_cursor;
							if constexpr (kind == literal_kind::by_last_byte)
								*to = next(*(to - 1) >> 4);
							else
								*to = static_cast<uint8_t>(next((to - chunk) & (kind == literal_kind::by_position_4 ? 3 : 15)) + *(to - distance));
						}
					}
				};

				c_recent<7> recent;
				size_t next_distance = 0;
				size_t first_length = 0; // lengths of literals come from the start, those of matches from the end
				size_t last_length = matches.m_lengths.size();
				size_t left = 0;
				for (const auto& each : commands)
					left += each.size();
				for (; left; --left) {
					auto& from = commands[(window.m_cursor - chunk) & command_mask];
					require_intact(!from.empty());
					const uint8_t command = from[0];
					from = from.subspan(1);

					size_t count = command >> 3 & 3;
					if (count == 3) {
						require_intact(first_length < last_length);
						count = matches.m_lengths[first_length++];
					}
					if (count)
						put_literals(count);
					if (command >> 5 == 7) {
						require_intact(next_distance < matches.m_distances.size());
						distance = recent.push(matches.m_distances[next_distance++]);
					} else {
						distance = recent.use(command >> 5);
					}
					size_t length = (command & 7) + 2;
					if (length == 9) {
						require_intact(first_length < last_length);
						length = size_t{ matches.m_lengths[--last_length] } + 6;
					}
					window.match(distance, length);
				}
				require_intact(next_distance == matches.m_distances.size() && first_length == last_length);
				if (window.left())
					put_literals(window.left());
				require_intact(std::all_of(literals.begin(), literals.end(), [](const byte_view& each) { return each.empty(); }));
			}

			byte_view m_packed;
			std::span<uint8_t> m_raw;
			c_scratch m_scratch;
			c_lists m_lists;
		};
	}

	void unpack_oodle(byte_view packed, std::span<uint8_t> raw) {
		c_unpacker(packed, raw).run();
	}
}
