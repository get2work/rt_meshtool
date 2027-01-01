// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/model_body.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <numeric>
#include <set>

#include "core/build/guard.h"
#include "core/image/parallel.h"
#include "core/mod/ini.h"
#include "core/sp/cooked_geometry.h"
#include "core/sp/model_decimate.h"
#include "core/sp/model_mesh.h"
#include "core/sp/model_rig.h"
#include "core/sp/model_skin.h"

namespace rt_meshtool::sp {
	namespace {
		constexpr size_t most_vertices = 250000; // the game's own bodies have about 50000
		constexpr size_t block = 512;            // vertices for one step of a thread
		constexpr size_t least_vertices = 64;    // of a LOD
		constexpr double rain_size = 408;        // centimetres for one unit of the second UV set on the game's bodies, rain drops use it
		constexpr double largest_position = 100000;
		constexpr std::array<uint8_t, 4> unpainted{ 127, 255, 255, 127 }; // vertex colour of the game where nothing was painted

		[[noreturn]] void refuse(const std::string& why) {
			throw c_data_error(problem_kind::not_supported, why);
		}

		void check_stop(std::stop_token cancel) {
			if (cancel.stop_requested())
				throw s_cancelled{};
		}

		void in_blocks(size_t count, std::stop_token cancel, const auto& work) {
			if (!in_parallel((count + block - 1) / block, 0, cancel, [&](size_t i) { work(i * block, (std::min)(count, (i + 1) * block)); }))
				throw s_cancelled{};
		}

		// the vertices of one slot in the game's reference pose
		struct s_shape {
			triangle_list m_triangles;
			std::vector<vec3> m_positions, m_normals;
			std::vector<std::array<double, 4>> m_tangents;
			std::vector<std::vector<std::array<double, 2>>> m_uvs; // one list for each channel
			std::vector<std::array<uint8_t, 4>> m_colors;
			std::vector<std::array<uint16_t, 4>> m_bones;
			std::vector<std::array<uint8_t, 4>> m_weights;

			template <typename fn>
			void each_list(const fn& work) {
				work(m_positions);
				work(m_normals);
				work(m_tangents);
				for (auto& uvs : m_uvs)
					work(uvs);
				work(m_colors);
				work(m_bones);
				work(m_weights);
			}

			// only vertices that these triangles use, in their old order
			s_shape with(const triangle_list& triangles) const {
				std::vector<uint32_t> number(m_positions.size());
				for (const auto& t : triangles)
					for (const auto v : t)
						number[v] = 1;
				s_shape result = *this;
				result.each_list([&](auto& list) {
					size_t kept = 0;
					for (size_t i = 0; i < number.size(); ++i)
						if (number[i])
							list[kept++] = list[i];
					list.resize(kept);
				});
				uint32_t next = 0;
				for (auto& each : number)
					each = each ? next++ : 0;
				result.m_triangles = triangles;
				for (auto& t : result.m_triangles)
					for (auto& v : t)
						v = number[v];
				return result;
			}

			void append(s_shape& more) {
				const auto first = static_cast<uint32_t>(m_positions.size());
				for (const auto& t : more.m_triangles)
					m_triangles.push_back({ t[0] + first, t[1] + first, t[2] + first });
				const auto join = [](auto& to, const auto& from) { to.insert(to.end(), from.begin(), from.end()); };
				join(m_positions, more.m_positions);
				join(m_normals, more.m_normals);
				join(m_tangents, more.m_tangents);
				m_uvs.resize((std::max)(m_uvs.size(), more.m_uvs.size()));
				for (size_t i = 0; i < more.m_uvs.size(); ++i)
					join(m_uvs[i], more.m_uvs[i]);
				join(m_colors, more.m_colors);
				join(m_bones, more.m_bones);
				join(m_weights, more.m_weights);
			}
		};
		using shapes = std::map<uint32_t, s_shape>; // of each slot

