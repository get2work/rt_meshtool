// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/image/packing.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <numeric>
#include <tuple>
#include <utility>

#pragma fp_contract (off)

namespace rt_meshtool {
	namespace {
		using uv = std::array<double, 2>;
		using corners = std::array<uv, 3>;

		constexpr uint32_t scale_steps = 8;     // a source can get as small as one of them
		constexpr double one_tile = 1. + 1. / 256;
		constexpr uint64_t most_work = 1ull << 34; // some seconds. a real mod needs a hundredth
		constexpr uint64_t most_pass = most_work / 16; // for all triangles once, which is done for each size and margin

		struct s_margin {
			uint32_t m_pixels; // around each triangle: so many levels as it can be halved do not mix with a neighbour
			bool m_cut;        // not beyond the edge of the source, where even the mod's own picture goes on with something else
		};
		constexpr s_margin margins[] = { { 32, false }, { 16, false }, { 8, false }, { 4, false }, { 8, true } };
		constexpr s_margin smallest_margin{ 4, false };

		// a broken file can hold anything
		uv usable(const std::array<float, 2>& at) {
			const auto number = [](float each) { return each > -1e6f && each < 1e6f ? static_cast<double>(each) : 0.; };
			return { number(at[0]), number(at[1]) };
		}

		uv read_uv(const s_drawn_mesh& mesh, uint32_t vertex, uint32_t set) { return usable(mesh.m_uvs[size_t{ vertex } * mesh.m_uv_sets + set]); }

		// rows of bits
		class c_bits {
		public:
			c_bits(size_t width, size_t height) : m_width(width), m_height(height), m_words((width + 63) / 64), m_bits(m_words * height) {}

			size_t width() const { return m_width; }
			size_t height() const { return m_height; }
			size_t words() const { return m_words; }
			const uint64_t* row(size_t y) const { return &m_bits[y * m_words]; }
			bool get(size_t x, size_t y) const { return m_bits[y * m_words + x / 64] >> (x % 64) & 1; }

			void set(size_t from, size_t to, size_t y) {
				auto* const row = &m_bits[y * m_words];
				for (size_t word = from / 64; word * 64 < to; ++word) {
					const size_t low = word * 64 < from ? from % 64 : 0, high = (std::min)(to - word * 64, size_t{ 64 });
					row[word] |= (high == 64 ? ~0ull : (1ull << high) - 1) & ~((1ull << low) - 1);
				}
			}

			// a picture that repeats
			void set_around(int64_t from, int64_t to, int64_t y) {
				const auto width = static_cast<int64_t>(m_width), height = static_cast<int64_t>(m_height);
				const auto row = static_cast<size_t>((y % height + height) % height);
				if (to - from >= width)
					return set(0, m_width, row);
				const auto first = static_cast<size_t>((from % width + width) % width), last = first + static_cast<size_t>(to - from);
				set(first, (std::min)(last, m_width), row);
				if (last > m_width)
					set(0, last - m_width, row);
			}

			size_t count() const {
				return std::accumulate(m_bits.begin(), m_bits.end(), size_t{ 0 }, [](size_t sum, uint64_t word) { return sum + static_cast<size_t>(std::popcount(word)); });
			}

		private:
			size_t m_width, m_height, m_words;
			std::vector<uint64_t> m_bits;
		};

		// a broken or odd mesh can ask for any amount of work. it is counted and not timed, so that every pc gives the same answer
		class c_work {
		public:
			explicit c_work(std::stop_token cancel) : m_cancel(std::move(cancel)) {}

			// a step is about a nanosecond. false: stop
			bool spend(uint64_t steps) {
				m_left -= (std::min)(m_left, steps);
				return m_left && !m_cancel.stop_requested();
			}
			// before a pass: what is too much is not even begun
			bool allows(uint64_t steps) {
				if (steps > most_pass)
					m_left = 0;
				return m_left != 0;
			}
			bool is_used_up() const { return !m_left; }

		private:
			uint64_t m_left = most_work;
			std::stop_token m_cancel;
		};

		constexpr uint64_t row_steps = 32; // of one row in for_cells

		uint64_t steps_of(const corners& at, double margin, double unit) {
			const auto [low, high] = std::minmax({ at[0][1], at[1][1], at[2][1] });
			return (static_cast<uint64_t>((high - low + 2. * margin) / unit) + 2) * row_steps;
		}

		/*
		* @param at - in pixels.
		* @param add - called with a row of cells and the first and the last + 1 of its cells that lie nearer than margin to the triangle.
		*/
		template <typename function>
		void for_cells(const corners& at, double margin, double unit, const function& add) {
			const auto [low, high] = std::minmax({ at[0][1], at[1][1], at[2][1] });
			const auto first = static_cast<int64_t>(std::floor((low - margin) / unit)), last = static_cast<int64_t>(std::floor((high + margin) / unit));
			for (int64_t row = first; row <= last; ++row) {
				const double top = static_cast<double>(row) * unit - margin, bottom = static_cast<double>(row + 1) * unit + margin;
				double left = std::numeric_limits<double>::infinity(), right = -left;
				const auto include = [&](double x) {
					left = (std::min)(left, x);
					right = (std::max)(right, x);
				};
				for (size_t i = 0; i < 3; ++i) {
					const auto &a = at[i], &b = at[(i + 1) % 3];
					if (a[1] >= top && a[1] <= bottom)
						include(a[0]);
					for (const double line : { top, bottom })
						if ((a[1] < line) != (b[1] < line))
							include(a[0] + (b[0] - a[0]) * ((line - a[1]) / (b[1] - a[1])));
				}
				if (left <= right)
					add(row, static_cast<int64_t>(std::floor((left - margin) / unit)), static_cast<int64_t>(std::floor((right + margin) / unit)) + 1);
			}
		}

