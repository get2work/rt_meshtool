// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/build/preview_normals.h"

#include <algorithm>
#include <utility>

namespace fs = std::filesystem;

namespace rt_meshtool {
	namespace {
		constexpr size_t most_normals = 16;
		constexpr uint32_t normal_side = 512;

		// _BumpMap names the slot, not its swizzle. Require opaque, forward, near-unit XYZ
		// (allow block quantization); an alpha/green encoding or extra mask is not an RGB normal.
		bool conventional(const s_image& image) {
			return !image.m_pixels.empty() && std::ranges::all_of(image.m_pixels, [](const auto& p) {
				const int x = 2 * p[0] - 255, y = 2 * p[1] - 255, z = 2 * p[2] - 255;
				const int squared = x * x + y * y + z * z;
				return p[3] >= 254 && p[2] > 128 && squared >= 240 * 240 && squared <= 270 * 270;
			});
		}

		std::shared_ptr<const s_image> normal_picture(const fs::path& folder, const fs::path& file, uint32_t bundle, const c_normal_bindings::game_loader& load) {
			std::optional<s_image> image;
			if (!file.empty()) {
				s_problem ignored;
				if (const auto bytes = read_mod_file(folder, file, ignored))
					image = read_dds_normal(*bytes, normal_side);
			} else {
				try {
					const auto texture = load(bundle);
					const auto& object = texture.m_object;
					if (object.m_color_space != 0 || object.m_levels < 1 || object.m_levels > 15 ||
						((std::max)(object.m_width, object.m_height) >> (object.m_levels - 1)) > 2048)
						return {};
					image = game_texture_picture(texture, normal_side);
				} catch (const c_data_error&) {
					return {};
				}
			}
			if (!image || !conventional(*image))
				return {};
			while ((std::max)(image->m_width, image->m_height) > normal_side)
				*image = halved(*image, false);
			return std::make_shared<const s_image>(std::move(*image));
		}
	}

	c_normal_bindings::c_normal_bindings(normal_cache& cache, const fs::path& folder, game_loader load) :
		m_cache(cache), m_folder(folder), m_load(std::move(load)) {}

	c_normal_bindings::~c_normal_bindings() {
		// game shapes survive option changes; remove their pointers before any eviction
		for (auto* piece : m_bound)
			piece->m_surface.reset();
	}

	void c_normal_bindings::bind(s_figure_shape::s_piece& piece, const fs::path& file) {
		if (!piece.m_normal_bundle || piece.m_surface)
			return;
		const uint32_t bundle = file.empty() ? *piece.m_normal_bundle : 0;
		auto found = std::ranges::find_if(m_cache, [&](const auto& entry) { return entry.m_bundle == bundle && entry.m_file == file; });
		if (found == m_cache.end()) {
			if (m_used == most_normals)
				return;
			if (m_cache.size() == most_normals)
				m_cache.pop_back();
			m_cache.push_back({ bundle, file, normal_picture(m_folder, file, bundle, m_load) });
			found = m_cache.end() - 1;
		}
		// keep the active images at the front, then recent unused entries (including misses)
		const auto* image = found->m_image.get();
		const auto first = m_cache.begin() + static_cast<ptrdiff_t>(m_used);
		if (found >= first) {
			std::rotate(first, found, found + 1);
			if (image)
				++m_used;
		}
		if (image) {
			m_bound.push_back(&piece);
			piece.m_surface.emplace().m_normal = image;
		}
	}
}
