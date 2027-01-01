// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/model_decimate.h"

#include <algorithm>
#include <functional>
#include <numeric>
#include <optional>
#include <queue>
#include <tuple>

#include "core/build/guard.h"

namespace rt_meshtool::sp {
	namespace {
		using quadric = std::array<double, 10>; // the upper half of a symmetric 4 x 4 matrix
		using corners = std::array<uint32_t, 3>;
		constexpr size_t most_around = 256; // triangles at one place. a busier one stays where it is, or it would take forever

		quadric sum(const quadric& a, const quadric& b) {
			quadric result;
			std::ranges::transform(a, b, result.begin(), std::plus{});
			return result;
		}

		double error_at(const quadric& k, const vec3& at) {
			const auto [x, y, z] = at;
			return k[0] * x * x + 2 * k[1] * x * y + 2 * k[2] * x * z + 2 * k[3] * x + k[4] * y * y + 2 * k[5] * y * z
				+ 2 * k[6] * y + k[7] * z * z + 2 * k[8] * z + k[9];
		}

		quadric plane(const vec3& normal, const vec3& point, double weight) {
			const auto [x, y, z] = normal;
			const double d = -dot(normal, point);
			quadric result{ x * x, x * y, x * z, x * d, y * y, y * z, y * d, z * z, z * d, d * d };
			for (auto& value : result)
				value *= weight;
			return result;
		}

		bool holds(const auto& list, uint32_t value) { return std::ranges::find(list, value) != list.end(); }

		void add(quadric& to, const quadric& more) { to = sum(to, more); }

		class c_collapse {
		public:
			c_collapse(std::span<const vec3> points, std::span<const vec3> normals, const triangle_list& triangles)
				: m_place(places_of(points)), m_normals(normals), m_vertex_uses(points.size()) {
				const size_t count = m_place.empty() ? 0 : *std::ranges::max_element(m_place) + size_t{ 1 };
				m_points.resize(count);
				for (size_t i = 0; i < points.size(); ++i)
					m_points[m_place[i]] = points[i];
				for (const auto& t : triangles)
					if (const auto p = placed(t); p[0] != p[1] && p[1] != p[2] && p[0] != p[2])
						m_triangles.push_back(t);
				m_gone.resize(m_triangles.size());
				m_around.resize(count);
				m_stamps.resize(count);
				for (uint32_t i = 0; i < m_triangles.size(); ++i)
					for (const auto v : m_triangles[i]) {
						m_around[m_place[v]].push_back(i);
						use(v);
					}
				measure();
			}

			void run(size_t target, std::stop_token cancel) {
				for (size_t step = 0; m_used > target && !m_queue.empty(); ++step) {
					if (step % 1024 == 0 && cancel.stop_requested())
						throw s_cancelled{};
					const auto [error, from, to, a, b] = m_queue.top();
					m_queue.pop();
					if (m_stamps[from] == a && m_stamps[to] == b && !m_around[from].empty())
						collapse(from, to);
				}
			}

			triangle_list left() const {
				triangle_list result;
				for (size_t i = 0; i < m_triangles.size(); ++i)
					if (!m_gone[i])
						result.push_back(m_triangles[i]);
				return result;
			}

		private:
			using s_step = std::tuple<double, uint32_t, uint32_t, uint32_t, uint32_t>; // error, from, to and their stamps

			corners placed(const corners& t) const { return { m_place[t[0]], m_place[t[1]], m_place[t[2]] }; }

			void use(uint32_t vertex) {
				if (!m_vertex_uses[vertex]++)
					++m_used;
			}
			void release(uint32_t vertex) {
				if (!--m_vertex_uses[vertex])
					--m_used;
			}

			// cross product of two sides. it points into the body, the game's winding is clockwise
			vec3 face(const corners& t) const {
				const auto& a = m_points[m_place[t[0]]];
				return cross(m_points[m_place[t[1]]] - a, m_points[m_place[t[2]]] - a);
			}