		struct s_run {
			uint32_t m_row = 0, m_from = 0, m_to = 0;
		};

		// something that moves as a whole, in cells
		struct s_piece {
			size_t m_source = 0;
			int64_t m_x = 0, m_y = 0; // of its box in the source, which repeats
			uint32_t m_width = 0, m_height = 0;
			std::vector<s_run> m_runs;
			size_t m_cells = 0;
		};

		// for each y all x at once: a bit of blocked says that the piece hits something if its box starts there
		std::optional<std::array<uint32_t, 2>> find_place(const c_bits& used, const s_piece& piece, c_work& work) {
			if (piece.m_width > used.width() || piece.m_height > used.height())
				return std::nullopt;
			auto runs = piece.m_runs;
			std::ranges::stable_sort(runs, std::greater{}, [](const s_run& run) { return run.m_to - run.m_from; });
			const size_t words = used.words(), places = used.width() - piece.m_width + 1;
			std::vector<uint64_t> blocked(words), wide(words);
			const auto merge_shifted = [words](std::vector<uint64_t>& to, const std::vector<uint64_t>& from, size_t shift) {
				const size_t whole = shift / 64, part = shift % 64;
				for (size_t i = 0; i + whole < words; ++i) // upwards: also right when both are the same
					to[i] |= from[i + whole] >> part | (part && i + whole + 1 < words ? from[i + whole + 1] << (64 - part) : 0);
			};
			for (uint32_t y = 0; y + piece.m_height <= used.height(); ++y) {
				std::ranges::fill(blocked, 0);
				const auto free_place = [&]() -> std::optional<uint32_t> {
					for (size_t i = 0; i * 64 < places; ++i)
						if (~blocked[i]) {
							const size_t x = i * 64 + static_cast<size_t>(std::countr_one(blocked[i]));
							return x < places ? std::optional(static_cast<uint32_t>(x)) : std::nullopt;
						}
					return std::nullopt;
				};
				bool full = false;
				uint64_t steps = words;
				for (size_t i = 0; i < runs.size() && !full; ++i) {
					const auto& run = runs[i];
					std::copy_n(used.row(y + run.m_row), words, wide.begin());
					for (uint32_t length = 1, all = run.m_to - run.m_from; length < all;) {
						const uint32_t more = (std::min)(length, all - length);
						merge_shifted(wide, wide, more);
						length += more;
						steps += words;
					}
					merge_shifted(blocked, wide, run.m_from);
					steps += 2 * words;
					full = i % 8 == 0 && !free_place();
				}
				if (!full)
					if (const auto x = free_place())
						return std::array{ *x, y };
				if (!work.spend(steps))
					return std::nullopt;
			}
			return std::nullopt;
		}

		class c_packer {
		public:
			c_packer(std::span<const s_drawn_mesh* const> meshes, std::span<const s_pack_part> parts, std::span<const s_pack_source> sources, const s_pack_fixed* fixed, uint32_t unit, std::stop_token cancel)
				: m_meshes(meshes), m_parts(parts), m_full(sources.begin(), sources.end()), m_sources(m_full), m_steps(sources.size(), scale_steps), m_fixed(fixed), m_unit(unit), m_cancel(cancel), m_work(std::move(cancel)) {
				collect();
			}

			std::optional<s_packing> run(pack_failure& failed, size_t& refused) {
				auto result = search(failed, refused);
				if (!result && m_work.is_used_up()) {
					const auto extent = [](const s_chip& chip) { return (std::max)(chip.m_high[0] - chip.m_low[0], chip.m_high[1] - chip.m_low[1]); };
					const auto widest = std::ranges::max_element(m_chips, {}, extent);
					const bool repeats = widest != m_chips.end() && extent(*widest) > one_tile;
					failed = repeats ? pack_failure::repeats : pack_failure::too_many_pieces;
					refused = repeats ? widest->m_source : 0;
				}
				return result;
			}

		private:
			static constexpr size_t no_base = s_packing::nothing;

