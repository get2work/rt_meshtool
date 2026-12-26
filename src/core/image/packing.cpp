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
#include <unordered_map>
#include <utility>

#pragma fp_contract (off)

namespace rt_meshtool {
	namespace {
		using uv = std::array<double, 2>;
		using corners = std::array<uv, 3>;

		constexpr uint32_t scale_steps = 8;     // a source can get as small as one of them
		constexpr double one_tile = 1. + 1. / 256;
		constexpr uint64_t most_work = 1ull << 32; // some seconds. a real mod needs a tenth at most
		constexpr uint64_t most_pass = most_work / 4; // for all triangles once, which is done for each size and margin

		constexpr uint64_t most_runs = 1ull << 24;     // of the islands of one source, for the memory

		struct s_margin {
			uint32_t m_pixels; // around each triangle: so many levels as it can be halved do not mix with a neighbour
			bool m_cut;        // not beyond the edge of the source, where even the mod's own picture goes on with something else
		};
		constexpr s_margin margins[] = { { 32, false }, { 16, false }, { 8, false }, { 4, false }, { 8, true } };
		constexpr size_t smallest_margin = 3; // in margins

		// a broken file can hold anything
		uv usable(const std::array<float, 2>& at) {
			const auto number = [](float each) { return each > -1e6f && each < 1e6f ? static_cast<double>(each) : 0.; };
			return { number(at[0]), number(at[1]) };
		}

		uv read_uv(const s_drawn_mesh& mesh, uint32_t vertex, uint32_t set) { return usable(mesh.m_uvs[size_t{ vertex } * mesh.m_uv_sets + set]); }

		constexpr uint32_t fine = 4; // pixels of a cell in the masks. the units and the margins are multiples of it

		struct s_run {
			uint32_t m_row = 0, m_from = 0, m_to = 0;
		};

		// rows of bits
		class c_bits {
		public:
			c_bits() = default;
			c_bits(size_t width, size_t height) : m_width(width), m_height(height), m_words((width + 63) / 64), m_bits(m_words * height) {}

			size_t width() const { return m_width; }
			size_t height() const { return m_height; }
			size_t words() const { return m_words; }
			const uint64_t* row(size_t y) const { return m_bits.data() + y * m_words; }

