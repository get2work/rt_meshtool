// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/image/bc7.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <emmintrin.h>
#include <limits>
#include <utility>

#include "core/image/bc7_tables.h"
#include "core/image/parallel.h"

// the order of the additions below is part of the result: rounding decides between two ends that are equally good
#pragma fp_contract (off)

namespace rt_meshtool {
	namespace {
		using ends_float = std::array<double, 4>;
		using ends_int = std::array<int, 4>;
		using block_float = std::array<std::array<double, 4>, 16>;
		using block_int = std::array<std::array<int, 4>, 16>;
		using indices = std::array<uint8_t, 16>;

		constexpr uint32_t all_pixels = 0xffff;
		constexpr int good_enough = 16 * 4; // squared error of a block, one step for each value. nothing better is looked for then

		int round_even(double value) {
			return _mm_cvtsd_si32(_mm_set_sd(value));
		}

		int quantized(double value, int most) {
			return round_even((std::min)((std::max)(value, 0.), static_cast<double>(most)));
		}

		class c_bits {
		public:
			void put(uint64_t value, uint32_t count) {
				if (m_at < 64) {
					m_words[0] |= value << m_at;
					if (m_at + count > 64)
						m_words[1] |= value >> (64 - m_at);
				} else {
					m_words[1] |= value << (m_at - 64);
				}
				m_at += count;
			}

			bc7_block done() const {
				bc7_block block;
				std::memcpy(block.data(), m_words, sizeof(m_words));
				return block;
			}

		private:
			uint64_t m_words[2]{};
			uint32_t m_at = 0;
		};

		double sum_lanes(const double* values, int count) {
			if (count == 1)
				return values[0];
			if (count == 3)
				return (values[0] + values[2]) + values[1];
			return (values[0] + values[2]) + (values[1] + values[3]);
		}

		// count is a multiple of 8
		double sum_eights(const double* values, int count) {
			double sums[8];
			std::copy_n(values, 8, sums);
			for (int i = 8; i < count; i += 8)
				for (int j = 0; j < 8; ++j)
					sums[j] += values[i + j];
			return ((sums[0] + sums[1]) + (sums[2] + sums[3])) + ((sums[4] + sums[5]) + (sums[6] + sums[7]));
		}

		// the main direction of some pixels
		struct s_axis {
			ends_float m_mean{};
			ends_float m_direction{};
			block_float m_away{}; // from the mean, zero for the other pixels
		};

		template <int channels>
		void find_axis(const block_int& pixels, uint32_t mask, int rounds, s_axis& axis) {
			int sums[4]{}, count = 0;
			for (int i = 0; i < 16; ++i)
				if (mask >> i & 1) {
					++count;
					for (int c = 0; c < channels; ++c)
						sums[c] += pixels[i][c];
				}
			for (int c = 0; c < channels; ++c)
				axis.m_mean[c] = static_cast<double>(sums[c]) / (std::max)(count, 1);

			double lowest[4], highest[4], spread[4][4]{};
			std::fill_n(lowest, 4, std::numeric_limits<double>::infinity());
			std::fill_n(highest, 4, -std::numeric_limits<double>::infinity());
			for (int i = 0; i < 16; ++i) {
				auto& away = axis.m_away[i];
				const bool inside = mask >> i & 1;
				for (int c = 0; c < channels; ++c) {
					away[c] = inside ? pixels[i][c] - axis.m_mean[c] : 0.;
					lowest[c] = (std::min)(lowest[c], away[c]);
					highest[c] = (std::max)(highest[c], away[c]);
				}
				if (inside)
					for (int a = 0; a < channels; ++a)
						for (int b = a; b < channels; ++b)
							spread[a][b] += away[a] * away[b];
			}
			for (int a = 0; a < channels; ++a)
				for (int b = 0; b < a; ++b)
					spread[a][b] = spread[b][a];

			auto& direction = axis.m_direction;
			for (int c = 0; c < channels; ++c)
				direction[c] = highest[c] - lowest[c] + 1e-3;
			for (int round = 0; round < rounds; ++round) {
				double next[4], length = 0.;
				for (int a = 0; a < channels; ++a) {
					double terms[4];
					for (int b = 0; b < channels; ++b)
						terms[b] = spread[a][b] * direction[b];
					next[a] = sum_lanes(terms, channels);
					length += next[a] * next[a];
				}
				length = (std::max)(std::sqrt(length), 1e-20);
				for (int c = 0; c < channels; ++c)
					direction[c] = next[c] / length;
			}
		}