			std::optional<s_packing> search(pack_failure& failed, size_t& refused) {
				for (const size_t base : bases())
					for (const auto& size : canvases(base))
						if (auto result = attempts(size, base))
							return result;

				if (m_cancel.stop_requested())
					return std::nullopt;
				if (const auto wide = std::ranges::find_if(m_chips, [&](const s_chip& chip) { return !fits(chip, m_full[chip.m_source], 1. / scale_steps); }); wide != m_chips.end()) {
					failed = pack_failure::repeats;
					refused = wide->m_source;
					return std::nullopt;
				}
				// a little smaller each time, always the one that takes the most room
				while (m_work.spend(1)) {
					const auto next = largest_source();
					if (!next) {
						failed = pack_failure::no_room;
						return std::nullopt;
					}
					--m_steps[*next];
					const auto scaled = [&](uint32_t side) { return (std::max)((side * m_steps[*next] / scale_steps + m_unit - 1) / m_unit, 1u) * m_unit; };
					m_sources[*next] = { scaled(m_full[*next].m_width), scaled(m_full[*next].m_height) };
					m_known.clear();
					const auto sizes = canvases(bases()[0]);
					for (const auto& size : sizes)
						if (size.m_width * size.m_height == sizes.back().m_width * sizes.back().m_height)
							if (auto result = attempts(size, no_base))
								return result;
				}
				return std::nullopt;
			}

			// triangles that hang together in the picture
			struct s_chip {
				size_t m_source = 0;
				uv m_tile{};         // how many whole pictures it lies beside the first one
				uv m_low{}, m_high{}; // without m_tile
			};
			struct s_triangle {
				size_t m_part = 0, m_number = 0; // of the part's shifts
				size_t m_chip = 0;
				corners m_at{};
			};

			void add_chip(size_t source, std::span<s_triangle> triangles) {
				s_chip chip{ source, {}, triangles[0].m_at[0], triangles[0].m_at[0] };
				for (const auto& triangle : triangles)
					for (const auto& corner : triangle.m_at)
						for (size_t axis = 0; axis < 2; ++axis) {
							chip.m_low[axis] = (std::min)(chip.m_low[axis], corner[axis]);
							chip.m_high[axis] = (std::max)(chip.m_high[axis], corner[axis]);
						}
				if (triangles.size() > 1 && (chip.m_high[0] - chip.m_low[0] > one_tile || chip.m_high[1] - chip.m_low[1] > one_tile)) {
					for (size_t i = 0; i < triangles.size(); ++i) // it repeats: each triangle is brought back alone
						add_chip(source, triangles.subspan(i, 1));
					return;
				}
				for (size_t axis = 0; axis < 2; ++axis) {
					chip.m_tile[axis] = std::floor((chip.m_low[axis] + chip.m_high[axis]) / 2.);
					chip.m_low[axis] -= chip.m_tile[axis];
					chip.m_high[axis] -= chip.m_tile[axis];
				}
				for (auto& triangle : triangles) {
					triangle.m_chip = m_chips.size();
					m_triangles.push_back(triangle);
				}
				m_chips.push_back(chip);
			}

			void collect() {
				for (size_t p = 0; p < m_parts.size(); ++p) {
					const auto& part = m_parts[p];
					const auto& mesh = *m_meshes[part.m_mesh];
					const auto& indices = mesh.m_sub_meshes[part.m_sub_mesh].m_indices;
					std::vector<uint32_t> parent(mesh.m_positions.size());
					std::iota(parent.begin(), parent.end(), 0u);
					const auto root = [&](uint32_t vertex) {
						while (parent[vertex] != vertex)
							vertex = parent[vertex] = parent[parent[vertex]];
						return vertex;
					};
					for (size_t i = 0; i + 2 < indices.size(); i += 3)
						for (size_t k = 1; k < 3; ++k)
							parent[root(indices[i])] = root(indices[i + k]);
					for (uint32_t set = 0; set < mesh.m_uv_sets; ++set) {
						if (set && !(part.m_sets >> set & 1))
							continue;
						std::vector<std::pair<uint32_t, s_triangle>> found;
						for (size_t i = 0; i + 2 < indices.size(); i += 3) {
							s_triangle triangle{ p, i / 3 * mesh.m_uv_sets + set };
							bool copy = set > 0;
							for (size_t k = 0; k < 3; ++k) {
								triangle.m_at[k] = read_uv(mesh, indices[i + k], set);
								copy &= triangle.m_at[k] == read_uv(mesh, indices[i + k], 0);
							}
							if (!copy) // else it goes with the first set
								found.emplace_back(root(indices[i]), triangle);
						}
						std::ranges::stable_sort(found, {}, &std::pair<uint32_t, s_triangle>::first);
						std::vector<s_triangle> chip;
						for (size_t i = 0; i < found.size(); ++i) {
							chip.push_back(found[i].second);
							if (i + 1 == found.size() || found[i + 1].first != found[i].first) {
								add_chip(part.m_source, chip);
								chip.clear();
							}
						}
					}
				}
			}

			// smallest first, and of two that are as large the one that is more like a square
			std::vector<s_pack_source> canvases(size_t base_source) const {
				const auto base = m_fixed ? s_pack_source{ m_fixed->m_width, m_fixed->m_height } : m_full[base_source];
				std::vector<s_pack_source> sizes;
				for (uint64_t width = base.m_width; width <= largest_shared_side; width *= 2)
					for (uint64_t height = base.m_height; height <= largest_shared_side && width * height <= largest_shared_pixels; height *= 2)
						sizes.push_back({ static_cast<uint32_t>(width), static_cast<uint32_t>(height) });
				if (sizes.empty())
					sizes.push_back(base);
				std::ranges::stable_sort(sizes, {}, [](const s_pack_source& size) { return std::pair(size.m_width * size.m_height, (std::max)(size.m_width, size.m_height)); });
				return sizes;
			}

