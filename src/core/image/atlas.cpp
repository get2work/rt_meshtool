// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/image/atlas.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>

#pragma fp_contract (off)

namespace rt_meshtool {
	namespace {
		using uv = std::array<float, 2>;
		constexpr float margin = 2.f; // pixels around each triangle: filtering reads one, the rest is slack
		constexpr uint32_t gap = 16;  // between two bands

		// which pixels some triangles can read
		class c_coverage {
		public:
			explicit c_coverage(uint32_t side) : m_side(side), m_counts((size_t{ side } + 1) * (size_t{ side } + 1)) {}

			// the box around each triangle, a little larger. false: a coordinate lies outside of the picture
			bool add(const s_drawn_mesh& mesh, std::span<const uint32_t> indices, uint32_t set) {
				const float side = static_cast<float>(m_side);
				for (size_t i = 0; i + 2 < indices.size(); i += 3) {
					uv low{ side, side }, high{ 0.f, 0.f };
					for (size_t corner = 0; corner < 3; ++corner) {
						const auto& at = mesh.m_uvs[size_t{ indices[i + corner] } * mesh.m_uv_sets + set];
						for (size_t axis = 0; axis < 2; ++axis) {
							const float value = at[axis] * side;
							if (!(value >= 0.f && value <= side))
								return false;
							low[axis] = (std::min)(low[axis], value);
							high[axis] = (std::max)(high[axis], value);
						}
					}
					size_t from[2], to[2];
					for (size_t axis = 0; axis < 2; ++axis) {
						from[axis] = static_cast<size_t>((std::max)(std::floor(low[axis] - margin), 0.f));
						to[axis] = static_cast<size_t>((std::min)(std::ceil(high[axis] + margin), side - 1.f)) + 1;
					}
					++at(from[0], from[1]);
					--at(to[0], from[1]);
					--at(from[0], to[1]);
					++at(to[0], to[1]);
				}
				return true;
			}

			// after the last add. from then on used() can be asked
			void finish() {
				for (size_t y = 0; y < m_side; ++y)
					for (size_t x = 1; x < m_side; ++x)
						at(x, y) += at(x - 1, y);
				for (size_t y = 1; y < m_side; ++y)
					for (size_t x = 0; x < m_side; ++x)
						at(x, y) += at(x, y - 1);
			}

			bool used(uint32_t x, uint32_t y) const { return m_counts[y * (size_t{ m_side } + 1) + x] != 0; }
			bool row_used(uint32_t y) const {
				const auto row = m_counts.begin() + static_cast<ptrdiff_t>(y * (size_t{ m_side } + 1));
				return std::any_of(row, row + m_side, [](int32_t each) { return each != 0; });
			}
			uint32_t side() const { return m_side; }

		private:
			int32_t& at(size_t x, size_t y) { return m_counts[y * (size_t{ m_side } + 1) + x]; }

			uint32_t m_side;
			std::vector<int32_t> m_counts;
		};

		// runs of used rows with their used columns, grown to whole blocks
		std::vector<s_band> find_bands(const c_coverage& cover) {
			std::vector<s_band> bands;
			const uint32_t side = cover.side();
			for (uint32_t y = 0; y < side; ++y) {
				if (!cover.row_used(y))
					continue;
				const uint32_t first = y;
				uint32_t left = side, right = 0;
				for (; y < side && cover.row_used(y); ++y)
					for (uint32_t x = 0; x < side; ++x)
						if (cover.used(x, y)) {
							left = (std::min)(left, x);
							right = (std::max)(right, x);
						}
				uint32_t top = first / 4 * 4;
				const uint32_t bottom = ((y - 1) / 4 + 1) * 4;
				left = left / 4 * 4;
				right = (right / 4 + 1) * 4;
				if (!bands.empty() && top < bands.back().m_y + bands.back().m_height) { // two runs in one row of blocks
					const auto last = bands.back();
					bands.pop_back();
					left = (std::min)(left, last.m_x);
					right = (std::max)(right, last.m_x + last.m_width);
					top = last.m_y;
				}
				bands.push_back({ left, top, right - left, bottom - top });
			}
			return bands;
		}