		template <int channels>
		double along(const s_axis& axis, int pixel) {
			double terms[4];
			for (int c = 0; c < channels; ++c)
				terms[c] = axis.m_away[pixel][c] * axis.m_direction[c];
			return sum_lanes(terms, channels);
		}

		template <int channels>
		void find_ends(const block_int& pixels, uint32_t mask, ends_float& first, ends_float& second) {
			s_axis axis;
			find_axis<channels>(pixels, mask, 8, axis);
			double low = std::numeric_limits<double>::infinity(), high = -low;
			for (int i = 0; i < 16; ++i)
				if (mask >> i & 1) {
					const double at = along<channels>(axis, i);
					low = (std::min)(low, at);
					high = (std::max)(high, at);
				}
			if (!mask)
				low = high = 0.;
			for (int c = 0; c < channels; ++c) {
				first[c] = axis.m_mean[c] + axis.m_direction[c] * low;
				second[c] = axis.m_mean[c] + axis.m_direction[c] * high;
			}
		}

		// what a line through the pixels leaves over, before anything is rounded to the block's steps
		template <int channels>
		double left_over(const block_int& pixels, uint32_t mask) {
			s_axis axis;
			find_axis<channels>(pixels, mask, 6, axis);
			double squares[16 * channels], explained[16];
			for (int i = 0; i < 16; ++i) {
				for (int c = 0; c < channels; ++c)
					squares[i * channels + c] = axis.m_away[i][c] * axis.m_away[i][c];
				const double at = along<channels>(axis, i);
				explained[i] = at * at;
			}
			return sum_eights(squares, 16 * channels) - sum_eights(explained, 16);
		}

		// the least squares ends for fixed indices. false: all pixels have the same one
		template <int channels, size_t steps>
		bool refit(const block_int& pixels, uint32_t mask, const std::array<int, steps>& weights, const indices& index, ends_float& first, ends_float& second) {
			// whole numbers of 1/64 and 1/4096, so nothing is lost here
			int64_t second_squares = 0, first_squares = 0, mixed = 0, second_sums[4]{}, first_sums[4]{};
			for (int i = 0; i < 16; ++i)
				if (mask >> i & 1) {
					const int part = weights[index[i]], rest = 64 - part;
					second_squares += part * part;
					first_squares += rest * rest;
					mixed += part * rest;
					for (int c = 0; c < channels; ++c) {
						second_sums[c] += part * pixels[i][c];
						first_sums[c] += rest * pixels[i][c];
					}
				}
			const int64_t scale = second_squares * first_squares - mixed * mixed;
			if (scale <= 16) // 1e-6 of 64^4
				return false;
			const double divisor = static_cast<double>(scale) / 16777216.;
			for (int c = 0; c < channels; ++c) {
				first[c] = static_cast<double>(first_sums[c] * second_squares - second_sums[c] * mixed) / 262144. / divisor;
				second[c] = static_cast<double>(second_sums[c] * first_squares - first_sums[c] * mixed) / 262144. / divisor;
			}
			return true;
		}

