// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <filesystem>
#include <map>
#include <memory>
#include <stop_token>
#include <vector>

#include "core/build/figure.h"

namespace rt_meshtool {
	struct s_diffuse_entry {
		std::shared_ptr<const s_image> m_image;
		size_t m_checked; // largest budget known not to yield more detail, zero for a CPU read
	};
	using diffuse_cache = std::map<std::filesystem::path, s_diffuse_entry>;

	// One selection per cache. Fork the cache, never the bindings; pieces must outlive them.
	class c_diffuse_bindings {
	public:
		c_diffuse_bindings() = default;
		c_diffuse_bindings(const c_diffuse_bindings&) = delete;
		c_diffuse_bindings& operator=(const c_diffuse_bindings&) = delete;
		~c_diffuse_bindings();

		void add(s_figure_shape::s_piece& piece, const std::filesystem::path& file);
		void bind(diffuse_cache& cache, const std::filesystem::path& folder, bool detail, std::stop_token cancel);

	private:
		struct s_binding {
			s_figure_shape::s_piece* m_piece;
			std::filesystem::path m_file;
		};
		std::vector<s_binding> m_bindings;
	};
}