		bool place_bands(std::vector<s_band>& bands, const c_coverage& used, std::string& reason) {
			const uint32_t side = used.side();
			uint32_t free = 0; // the first row of blocks below everything that is in use
			for (uint32_t y = side; y-- > 0 && !free;)
				if (used.row_used(y))
					free = (y / 4 + 1) * 4;
			std::ranges::stable_sort(bands, std::greater{}, &s_band::m_height);
			const uint32_t room = side - free;
			if (bands.empty() || bands[0].m_height > room) {
				reason = "it needs " + std::to_string(bands.empty() ? 0 : bands[0].m_height) + " free rows and there are " + std::to_string(room);
				return false;
			}
			const uint32_t y = free + (room - bands[0].m_height) / 2 / 4 * 4;
			uint32_t x = 0;
			for (auto& band : bands) {
				if (x + band.m_width > side) {
					reason = "its pieces are wider than the picture";
					return false;
				}
				band.m_to_x = x;
				band.m_to_y = y;
				x += band.m_width + gap;
			}
			std::ranges::stable_sort(bands, {}, &s_band::m_y);
			return true;
		}

		bool move_uv(uv& point, const std::vector<s_band>& bands, uint32_t small, uint32_t big) {
			const double x = static_cast<double>(point[0]) * small, y = static_cast<double>(point[1]) * small;
			const s_band* found = nullptr;
			for (const auto& band : bands) {
				if (!(x >= band.m_x && x <= band.m_x + band.m_width && y >= band.m_y && y <= band.m_y + band.m_height))
					continue;
				if (found)
					return false;
				found = &band;
			}
			if (!found)
				return false;
			point = { static_cast<float>((x - found->m_x + found->m_to_x) / big), static_cast<float>((y - found->m_y + found->m_to_y) / big) };
			return true;
		}

		s_texture with_bands(const s_texture& big, const s_texture& small, const std::vector<s_band>& bands) {
			s_texture result{ big.m_width, big.m_height, big.m_srgb, { big.m_levels[0] } };
			const size_t big_row = size_t{ big.m_width } / 4 * 16, small_row = size_t{ small.m_width } / 4 * 16;
			for (const auto& band : bands)
				for (size_t row = 0; row < band.m_height / 4; ++row)
					std::memcpy(result.m_levels[0].data() + (band.m_to_y / 4 + row) * big_row + band.m_to_x / 4 * 16,
						small.m_levels[0].data() + (band.m_y / 4 + row) * small_row + band.m_x / 4 * 16, size_t{ band.m_width } / 4 * 16);
			return result;
		}

		bool is_square(const s_texture& texture, uint32_t side) {
			return texture.m_width == side && texture.m_height == side && side >= 4 && !texture.m_levels.empty() && texture.m_levels[0].size() == bc7_size(side, side);
		}
	}

	// where the bands go and the new texture coordinates. returns why not, empty: it fits
	static std::string find_places(const s_drawn_mesh& mesh, const s_drawn_sub_mesh& into, const s_drawn_sub_mesh& moved, uint32_t big_side, uint32_t small_side, std::vector<s_band>& bands, std::vector<uv>& uvs) {
		std::vector<uint8_t> moves(mesh.m_positions.size());
		for (const uint32_t index : moved.m_indices)
			moves[index] = 1;
		for (const auto& sub_mesh : mesh.m_sub_meshes)
			if (&sub_mesh != &moved && std::ranges::any_of(sub_mesh.m_indices, [&](uint32_t index) { return moves[index] != 0; }))
				return "the parts of the mod have vertices in common";

		c_coverage wanted(small_side), used(big_side);
		for (uint32_t set = 0; set < mesh.m_uv_sets; ++set) // the back of cloth is drawn with the second one
			if (!wanted.add(mesh, moved.m_indices, set))
				return "the picture of " + moved.m_name + " repeats";
		if (!used.add(mesh, into.m_indices, 0))
			return "the picture of " + into.m_name + " repeats";
		wanted.finish();
		used.finish();
		bands = find_bands(wanted);
		std::string reason;
		if (!place_bands(bands, used, reason))
			return reason;

		uvs = mesh.m_uvs;
		for (size_t i = 0; i < moves.size(); ++i)
			for (size_t set = 0; moves[i] && set < mesh.m_uv_sets; ++set)
				if (!move_uv(uvs[i * mesh.m_uv_sets + set], bands, small_side, big_side))
					return "a texture coordinate cannot be moved";
		return {};
	}