		template <int channels, size_t steps>
		int pick(const block_int& pixels, uint32_t mask, const std::array<int, steps>& weights, const ends_int& first, const ends_int& second, indices& index) {
			int palette[steps][4];
			for (size_t step = 0; step < steps; ++step)
				for (int c = 0; c < channels; ++c)
					palette[step][c] = ((64 - weights[step]) * first[c] + weights[step] * second[c] + 32) >> 6;
			int error = 0;
			for (int i = 0; i < 16; ++i) {
				if (!(mask >> i & 1))
					continue;
				int least = std::numeric_limits<int>::max();
				for (size_t step = 0; step < steps; ++step) {
					int distance = 0;
					for (int c = 0; c < channels; ++c) {
						const int difference = pixels[i][c] - palette[step][c];
						distance += difference * difference;
					}
					if (distance < least) {
						least = distance;
						index[i] = static_cast<uint8_t>(step);
					}
				}
				error += least;
			}
			return error;
		}

		// one end as a mode can store it
		struct s_end {
			ends_int m_value{};  // 0 to 255
			ends_int m_stored{}; // without the low bit
			int m_low = 0;
			double m_error = 0.;
		};

		template <int channels>
		s_end with_low_bit(const ends_float& wanted, int bits, int low, bool scale = true) {
			const int all = bits + 1;
			s_end end;
			end.m_low = low;
			for (int c = 0; c < channels; ++c) {
				const double scaled = scale ? wanted[c] * ((1 << all) - 1) / 255. : wanted[c];
				end.m_stored[c] = quantized((scaled - low) / 2, (1 << bits) - 1);
				int value = end.m_stored[c] * 2 + low;
				if (all < 8)
					value = value << (8 - all) | value >> (2 * all - 8);
				end.m_value[c] = value;
				end.m_error += (value - wanted[c]) * (value - wanted[c]);
			}
			return end;
		}

		template <int channels>
		s_end with_best_low_bit(const ends_float& wanted, int bits, bool scale = true) {
			const auto even = with_low_bit<channels>(wanted, bits, 0, scale), odd = with_low_bit<channels>(wanted, bits, 1, scale);
			return odd.m_error < even.m_error ? odd : even;
		}

		template <int channels>
		s_end without_low_bit(const ends_float& wanted, int bits) {
			s_end end;
			for (int c = 0; c < channels; ++c) {
				const int stored = quantized(wanted[c] * ((1 << bits) - 1) / 255., (1 << bits) - 1);
				end.m_stored[c] = stored;
				end.m_value[c] = stored << (8 - bits) | stored >> (2 * bits - 8);
			}
			return end;
		}

		struct s_line {
			s_end m_first, m_second;
			indices m_index{};
			int m_error = 0;
		};

		// ends from the main direction, then two rounds of fitting them again
		template <int channels, size_t steps, typename function>
		s_line best_line(const block_int& pixels, const std::array<int, steps>& weights, const function& quantize) {
			ends_float first{}, second{};
			find_ends<channels>(pixels, all_pixels, first, second);
			s_line best;
			for (int round = 0; round < 3; ++round) {
				s_line line;
				line.m_first = quantize(first);
				line.m_second = quantize(second);
				line.m_error = pick<channels>(pixels, all_pixels, weights, line.m_first.m_value, line.m_second.m_value, line.m_index);
				if (!round || line.m_error < best.m_error)
					best = line;
				refit<channels>(pixels, all_pixels, weights, best.m_index, first, second);
			}
			return best;
		}

		// the anchor's index has to fit into one bit less
		void turn(s_line& line, uint32_t anchor, int top, uint32_t mask = all_pixels) {
			if (line.m_index[anchor] <= top / 2)
				return;
			std::swap(line.m_first, line.m_second);
			for (int i = 0; i < 16; ++i)
				if (mask >> i & 1)
					line.m_index[i] = static_cast<uint8_t>(top - line.m_index[i]);
		}

		struct s_result {
			bc7_block m_block{};
			int m_error = 0;
		};