		// shared by all vertices in one place, larger triangles count more
		std::vector<vec3> surface_normals(const std::vector<vec3>& positions, const triangle_list& triangles) {
			auto low = positions.front(), high = low;
			for (const auto& p : positions)
				for (size_t c = 0; c < 3; ++c) {
					low[c] = (std::min)(low[c], p[c]);
					high[c] = (std::max)(high[c], p[c]);
				}
			const double step = (std::max)({ high[0], high[1], high[2] }) - (std::min)({ low[0], low[1], low[2] });
			std::vector<vec3> scaled;
			for (const auto& p : positions)
				scaled.push_back(p * (1 / (step * 1e-6 + 1e-12) / 1e4)); // places_of rounds to 1/10000
			const auto place = places_of(scaled);
			std::vector<vec3> sums(positions.size());
			for (const auto& t : triangles) {
				const auto& a = positions[t[0]];
				const auto face = cross(positions[t[1]] - a, positions[t[2]] - a);
				for (const auto v : t)
					sums[place[v]] = sums[place[v]] + face;
			}
			std::vector<vec3> result;
			for (const auto each : place)
				result.push_back(sums[each] * (1 / (std::max)(length(sums[each]), 1e-20)));
			return result;
		}

		// along +u, and the sign that makes cross(normal, tangent) point along +v in the game's space
		std::vector<std::array<double, 4>> surface_tangents(const s_shape& shape, const triangle_list& triangles) {
			const auto& [all, positions, normals, tangents, uvs, colors, bones, weights] = shape;
			std::vector<vec3> along(positions.size()), down(positions.size());
			for (const auto& t : triangles) {
				const auto e = positions[t[1]] - positions[t[0]], f = positions[t[2]] - positions[t[0]];
				const auto &a = uvs[0][t[0]], &b = uvs[0][t[1]], &c = uvs[0][t[2]];
				const double du = b[0] - a[0], dv = b[1] - a[1], gu = c[0] - a[0], gv = c[1] - a[1];
				const double turn = du * gv - gu * dv < 0 ? -1 : 1;
				const auto u = (e * gv - f * dv) * turn, v = (f * du - e * gu) * turn;
				for (const auto i : t) {
					along[i] = along[i] + u;
					down[i] = down[i] + v;
				}
			}
			std::vector<std::array<double, 4>> result;
			for (size_t i = 0; i < positions.size(); ++i) {
				const auto& n = normals[i];
				auto t = along[i] - n * dot(along[i], n);
				if (length(t) <= 1e-12)
					t = cross(n, std::abs(n[2]) < .9 ? vec3{ 0, 0, 1 } : vec3{ 1, 0, 0 });
				t = unit(t);
				result.push_back({ t[0], t[1], t[2], dot(cross(n, t), down[i]) < 0 ? -1. : 1. });
			}
			return result;
		}

		/*
		* @brief The four strongest bones, in bytes that add up to 255.
		* @param row - weight on each bone.
		* @return The share that is lost.
		*/
		double limit(const std::vector<double>& row, std::array<uint16_t, 4>& bones, std::array<uint8_t, 4>& weights) {
			struct s_influence {
				uint32_t m_bone = 0;
				double m_weight = 0;
				int m_whole = 0;
			};
			std::array<s_influence, 4> best{};
			double all = 0;
			for (uint32_t i = 0; i < row.size(); ++i) {
				if (!(row[i] > 0))
					continue;
				all += row[i];
				const s_influence next{ i, static_cast<float>(row[i]) }; // so that noise in the last bits decides no tie
				const auto place = std::ranges::find_if(best, [&](const auto& each) { return next.m_weight > each.m_weight; });
				if (place == best.end())
					continue;
				std::shift_right(place, best.end(), 1);
				*place = next;
			}
			double total = 0;
			for (const auto& each : best)
				total += each.m_weight;
			if (!(total > 0)) { // hangs on nothing: on the root
				best = {};
				best[0].m_weight = total = all = 1;
			}
			int left = 255;
			std::array<size_t, 4> order{ 0, 1, 2, 3 };
			std::array<double, 4> rest{};
			for (size_t i = 0; i < 4; ++i) {
				const double exact = best[i].m_weight / total * 255;
				best[i].m_whole = static_cast<int>(std::floor(exact));
				rest[i] = exact - best[i].m_whole;
				left -= best[i].m_whole;
			}
			std::ranges::stable_sort(order, std::greater{}, [&](size_t i) { return rest[i]; });
			for (int i = 0; i < left; ++i)
				++best[order[static_cast<size_t>(i) % 4]].m_whole;
			std::ranges::stable_sort(best, std::greater{}, &s_influence::m_whole);
			for (size_t i = 0; i < 4; ++i) {
				weights[i] = static_cast<uint8_t>(best[i].m_whole);
				bones[i] = static_cast<uint16_t>(best[i].m_whole ? best[i].m_bone : 0);
			}
			return 1 - total / all;
		}