	bool can_share_textures(const s_drawn_mesh& mesh, std::array<uint32_t, 2> sub_meshes, std::array<uint32_t, 2> sides, std::array<uint32_t, 2> sets) {
		const size_t big = sides[1] > sides[0] ? 1 : 0, small = 1 - big;
		const auto& into = mesh.m_sub_meshes[sub_meshes[big]];
		std::vector<s_band> bands;
		std::vector<uv> uvs;
		if (!find_places(mesh, into, mesh.m_sub_meshes[sub_meshes[small]], sides[big], sides[small], bands, uvs).empty())
			return false;
		c_coverage others(sides[big]); // find_places looks at the first set only
		for (uint32_t set = 1; set < mesh.m_uv_sets; ++set)
			if (sets[big] >> set & 1 && !others.add(mesh, into.m_indices, set))
				return false;
		others.finish();
		return std::ranges::none_of(bands, [&](const s_band& band) {
			for (uint32_t y = 0; y < band.m_height; ++y)
				for (uint32_t x = 0; x < band.m_width; ++x)
					if (others.used(band.m_to_x + x, band.m_to_y + y))
						return true;
			return false;
		});
	}

	std::optional<s_shared_textures> share_textures(s_drawn_mesh& mesh, std::array<uint32_t, 2> sub_meshes, const std::array<s_part_textures, 2>& textures, s_problem& problem) {
		if (sub_meshes[0] == sub_meshes[1] || (std::max)(sub_meshes[0], sub_meshes[1]) >= mesh.m_sub_meshes.size() || !mesh.m_uv_sets) {
			problem = { problem_kind::internal, {}, 0, "two different parts are needed to share a texture" };
			return std::nullopt;
		}
		const size_t big = textures[1].m_diffuse.m_width > textures[0].m_diffuse.m_width ? 1 : 0, small = 1 - big;
		const auto& into = mesh.m_sub_meshes[sub_meshes[big]];
		const auto& moved = mesh.m_sub_meshes[sub_meshes[small]];
		const auto refuse = [&](const std::string& detail) {
			problem = { problem_kind::not_supported, moved.m_name, 0, moved.m_name + " and " + into.m_name + " have to share a texture, but " + detail };
			return std::nullopt;
		};
		const uint32_t big_side = textures[big].m_diffuse.m_width, small_side = textures[small].m_diffuse.m_width;
		if (!is_square(textures[big].m_diffuse, big_side) || !is_square(textures[big].m_light_map, big_side) || !is_square(textures[small].m_diffuse, small_side) || !is_square(textures[small].m_light_map, small_side))
			return refuse("that needs square ones, with the diffuse and the light map of one size");

		s_shared_textures result;
		result.m_into = sub_meshes[big];
		result.m_moved = sub_meshes[small];
		std::vector<uv> uvs;
		if (const auto reason = find_places(mesh, into, moved, big_side, small_side, result.m_bands, uvs); !reason.empty())
			return refuse(reason);
		result.m_textures.m_diffuse = with_bands(textures[big].m_diffuse, textures[small].m_diffuse, result.m_bands);
		result.m_textures.m_light_map = with_bands(textures[big].m_light_map, textures[small].m_light_map, result.m_bands);
		mesh.m_uvs = std::move(uvs);
		return result;
	}
}
