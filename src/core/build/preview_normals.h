// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>
#include <functional>
#include <memory>
#include <vector>

#include "core/build/figure.h"
#include "core/build/new_texture.h"

namespace rt_meshtool {
	// copy the cache, never the bindings, to the thumbnail worker
	struct s_normal_entry {
		uint32_t m_bundle;
		std::filesystem::path m_file;
		std::shared_ptr<const s_image> m_image;
	};
	using normal_cache = std::vector<s_normal_entry>;

	class c_normal_bindings {
	public:
		using game_loader = std::function<s_game_texture(uint32_t)>;
		c_normal_bindings(normal_cache& cache, const std::filesystem::path& folder, game_loader load);
		c_normal_bindings(const c_normal_bindings&) = delete;
		c_normal_bindings& operator=(const c_normal_bindings&) = delete;
		~c_normal_bindings();

		// the pieces must outlive the bindings, one selection at a time per cache
		void bind(s_figure_shape::s_piece& piece, const std::filesystem::path& file);

	private:
		normal_cache& m_cache;
		std::filesystem::path m_folder;
		game_loader m_load;
		size_t m_used = 0;
		std::vector<s_figure_shape::s_piece*> m_bound;
	};
}
