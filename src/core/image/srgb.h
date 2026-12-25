// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstdint>

namespace rt_meshtool {
	uint8_t round_to_byte(double value) noexcept; // of 0 to 1, a half goes to the even one

	// between srgb bytes and linear light, with the same result on every pc
	class c_srgb_curve {
	public:
		c_srgb_curve();

		double light(uint8_t value) const { return m_light[value]; }
		const std::array<double, 256>& lights() const { return m_light; }
		uint8_t to_byte(double light) const; // of 0 to 1

	private:
		std::array<double, 256> m_light;
		std::array<double, 255> m_up;        // light above m_up[i] is more than i
		std::array<uint8_t, 4097> m_start{}; // where to begin to look in m_up
	};

	const c_srgb_curve& srgb_curve();
}
