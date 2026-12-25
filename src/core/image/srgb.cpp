// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/image/srgb.h"

#include <algorithm>
#include <cstddef>
#include <emmintrin.h>

#pragma fp_contract (off)

namespace rt_meshtool {
	// what windows' own pow gives depends on the processor, this does not. value from 0 to 1
	static double power_2_4(double value) {
		if (value <= 0.)
			return 0.;
		const double square = value * value;
		double root = 1.;
		for (int i = 0; i < 64; ++i) // newton, for the fifth root of the square
			root -= (root - square / (root * root * root * root)) / 5.;
		return square * root;
	}

	static double light_of(double value) {
		return value <= .04045 ? value / 12.92 : power_2_4((value + .055) / 1.055);
	}

	uint8_t round_to_byte(double value) noexcept {
		return static_cast<uint8_t>(_mm_cvtsd_si32(_mm_set_sd(value * 255)));
	}

	c_srgb_curve::c_srgb_curve() {
		for (int i = 0; i < 256; ++i)
			m_light[i] = light_of(i / 255.);
		for (int i = 0; i < 255; ++i)
			m_up[i] = light_of((i + .5) / 255.);
		for (size_t i = 0, value = 0; i < m_start.size(); ++i) {
			while (value < 255 && m_up[value] < static_cast<double>(i) / 4096.)
				++value;
			m_start[i] = static_cast<uint8_t>(value);
		}
	}

	uint8_t c_srgb_curve::to_byte(double light) const {
		light = (std::min)((std::max)(light, 0.), 1.);
		if (light <= .0031308)
			return round_to_byte(light * 12.92); // halves are common in the straight part
		size_t value = m_start[static_cast<size_t>(light * 4096.)];
		while (value < 255 && m_up[value] < light)
			++value;
		return static_cast<uint8_t>(value);
	}

	const c_srgb_curve& srgb_curve() {
		static const c_srgb_curve curve;
		return curve;
	}
}