			void measure() {
				m_quadrics.resize(m_points.size());
				m_border.resize(m_points.size());
				std::vector<vec3> normals;
				std::vector<double> areas;
				for (const auto& t : m_triangles) {
					const auto n = face(t);
					areas.push_back(length(n));
					const double size = (std::max)(areas.back(), 1e-20);
					normals.push_back({ n[0] / size, n[1] / size, n[2] / size });
				}
				// corner by corner and not triangle by triangle: the order of a sum decides its last bit, and that decides between equal errors
				for (size_t k = 0; k < 3; ++k)
					for (size_t i = 0; i < m_triangles.size(); ++i)
						add(m_quadrics[m_place[m_triangles[i][k]]], plane(normals[i], m_points[m_place[m_triangles[i][0]]], areas[i]));

				struct s_edge {
					std::array<uint32_t, 2> m_key, m_ends;
					uint32_t m_triangle;
				};
				std::vector<s_edge> edges;
				for (size_t k = 0; k < 3; ++k)
					for (uint32_t i = 0; i < m_triangles.size(); ++i) {
						const auto p = placed(m_triangles[i]);
						const auto a = p[k], b = p[(k + 1) % 3];
						edges.push_back({ { (std::min)(a, b), (std::max)(a, b) }, { a, b }, i });
					}
				std::ranges::stable_sort(edges, {}, &s_edge::m_key);

				// a wall on each open edge keeps the border where it is
				std::vector<std::pair<s_edge, quadric>> walls;
				std::vector<std::array<uint32_t, 2>> ways;
				for (size_t i = 0, end; i < edges.size(); i = end) {
					for (end = i + 1; end < edges.size() && edges[end].m_key == edges[i].m_key;)
						++end;
					const auto& [key, ends, triangle] = edges[i];
					ways.push_back(key);
					ways.push_back({ key[1], key[0] });
					if (end != i + 1)
						continue;
					const auto& start = m_points[ends[0]];
					const auto wall = cross(m_points[ends[1]] - start, normals[triangle]);
					const double size = length(wall), divisor = (std::max)(size, 1e-20);
					walls.emplace_back(edges[i], plane({ wall[0] / divisor, wall[1] / divisor, wall[2] / divisor }, start, 10 * (size * size)));
				}
				for (size_t k = 0; k < 2; ++k)
					for (const auto& [edge, wall] : walls) {
						add(m_quadrics[edge.m_ends[k]], wall);
						m_border[edge.m_ends[k]] = true;
					}
				std::vector<s_step> steps;
				for (const auto& [from, to] : ways)
					steps.emplace_back(error_at(sum(m_quadrics[from], m_quadrics[to]), m_points[to]), from, to, 0, 0);
				m_queue = decltype(m_queue)(std::greater{}, std::move(steps));
			}

			std::vector<uint32_t> neighbours(uint32_t place) const {
				std::vector<uint32_t> result;
				for (const auto i : m_around[place])
					for (const auto v : m_triangles[i])
						if (m_place[v] != place)
							result.push_back(m_place[v]);
				std::ranges::sort(result);
				result.erase(std::unique(result.begin(), result.end()), result.end());
				return result;
			}