			void set(size_t from, size_t to, size_t y) {
				auto* const row = m_bits.data() + y * m_words;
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

			// each cell becomes a square of this side, to the right and downwards. there has to be room for it
			void grow(size_t side) {
				for (size_t have = 1; have < side;) {
					const size_t more = (std::min)(have, side - have), whole = more / 64, part = more % 64;
					for (size_t y = 0; y < m_height; ++y) {
						auto* const row = m_bits.data() + y * m_words;
						for (size_t i = m_words; i-- > whole;)
							row[i] |= row[i - whole] << part | (part && i > whole ? row[i - whole - 1] >> (64 - part) : 0);
					}
					for (size_t i = m_bits.size(); i-- > more * m_words;)
						m_bits[i] |= m_bits[i - more * m_words];
					have += more;
				}
			}

			size_t count() const {
				return std::accumulate(m_bits.begin(), m_bits.end(), size_t{ 0 }, [](size_t sum, uint64_t word) { return sum + static_cast<size_t>(std::popcount(word)); });
			}

			// the first cell from x on that is set or free, else width
			size_t next(size_t x, size_t y, bool is_set) const {
				const auto* const words = row(y);
				for (size_t i = x / 64; i < m_words; ++i) {
					auto word = is_set ? words[i] : ~words[i];
					if (i == x / 64)
						word &= ~0ull << (x % 64);
					if (word)
						return (std::min)(i * 64 + static_cast<size_t>(std::countr_zero(word)), m_width);
				}
				return m_width;
			}

			template <typename function>
			void for_runs(const function& call) const {
				for (uint32_t y = 0; y < m_height; ++y)
					for (size_t from = next(0, y, true); from < m_width;) {
						const size_t to = next(from, y, false);
						call(s_run{ y, static_cast<uint32_t>(from), static_cast<uint32_t>(to) });
						from = next(to, y, true);
					}
			}

			uint32_t longest_gap(size_t y) const {
				size_t longest = 0;
				for (size_t from = next(0, y, false); from < m_width;) {
					const size_t to = next(from, y, true);
					longest = (std::max)(longest, to - from);
					from = next(to, y, false);
				}
				return static_cast<uint32_t>(longest);
			}

		private:
			size_t m_width = 0, m_height = 0, m_words = 0;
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
		constexpr uint64_t word_steps = 2;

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

		// something that moves as a whole, in cells
		struct s_piece {
			size_t m_first = 0;       // of its chips
			int64_t m_x = 0, m_y = 0; // of its box in the source, which repeats
			uint32_t m_width = 0, m_height = 0;
			std::vector<s_run> m_runs;       // the longest first
			std::vector<uint32_t> m_longest; // of the runs in each row
			size_t m_cells = 0;
			uint64_t m_shape = 0; // the same for two of the same shape
		};

		// what is taken in the new picture
		class c_places {
		public:
			explicit c_places(c_bits used) : m_used(std::move(used)), m_gaps(m_used.height()) {
				for (size_t y = 0; y < m_gaps.size(); ++y)
					m_gaps[y] = m_used.longest_gap(y);
			}

			// the first place from the top where nothing is taken
			std::optional<std::array<uint32_t, 2>> take(const s_piece& piece, c_work& work) {
				if (piece.m_width > m_used.width() || piece.m_height > m_used.height())
					return std::nullopt;
				auto& last = m_last[piece.m_shape];
				const bool again = last.m_piece && last.m_piece->m_width == piece.m_width && last.m_piece->m_height == piece.m_height && std::ranges::equal(last.m_piece->m_runs, piece.m_runs, {}, &s_run::m_row, &s_run::m_row) &&
					std::ranges::equal(last.m_piece->m_runs, piece.m_runs, {}, &s_run::m_from, &s_run::m_from) && std::ranges::equal(last.m_piece->m_runs, piece.m_runs, {}, &s_run::m_to, &s_run::m_to);
				const auto place = find(piece, again ? last.m_y : 0, work); // above that there was no room before either
				if (!place)
					return std::nullopt;
				last = { &piece, (*place)[1] };
				for (const auto& run : piece.m_runs)
					m_used.set(run.m_from + (*place)[0], run.m_to + (*place)[0], run.m_row + (*place)[1]);
				for (uint32_t y = 0; y < piece.m_height; ++y)
					m_gaps[y + (*place)[1]] = m_used.longest_gap(y + (*place)[1]);
				return place;
			}

		private:
			struct s_last {
				const s_piece* m_piece = nullptr;
				uint32_t m_y = 0;
			};

			// for each y all x at once: a bit of blocked says that the piece hits something if its box starts there
			std::optional<std::array<uint32_t, 2>> find(const s_piece& piece, uint32_t start, c_work& work) const {
				const size_t words = m_used.words(), places = m_used.width() - piece.m_width + 1;
				std::vector<uint64_t> blocked(words), wide(words);
				const auto merge_shifted = [words](std::vector<uint64_t>& to, const std::vector<uint64_t>& from, size_t shift) {
					const size_t whole = shift / 64, part = shift % 64;
					for (size_t i = 0; i + whole < words; ++i) // upwards: also right when both are the same
						to[i] |= from[i + whole] >> part | (part && i + whole + 1 < words ? from[i + whole + 1] << (64 - part) : 0);
				};
				const auto free_place = [&]() -> std::optional<uint32_t> {
					for (size_t i = 0; i * 64 < places; ++i)
						if (~blocked[i]) {
							const size_t x = i * 64 + static_cast<size_t>(std::countr_one(blocked[i]));
							return x < places ? std::optional(static_cast<uint32_t>(x)) : std::nullopt;
						}
					return std::nullopt;
				};
				size_t narrow = 0; // the row that had too little room for the last y
				for (uint32_t y = start; y + piece.m_height <= m_used.height(); ++y) {
					const auto is_narrow = [&](size_t row) { return m_gaps[row] < piece.m_longest[row - y]; };
					if (narrow >= y && narrow < size_t{ y } + piece.m_height && is_narrow(narrow))
						continue;
					narrow = y;
					while (narrow < size_t{ y } + piece.m_height && !is_narrow(narrow))
						++narrow;
					uint64_t steps = narrow - y + 1;
					bool full = narrow < size_t{ y } + piece.m_height;
					if (!full)
						std::ranges::fill(blocked, 0);
					for (size_t i = 0; i < piece.m_runs.size() && !full; ++i) {
						const auto& run = piece.m_runs[i];
						std::copy_n(m_used.row(y + run.m_row), words, wide.begin());
						for (uint32_t length = 1, all = run.m_to - run.m_from; length < all;) {
							const uint32_t more = (std::min)(length, all - length);
							merge_shifted(wide, wide, more);
							length += more;
							steps += word_steps * words;
						}
						merge_shifted(blocked, wide, run.m_from);
						steps += 3 * word_steps * words;
						full = !free_place();
					}
					if (!work.spend(steps))
						return std::nullopt;
					if (!full)
						return std::array{ *free_place(), y };
				}
				return std::nullopt;
			}

			c_bits m_used;
			std::vector<uint32_t> m_gaps; // the longest one in each row
			std::unordered_map<uint64_t, s_last> m_last; // by shape
		};

		class c_packer {
		public:
			c_packer(std::span<const s_drawn_mesh* const> meshes, std::span<const s_pack_part> parts, std::span<const s_pack_source> sources, const s_pack_fixed* fixed, uint32_t unit, std::stop_token cancel)
				: m_meshes(meshes), m_parts(parts), m_full(sources.begin(), sources.end()), m_sources(m_full), m_steps(sources.size(), scale_steps), m_fixed(fixed), m_unit(unit), m_cancel(cancel), m_work(std::move(cancel)),
				  m_chips_of(sources.size()), m_masks(sources.size()), m_joined(sources.size()), m_pieces(sources.size()) {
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
				if (!measure())
					return std::nullopt;
				for (const size_t base : bases())
					for (const auto& size : canvases(base))
						if (has_room(size))
							if (auto result = attempts(size, base))
								return result;

				if (m_cancel.stop_requested())
					return std::nullopt;
				if (const auto wide = std::ranges::find_if(m_chips, [&](const s_chip& chip) { return !fits(chip, m_full[chip.m_source], 1. / scale_steps); }); wide != m_chips.end()) {
					failed = pack_failure::repeats;
					refused = wide->m_source;
					return std::nullopt;
				}
				auto sizes = canvases(bases()[0]);
				std::erase_if(sizes, [most = sizes.back()](const s_pack_source& size) { return size.m_width * size.m_height != most.m_width * most.m_height; });
				const auto full = m_sources;
				for (size_t i = 0; i < m_sources.size(); ++i)
					m_sources[i] = scaled(i, 1);
				const bool hopeless = std::ranges::none_of(sizes, [&](const s_pack_source& size) { return has_room(size); });
				m_sources = full;

				// a little smaller each time, always the one that takes the most room
				while (m_work.spend(1)) {
					const auto next = hopeless ? std::nullopt : largest_source();
					if (!next) {
						failed = pack_failure::no_room;
						return std::nullopt;
					}
					m_sources[*next] = scaled(*next, --m_steps[*next]);
					m_masks[*next] = {};
					m_joined[*next] = {};
					m_pieces[*next] = {};
					if (std::ranges::all_of(m_chips, [&](const s_chip& chip) { return fits(chip); }))
						for (const auto& size : sizes)
							if (has_room(size))
								if (auto result = attempts(size, no_base))
									return result;
				}
				return std::nullopt;
			}

			s_pack_source scaled(size_t source, uint32_t steps) const {
				const auto side = [&](uint32_t full) { return (std::max)((full * steps / scale_steps + m_unit - 1) / m_unit, 1u) * m_unit; };
				return { side(m_full[source].m_width), side(m_full[source].m_height) };
			}

			// how much of each source is used at least, and which cells of it. false: too much work
			bool measure() {
				for (size_t source = 0; source < m_full.size(); ++source) {
					const auto& size = m_full[source];
					const auto is_drawn = [&](const s_chip& chip) { return is_inside(chip) || fits(chip); };
					uint64_t steps = size_t{ size.m_width } * size.m_height / 64;
					for (const size_t i : m_chips_of[source])
						for (const auto& triangle : triangles_of(m_chips[i]))
							steps += is_drawn(m_chips[i]) ? steps_of(in_pixels(triangle, m_chips[i].m_tile, size.m_width, size.m_height), 0., fine) : 1;
					if (!m_work.allows(steps) || !m_work.spend(steps))
						return false;
					c_bits inside(size.m_width / fine + 1, size.m_height / fine + 1), used(size.m_width / fine, size.m_height / fine);
					for (const size_t i : m_chips_of[source]) {
						const auto& chip = m_chips[i];
						if (!is_drawn(chip))
							continue;
						for (const auto& triangle : triangles_of(chip))
							for_cells(in_pixels(triangle, chip.m_tile, size.m_width, size.m_height), 0., fine, [&](int64_t row, int64_t from, int64_t to) {
								if (is_inside(chip))
									inside.set(static_cast<size_t>((std::max)(from, int64_t{ 0 })), (std::min)(static_cast<size_t>(to), inside.width()), static_cast<size_t>(row));
								else
									used.set_around(from, to, row);
							});
					}
					inside.for_runs([&](const s_run& run) {
						if (run.m_row < used.height() && run.m_from < used.width())
							used.set(run.m_from, (std::min)(size_t{ run.m_to }, used.width()), run.m_row);
					});
					m_least.push_back(static_cast<double>(used.count()) / static_cast<double>(used.width() * used.height()));
					m_inside.push_back(std::move(inside));
				}
				return true;
			}

			/*
			* @return False if the pieces surely take more than the whole picture. The smallest margin is as wide as a cell of the masks, and it does not
			* get smaller with the source: so a piece always takes at least the part of its source that measure found.
			*/
			bool has_room(const s_pack_source& size) {
				double wanted = 0.;
				if (m_fixed)
					if (const auto* const kept = kept_cells(size, smallest_margin, no_base))
						wanted = static_cast<double>(kept->count()) * m_unit * m_unit;
				for (size_t i = 0; i < m_sources.size(); ++i)
					wanted += m_least[i] * m_sources[i].m_width * m_sources[i].m_height;
				return wanted <= static_cast<double>(size.m_width) * size.m_height;
			}

			// triangles that hang together in the picture
			struct s_chip {
				size_t m_source = 0;
				uv m_tile{};         // how many whole pictures it lies beside the first one
				uv m_low{}, m_high{}; // without m_tile
				size_t m_first = 0, m_count = 0; // of its triangles
				size_t m_number = 0;             // in m_chips_of its source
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
				chip.m_first = m_triangles.size();
				chip.m_count = triangles.size();
				chip.m_number = m_chips_of[source].size();
				m_chips_of[source].push_back(m_chips.size());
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
				for (const auto& chip : m_chips)
					if (!fits(chip))
						room[chip.m_source] = std::numeric_limits<double>::infinity();
				if (std::ranges::all_of(room, [](double each) { return each == 0.; }))
					for (size_t i = 0; i < room.size(); ++i) { // one with a piece that is too large for any picture has to get smaller too
						const auto* const all = pieces_of(i, smallest_margin, false);
						room[i] = all ? static_cast<double>(all->m_cells) : std::numeric_limits<double>::infinity();
					}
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

			// the cells of the masks that a chip touches
			struct s_mask {
				int64_t m_x = 0, m_y = 0;
				uint32_t m_width = 0, m_height = 0;
				std::vector<s_run> m_runs; // row by row. bits would take much more for long and thin ones
			};
			struct s_pieces {
				std::vector<s_piece> m_all;
				std::vector<size_t> m_piece_of; // for each chip of the source
				size_t m_cells = 0;
			};
			using mask_list = std::vector<s_mask>;

			/*
			* @return For each chip of the source, empty for one that does not fit into any picture. Null: too much work.
			*/
			const mask_list* masks_of(size_t source) {
				auto& result = m_masks[source];
				if (result)
					return &*result;
				const auto& size = m_sources[source];
				uint64_t steps = 0;
				for (const size_t i : m_chips_of[source])
					for (const auto& triangle : triangles_of(m_chips[i]))
						steps += fits(m_chips[i]) ? steps_of(in_pixels(triangle, m_chips[i].m_tile, size.m_width, size.m_height), 0., fine) : 1;
				if (!m_work.allows(steps))
					return nullptr;
				mask_list masks(m_chips_of[source].size());
				size_t runs = 0;
				for (size_t number = 0; number < masks.size(); ++number) {
					const auto& chip = m_chips[m_chips_of[source][number]];
					if (!fits(chip))
						continue;
					const auto cell = [](double at, uint32_t side) { return static_cast<int64_t>(std::floor(at * side / fine)); };
					auto& mask = masks[number];
					mask.m_x = cell(chip.m_low[0], size.m_width);
					mask.m_y = cell(chip.m_low[1], size.m_height);
					const int64_t right = cell(chip.m_high[0], size.m_width) + 1, bottom = cell(chip.m_high[1], size.m_height) + 1;
					mask.m_width = static_cast<uint32_t>(right - mask.m_x);
					mask.m_height = static_cast<uint32_t>(bottom - mask.m_y);
					const auto triangles = triangles_of(chip);
					c_bits bits;
					if (triangles.size() > 1)
						bits = c_bits(mask.m_width, mask.m_height);
					steps = bits.words() * bits.height() * word_steps + 100;
					for (const auto& triangle : triangles) {
						const auto at = in_pixels(triangle, chip.m_tile, size.m_width, size.m_height);
						steps += steps_of(at, 0., fine);
						for_cells(at, 0., fine, [&](int64_t row, int64_t from, int64_t to) {
							from = (std::max)(from, mask.m_x);
							to = (std::min)(to, right);
							if (row < mask.m_y || row >= bottom || from >= to)
								return;
							const s_run run{ static_cast<uint32_t>(row - mask.m_y), static_cast<uint32_t>(from - mask.m_x), static_cast<uint32_t>(to - mask.m_x) };
							if (bits.width())
								bits.set(run.m_from, run.m_to, run.m_row);
							else
								mask.m_runs.push_back(run);
						});
					}
					bits.for_runs([&](const s_run& run) { mask.m_runs.push_back(run); });
					runs += mask.m_runs.size();
					if (!m_work.allows(runs * (most_pass / most_runs)) || !m_work.spend(steps))
						return nullptr;
				}
				return &result.emplace(std::move(masks));
			}

			/*
			* @param together - all of a source moves as it is, which takes the least room if its pieces lie close.
			* @return Null if one does not fit into any picture, or for too much work.
			*/
			const s_pieces* pieces_of(size_t source, size_t margin_number, bool together) {
				auto& known = m_pieces[source][margin_number * 2 + together];
				if (known)
					return &*known;
				const auto* const masks = masks_of(source);
				if (!masks)
					return nullptr;
				const auto& margin = margins[margin_number];
				const auto& chips = m_chips_of[source];
				auto& joined = m_joined[source];
				if (!together && joined.empty() && !join_overlapping(source, *masks, joined))
					return nullptr;

				std::vector<std::vector<size_t>> members(chips.size()); // by the first chip of each piece
				for (size_t i = 0; i < chips.size(); ++i)
					members[together ? 0 : joined[i]].push_back(i);
				s_pieces result;
				result.m_piece_of.resize(chips.size());
				for (size_t first = 0; first < members.size(); ++first) {
					if (members[first].empty())
						continue;
					auto piece = make_piece(source, *masks, members[first], margin);
					if (!piece)
						return nullptr;
					for (const size_t i : members[first])
						result.m_piece_of[i] = result.m_all.size();
					piece->m_first = chips[first];
					result.m_cells += piece->m_cells;
					result.m_all.push_back(std::move(*piece));
				}
				return &known.emplace(std::move(result));
			}

			// a margin is a whole number of cells of the masks: they only have to grow
			std::optional<s_piece> make_piece(size_t source, const mask_list& masks, const std::vector<size_t>& members, const s_margin& margin) {
				int64_t left = INT64_MAX, top = INT64_MAX, right = INT64_MIN, bottom = INT64_MIN;
				for (const size_t i : members) {
					const auto& mask = masks[i];
					left = (std::min)(left, mask.m_x);
					top = (std::min)(top, mask.m_y);
					right = (std::max)(right, mask.m_x + mask.m_width);
					bottom = (std::max)(bottom, mask.m_y + mask.m_height);
				}
				const int64_t reach = margin.m_pixels / fine, most = largest_shared_side / fine;
				if (right - left > most || bottom - top > most) // together, two that lie far from each other can need more than any picture has
					return std::nullopt;
				const auto width = static_cast<size_t>(right - left + 2 * reach), height = static_cast<size_t>(bottom - top + 2 * reach);
				if (!m_work.spend((width / 64 + 1) * height * 2 * 8 + 1000))
					return std::nullopt;
				left -= reach;
				top -= reach;

				// cells of the unit, from the first that can be used
				const int64_t factor = m_unit / fine;
				const auto below = [factor](int64_t at) { return (at >= 0 ? at : at - factor + 1) / factor; };
				const int64_t first_x = below(left), first_y = below(top);
				c_bits cells(static_cast<size_t>(below(left + static_cast<int64_t>(width) - 1) - first_x + 1), static_cast<size_t>(below(top + static_cast<int64_t>(height) - 1) - first_y + 1));
				const int64_t across = m_sources[source].m_width / fine, down = m_sources[source].m_height / fine;
				for (const bool cut : { false, true }) { // those that end at the edge of the source apart from the others
					c_bits grown;
					for (const size_t i : members) {
						if ((margin.m_cut && is_inside(m_chips[m_chips_of[source][i]])) != cut)
							continue;
						if (!grown.width())
							grown = c_bits(width, height);
						const auto x = static_cast<size_t>(masks[i].m_x - left - reach), y = static_cast<size_t>(masks[i].m_y - top - reach);
						for (const auto& run : masks[i].m_runs)
							grown.set(x + run.m_from, x + run.m_to, y + run.m_row);
					}
					if (!grown.width())
						continue;
					grown.grow(static_cast<size_t>(2 * reach + 1));
					grown.for_runs([&](const s_run& run) {
						const int64_t row = top + run.m_row;
						int64_t from = left + run.m_from, to = left + run.m_to;
						if (cut) {
							from = (std::max)(from, int64_t{ 0 });
							to = (std::min)(to, across);
							if (row < 0 || row >= down || from >= to)
								return;
						}
						cells.set(static_cast<size_t>(below(from) - first_x), static_cast<size_t>(below(to - 1) - first_x + 1), static_cast<size_t>(below(row) - first_y));
					});
				}

				s_piece piece;
				uint32_t box_left = UINT32_MAX, box_right = 0;
				cells.for_runs([&](const s_run& run) {
					piece.m_runs.push_back(run);
					box_left = (std::min)(box_left, run.m_from);
					box_right = (std::max)(box_right, run.m_to);
				});
				if (piece.m_runs.empty())
					return std::nullopt;
				const uint32_t box_top = piece.m_runs.front().m_row;
				piece.m_x = first_x + box_left;
				piece.m_y = first_y + box_top;
				piece.m_width = box_right - box_left;
				piece.m_height = piece.m_runs.back().m_row - box_top + 1;
				if (piece.m_width > largest_shared_side / m_unit || piece.m_height > largest_shared_side / m_unit)
					return std::nullopt;
				piece.m_longest.resize(piece.m_height);
				for (auto& run : piece.m_runs) {
					run = { run.m_row - box_top, run.m_from - box_left, run.m_to - box_left };
					const uint32_t length = run.m_to - run.m_from;
					piece.m_longest[run.m_row] = (std::max)(piece.m_longest[run.m_row], length);
					piece.m_cells += length;
					for (const uint64_t each : { run.m_row, run.m_from, run.m_to })
						piece.m_shape = (piece.m_shape ^ each) * 0x100000001b3 + (piece.m_shape >> 47);
				}
				std::ranges::stable_sort(piece.m_runs, std::greater{}, [](const s_run& run) { return run.m_to - run.m_from; });
				return piece;
			}

			/*
			* @param joined - for each chip the first one of its piece, still empty.
			* @brief Chips that use the same cells become one piece, so those are copied once.
			*/
			bool join_overlapping(size_t source, const mask_list& masks, std::vector<size_t>& joined) {
				std::vector<size_t> group(masks.size());
				std::iota(group.begin(), group.end(), size_t{ 0 });
				const auto root = [&](size_t chip) {
					while (group[chip] != chip)
						chip = group[chip] = group[group[chip]];
					return chip;
				};
				// a row of the source: who uses which cells, and in which tile
				struct s_owner {
					int32_t m_from = 0, m_to = 0;
					uint32_t m_chip = 0;
					int32_t m_tile_x = 0, m_tile_y = 0;
				};
				const int64_t factor = m_unit / fine, across = m_sources[source].m_width / m_unit, down = m_sources[source].m_height / m_unit;
				const auto below = [](int64_t at, int64_t side) { return (at >= 0 ? at : at - side + 1) / side; };
				std::vector<std::vector<s_owner>> rows(static_cast<size_t>(down));
				std::vector<s_owner> changed;
				for (size_t i = 0; i < masks.size() && masks.size() > 1; ++i) {
					uint64_t steps = 1;
					for (const auto& run : masks[i].m_runs) {
						const int64_t y = below(masks[i].m_y + run.m_row, factor), tile_y = below(y, down);
						const int64_t first = below(masks[i].m_x + run.m_from, factor), last = below(masks[i].m_x + run.m_to - 1, factor) + 1;
						auto& row = rows[static_cast<size_t>(y - tile_y * down)];
						for (int64_t from = first; from < last;) {
							const int64_t tile_x = below(from, across), to = (std::min)(last, (tile_x + 1) * across);
							s_owner own{ static_cast<int32_t>(from - tile_x * across), static_cast<int32_t>(to - tile_x * across), static_cast<uint32_t>(i), static_cast<int32_t>(tile_x), static_cast<int32_t>(tile_y) };
							from = to;
							// the last one that comes before it, then all that it meets
							auto place = std::ranges::lower_bound(row, own.m_from, {}, &s_owner::m_to);
							const auto start = place;
							changed.clear();
							for (; place != row.end() && place->m_from <= own.m_to; ++place) {
								const bool same_tile = place->m_tile_x == own.m_tile_x && place->m_tile_y == own.m_tile_y, meets = place->m_from < own.m_to && place->m_to > own.m_from;
								if (same_tile && meets) {
									const size_t a = root(i), b = root(place->m_chip);
									group[(std::max)(a, b)] = (std::min)(a, b);
								}
								if (same_tile && root(place->m_chip) == root(i)) {
									own.m_from = (std::min)(own.m_from, place->m_from);
									own.m_to = (std::max)(own.m_to, place->m_to);
									continue;
								}
								if (place->m_from < own.m_from)
									changed.push_back({ place->m_from, (std::min)(place->m_to, own.m_from), place->m_chip, place->m_tile_x, place->m_tile_y });
								if (place->m_to > own.m_to)
									changed.push_back({ (std::max)(place->m_from, own.m_to), place->m_to, place->m_chip, place->m_tile_x, place->m_tile_y });
							}
							changed.push_back(own);
							std::ranges::sort(changed, {}, &s_owner::m_from);
							steps += 40 + static_cast<uint64_t>(row.end() - start);
							const auto met = place - start, common = (std::min)(met, static_cast<ptrdiff_t>(changed.size()));
							std::copy_n(changed.begin(), common, start);
							if (met > common)
								row.erase(start + common, place);
							else
								row.insert(place, changed.begin() + common, changed.end());
						}
					}
					if (!m_work.spend(steps))
						return false;
				}
				for (size_t i = 0; i < group.size(); ++i)
					group[i] = root(i);
				joined = std::move(group);
				return true;
			}

			std::span<const s_triangle> triangles_of(const s_chip& chip) const { return std::span(m_triangles).subspan(chip.m_first, chip.m_count); }

			std::optional<s_packing> attempts(const s_pack_source& size, size_t base) {
				for (size_t margin = 0; margin < std::size(margins); ++margin)
					for (const bool together : { false, true })
						if (auto result = attempt(size, margin, together, base))
							return result;
				return std::nullopt;
			}

			// what stays where it is, without a margin, in cells of the masks
			struct s_kept {
				c_bits m_inside; // of the source, and one cell more at the right and the bottom
				c_bits m_around; // of the new picture, for what goes on beyond the edge
			};

			const s_kept* find_kept(const s_pack_source& size, size_t base) {
				auto& known = m_kept[{ size.m_width, size.m_height, base }];
				if (known)
					return &*known;
				s_kept result{ {}, c_bits(size.m_width / fine, size.m_height / fine) };
				std::vector<corners> around;
				if (base != no_base) {
					const auto& source = m_sources[base];
					result.m_inside = m_inside[base];
					for (const size_t i : m_chips_of[base])
						if (const auto& chip = m_chips[i]; !is_inside(chip)) // brought back also where it stays in another tile: the texture repeats
							for (const auto& triangle : triangles_of(chip))
								around.push_back(in_pixels(triangle, chip.m_tile, source.m_width, source.m_height));
				}
				if (m_fixed)
					for (size_t i = 0; i + 2 < m_fixed->m_corners.size(); i += 3) {
						s_triangle triangle;
						for (size_t k = 0; k < 3; ++k)
							triangle.m_at[k] = usable(m_fixed->m_corners[i + k]);
						around.push_back(in_pixels(triangle, {}, size.m_width, size.m_height));
					}

				const auto rows = static_cast<int64_t>(result.m_around.height());
				const auto is_tall = [&](const corners& at) { // too many rows to go through
					const auto [low, high] = std::minmax({ at[0][1], at[1][1], at[2][1] });
					return high - low > 16. * size.m_height;
				};
				const auto steps_for = [&](const corners& at) { return is_tall(at) ? static_cast<uint64_t>(rows) * 8 : steps_of(at, 0., fine); };
				if (!m_work.allows(std::accumulate(around.begin(), around.end(), uint64_t{ 0 }, [&](uint64_t sum, const corners& at) { return sum + steps_for(at); })))
					return nullptr;
				for (const auto& at : around) {
					if (!m_work.spend(steps_for(at)))
						return nullptr;
					if (is_tall(at)) {
						const auto [left, right] = std::minmax({ at[0][0], at[1][0], at[2][0] });
						for (int64_t row = 0; row < rows; ++row)
							result.m_around.set_around(static_cast<int64_t>(std::floor(left / fine)), static_cast<int64_t>(std::floor(right / fine)) + 1, row);
						continue;
					}
					for_cells(at, 0., fine, [&](int64_t row, int64_t from, int64_t to) { result.m_around.set_around(from, to, row); });
				}
				return &known.emplace(std::move(result));
			}

			/*
			* @return The cells that nothing may move to, null for too much work.
			*/
			const c_bits* kept_cells(const s_pack_source& size, size_t margin_number, size_t base) {
				auto& known = m_kept_cells[{ size.m_width, size.m_height, base, margin_number }];
				if (known)
					return &*known;
				const auto* const kept = find_kept(size, base);
				if (!kept || !m_work.spend(size_t{ size.m_width } * size.m_height / 64))
					return nullptr;
				const auto& margin = margins[margin_number];
				const int64_t reach = margin.m_pixels / fine, factor = m_unit / fine;
				c_bits used(size.m_width / fine, size.m_height / fine);
				for (const auto* const from : { &kept->m_inside, &kept->m_around }) {
					if (!from->width())
						continue;
					c_bits grown(from->width() + static_cast<size_t>(2 * reach), from->height() + static_cast<size_t>(2 * reach));
					from->for_runs([&](const s_run& run) { grown.set(run.m_from, run.m_to, run.m_row); });
					grown.grow(static_cast<size_t>(2 * reach + 1));
					grown.for_runs([&](const s_run& run) {
						int64_t left = run.m_from - reach, right = run.m_to - reach;
						const int64_t row = run.m_row - reach;
						if (margin.m_cut && from == &kept->m_inside) {
							left = (std::max)(left, int64_t{ 0 });
							right = (std::min)(right, static_cast<int64_t>(from->width()) - 1);
							if (row < 0 || row + 1 >= static_cast<int64_t>(from->height()) || left >= right)
								return;
						}
						used.set_around(left, right, row);
					});
				}
				c_bits cells(size.m_width / m_unit, size.m_height / m_unit);
				used.for_runs([&](const s_run& run) { cells.set(static_cast<size_t>(run.m_from / factor), static_cast<size_t>((run.m_to - 1) / factor + 1), static_cast<size_t>(run.m_row / factor)); });
				return &known.emplace(std::move(cells));
			}

			std::optional<s_packing> attempt(const s_pack_source& size, size_t margin, bool together, size_t base) {
				if (!m_work.spend(1))
					return std::nullopt;
				const bool keep_base = base != no_base;
				if (std::ranges::any_of(m_chips, [&](const s_chip& chip) { return chip.m_source != base && !fits(chip); }))
					return std::nullopt;
				const uint32_t across = size.m_width / m_unit, down = size.m_height / m_unit;
				const bool same_size = keep_base && m_sources[base] == size;
				const auto* const kept = kept_cells(size, margin, base);
				if (!kept)
					return std::nullopt;
				size_t wanted = kept->count();
				std::vector<const s_pieces*> pieces(m_sources.size());
				std::vector<std::vector<std::array<uint32_t, 2>>> places(m_sources.size());
				struct s_next {
					uint64_t m_box = 0;
					const s_piece* m_piece = nullptr;
					std::array<uint32_t, 2>* m_place = nullptr;
				};
				std::vector<s_next> order;
				for (size_t i = 0; i < m_sources.size(); ++i) {
					if (i == base)
						continue;
					pieces[i] = pieces_of(i, margin, together);
					if (!pieces[i])
						return std::nullopt;
					wanted += pieces[i]->m_cells;
					if (wanted > size_t{ across } * down)
						return std::nullopt;
				}
				for (size_t i = 0; i < m_sources.size(); ++i) {
					if (!pieces[i])
						continue;
					places[i].resize(pieces[i]->m_all.size());
					for (size_t number = 0; number < places[i].size(); ++number) {
						const auto& piece = pieces[i]->m_all[number];
						order.push_back({ uint64_t{ piece.m_width } * piece.m_height, &piece, &places[i][number] });
					}
				}
				std::ranges::sort(order, [](const s_next& a, const s_next& b) { return a.m_box != b.m_box ? a.m_box > b.m_box : a.m_piece->m_first < b.m_piece->m_first; });
				if (!m_work.spend(order.size() * 200))
					return std::nullopt;
				c_places free(*kept);
				for (const auto& next : order) {
					const auto place = free.take(*next.m_piece, m_work);
					if (!place)
						return std::nullopt;
					*next.m_place = *place;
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
							if ((x < own_across && y < own_down) || kept->next(x, y, true) == x)
								cell(x, y) = { m_fixed ? count : static_cast<uint32_t>(base), x % own_across, y % own_down };
				}
				for (size_t i = 0; i < m_sources.size(); ++i) {
					const int64_t own_across = m_sources[i].m_width / m_unit, own_down = m_sources[i].m_height / m_unit;
					for (size_t number = 0; number < places[i].size(); ++number) {
						const auto& piece = pieces[i]->m_all[number];
						for (const auto& run : piece.m_runs)
							for (uint32_t x = run.m_from; x < run.m_to; ++x) {
								const int64_t from_x = piece.m_x + x, from_y = piece.m_y + run.m_row;
								cell(places[i][number][0] + x, places[i][number][1] + run.m_row) = { static_cast<uint32_t>(i), static_cast<uint32_t>((from_x % own_across + own_across) % own_across), static_cast<uint32_t>((from_y % own_down + own_down) % own_down) };
							}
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
					const size_t number = pieces[chip.m_source]->m_piece_of[chip.m_number];
					const auto& piece = pieces[chip.m_source]->m_all[number];
					shift.m_x += (places[chip.m_source][number][0] - piece.m_x) * int64_t{ m_unit };
					shift.m_y += (places[chip.m_source][number][1] - piece.m_y) * int64_t{ m_unit };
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
			std::vector<std::vector<size_t>> m_chips_of; // for each source
			std::vector<double> m_least;                 // for each source: the part of it that is used at least
			std::vector<c_bits> m_inside;                // for each source: the cells of the masks that its islands use, but for those beyond its edge

			// for the present size of each source
			std::vector<std::optional<mask_list>> m_masks;
			std::vector<std::vector<size_t>> m_joined; // see join_overlapping
			std::vector<std::array<std::optional<s_pieces>, 2 * std::size(margins)>> m_pieces; // for each margin, then together

			std::map<std::tuple<uint32_t, uint32_t, size_t>, std::optional<s_kept>> m_kept; // by size and base
			std::map<std::tuple<uint32_t, uint32_t, size_t, size_t>, std::optional<c_bits>> m_kept_cells;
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