		// the file uses the game's bone names in the game's reference pose
		bool is_own_skeleton(const s_model_source& source, const s_game_skeleton& skeleton) {
			for (const auto& bone : source.m_bones) {
				const auto found = skeleton.find(bone.m_name);
				if (!found)
					return false;
				const auto& at = bone.m_bind.m_move;
				const auto& there = skeleton.m_joints[*found];
				if (std::abs(at[0] * 100 - there[0]) >= .05 || std::abs(at[2] * 100 - there[1]) >= .05 || std::abs(at[1] * 100 - there[2]) >= .05)
					return false;
			}
			return true;
		}

		// how firmly cloth sits on the hips: 1 at its upper edge, 0 from a quarter of its length down
		std::vector<double> waistband(const std::vector<vec3>& positions, const std::vector<double>& loose) {
			double low = HUGE_VAL, high = -HUGE_VAL;
			for (const double least : { .5, 0. }) {
				for (size_t i = 0; i < positions.size(); ++i)
					if (loose[i] > least) {
						low = (std::min)(low, positions[i][2]);
						high = (std::max)(high, positions[i][2]);
					}
				if (high >= low)
					break;
			}
			std::vector<double> result;
			for (const auto& p : positions) {
				const double t = std::clamp((high - p[2]) / (std::max)(.25 * (high - low), 1e-6), 0., 1.);
				result.push_back(1 - t * t * (3 - 2 * t));
			}
			return result;
		}

		void check_size(const s_model_source& source) {
			if (source.m_parts.empty() || source.m_bones.empty() || source.m_options.m_lods.empty())
				refuse("the model has no triangles on a skeleton");
			if (source.m_materials.size() > source.m_most_materials)
				refuse_materials(source, source.m_most_materials);
			size_t count = 0;
			for (const auto& part : source.m_parts)
				count += part.m_positions.size();
			if (count > most_vertices)
				refuse("the model has " + std::to_string(count) + " vertices, more than " + std::to_string(most_vertices) + "; simplify it first");
		}

		struct s_lost {
			double m_sum = 0, m_most = 0;
			size_t m_count = 0;
		};

		class c_builder {
		public:
			c_builder(const s_model_source& source, byte_view reference, std::stop_token cancel) : m_source(source), m_mesh(reference), m_cancel(cancel) {}

			s_cooked_package build(s_body_report& report) {
				fill_lods(placed(report));
				check_stop(m_cancel);

				s_cooked_package result{ m_mesh.package(), m_mesh.to_package(), {} };
				check_stop(m_cancel);
				read_cooked_geometry(byte_view(result.m_bytes), m_cancel); // another reader than the one above has to understand it
				for (const auto& lod : c_cooked_mesh(result.m_bytes).m_lods)
					report.m_lods.emplace_back(static_cast<uint32_t>(lod.m_positions.size()), static_cast<uint32_t>(lod.m_indices.size() / 3));
				return result;
			}

			void check(s_body_report& report) {
				const auto made = placed(report);
				check_stop(m_cancel);
				// what holds for all vertices holds for fewer. if even the first LOD gets fewer, only building it tells
				if (m_source.m_options.m_lods.front() >= 1)
					fill_lod(m_mesh.m_lods.front(), made);
			}

		private:
			// everything up to the LODs, and nearly every reason to refuse a model
			shapes placed(s_body_report& report) {
				std::vector<std::string> names;
				for (const auto& slot : m_mesh.m_slots)
					names.push_back(slot.m_text);
				const auto assigned = assign_slots(m_source, names);
				report = {};
				for (size_t i = 0; i < names.size(); ++i)
					report.m_slots.push_back({ names[i], m_mesh.m_slots[i].m_package, assigned[i], assigned[i] && is_skin(*assigned[i]) });
				for (uint32_t i = 0; i < assigned.size(); ++i)
					if (assigned[i])
						m_slot_of[*assigned[i]] = i;

				report.m_own_skeleton = is_own_skeleton(m_source, m_mesh.skeleton());
				auto made = report.m_own_skeleton ? taken_over() : fitted(report);
				if (made.empty())
					refuse("nothing of the model is left for the body");
				report.m_weight_lost = m_lost.m_count ? m_lost.m_sum / static_cast<double>(m_lost.m_count) : 0;
				report.m_most_weight_lost = m_lost.m_most;
				return made;
			}