			// the sources that can stay where they are: the largest one, else one that repeats, which then can go on with it
			std::vector<size_t> bases() const {
				if (m_fixed)
					return { no_base };
				std::vector<size_t> result{ 0 };
				for (size_t i = 1; i < m_full.size(); ++i)
					if (uint64_t{ m_full[i].m_width } * m_full[i].m_height > uint64_t{ m_full[result[0]].m_width } * m_full[result[0]].m_height)
						result[0] = i;
				for (const auto& chip : m_chips)
					if ((chip.m_high[0] - chip.m_low[0] > one_tile || chip.m_high[1] - chip.m_low[1] > one_tile) && std::ranges::find(result, chip.m_source) == result.end())
						result.push_back(chip.m_source);
				return result;
			}

			std::optional<size_t> largest_source() {
				std::vector<double> room(m_sources.size());
				for (const auto& piece : pieces(smallest_margin, false, no_base))
					room[piece.m_source] += static_cast<double>(piece.m_cells);
				for (const auto& chip : m_chips)
					if (!fits(chip))
						room[chip.m_source] = std::numeric_limits<double>::infinity();
				std::optional<size_t> best;
				for (size_t i = 0; i < room.size(); ++i)
					if (m_steps[i] > 1 && (!best || room[i] > room[*best]))
						best = i;
				return best;
			}

			static bool is_inside(const s_chip& chip) { return chip.m_low[0] >= 0. && chip.m_low[1] >= 0. && chip.m_high[0] <= 1. && chip.m_high[1] <= 1.; }

			static bool fits(const s_chip& chip, const s_pack_source& source, double scale) {
				return (chip.m_high[0] - chip.m_low[0]) * source.m_width * scale <= largest_shared_side && (chip.m_high[1] - chip.m_low[1]) * source.m_height * scale <= largest_shared_side;
			}
			bool fits(const s_chip& chip) const { return fits(chip, m_sources[chip.m_source], 1.); }

			corners in_pixels(const s_triangle& triangle, const uv& tile, double width, double height) const {
				auto at = triangle.m_at;
				for (auto& corner : at)
					corner = { (corner[0] - tile[0]) * width, (corner[1] - tile[1]) * height };
				return at;
			}

			/*
			* @param together - all of a source moves as it is, which takes the least room if its pieces lie close.
			* @return None if one does not fit into any picture.
			*/
			const std::vector<s_piece>& pieces(const s_margin& margin, bool together, size_t base) {
				const auto key = std::tuple(margin.m_pixels, margin.m_cut, together, base);
				if (const auto known = m_known.find(key); known != m_known.end())
					return known->second.m_pieces;
				auto& result = m_known[key];
				if (std::ranges::any_of(m_chips, [&](const s_chip& chip) { return chip.m_source != base && !fits(chip); }))
					return result.m_pieces;

				std::vector<size_t> parent(m_chips.size());
				std::iota(parent.begin(), parent.end(), size_t{ 0 });
				const auto root = [&](size_t chip) {
					while (parent[chip] != chip)
						chip = parent[chip] = parent[parent[chip]];
					return chip;
				};
				if (together) {
					std::vector<size_t> first(m_sources.size(), m_chips.size());
					for (size_t i = 0; i < m_chips.size(); ++i) {
						auto& known = first[m_chips[i].m_source];
						known = (std::min)(known, i);
						parent[i] = known;
					}
				} else if (!join_overlapping(parent, root, base)) {
					return result.m_pieces;
				}

				struct s_box {
					int64_t m_left = INT64_MAX, m_top = INT64_MAX, m_right = INT64_MIN, m_bottom = INT64_MIN;
				};
				std::vector<s_box> boxes(m_chips.size());
				const double pixels = margin.m_pixels, unit = m_unit;
				const auto steps_for = [&](const s_triangle& triangle) {
					const auto& chip = m_chips[triangle.m_chip];
					const auto& source = m_sources[chip.m_source];
					return chip.m_source == base ? 0 : 2 * steps_of(in_pixels(triangle, chip.m_tile, source.m_width, source.m_height), pixels, unit); // the boxes, then the cells
				};
				if (!m_work.allows(std::accumulate(m_triangles.begin(), m_triangles.end(), uint64_t{ 0 }, [&](uint64_t sum, const s_triangle& each) { return sum + steps_for(each); })))
					return result.m_pieces;
				const auto cells_of = [&](const s_triangle& triangle, const auto& add) {
					const auto& chip = m_chips[triangle.m_chip];
					const auto& source = m_sources[chip.m_source];
					const bool cut = margin.m_cut && is_inside(chip);
					const int64_t across = source.m_width / m_unit, down = source.m_height / m_unit;
					for_cells(in_pixels(triangle, chip.m_tile, source.m_width, source.m_height), pixels, unit, [&](int64_t row, int64_t from, int64_t to) {
						if (cut) {
							from = (std::max)(from, int64_t{ 0 });
							to = (std::min)(to, across);
							if (row < 0 || row >= down || from >= to)
								return;
						}
						add(row, from, to);
					});
				};
				for (const auto& triangle : m_triangles) {
					if (m_chips[triangle.m_chip].m_source == base)
						continue;
					if (!m_work.spend(steps_for(triangle)))
						return result.m_pieces;
					auto& box = boxes[root(triangle.m_chip)];
					cells_of(triangle, [&](int64_t row, int64_t from, int64_t to) {
						box = { (std::min)(box.m_left, from), (std::min)(box.m_top, row), (std::max)(box.m_right, to), (std::max)(box.m_bottom, row + 1) };
					});
				}
				std::vector<c_bits> masks;
				result.m_piece_of.assign(m_chips.size(), 0);
				std::vector<size_t> piece_of_root(m_chips.size(), m_chips.size());
				for (size_t i = 0; i < m_chips.size(); ++i) {
					if (m_chips[i].m_source == base)
						continue;
					auto& known = piece_of_root[root(i)];
					if (known == m_chips.size()) {
						const auto& box = boxes[root(i)];
						// together, two that lie far from each other can need more than any picture has
						const int64_t most = largest_shared_side / m_unit;
						if (box.m_right - box.m_left > most || box.m_bottom - box.m_top > most || !m_work.spend(static_cast<uint64_t>(4 * (box.m_right - box.m_left) * (box.m_bottom - box.m_top)))) {
							result.m_pieces.clear();
							return result.m_pieces;
						}
						known = result.m_pieces.size();
						result.m_pieces.push_back({ m_chips[i].m_source, box.m_left, box.m_top, static_cast<uint32_t>(box.m_right - box.m_left), static_cast<uint32_t>(box.m_bottom - box.m_top) });
						masks.emplace_back(result.m_pieces.back().m_width, result.m_pieces.back().m_height);
					}
					result.m_piece_of[i] = known;
				}
				for (const auto& triangle : m_triangles) {
					if (m_chips[triangle.m_chip].m_source == base)
						continue;
					const size_t number = result.m_piece_of[triangle.m_chip];
					const auto& piece = result.m_pieces[number];
					cells_of(triangle, [&](int64_t row, int64_t from, int64_t to) {
						masks[number].set(static_cast<size_t>(from - piece.m_x), static_cast<size_t>(to - piece.m_x), static_cast<size_t>(row - piece.m_y));
					});
				}
				for (size_t i = 0; i < masks.size(); ++i) {
					auto& piece = result.m_pieces[i];
					for (uint32_t y = 0; y < piece.m_height; ++y)
						for (uint32_t x = 0; x < piece.m_width; ++x) {
							if (!masks[i].get(x, y))
								continue;
							const uint32_t from = x;
							while (x < piece.m_width && masks[i].get(x, y))
								++x;
							piece.m_runs.push_back({ y, from, x });
							piece.m_cells += x - from;
						}
				}
				return result.m_pieces;
			}

