// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/image/bc5.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <emmintrin.h>

#include "core/image/parallel.h"

// as in bc7_encode.cpp: the order of the additions is part of the result
#pragma fp_contract (off)

namespace rt_meshtool {
	namespace {
		using values = std::array<double, 16>;

		double whole(double value) {
			return _mm_cvtsd_si32(_mm_set_sd((std::min)((std::max)(value, 0.), 255.)));
		}

		double sum(const values& list) {
			double lanes[8];
			for (size_t i = 0; i < 8; ++i)
				lanes[i] = list[i] + list[i + 8];
			return ((lanes[0] + lanes[1]) + (lanes[2] + lanes[3])) + ((lanes[4] + lanes[5]) + (lanes[6] + lanes[7]));
		}

		// one channel. eight steps between two ends, the ends fitted again twice
		uint64_t encode_channel(const values& pixels) {
			static constexpr std::array<double, 8> share{ 0., 1., 1 / 7., 2 / 7., 3 / 7., 4 / 7., 5 / 7., 6 / 7. }; // of the low end, by index
			const auto [lowest, highest] = std::ranges::minmax(pixels);
			double high = highest, low = lowest, best_error = 0.;
			uint64_t best = 0;
			for (int round = 0; round < 3; ++round) {
				double a = whole(high), b = whole(low);
				if (a < b)
					std::swap(a, b);
				if (a == b) // equal ends would mean another list of steps
					a < 255. ? a += 1. : b -= 1.;
				std::array<double, 8> steps;
				for (size_t i = 0; i < steps.size(); ++i)
					steps[i] = a + (b - a) * share[i];
				values squares, seconds, firsts;
				uint64_t bits = 0;
				for (size_t i = 0; i < pixels.size(); ++i) {
					size_t index = 0;
					for (size_t step = 1; step < steps.size(); ++step)
						if (std::abs(pixels[i] - steps[step]) < std::abs(pixels[i] - steps[index]))
							index = step;
					squares[i] = (steps[index] - pixels[i]) * (steps[index] - pixels[i]);
					seconds[i] = share[index];
					firsts[i] = 1 - share[index];
					bits |= uint64_t{ index } << 3 * i;
				}
				if (const double error = sum(squares); !round || error < best_error) {
					best_error = error;
					best = static_cast<uint64_t>(a) | static_cast<uint64_t>(b) << 8 | bits << 16;
				}
				const auto products = [](const values& x, const values& y) {
					values each;
					for (size_t i = 0; i < each.size(); ++i)
						each[i] = x[i] * y[i];
					return sum(each);
				};
				const double first_squares = products(firsts, firsts), second_squares = products(seconds, seconds), mixed = products(firsts, seconds);
				const double scale = first_squares * second_squares - mixed * mixed;
				if (scale <= 1e-6)
					continue; // all pixels have the same index
				const double first_sum = products(firsts, pixels), second_sum = products(seconds, pixels);
				high = (first_sum * second_squares - second_sum * mixed) / scale;
				low = (second_sum * first_squares - first_sum * mixed) / scale;
			}
			return best;
		}
	}

	std::vector<uint8_t> encode_bc5(const s_image& image, std::stop_token cancel, uint32_t threads) {
		const size_t width = image.m_width, height = image.m_height;
		std::vector<uint8_t> blocks;
		if (!width || !height || image.m_pixels.size() != width * height)
			return blocks;
		const size_t across = (width + 3) / 4, down = (height + 3) / 4;
		blocks.resize(across * down * 16);
		const bool done = in_parallel(down, threads, cancel, [&](size_t row) {
			for (size_t column = 0; column < across; ++column)
				for (size_t channel = 0; channel < 2; ++channel) {
					values pixels;
					for (size_t i = 0; i < 16; ++i)
						pixels[i] = image.m_pixels[(std::min)(row * 4 + i / 4, height - 1) * width + (std::min)(column * 4 + i % 4, width - 1)][channel];
					const uint64_t block = encode_channel(pixels);
					std::memcpy(blocks.data() + (row * across + column) * 16 + channel * 8, &block, 8);
				}
		});
		if (!done)
			blocks.clear();
		return blocks;
	}
}