			bool is_skin(uint32_t material) const {
				const auto& name = m_source.m_materials[material].m_name;
				const auto& options = m_source.m_options;
				if (!options.m_guess_skin)
					return std::ranges::find(options.m_skin, name) != options.m_skin.end();
				return std::ranges::find_if(m_source.m_materials, [](const auto& each) { return named_skin(each.m_name); }) - m_source.m_materials.begin() == material;
			}

			std::vector<vec3> normals_of(const s_source_part& part) const {
				auto normals = part.m_normals;
				if (normals.empty() || std::ranges::any_of(normals, [](const vec3& n) { return length(n) < .5; })) {
					const auto made = surface_normals(part.m_positions, part.m_triangles);
					normals.resize(made.size());
					for (size_t i = 0; i < made.size(); ++i)
						if (length(normals[i]) < .5)
							normals[i] = length(made[i]) < .5 ? vec3{ 0, 1, 0 } : made[i];
				}
				return normals;
			}

			// bone by bone, nothing is fitted
			shapes taken_over() {
				const auto& skeleton = m_mesh.skeleton();
				std::vector<uint32_t> table;
				for (const auto& bone : m_source.m_bones)
					table.push_back(skeleton.at(bone.m_name));
				shapes result;
				for (const auto& part : m_source.m_parts) {
					s_shape shape;
					const auto turned = [](const vec3& v) { return vec3{ v[0], v[2], v[1] }; };
					for (const auto& p : part.m_positions)
						shape.m_positions.push_back(turned(p) * 100);
					for (const auto& n : normals_of(part))
						shape.m_normals.push_back(turned(n));
					for (const auto& t : part.m_tangents)
						shape.m_tangents.push_back({ t[0], t[2], t[1], t[3] });
					shape.m_uvs.assign(part.m_uvs.begin(), part.m_uvs.begin() + static_cast<ptrdiff_t>((std::min)(part.m_uvs.size(), channels())));
					shape.m_colors = part.m_colors;
					weigh(shape, [&](size_t i, std::vector<double>& row) {
						for (size_t k = i * part.m_influences; k < (i + 1) * part.m_influences; ++k)
							row[table[part.m_joints[k]]] += part.m_weights[k];
					});
					finish(part, std::move(shape), part.m_triangles, result);
				}
				return result;
			}

			shapes fitted(s_body_report& report) {
				auto source = m_source; // with normals everywhere
				for (auto& part : source.m_parts)
					part.m_normals = normals_of(part);
				double ground = HUGE_VAL;
				for (const auto& p : m_mesh.m_lods.front().m_positions)
					ground = (std::min)(ground, double{ p[2] });
				const c_rig_fit fit(source, m_mesh.skeleton(), ground);
				report.m_scale = fit.scale();
				for (const auto& role : fit.roles())
					report.m_bones[role.m_name] = source.m_bones[role.m_bone].m_name;
				check_stop(m_cancel);
				const c_skin_example example(m_mesh);
				shapes result;
				for (size_t i = 0; i < source.m_parts.size(); ++i) {
					const auto& part = source.m_parts[i];
					const auto count = part.m_positions.size();
					c_rig_fit::s_placed placed;
					placed.m_positions.resize(count);
					placed.m_normals.resize(count);
					placed.m_tangents.resize(part.m_tangents.size());
					in_blocks(count, m_cancel, [&](size_t first, size_t end) { fit.place(i, first, end - first, placed); });
					for (const auto& p : placed.m_positions)
						if (!(length(p) < largest_position))
							refuse("the bind pose of the model cannot be brought onto the game's skeleton");
					s_shape shape;
					shape.m_positions = std::move(placed.m_positions);
					shape.m_normals = std::move(placed.m_normals);
					shape.m_tangents = std::move(placed.m_tangents);
					if (!part.m_uvs.empty())
						shape.m_uvs.push_back(part.m_uvs.front());
					weigh_fitted(shape, fit, example, i);

					auto triangles = part.m_triangles;
					if (!source.m_options.m_keep_head) {
						const auto head = static_cast<size_t>(std::ranges::find(fit.roles(), "head", &c_rig_fit::s_role::m_name) - fit.roles().begin());
						const auto on_head = [&](uint32_t v) { return fit.weights(i)[v * fit.roles().size() + head] > .5; };
						report.m_head_triangles += static_cast<uint32_t>(std::erase_if(triangles, [&](const auto& t) { return on_head(t[0]) && on_head(t[1]) && on_head(t[2]); }));
					}
					finish(part, std::move(shape), triangles, result);
				}
				return result;
			}