			// chips that use the same cells become one piece, so those are copied once
			template <typename function>
			bool join_overlapping(std::vector<size_t>& parent, const function& root, size_t base) {
				struct s_owner {
					size_t m_chip = ~size_t{ 0 };
					int64_t m_x = 0, m_y = 0;
				};
				constexpr uint64_t cell_steps = 8;
				const auto steps_for = [&](const s_triangle& triangle) {
					const auto& chip = m_chips[triangle.m_chip];
					const auto& source = m_sources[chip.m_source];
					if (chip.m_source == base)
						return uint64_t{ 0 };
					const auto at = in_pixels(triangle, chip.m_tile, source.m_width, source.m_height);
					const auto [left, right] = std::minmax({ at[0][0], at[1][0], at[2][0] });
					const double area = std::fabs((at[1][0] - at[0][0]) * (at[2][1] - at[0][1]) - (at[2][0] - at[0][0]) * (at[1][1] - at[0][1])) / 2.;
					const auto cells = static_cast<uint64_t>(area / m_unit / m_unit + (right - left) / m_unit); // and one or two more in each row
					return steps_of(at, 0., m_unit) * 3 / 2 + cells * cell_steps;
				};
				if (!m_work.allows(std::accumulate(m_triangles.begin(), m_triangles.end(), uint64_t{ 0 }, [&](uint64_t sum, const s_triangle& each) { return sum + steps_for(each); })))
					return false;
				std::vector<std::vector<s_owner>> owners(m_sources.size());
				for (const auto& triangle : m_triangles) {
					const auto& chip = m_chips[triangle.m_chip];
					if (chip.m_source == base)
						continue;
					const auto& source = m_sources[chip.m_source];
					const int64_t across = source.m_width / m_unit, down = source.m_height / m_unit;
					auto& grid = owners[chip.m_source];
					grid.resize(static_cast<size_t>(across * down));
					if (!m_work.spend(steps_for(triangle)))
						return false;
					for_cells(in_pixels(triangle, chip.m_tile, source.m_width, source.m_height), 0., m_unit, [&](int64_t row, int64_t from, int64_t to) {
						for (int64_t x = from; x < to; ++x) {
							auto& owner = grid[static_cast<size_t>((row % down + down) % down * across + (x % across + across) % across)];
							if (owner.m_chip < m_chips.size() && owner.m_x == x && owner.m_y == row)
								parent[root(triangle.m_chip)] = root(owner.m_chip);
							else
								owner = { triangle.m_chip, x, row };
						}
					});
				}
				return true;
			}

