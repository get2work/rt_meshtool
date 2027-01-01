// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/image/card.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

#include "core/image/parallel.h"
#include "core/image/srgb.h"

// only + - * / and square roots in the straight view: they give the same bits on every processor.
// the turned view at the bottom also uses sine and cosine, it is not for the byte comparisons
#pragma fp_contract (off)

namespace rt_meshtool {
	namespace {
		using vec3 = std::array<double, 3>;

		constexpr uint32_t samples = 4; // for each pixel, along each side
		constexpr uint32_t strip = 64; // rows of the canvas that one thread draws at once
		constexpr double border = .03;
		constexpr double largest_coordinate = 1e6;  // metres. a broken file can hold anything
		constexpr uint64_t most_work = 1ull << 33;  // pixels looked at, a figure needs far less than a hundredth

		double dot(const vec3& a, const vec3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

		vec3 normalized(const vec3& a) {
			const double length = std::sqrt(dot(a, a));
			return length > 1e-12 ? vec3{ a[0] / length, a[1] / length, a[2] / length } : vec3{ 0., 0., 1. };
		}

		vec3 widened(const std::array<float, 3>& a) { return { a[0], a[1], a[2] }; }

		// what is left of a at a right angle to the normal
		vec3 flattened(const vec3& a, const vec3& normal) {
			const double along = dot(a, normal);
			return { a[0] - along * normal[0], a[1] - along * normal[1], a[2] - along * normal[2] };
		}

		bool is_usable(const std::array<float, 3>& a) {
			return std::ranges::all_of(a, [](float each) { return each >= -largest_coordinate && each <= largest_coordinate; });
		}

		struct s_corner {
			double m_x = 0., m_y = 0., m_depth = 0.; // on the canvas, y down, larger is nearer
			vec3 m_normal{};
			double m_u = 0., m_v = 0.;
		};

		struct s_triangle {
			const s_card_part* m_part = nullptr;
			std::array<uint32_t, 3> m_indices{};
			uint32_t m_first_row = 0, m_last_row = 0;
			uint32_t m_layer = 0; // the number of its part

			// drawn after the rest, onto it
			bool is_overlay() const {
				const auto* const surface = m_part->m_surface;
				return surface && (surface->m_blend == s_surface::blend::multiplied || surface->m_blend == s_surface::blend::added);
			}
		};

		// how the figure lies on the canvas
		struct s_view {
			double m_center_x = 0., m_center_y = 0., m_scale = 1., m_half = 0.; // of the canvas

			double x(double value) const { return m_half + (value - m_center_x) * m_scale; }
			double y(double value) const { return m_half - (value - m_center_y) * m_scale; }
		};

		// the four pixels around a place and how much of each
		struct s_tap {
			const std::array<uint8_t, 4>* m_pixel;
			double m_part;
		};

		std::array<s_tap, 4> taps(const s_image& picture, double u, double v) {
			const auto place = [](double at, uint32_t side, uint32_t& first, uint32_t& second) {
				at -= std::floor(at); // it repeats
				at = at * side - .5;
				const double whole = std::floor(at);
				first = static_cast<uint32_t>((static_cast<int64_t>(whole) + side) % side);
				second = (first + 1) % side;
				return at - whole;
			};
			uint32_t x[2], y[2];
			const double across = place(u, picture.m_width, x[0], x[1]), down = place(v, picture.m_height, y[0], y[1]);
			std::array<s_tap, 4> result;
			for (int i = 0; i < 4; ++i)
				result[i] = { &picture.m_pixels[size_t{ y[i / 2] } * picture.m_width + x[i % 2]], (i % 2 ? across : 1. - across) * (i / 2 ? down : 1. - down) };
			return result;
		}

		vec3 picture_light(const std::array<s_tap, 4>& around) {
			const auto& curve = srgb_curve();
			vec3 light{};
			for (const auto& [pixel, part] : around)
				for (size_t c = 0; c < 3; ++c)
					light[c] += part * curve.light((*pixel)[c]);
			return light;
		}

		double picture_value(const std::array<s_tap, 4>& around, size_t channel) {
			double value = 0.;
			for (const auto& [pixel, part] : around)
				value += part * (*pixel)[channel];
			return value / 255.;
		}

		bool is_usable(const s_card_part& part, const s_image* picture) {
			return picture && picture->m_width && picture->m_height && part.m_uvs.size() == part.m_positions.size()
				&& picture->m_pixels.size() == size_t{ picture->m_width } * picture->m_height;
		}

		bool is_near(double u, double v) { return std::abs(u) < 1e6 && std::abs(v) < 1e6; }

		// from everywhere, from above and from the other side
		struct s_lamps {
			double m_around, m_key, m_fill;
		};
		constexpr s_lamps usual_lamps{ .42, .52, .14 };
		constexpr s_lamps surface_lamps{ .5, .62, .1 }; // a front as bright as its picture, what is turned away darker than that

		vec3 shade(vec3 light, const vec3& normal, const s_lamps& lamps) {
			static const vec3 key = normalized({ .45, .75, .8 }), fill = normalized({ -.7, .1, .6 });
			const double from_key = .5 + .5 * dot(normal, key), from_fill = .5 + .5 * dot(normal, fill);
			const double sum = lamps.m_around + lamps.m_key * from_key * from_key + lamps.m_fill * from_fill;
			for (auto& each : light)
				each = (std::min)(each * sum, 1.);
			return light;
		}

		vec3 shade(const s_card_part& part, const vec3& normal, double u, double v) {
			return shade(is_usable(part, part.m_picture) && is_near(u, v) ? picture_light(taps(*part.m_picture, u, v)) : vec3{ .5, .5, .5 }, normal, part.m_surface ? surface_lamps : usual_lamps);
		}

		// where u and v grow on a triangle, for its normal map. nothing: its corners say nothing about it
		struct s_grain {
			vec3 m_across{}, m_down{};
			bool m_known = false;
		};

		s_grain grain_of(const s_card_part& part, const std::array<uint32_t, 3>& corners) {
			s_grain grain;
			if (!part.m_surface || !is_usable(part, part.m_surface->m_normal))
				return grain;
			const auto from = [&](uint32_t to, size_t axis) { return static_cast<double>(part.m_positions[corners[to]][axis]) - part.m_positions[corners[0]][axis]; };
			const auto along = [&](uint32_t to, size_t axis) { return static_cast<double>(part.m_uvs[corners[to]][axis]) - part.m_uvs[corners[0]][axis]; };
			const double u1 = along(1, 0), v1 = along(1, 1), u2 = along(2, 0), v2 = along(2, 1), turn = u1 * v2 - u2 * v1;
			if (!(std::abs(turn) > 1e-14))
				return grain;
			for (size_t i = 0; i < 3; ++i) {
				grain.m_across[i] = (v2 * from(1, i) - v1 * from(2, i)) / turn;
				grain.m_down[i] = (u1 * from(2, i) - u2 * from(1, i)) / turn;
			}
			grain.m_known = true;
			return grain;
		}

		vec3 rough_normal(const vec3& normal, const s_grain& grain, const s_image& map, double u, double v) {
			const auto around = taps(map, u, v);
			const double x = picture_value(around, 0) * 2. - 1., y = picture_value(around, 1) * 2. - 1.;
			const double z = std::sqrt((std::max)(1. - x * x - y * y, 0.));
			const auto across = flattened(grain.m_across, normal), down = flattened(grain.m_down, normal);
			const double a = std::sqrt(dot(across, across)), b = std::sqrt(dot(down, down));
			if (!(a > 1e-12) || !(b > 1e-12))
				return normal;
			vec3 result;
			for (size_t i = 0; i < 3; ++i)
				result[i] = normal[i] * z + across[i] / a * x + down[i] / b * y;
			result = normalized(result);
			return result[2] > 0. ? result : normal;
		}

		// spreads partial cover over the samples of a pixel, so that the order of the triangles does not matter
		bool is_covered(double alpha, uint32_t column, uint32_t row, uint32_t layer) {
			static_assert(samples == 4);
			constexpr uint32_t order[16]{ 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
			const auto step = (order[row % samples * samples + column % samples] + 7 * (layer % 16)) % 16;
			return alpha * 16. > step + .5;
		}

		class c_figure {
		public:
			c_figure(std::span<const s_card_part> parts, uint32_t side) : m_side(side), m_canvas(side * samples) {
				collect(parts);
			}

			// a framing of its own, for the turned view: the same extent at every yaw
			c_figure(std::span<const s_card_part> parts, uint32_t side, double extent, double center_x, double center_y)
				: m_side(side), m_canvas(side * samples), m_extent(extent), m_center_x(center_x), m_center_y(center_y) {
				collect(parts);
			}

			s_image draw() const {
				s_image card{ m_side, m_side, {} };
				card.m_pixels.resize(size_t{ m_side } * m_side);
				if (m_triangles.empty())
					return card;
				static_assert(strip % samples == 0);
				in_parallel((m_canvas + strip - 1) / strip, 0, {}, [&](size_t i) { draw_strip(static_cast<uint32_t>(i) * strip, card); });
				return card;
			}

		private:
			void collect(std::span<const s_card_part> parts) {
				double low[2]{ largest_coordinate, largest_coordinate }, high[2]{ -largest_coordinate, -largest_coordinate };
				for (const auto& part : parts)
					for (size_t i = 0; i + 2 < part.m_indices.size(); i += 3) {
						const std::array<uint32_t, 3> corners{ part.m_indices[i], part.m_indices[i + 1], part.m_indices[i + 2] };
						if (!std::ranges::all_of(corners, [&](uint32_t each) { return each < part.m_positions.size() && is_usable(part.m_positions[each]); }))
							continue;
						m_triangles.push_back({ &part, corners, 0, 0, static_cast<uint32_t>(&part - parts.data()) });
						m_overlays |= m_triangles.back().is_overlay();
						for (const uint32_t each : corners)
							for (size_t axis = 0; axis < 2; ++axis) {
								low[axis] = (std::min)(low[axis], static_cast<double>(part.m_positions[each][axis]));
								high[axis] = (std::max)(high[axis], static_cast<double>(part.m_positions[each][axis]));
							}
					}
				const double size = m_extent > 0. ? m_extent : m_triangles.empty() ? 0. : (std::max)(high[0] - low[0], high[1] - low[1]);
				if (size < 1e-6) {
					m_triangles.clear();
					return;
				}
				m_view = { m_extent > 0. ? m_center_x : (low[0] + high[0]) / 2., m_extent > 0. ? m_center_y : (low[1] + high[1]) / 2.,
					m_canvas * (1. - 2. * border) / size, m_canvas / 2. };

				uint64_t work = 0;
				for (size_t i = 0; i < m_triangles.size(); ++i) {
					auto& triangle = m_triangles[i];
					double x[2]{ static_cast<double>(m_canvas), 0. }, y[2]{ static_cast<double>(m_canvas), 0. };
					for (const uint32_t each : triangle.m_indices) {
						const auto& position = triangle.m_part->m_positions[each];
						x[0] = (std::min)(x[0], m_view.x(position[0]));
						x[1] = (std::max)(x[1], m_view.x(position[0]));
						y[0] = (std::min)(y[0], m_view.y(position[1]));
						y[1] = (std::max)(y[1], m_view.y(position[1]));
					}
					triangle.m_first_row = clamped(y[0]);
					triangle.m_last_row = clamped(y[1]);
					work += (static_cast<uint64_t>(x[1] - x[0]) + 1) * (triangle.m_last_row - triangle.m_first_row + 1);
					if (work > most_work) {
						m_triangles.resize(i);
						break;
					}
				}
			}

			uint32_t clamped(double value) const {
				return static_cast<uint32_t>((std::min)((std::max)(value, 0.), m_canvas - 1.));
			}

			s_corner corner(const s_triangle& triangle, size_t i) const {
				const auto& part = *triangle.m_part;
				const uint32_t index = triangle.m_indices[i];
				const auto position = widened(part.m_positions[index]);
				s_corner result{ m_view.x(position[0]), m_view.y(position[1]), position[2] };
				if (part.m_normals.size() == part.m_positions.size() && is_usable(part.m_normals[index]))
					result.m_normal = widened(part.m_normals[index]);
				if (part.m_uvs.size() == part.m_positions.size()) {
					result.m_u = part.m_uvs[index][0];
					result.m_v = part.m_uvs[index][1];
				}
				return result;
			}

			struct s_sample {
				double m_depth = -std::numeric_limits<double>::infinity();
				std::array<float, 3> m_light{};
			};

			void draw_strip(uint32_t first_row, s_image& card) const {
				std::vector<s_sample> pixels(size_t{ m_canvas } * strip);
				for (const bool overlays : { false, true }) {
					if (overlays && !m_overlays)
						break;
					for (const auto& triangle : m_triangles) {
						if (triangle.m_last_row < first_row || triangle.m_first_row >= first_row + strip || (m_overlays && triangle.is_overlay() != overlays))
							continue;
						draw_triangle(triangle, first_row, pixels);
					}
				}
				const auto& curve = srgb_curve();
				for (uint32_t row = 0; row < strip / samples && first_row / samples + row < m_side; ++row)
					for (uint32_t column = 0; column < m_side; ++column) {
						vec3 sum{};
						int hits = 0;
						for (uint32_t i = 0; i < samples * samples; ++i) {
							const auto& sample = pixels[size_t{ row * samples + i / samples } * m_canvas + column * samples + i % samples];
							if (!std::isfinite(sample.m_depth))
								continue;
							++hits;
							for (size_t c = 0; c < 3; ++c)
								sum[c] += sample.m_light[c];
						}
						if (!hits)
							continue;
						auto& pixel = card.m_pixels[size_t{ first_row / samples + row } * m_side + column];
						for (size_t c = 0; c < 3; ++c)
							pixel[c] = curve.to_byte(sum[c] / hits);
						pixel[3] = round_to_byte(static_cast<double>(hits) / (samples * samples));
					}
			}

			void draw_triangle(const s_triangle& triangle, uint32_t first_row, std::vector<s_sample>& pixels) const {
				const std::array<s_corner, 3> at{ corner(triangle, 0), corner(triangle, 1), corner(triangle, 2) };
				const double area = (at[1].m_x - at[0].m_x) * (at[2].m_y - at[0].m_y) - (at[2].m_x - at[0].m_x) * (at[1].m_y - at[0].m_y);
				if (std::abs(area) < 1e-9)
					return;
				const auto& part = *triangle.m_part;
				const auto* const surface = part.m_surface;
				if (surface && surface->m_one_sided && area > 0.) // y runs down here
					return;
				const auto grain = grain_of(part, triangle.m_indices);
				const uint32_t left = clamped((std::min)({ at[0].m_x, at[1].m_x, at[2].m_x })), right = clamped((std::max)({ at[0].m_x, at[1].m_x, at[2].m_x }));
				for (uint32_t row = (std::max)(triangle.m_first_row, first_row); row <= (std::min)(triangle.m_last_row, first_row + strip - 1); ++row)
					for (uint32_t column = left; column <= right; ++column) {
						const double x = column + .5, y = row + .5;
						const double a = ((at[1].m_x - x) * (at[2].m_y - y) - (at[2].m_x - x) * (at[1].m_y - y)) / area;
						const double b = ((at[2].m_x - x) * (at[0].m_y - y) - (at[0].m_x - x) * (at[2].m_y - y)) / area;
						const double c = 1. - a - b;
						if (a < 0. || b < 0. || c < 0.)
							continue;
						auto& pixel = pixels[size_t{ row - first_row } * m_canvas + column];
						const double depth = a * at[0].m_depth + b * at[1].m_depth + c * at[2].m_depth;
						if (depth <= pixel.m_depth)
							continue;
						const double u = a * at[0].m_u + b * at[1].m_u + c * at[2].m_u, v = a * at[0].m_v + b * at[1].m_v + c * at[2].m_v;
						double alpha = 1.;
						if (surface) {
							if (is_usable(part, part.m_picture) && is_near(u, v))
								alpha = picture_value(taps(*part.m_picture, u, v), 3);
							if (surface->m_blend == s_surface::blend::cutout && alpha < surface->m_cutoff)
								continue;
							alpha *= surface->m_opacity;
							if (surface->m_blend == s_surface::blend::sheer && !is_covered(alpha, column, row, triangle.m_layer))
								continue;
							if (triangle.is_overlay()) {
								if (std::isfinite(pixel.m_depth))
									overlay(part, u, v, alpha, pixel);
								continue;
							}
						}
						pixel.m_depth = depth;
						vec3 normal;
						for (size_t i = 0; i < 3; ++i)
							normal[i] = a * at[0].m_normal[i] + b * at[1].m_normal[i] + c * at[2].m_normal[i];
						normal = normalized(normal);
						if (normal[2] < 0.) // the inside of cloth
							normal = { -normal[0], -normal[1], -normal[2] };
						if (grain.m_known && is_near(u, v))
							normal = rough_normal(normal, grain, *surface->m_normal, u, v);
						auto light = surface && surface->m_unlit && is_usable(part, part.m_picture) && is_near(u, v)
							? picture_light(taps(*part.m_picture, u, v)) : shade(part, normal, u, v);
						if (surface && surface->m_gain != 1.f)
							for (auto& each : light)
								each = (std::min)(each * surface->m_gain, 1.);
						for (size_t i = 0; i < 3; ++i)
							pixel.m_light[i] = static_cast<float>(light[i]);
					}
			}

			static void overlay(const s_card_part& part, double u, double v, double alpha, s_sample& pixel) {
				if (!is_usable(part, part.m_picture) || !is_near(u, v))
					return;
				const auto light = picture_light(taps(*part.m_picture, u, v));
				const bool multiplied = part.m_surface->m_blend == s_surface::blend::multiplied;
				for (size_t i = 0; i < 3; ++i) {
					const double behind = pixel.m_light[i];
					pixel.m_light[i] = static_cast<float>(multiplied ? behind * light[i] : (std::min)(behind + light[i] * alpha, 1.));
				}
			}

			uint32_t m_side, m_canvas;
			std::vector<s_triangle> m_triangles;
			bool m_overlays = false;
			s_view m_view;
			double m_extent = 0., m_center_x = 0., m_center_y = 0.; // 0: the framing is computed from the parts
		};
	}

	s_image draw_card(std::span<const s_card_part> parts, uint32_t side) {
		side = (std::min)((std::max)(side, 1u), 4096u);
		return c_figure(parts, side).draw();
	}

	s_image draw_card(std::span<const s_card_part> parts, uint32_t side, float yaw, float pitch) {
		side = (std::min)((std::max)(side, 1u), 4096u);
		if (yaw == 0.f && pitch == 0.f)
			return c_figure(parts, side).draw();
		constexpr double pi = std::numbers::pi;
		const double ya = static_cast<double>(yaw) * pi / 180., pa = static_cast<double>(std::clamp(pitch, -60.f, 60.f)) * pi / 180.;
		const double cy = std::cos(ya), sy = std::sin(ya), cp = std::cos(pa), sp = std::sin(pa);

		// the bounds in the figure's own space, over the corners that are drawn
		double low[3]{ largest_coordinate, largest_coordinate, largest_coordinate }, high[3]{ -largest_coordinate, -largest_coordinate, -largest_coordinate };
		for (const auto& part : parts)
			for (size_t i = 0; i + 2 < part.m_indices.size(); i += 3)
				for (size_t k = 0; k < 3; ++k) {
					const uint32_t index = part.m_indices[i + k];
					if (index >= part.m_positions.size() || !is_usable(part.m_positions[index]))
						continue;
					for (size_t axis = 0; axis < 3; ++axis) {
						low[axis] = (std::min)(low[axis], static_cast<double>(part.m_positions[index][axis]));
						high[axis] = (std::max)(high[axis], static_cast<double>(part.m_positions[index][axis]));
					}
				}
		const double center[3]{ (low[0] + high[0]) / 2., (low[1] + high[1]) / 2., (low[2] + high[2]) / 2. };
		const double across = (std::max)(high[0] - low[0], high[2] - low[2]); // the same at every yaw
		const double upright = (high[1] - low[1]) * std::abs(cp) + across * std::abs(sp);
		const double extent = (std::max)({ across, upright, 1e-6 });

		const auto turn = [&](double x, double y, double z) {
			const double x1 = x * cy + z * sy, z1 = z * cy - x * sy;
			return std::array<float, 3>{ static_cast<float>(x1), static_cast<float>(y * cp - z1 * sp), static_cast<float>(y * sp + z1 * cp) };
		};
		size_t total = 0, total_normals = 0;
		for (const auto& part : parts) {
			total += part.m_positions.size();
			total_normals += part.m_normals.size();
		}
		std::vector<std::array<float, 3>> positions, normals;
		positions.reserve(total);
		normals.reserve(total_normals);
		std::vector<s_card_part> turned;
		turned.reserve(parts.size());
		for (const auto& part : parts) {
			const size_t first = positions.size(), first_normal = normals.size();
			for (const auto& a : part.m_positions)
				positions.push_back(turn(a[0] - center[0], a[1] - center[1], a[2] - center[2]));
			for (const auto& a : part.m_normals)
				normals.push_back(turn(a[0], a[1], a[2]));
			turned.push_back({ std::span(positions).subspan(first, part.m_positions.size()), std::span(normals).subspan(first_normal, part.m_normals.size()),
				part.m_uvs, part.m_indices, part.m_picture, part.m_surface });
		}
		return c_figure(turned, side, extent, 0., 0.).draw();
	}
}