		s_result mode_6(const block_int& pixels) {
			auto line = best_line<4>(pixels, bc7_tables::weights_4, [](const ends_float& end) { return with_best_low_bit<4>(end, 7, false); });
			turn(line, 0, 15);
			c_bits bits;
			bits.put(0x40, 7);
			for (int c = 0; c < 4; ++c) {
				bits.put(static_cast<uint64_t>(line.m_first.m_stored[c]), 7);
				bits.put(static_cast<uint64_t>(line.m_second.m_stored[c]), 7);
			}
			bits.put(static_cast<uint64_t>(line.m_first.m_low), 1);
			bits.put(static_cast<uint64_t>(line.m_second.m_low), 1);
			for (int i = 0; i < 16; ++i)
				bits.put(line.m_index[i], i ? 4 : 3);
			return { bits.done(), line.m_error };
		}

		// rotation 1 to 3: red, green or blue is the channel on its own, and alpha takes its place
		s_result mode_5(block_int pixels, int rotation) {
			if (rotation)
				for (auto& pixel : pixels)
					std::swap(pixel[rotation - 1], pixel[3]);
			block_int alone{};
			for (int i = 0; i < 16; ++i)
				alone[i][0] = pixels[i][3];

			auto color = best_line<3>(pixels, bc7_tables::weights_2, [](const ends_float& end) { return without_low_bit<3>(end, 7); });
			auto single = best_line<1>(alone, bc7_tables::weights_2, [](const ends_float& end) { return without_low_bit<1>(end, 8); });
			turn(color, 0, 3);
			turn(single, 0, 3);
			c_bits bits;
			bits.put(0x20, 6);
			bits.put(static_cast<uint64_t>(rotation), 2);
			for (int c = 0; c < 3; ++c) {
				bits.put(static_cast<uint64_t>(color.m_first.m_stored[c]), 7);
				bits.put(static_cast<uint64_t>(color.m_second.m_stored[c]), 7);
			}
			bits.put(static_cast<uint64_t>(single.m_first.m_stored[0]), 8);
			bits.put(static_cast<uint64_t>(single.m_second.m_stored[0]), 8);
			for (const auto* const index : { &color.m_index, &single.m_index })
				for (int i = 0; i < 16; ++i)
					bits.put((*index)[i], i ? 2 : 1);
			return { bits.done(), color.m_error + single.m_error };
		}

		using partitions = std::array<uint8_t, 3>;

		// the three that promise most
		template <typename function>
		partitions best_partitions(const function& cost) {
			std::array<std::pair<double, uint8_t>, 64> ranked;
			for (uint8_t i = 0; i < 64; ++i) {
				const uint32_t mask = bc7_tables::two_subsets[i];
				ranked[i] = { cost(~mask & all_pixels) + cost(mask), i };
			}
			std::partial_sort(ranked.begin(), ranked.begin() + 3, ranked.end());
			return { ranked[0].second, ranked[1].second, ranked[2].second };
		}