			std::optional<s_packing> attempts(const s_pack_source& size, size_t base) {
				for (const auto& margin : margins) {
					std::optional<c_bits> kept;
					for (const bool together : { false, true })
						if (auto result = attempt(size, margin, together, base, kept))
							return result;
				}
				return std::nullopt;
			}

			/*
			* @brief The cells that nothing may move to.
			* @return Nothing if that is too much work.
			*/
			std::optional<c_bits> kept_cells(const s_pack_source& size, const s_margin& margin, size_t base) {
				const uint32_t down = size.m_height / m_unit;
				c_bits used(size.m_width / m_unit, down);
				struct s_kept {
					corners m_at;
					s_pack_source m_edge; // empty: also beyond it
				};
				std::vector<s_kept> all;
				if (base != no_base)
					for (const auto& triangle : m_triangles)
						if (const auto& chip = m_chips[triangle.m_chip]; chip.m_source == base) // brought back also where it stays in another tile: the texture repeats, and the edge is that of the first tile
							all.push_back({ in_pixels(triangle, chip.m_tile, m_sources[base].m_width, m_sources[base].m_height), margin.m_cut && is_inside(chip) ? m_sources[base] : s_pack_source{} });
				if (m_fixed)
					for (size_t i = 0; i + 2 < m_fixed->m_corners.size(); i += 3) {
						s_triangle triangle;
						for (size_t k = 0; k < 3; ++k)
							triangle.m_at[k] = usable(m_fixed->m_corners[i + k]);
						all.push_back({ in_pixels(triangle, {}, size.m_width, size.m_height), {} });
					}

				const auto is_tall = [&](const corners& at) { // too many rows to go through
					const auto [low, high] = std::minmax({ at[0][1], at[1][1], at[2][1] });
					return high - low > 16. * size.m_height;
				};
				const auto steps_for = [&](const s_kept& each) { return is_tall(each.m_at) ? down * row_steps : steps_of(each.m_at, margin.m_pixels, m_unit); };
				if (!m_work.allows(std::accumulate(all.begin(), all.end(), uint64_t{ 0 }, [&](uint64_t sum, const s_kept& each) { return sum + steps_for(each); })))
					return std::nullopt;
				for (const auto& each : all) {
					if (!m_work.spend(steps_for(each)))
						return std::nullopt;
					if (is_tall(each.m_at)) {
						const auto [left, right] = std::minmax({ each.m_at[0][0], each.m_at[1][0], each.m_at[2][0] });
						for (int64_t row = 0; row < down; ++row)
							used.set_around(static_cast<int64_t>(std::floor(left / m_unit)), static_cast<int64_t>(std::floor(right / m_unit)) + 1, row);
						continue;
					}
					for_cells(each.m_at, margin.m_pixels, m_unit, [&](int64_t row, int64_t from, int64_t to) {
						if (each.m_edge.m_width) {
							from = (std::max)(from, int64_t{ 0 });
							to = (std::min)(to, int64_t{ each.m_edge.m_width / m_unit });
							if (row < 0 || row >= int64_t{ each.m_edge.m_height / m_unit } || from >= to)
								return;
						}
						used.set_around(from, to, row);
					});
				}
				return used;
			}