			void collapse(uint32_t from, uint32_t to) {
				if (m_around[from].size() > most_around || m_around[to].size() > most_around)
					return;
				std::vector<uint32_t> shared;
				std::ranges::copy_if(m_around[from], std::back_inserter(shared), [&](uint32_t i) { return holds(placed(m_triangles[i]), to); });
				if (shared.empty() || (m_border[from] && shared.size() != 1))
					return;
				std::vector<uint32_t> both;
				const auto a = neighbours(from), b = neighbours(to);
				std::ranges::set_intersection(a, b, std::back_inserter(both));
				if (both.size() != shared.size())
					return; // it would close a tunnel or a flap

				// which vertex takes over from which one. on a seam there are two and more at each place
				std::ranges::sort(shared);
				std::vector<std::pair<uint32_t, uint32_t>> heirs;
				const auto heir = [&](uint32_t vertex) {
					const auto found = std::ranges::find(heirs, vertex, &std::pair<uint32_t, uint32_t>::first);
					return found == heirs.end() ? std::nullopt : std::optional(found->second);
				};
				for (const auto i : shared) {
					const auto& t = m_triangles[i];
					const auto p = placed(t);
					const auto old = t[static_cast<size_t>(std::ranges::find(p, from) - p.begin())];
					if (!heir(old))
						heirs.emplace_back(old, t[static_cast<size_t>(std::ranges::find(p, to) - p.begin())]);
				}
				std::vector<std::pair<uint32_t, corners>> changed;
				for (const auto i : m_around[from]) {
					if (holds(shared, i))
						continue;
					auto t = m_triangles[i];
					for (auto& v : t)
						if (m_place[v] == from) {
							const auto next = heir(v);
							if (!next)
								return;
							v = *next;
						}
					if (!upright(m_triangles[i], t))
						return;
					changed.emplace_back(i, t);
				}

				for (const auto i : shared) {
					for (const auto v : m_triangles[i]) {
						std::erase(m_around[m_place[v]], i);
						release(v);
					}
					m_gone[i] = true;
				}
				for (const auto& [i, t] : changed) {
					std::ranges::for_each(t, [&](uint32_t v) { use(v); });
					std::ranges::for_each(m_triangles[i], [&](uint32_t v) { release(v); });
					m_triangles[i] = t;
					m_around[to].push_back(i);
				}
				m_around[from].clear();
				m_quadrics[to] = sum(m_quadrics[from], m_quadrics[to]);
				++m_stamps[from];
				++m_stamps[to];
				for (const auto near : neighbours(to)) {
					const auto k = sum(m_quadrics[near], m_quadrics[to]);
					m_queue.emplace(error_at(k, m_points[to]), near, to, m_stamps[near], m_stamps[to]);
					m_queue.emplace(error_at(k, m_points[near]), to, near, m_stamps[to], m_stamps[near]);
				}
			}

			// a triangle keeps its direction, against what it was and against the normals of its corners
			bool upright(const corners& old, const corners& now) const {
				const auto n = face(old), m = face(now);
				const double size = std::sqrt(dot(m, m));
				if (size < 1e-6 || dot(n, m) < 0.3 * size * std::sqrt(dot(n, n)))
					return false;
				return dot(m, m_normals[now[0]] + m_normals[now[1]] + m_normals[now[2]]) < 0;
			}

			std::vector<uint32_t> m_place; // of each vertex
			std::span<const vec3> m_normals;
			std::vector<uint32_t> m_vertex_uses;
			size_t m_used = 0;
			std::vector<vec3> m_points; // of each place
			std::vector<quadric> m_quadrics;
			std::vector<uint8_t> m_border;
			std::vector<std::vector<uint32_t>> m_around; // triangles at each place
			std::vector<uint32_t> m_stamps; // counts up when what was planned for a place is out of date
			triangle_list m_triangles;
			std::vector<uint8_t> m_gone;
			std::priority_queue<s_step, std::vector<s_step>, std::greater<>> m_queue;
		};
	}

	std::vector<uint32_t> places_of(std::span<const vec3> points) {
		std::vector<vec3> rounded;
		rounded.reserve(points.size());
		for (const auto& p : points)
			rounded.push_back({ std::nearbyint(p[0] * 1e4) / 1e4, std::nearbyint(p[1] * 1e4) / 1e4, std::nearbyint(p[2] * 1e4) / 1e4 });
		std::vector<uint32_t> order(points.size()), result(points.size());
		std::iota(order.begin(), order.end(), 0);
		std::ranges::sort(order, {}, [&](uint32_t i) -> const vec3& { return rounded[i]; });
		uint32_t place = 0;
		for (size_t i = 0; i < order.size(); ++i) {
			if (i && rounded[order[i]] != rounded[order[i - 1]])
				++place;
			result[order[i]] = place;
		}
		return result;
	}

	std::vector<triangle_list> fewer_triangles(std::span<const vec3> points, std::span<const vec3> normals, const triangle_list& triangles,
		std::span<const size_t> targets, std::stop_token cancel) {
		c_collapse work(points, normals, triangles);
		std::vector<triangle_list> result;
		for (const auto target : targets) {
			work.run(target, cancel);
			result.push_back(work.left());
		}
		return result;
	}
}
