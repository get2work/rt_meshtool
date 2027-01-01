// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <cmath>

// small matrices for the bones of a model, always for column vectors
namespace rt_meshtool::sp {
	using vec3 = std::array<double, 3>;
	using mat3 = std::array<vec3, 3>; // rows
	inline constexpr mat3 no_turn{ { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } } };

	constexpr vec3 operator+(const vec3& a, const vec3& b) { return { a[0] + b[0], a[1] + b[1], a[2] + b[2] }; }
	constexpr vec3 operator-(const vec3& a, const vec3& b) { return { a[0] - b[0], a[1] - b[1], a[2] - b[2] }; }
	constexpr vec3 operator*(const vec3& a, double s) { return { a[0] * s, a[1] * s, a[2] * s }; }
	constexpr double dot(const vec3& a, const vec3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
	constexpr vec3 cross(const vec3& a, const vec3& b) {
		return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
	}
	inline double length(const vec3& a) { return std::sqrt(dot(a, a)); }
	inline vec3 unit(const vec3& a) {
		const double size = (std::max)(length(a), 1e-12);
		return { a[0] / size, a[1] / size, a[2] / size };
	}

	constexpr vec3 operator*(const mat3& m, const vec3& v) { return { dot(m[0], v), dot(m[1], v), dot(m[2], v) }; }
	constexpr mat3 transposed(const mat3& m) {
		return { { { m[0][0], m[1][0], m[2][0] }, { m[0][1], m[1][1], m[2][1] }, { m[0][2], m[1][2], m[2][2] } } };
	}
	constexpr mat3 operator*(const mat3& a, const mat3& b) {
		const mat3 columns = transposed(b);
		mat3 result{};
		for (size_t r = 0; r < 3; ++r)
			result[r] = columns * a[r];
		return result;
	}
	constexpr double determinant(const mat3& m) { return dot(m[0], cross(m[1], m[2])); }

	// of a matrix with a determinant
	constexpr mat3 inverse(const mat3& m) {
		const double size = determinant(m);
		mat3 columns{ cross(m[1], m[2]), cross(m[2], m[0]), cross(m[0], m[1]) };
		for (auto& column : columns)
			for (auto& value : column)
				value /= size;
		return transposed(columns);
	}

	struct s_affine {
		mat3 m_linear = no_turn;
		vec3 m_move{};

		constexpr vec3 operator()(const vec3& v) const { return m_linear * v + m_move; }
	};
	constexpr s_affine operator*(const s_affine& a, const s_affine& b) { return { a.m_linear * b.m_linear, a(b.m_move) }; }
	constexpr s_affine inverse(const s_affine& a) {
		const auto linear = inverse(a.m_linear);
		return { linear, linear * (a.m_move * -1) };
	}

	// a unit quaternion x, y, z, w
	constexpr mat3 turned_by(const std::array<double, 4>& q) {
		const auto [x, y, z, w] = q;
		return { { { 1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w) },
			{ 2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w) },
			{ 2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y) } } };
	}
}