			// known: from kept_cells for this size, margin and base, found by the first call
			std::optional<s_packing> attempt(const s_pack_source& size, const s_margin& margin, bool together, size_t base, std::optional<c_bits>& known) {
				if (!m_work.spend(1))
					return std::nullopt;
				const bool keep_base = base != no_base;
				const auto& all = pieces(margin, together, base);
				const auto& piece_of = m_known.at(std::tuple(margin.m_pixels, margin.m_cut, together, base)).m_piece_of;
				if (all.empty() && std::ranges::any_of(m_chips, [&](const s_chip& chip) { return chip.m_source != base; }))
					return std::nullopt;

				const uint32_t across = size.m_width / m_unit, down = size.m_height / m_unit;
				const bool same_size = keep_base && m_sources[base] == size;
				if (!known)
					known = kept_cells(size, margin, base);
				if (!known)
					return std::nullopt;
				const auto& kept = *known;
				auto used = kept;
				size_t wanted = used.count();
				for (const auto& piece : all)
					wanted += piece.m_cells;
				if (wanted > size_t{ across } * down)
					return std::nullopt;

				std::vector<size_t> order(all.size());
				std::iota(order.begin(), order.end(), size_t{ 0 });
				std::ranges::stable_sort(order, std::greater{}, [&](size_t i) { return uint64_t{ all[i].m_width } * all[i].m_height; });
				std::vector<std::array<uint32_t, 2>> places(all.size());
				for (const size_t i : order) {
					const auto place = find_place(used, all[i], m_work);
					if (!place)
						return std::nullopt;
					places[i] = *place;
					for (const auto& run : all[i].m_runs)
						used.set(run.m_from + (*place)[0], run.m_to + (*place)[0], run.m_row + (*place)[1]);
				}

				s_packing result{ size.m_width, size.m_height, m_unit, m_sources };
				result.m_cells.resize(size_t{ across } * down);
				const auto cell = [&](size_t x, size_t y) -> s_packing::s_cell& { return result.m_cells[y * across + x]; };
				const auto count = static_cast<uint32_t>(m_sources.size());
				if (m_fixed || keep_base) {
					const auto stays = m_fixed ? size : m_sources[base];
					const uint32_t own_across = stays.m_width / m_unit, own_down = stays.m_height / m_unit;
					for (uint32_t y = 0; y < down; ++y)
						for (uint32_t x = 0; x < across; ++x)
							if ((x < own_across && y < own_down) || kept.get(x, y))
								cell(x, y) = { m_fixed ? count : static_cast<uint32_t>(base), x % own_across, y % own_down };
				}
				for (size_t i = 0; i < all.size(); ++i) {
					const auto& source = m_sources[all[i].m_source];
					const int64_t own_across = source.m_width / m_unit, own_down = source.m_height / m_unit;
					for (const auto& run : all[i].m_runs)
						for (uint32_t x = run.m_from; x < run.m_to; ++x) {
							const int64_t from_x = all[i].m_x + x, from_y = all[i].m_y + run.m_row;
							cell(places[i][0] + x, places[i][1] + run.m_row) = { static_cast<uint32_t>(all[i].m_source), static_cast<uint32_t>((from_x % own_across + own_across) % own_across), static_cast<uint32_t>((from_y % own_down + own_down) % own_down) };
						}
				}

				for (const auto& part : m_parts) {
					const auto& mesh = *m_meshes[part.m_mesh];
					result.m_shifts.emplace_back(mesh.m_sub_meshes[part.m_sub_mesh].m_indices.size() / 3 * mesh.m_uv_sets, s_packing::s_shift{ INT64_MAX, 0 });
				}
				for (const auto& triangle : m_triangles) {
					const auto& chip = m_chips[triangle.m_chip];
					const auto& source = m_sources[chip.m_source];
					auto& shift = result.m_shifts[triangle.m_part][triangle.m_number];
					shift = { static_cast<int64_t>(-chip.m_tile[0] * source.m_width), static_cast<int64_t>(-chip.m_tile[1] * source.m_height) };
					if (chip.m_source == base) {
						if (same_size)
							shift = {};
						continue;
					}
					const size_t number = piece_of[triangle.m_chip];
					shift.m_x += (places[number][0] - all[number].m_x) * int64_t{ m_unit };
					shift.m_y += (places[number][1] - all[number].m_y) * int64_t{ m_unit };
				}
				// a set that is a copy of the first
				for (size_t p = 0; p < m_parts.size(); ++p) {
					const size_t sets = m_meshes[m_parts[p].m_mesh]->m_uv_sets;
					for (size_t i = 0; i < result.m_shifts[p].size(); ++i)
						if (result.m_shifts[p][i].m_x == INT64_MAX)
							result.m_shifts[p][i] = result.m_shifts[p][i / sets * sets];
				}
				return result;
			}

			struct s_pieces {
				std::vector<s_piece> m_pieces;
				std::vector<size_t> m_piece_of; // for each chip
			};

			const std::span<const s_drawn_mesh* const> m_meshes;
			const std::span<const s_pack_part> m_parts;
			const std::vector<s_pack_source> m_full;
			std::vector<s_pack_source> m_sources; // as they are scaled now
			std::vector<uint32_t> m_steps;
			const s_pack_fixed* const m_fixed;
			const uint32_t m_unit;
			const std::stop_token m_cancel;
			c_work m_work;
			std::vector<s_chip> m_chips;
			std::vector<s_triangle> m_triangles;
			std::map<std::tuple<uint32_t, bool, bool, size_t>, s_pieces> m_known; // for the present sizes
		};
	}

	std::optional<s_packing> pack(std::span<const s_drawn_mesh* const> meshes, std::span<const s_pack_part> parts, std::span<const s_pack_source> sources,
		const s_pack_fixed* fixed, uint32_t unit, std::stop_token cancel, pack_failure& failed, size_t& refused_source) {
		return c_packer(meshes, parts, sources, fixed, unit, std::move(cancel)).run(failed, refused_source);
	}