			void weigh_fitted(s_shape& shape, const c_rig_fit& fit, const c_skin_example& example, size_t part) {
				const auto& roles = fit.roles();
				std::vector<double> loose(shape.m_positions.size());
				if (example.has_skirt())
					loose = fit.loose_weights(part);
				if (std::ranges::any_of(loose, [](double w) { return w > 0; })) {
					const auto firm = waistband(shape.m_positions, loose);
					for (size_t i = 0; i < loose.size(); ++i)
						loose[i] *= 1 - firm[i];
				}
				std::vector<std::pair<std::string, std::vector<size_t>>> mains; // roles that share one of the game's bones
				for (size_t i = 0; i < roles.size(); ++i) {
					auto found = std::ranges::find(mains, roles[i].m_game, &std::pair<std::string, std::vector<size_t>>::first);
					if (found == mains.end())
						found = mains.insert(mains.end(), { roles[i].m_game, {} });
					found->second.push_back(i);
				}
				weigh(shape, [&](size_t i, std::vector<double>& row) {
					const auto& point = shape.m_positions[i];
					const auto* weights = fit.weights(part).data() + i * roles.size();
					if (loose[i] > 0)
						example.share_skirt(point, loose[i], row);
					for (const auto& [bone, members] : mains) {
						double weight = 0;
						for (const auto member : members)
							weight += weights[member];
						if (bone == "pelvis")
							weight = (std::max)(weight - loose[i], 0.);
						if (weight > 0)
							example.share(bone, point, weight, row);
					}
				});
			}

			template <typename fn>
			void weigh(s_shape& shape, const fn& fill) {
				const auto count = shape.m_positions.size();
				shape.m_bones.resize(count);
				shape.m_weights.resize(count);
				std::vector<double> lost(count);
				in_blocks(count, m_cancel, [&](size_t first, size_t end) {
					std::vector<double> row(m_mesh.skeleton().m_names.size());
					for (size_t i = first; i < end; ++i) {
						std::ranges::fill(row, 0.);
						fill(i, row);
						lost[i] = limit(row, shape.m_bones[i], shape.m_weights[i]);
					}
				});
				for (const double each : lost) {
					m_lost.m_sum += each;
					m_lost.m_most = (std::max)(m_lost.m_most, each);
				}
				m_lost.m_count += count;
			}

			// of the LOD with the most UV sets, each takes as many of them as it has
			size_t channels() const { return std::ranges::max_element(m_mesh.m_lods, {}, &s_mesh_lod::m_channels)->m_channels; }

			// what the file does not say, then into the slot of its material
			void finish(const s_source_part& part, s_shape shape, triangle_list triangles, shapes& result) const {
				const auto count = shape.m_positions.size();
				if (shape.m_uvs.empty())
					shape.m_uvs.emplace_back(count);
				if (shape.m_uvs.size() < channels()) {
					const double factor = density(shape, part.m_triangles) / rain_size;
					auto next = shape.m_uvs.front();
					for (auto& uv : next)
						uv = { uv[0] * factor, uv[1] * factor };
					shape.m_uvs.resize(channels(), next);
				}
				if (shape.m_tangents.empty())
					shape.m_tangents = surface_tangents(shape, part.m_triangles);
				if (shape.m_colors.empty())
					shape.m_colors.assign(count, unpainted);
				std::erase_if(triangles, [](const auto& t) { return t[0] == t[1] || t[1] == t[2] || t[0] == t[2]; });
				if (triangles.empty())
					return;
				shape = shape.with(triangles);
				result[m_slot_of.at(part.m_material)].append(shape);
			}