		// two lines, each through the pixels of one subset. one_low: both ends of a line share their low bit
		template <int channels, int color_bits, bool one_low, size_t steps>
		s_result two_lines(const block_int& pixels, const std::array<int, steps>& weights, uint32_t mode, const partitions& candidates) {
			constexpr int top = static_cast<int>(steps) - 1;
			s_line best[2];
			uint8_t best_partition = 0;
			int best_error = std::numeric_limits<int>::max();
			for (const uint8_t partition : candidates) {
				s_line lines[2];
				for (uint32_t subset = 0; subset < 2; ++subset) {
					const uint32_t shape = bc7_tables::two_subsets[partition], mask = subset ? shape : ~shape & all_pixels;
					auto& kept = lines[subset];
					ends_float first{}, second{};
					find_ends<channels>(pixels, mask, first, second);
					bool any = false;
					const auto consider = [&](const s_end& a, const s_end& b) {
						s_line line{ a, b, {}, 0 };
						line.m_error = pick<channels>(pixels, mask, weights, a.m_value, b.m_value, line.m_index);
						if (!any || line.m_error < kept.m_error)
							kept = line;
						any = true;
					};
					for (int round = 0; round < 2; ++round) {
						if constexpr (one_low) {
							for (int low = 0; low < 2; ++low)
								consider(with_low_bit<channels>(first, color_bits, low), with_low_bit<channels>(second, color_bits, low));
						} else {
							consider(with_best_low_bit<channels>(first, color_bits), with_best_low_bit<channels>(second, color_bits));
						}
						refit<channels>(pixels, mask, weights, kept.m_index, first, second);
					}
					turn(kept, subset ? bc7_tables::second_of_two[partition] : 0u, top, mask);
				}
				if (const int error = lines[0].m_error + lines[1].m_error; error < best_error) {
					best_error = error;
					best_partition = partition;
					std::copy_n(lines, 2, best);
				}
			}

			c_bits bits;
			bits.put(uint64_t{ 1 } << mode, mode + 1);
			bits.put(best_partition, 6);
			for (int c = 0; c < channels; ++c)
				for (const auto& line : best) {
					bits.put(static_cast<uint64_t>(line.m_first.m_stored[c]), color_bits);
					bits.put(static_cast<uint64_t>(line.m_second.m_stored[c]), color_bits);
				}
			for (const auto& line : best) {
				bits.put(static_cast<uint64_t>(line.m_first.m_low), 1);
				if constexpr (!one_low)
					bits.put(static_cast<uint64_t>(line.m_second.m_low), 1);
			}
			constexpr uint32_t index_bits = steps == 8 ? 3 : 2;
			for (uint32_t i = 0; i < 16; ++i) {
				const uint32_t subset = bc7_tables::two_subsets[best_partition] >> i & 1u;
				const bool anchor = !i || i == bc7_tables::second_of_two[best_partition];
				bits.put(best[subset].m_index[i], index_bits - (anchor ? 1 : 0));
			}
			return { bits.done(), best_error };
		}
	}

	bc7_block encode_bc7(const rgba_block& source) noexcept {
		block_int pixels;
		bool opaque = true;
		for (size_t i = 0; i < 16; ++i) {
			for (size_t c = 0; c < 4; ++c)
				pixels[i][c] = source[i][c];
			opaque &= source[i][3] == 255;
		}
		auto best = mode_6(pixels);
		const auto keep_better = [&best](const s_result& other) {
			if (other.m_error < best.m_error)
				best = other;
		};
		for (int rotation = 0; rotation < 4; ++rotation)
			keep_better(mode_5(pixels, rotation));
		if (best.m_error <= good_enough)
			return best.m_block;

		if (opaque) {
			const auto candidates = best_partitions([&](uint32_t mask) { return left_over<3>(pixels, mask); });
			keep_better(two_lines<3, 6, true>(pixels, bc7_tables::weights_3, 1, candidates));
			if (best.m_error > good_enough)
				keep_better(two_lines<3, 7, false>(pixels, bc7_tables::weights_2, 3, candidates));
		} else {
			const auto candidates = best_partitions([&](uint32_t mask) { return left_over<4>(pixels, mask); });
			keep_better(two_lines<4, 5, false>(pixels, bc7_tables::weights_2, 7, candidates));
		}
		return best.m_block;
	}

	std::vector<uint8_t> encode_bc7(const s_image& image, std::stop_token cancel, uint32_t threads) {
		const size_t width = image.m_width, height = image.m_height;
		std::vector<uint8_t> blocks;
		if (!width || !height || image.m_pixels.size() != width * height)
			return blocks;
		const size_t across = (width + 3) / 4, down = (height + 3) / 4;
		blocks.resize(across * down * 16);
		const bool done = in_parallel(down, threads, cancel, [&](size_t row) {
			for (size_t column = 0; column < across; ++column) {
				rgba_block pixels;
				for (size_t i = 0; i < 16; ++i)
					pixels[i] = image.m_pixels[(std::min)(row * 4 + i / 4, height - 1) * width + (std::min)(column * 4 + i % 4, width - 1)];
				const auto block = encode_bc7(pixels);
				std::memcpy(blocks.data() + (row * across + column) * 16, block.data(), 16);
			}
		});
		if (!done)
			blocks.clear();
		return blocks;
	}
}