	void apply_packing(const s_packing& packing, std::span<s_drawn_mesh* const> meshes, std::span<const s_pack_part> parts) {
		using move = std::pair<size_t, std::vector<s_packing::s_shift>>; // the source, and for each set
		for (size_t m = 0; m < meshes.size(); ++m) {
			auto& mesh = *meshes[m];
			const size_t sets = mesh.m_uv_sets;
			constexpr size_t unused = ~size_t{ 0 }, stays = unused - 1;
			std::vector<size_t> owner(mesh.m_positions.size(), unused); // how a vertex was moved already: the number of the move, then a bit for each set that stays
			for (uint32_t i = 0; i < mesh.m_sub_meshes.size(); ++i)
				if (std::ranges::none_of(parts, [&](const s_pack_part& part) { return part.m_mesh == m && part.m_sub_mesh == i; }))
					for (const uint32_t index : mesh.m_sub_meshes[i].m_indices)
						owner[index] = stays;

			const auto before = mesh.m_uvs;
			std::map<move, size_t> moves;
			std::map<std::pair<uint32_t, size_t>, uint32_t> copies;
			for (size_t p = 0; p < parts.size(); ++p) {
				if (parts[p].m_mesh != m)
					continue;
				const auto& source = packing.m_sources[parts[p].m_source];
				auto& indices = mesh.m_sub_meshes[parts[p].m_sub_mesh].m_indices;
				for (size_t i = 0; i + 2 < indices.size(); i += 3) {
					const auto first = packing.m_shifts[p].begin() + static_cast<ptrdiff_t>(i / 3 * sets);
					const auto& [each, each_number] = *moves.try_emplace({ parts[p].m_source, { first, first + static_cast<ptrdiff_t>(sets) } }, moves.size()).first;
					for (size_t k = 0; k < 3; ++k) {
						const uint32_t old = indices[i + k];
						const auto stays_there = [&](size_t set) { return set && !(parts[p].m_sets >> set & 1) && before[old * sets + set] != before[old * sets]; };
						size_t number = each_number;
						for (size_t set = 0; set < sets; ++set)
							number = number * 2 + stays_there(set);
						if (owner[old] == number)
							continue;
						uint32_t place = old;
						if (owner[old] == unused) {
							owner[old] = number;
						} else {
							const auto [copy, added] = copies.try_emplace({ old, number }, static_cast<uint32_t>(mesh.m_positions.size()));
							indices[i + k] = place = copy->second;
							if (!added)
								continue;
							mesh.m_positions.push_back(s_position_vertex(mesh.m_positions[old]));
							mesh.m_blends.push_back(s_blend_vertex(mesh.m_blends[old]));
							mesh.m_colors.push_back(std::array<uint8_t, 4>(mesh.m_colors[old]));
							mesh.m_uvs.resize(mesh.m_uvs.size() + sets);
						}
						for (size_t set = 0; set < sets; ++set) {
							const auto& was = before[old * sets + set];
							auto& point = mesh.m_uvs[place * sets + set];
							point = was;
							if (stays_there(set))
								continue;
							const auto at = usable(was);
							point = { static_cast<float>((at[0] * source.m_width + static_cast<double>(each.second[set].m_x)) / packing.m_width), static_cast<float>((at[1] * source.m_height + static_cast<double>(each.second[set].m_y)) / packing.m_height) };
						}
					}
				}
			}
		}
	}

	std::optional<s_texture> packed_texture(const s_packing& packing, std::span<const s_texture* const> pictures, uint32_t shift, std::stop_token cancel) {
		std::vector<s_texture> scaled(pictures.size());
		std::vector<const s_texture*> used(pictures.begin(), pictures.end());
		s_texture result{ packing.m_width >> shift, packing.m_height >> shift };
		for (size_t i = 0; i < used.size(); ++i) {
			if (!used[i])
				continue;
			result.m_srgb = used[i]->m_srgb;
			const bool is_source = i < packing.m_sources.size();
			const uint32_t width = (is_source ? packing.m_sources[i].m_width : packing.m_width) >> shift, height = (is_source ? packing.m_sources[i].m_height : packing.m_height) >> shift;
			if (used[i]->m_width == width && used[i]->m_height == height)
				continue;
			const auto picture = resized(decode_bc7(used[i]->m_levels[0], used[i]->m_width, used[i]->m_height), width, height, used[i]->m_srgb);
			scaled[i] = { width, height, used[i]->m_srgb, { encode_bc7(picture, cancel) } };
			used[i] = &scaled[i];
			if (cancel.stop_requested())
				return std::nullopt;
		}

		// what is left takes over the nearest cell, so that the smaller levels mix in nothing foreign
		auto cells = packing.m_cells;
		const uint32_t across = packing.m_width / packing.m_unit, down = packing.m_height / packing.m_unit;
		std::vector<uint32_t> edge;
		for (uint32_t i = 0; i < cells.size(); ++i) {
			if (cells[i].m_source < used.size() && used[cells[i].m_source])
				edge.push_back(i);
			else
				cells[i] = {};
		}
		for (size_t i = 0; i < edge.size(); ++i) {
			const uint32_t x = edge[i] % across, y = edge[i] / across;
			const uint32_t beside[]{ y * across + (x + 1) % across, y * across + (x + across - 1) % across, (y + 1) % down * across + x, (y + down - 1) % down * across + x };
			for (const uint32_t next : beside)
				if (cells[next].m_source == s_packing::nothing) {
					cells[next] = cells[edge[i]];
					edge.push_back(next);
				}
		}

		const size_t blocks = (packing.m_unit >> shift) / 4, row_bytes = size_t{ result.m_width } / 4 * 16;
		auto& pixels = result.m_levels.emplace_back(static_cast<size_t>(bc7_size(result.m_width, result.m_height)));
		for (size_t i = 0; i < cells.size(); ++i) {
			if (cells[i].m_source == s_packing::nothing)
				continue;
			const auto& from = *used[cells[i].m_source];
			const size_t from_bytes = size_t{ from.m_width } / 4 * 16;
			for (size_t row = 0; row < blocks; ++row)
				std::memcpy(pixels.data() + (i / across * blocks + row) * row_bytes + i % across * blocks * 16,
					from.m_levels[0].data() + (cells[i].m_y * blocks + row) * from_bytes + cells[i].m_x * blocks * 16, blocks * 16);
		}
		return result;
	}
}