			// centimetres for one unit of the first UV set, as the engine measures it. 1 UV to 1 if there is none
			static double density(const s_shape& shape, const triangle_list& triangles) {
				std::vector<std::pair<double, double>> sizes; // and weight
				for (const auto& t : triangles) {
					const auto& p = shape.m_positions;
					const auto& uv = shape.m_uvs.front();
					const double area = length(cross(p[t[1]] - p[t[0]], p[t[2]] - p[t[0]]));
					const double flat = std::abs((uv[t[1]][0] - uv[t[0]][0]) * (uv[t[2]][1] - uv[t[0]][1]) - (uv[t[1]][1] - uv[t[0]][1]) * (uv[t[2]][0] - uv[t[0]][0]));
					if (area > 1e-8 && flat > 1e-8)
						sizes.emplace_back(std::sqrt(area / flat), std::sqrt(area));
				}
				std::ranges::stable_sort(sizes, {}, &std::pair<double, double>::first);
				const auto cut = static_cast<size_t>(.1 * static_cast<double>(sizes.size()));
				double sum = 0, weight = 0;
				for (size_t i = cut; i < sizes.size() - cut; ++i) {
					sum += sizes[i].first * sizes[i].second;
					weight += sizes[i].second;
				}
				return weight > 0 ? sum / weight : rain_size;
			}

			void fill_lods(const shapes& made) {
				s_shape whole;
				std::vector<std::pair<uint32_t, uint32_t>> ends; // slot, first vertex behind it
				for (const auto& [slot, shape] : made) {
					auto copy = shape;
					whole.append(copy);
					ends.emplace_back(slot, static_cast<uint32_t>(whole.m_positions.size()));
				}
				const auto& shares = m_source.m_options.m_lods;
				const auto count = whole.m_positions.size();
				const auto target = [&](size_t level) {
					const double share = shares[(std::min)(level, shares.size() - 1)];
					return share >= 1 ? count : (std::max)(static_cast<size_t>(static_cast<double>(count) * share), least_vertices);
				};
				std::vector<size_t> targets;
				for (size_t i = 0; i < m_mesh.m_lods.size(); ++i)
					if (target(i) < count)
						targets.push_back(target(i));
				std::ranges::sort(targets, std::greater{});
				targets.erase(std::unique(targets.begin(), targets.end()), targets.end());

				std::vector<vec3> stored; // the places that the package will have
				for (const auto& p : whole.m_positions)
					stored.push_back({ static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2]) });
				const auto fewer = targets.empty() ? std::vector<triangle_list>() : fewer_triangles(stored, whole.m_normals, whole.m_triangles, targets, m_cancel);
				for (size_t i = 0; i < m_mesh.m_lods.size(); ++i) {
					check_stop(m_cancel);
					if (target(i) >= count) {
						fill_lod(m_mesh.m_lods[i], made);
						continue;
					}
					const auto& left = fewer[static_cast<size_t>(std::ranges::find(targets, target(i)) - targets.begin())];
					shapes level;
					uint32_t first = 0;
					for (const auto& [slot, end] : ends) {
						triangle_list own;
						for (const auto& t : left)
							if (t[0] >= first && t[0] < end)
								own.push_back({ t[0] - first, t[1] - first, t[2] - first });
						if (!own.empty())
							level.emplace(slot, made.at(slot).with(own));
						first = end;
					}
					fill_lod(m_mesh.m_lods[i], level.empty() ? made : level);
				}
			}

			// all geometry of one LOD. what the sections say about drawing is kept for each slot
			void fill_lod(s_mesh_lod& lod, const shapes& made) const {
				const auto old = lod.m_sections;
				const auto& parents = m_mesh.skeleton().m_parents;
				std::set<uint16_t> used;
				lod.m_sections.clear();
				lod.m_indices.clear();
				lod.m_positions.clear();
				lod.m_tangents.clear();
				lod.m_uvs.clear();
				lod.m_weights.clear();
				lod.m_colors.clear();
				for (const auto& [slot, shape] : made) {
					const auto same = std::ranges::find(old, slot, &s_mesh_section::m_slot);
					auto section = same == old.end() ? old.front() : *same;
					section.m_slot = static_cast<uint16_t>(slot);
					section.m_first_index = static_cast<uint32_t>(lod.m_indices.size());
					section.m_triangles = static_cast<uint32_t>(shape.m_triangles.size());
					section.m_first_vertex = static_cast<uint32_t>(lod.m_positions.size());
					section.m_vertices = static_cast<uint32_t>(shape.m_positions.size());
					std::set<uint16_t> bones;
					section.m_influences = 0;
					for (size_t i = 0; i < shape.m_bones.size(); ++i) {
						uint32_t count = 0;
						for (size_t k = 0; k < 4; ++k)
							if (shape.m_weights[i][k]) {
								bones.insert(shape.m_bones[i][k]);
								++count;
							}
						section.m_influences = (std::max)(section.m_influences, count);
					}
					if (bones.size() > 256)
						refuse("slot " + std::to_string(slot) + " uses " + std::to_string(bones.size()) + " bones, the game can use 256");
					section.m_bones.assign(bones.begin(), bones.end());
					add_vertices(lod, section, shape);
					lod.m_sections.push_back(std::move(section));
					used.merge(bones);
				}
				for (const auto bone : std::vector(used.begin(), used.end()))
					for (auto i = static_cast<int32_t>(bone); i >= 0; i = parents[static_cast<size_t>(i)])
						used.insert(static_cast<uint16_t>(i));
				lod.m_used_bones.assign(used.begin(), used.end());
				used.insert(lod.m_needed_bones.begin(), lod.m_needed_bones.end()); // weapon, face and hair hang on bones without any skin
				lod.m_needed_bones.assign(used.begin(), used.end());
			}

			void add_vertices(s_mesh_lod& lod, s_mesh_section& section, const s_shape& shape) const {
				for (const auto& t : shape.m_triangles)
					for (const auto v : t)
						lod.m_indices.push_back(section.m_first_vertex + v);
				const auto packed = [](double value) { return static_cast<int8_t>(std::clamp(std::nearbyint(value * 127), -127., 127.)); };
				std::vector<std::array<float, 3>> positions;
				for (size_t i = 0; i < shape.m_positions.size(); ++i) {
					const auto& p = shape.m_positions[i];
					const auto& t = shape.m_tangents[i];
					const auto n = length(shape.m_normals[i]) < .5 ? vec3{ 0, 0, 1 } : shape.m_normals[i];
					positions.push_back({ static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2]) });
					lod.m_tangents.push_back({ packed(t[0]), packed(t[1]), packed(t[2]), 127, packed(n[0]), packed(n[1]), packed(n[2]), packed(t[3]) });
					for (size_t k = 0; k < lod.m_channels; ++k)
						lod.m_uvs.push_back({ stored_uv(shape.m_uvs[k][i][0], lod.m_full_uvs), stored_uv(shape.m_uvs[k][i][1], lod.m_full_uvs) });
					auto& row = lod.m_weights.emplace_back();
					for (size_t k = 0; k < 4; ++k) {
						if (shape.m_weights[i][k])
							row[k] = static_cast<uint8_t>(std::ranges::lower_bound(section.m_bones, shape.m_bones[i][k]) - section.m_bones.begin());
						row[4 + k] = shape.m_weights[i][k];
					}
					if (m_mesh.m_colors)
						lod.m_colors.push_back(shape.m_colors[i]);
				}
				find_twins(section, positions);
				lod.m_positions.insert(lod.m_positions.end(), positions.begin(), positions.end());
			}

			// vertices in exactly the same place, the game smooths recomputed tangents over them
			static void find_twins(s_mesh_section& section, const std::vector<std::array<float, 3>>& positions) {
				std::vector<uint32_t> order(positions.size());
				std::iota(order.begin(), order.end(), 0);
				std::ranges::stable_sort(order, {}, [&](uint32_t i) { return positions[i]; });
				std::vector<std::span<const uint32_t>> groups(positions.size());
				for (size_t i = 0, end; i < order.size(); i = end) {
					for (end = i + 1; end < order.size() && positions[order[end]] == positions[order[i]];)
						++end;
					for (size_t k = i; k < end; ++k)
						groups[order[k]] = std::span(order).subspan(i, end - i);
				}
				section.m_twins.clear();
				section.m_twin_ranges.assign(positions.size(), {});
				size_t most = 0;
				for (const auto& group : groups)
					most += group.size() - 1;
				if (most > most_twins)
					refuse("the model has too many vertices in one place");
				if (!most) {
					section.m_twins.push_back(0);
					return;
				}
				for (uint32_t i = 0; i < groups.size(); ++i) {
					section.m_twin_ranges[i] = { static_cast<uint32_t>(groups[i].size() - 1), static_cast<uint32_t>(section.m_twins.size()) };
					std::ranges::copy_if(groups[i], std::back_inserter(section.m_twins), [&](uint32_t other) { return other != i; });
				}
			}

			static constexpr size_t most_twins = 4 << 20;

			const s_model_source& m_source;
			c_cooked_mesh m_mesh;
			std::stop_token m_cancel;
			std::map<uint32_t, uint32_t> m_slot_of; // of each material
			s_lost m_lost;
		};
	}

	std::vector<std::optional<uint32_t>> assign_slots(const s_model_source& source, const std::vector<std::string>& slots) {
		const auto& [bones, chosen, skin, guess, keep_head, lods] = source.m_options;
		std::vector<size_t> sizes(source.m_materials.size());
		for (const auto& part : source.m_parts)
			sizes.at(part.m_material) += part.m_triangles.size();
		std::vector<std::optional<uint32_t>> result(slots.size());
		std::vector<uint8_t> placed(sizes.size());
		const auto named = [&](const std::string& name) {
			const auto found = std::ranges::find(source.m_materials, name, &s_source_material::m_name);
			if (found == source.m_materials.end())
				refuse("the options name the material " + shortened(name) + ", which the model does not use");
			return static_cast<uint32_t>(found - source.m_materials.begin());
		};
		const auto put = [&](uint32_t material, size_t slot) {
			if (result[slot])
				refuse("two materials were sent to slot " + std::to_string(slot) + "; each needs its own");
			result[slot] = material;
			placed[material] = true;
		};
		for (const auto& [name, slot] : chosen) {
			if (slot >= slots.size())
				refuse("material " + shortened(name) + " was sent to slot " + std::to_string(slot) + ", the body has slots 0 to " + std::to_string(slots.size() - 1));
			put(named(name), slot);
		}
		for (uint32_t i = 0; i < placed.size(); ++i)
			if (const auto same = std::ranges::find(slots, source.m_materials[i].m_name); !placed[i] && same != slots.end() && !result[static_cast<size_t>(same - slots.begin())])
				put(i, static_cast<size_t>(same - slots.begin()));
		std::optional<uint32_t> body_skin;
		for (const auto& name : skin)
			if (const auto material = named(name); !body_skin)
				body_skin = material;
		for (uint32_t i = 0; guess && !body_skin && i < placed.size(); ++i)
			if (named_skin(source.m_materials[i].m_name))
				body_skin = i;
		const auto skin_slot = std::ranges::find_if(slots, named_skin);
		if (body_skin && !placed[*body_skin] && skin_slot != slots.end() && !result[static_cast<size_t>(skin_slot - slots.begin())])
			put(*body_skin, static_cast<size_t>(skin_slot - slots.begin()));

		std::vector<uint32_t> order;
		for (uint32_t i = 0; i < placed.size(); ++i)
			if (!placed[i])
				order.push_back(i);
		std::ranges::stable_sort(order, std::greater{}, [&](uint32_t i) { return sizes[i]; });
		for (const auto material : order) {
			const auto free = std::ranges::find(result, std::nullopt);
			if (free == result.end())
				refuse_materials(source, slots.size());
			put(material, static_cast<size_t>(free - result.begin()));
		}
		return result;
	}

	void check_body(const s_model_source& source, byte_view reference, std::stop_token cancel, s_body_report* report) {
		check_stop(cancel);
		check_size(source);
		s_body_report unused;
		if (!reference.empty())
			c_builder(source, reference, cancel).check(report ? *report : unused);
		else if (std::ranges::find(source.m_bones, "pelvis", &s_source_bone::m_name) == source.m_bones.end())
			find_roles(source); // the game's own skeleton needs no recognising, and may be a part of it
	}

	s_cooked_package build_body(const s_model_source& source, byte_view reference, std::stop_token cancel, s_body_report* report) {
		check_stop(cancel);
		check_size(source);
		s_body_report unused;
		return c_builder(source, reference, cancel).build(report ? *report : unused);
	}
}
