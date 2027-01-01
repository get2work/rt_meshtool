// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>
#include <memory>
#include <span>
#include <stop_token>
#include <vector>

#include "core/build/figure.h"
#include "core/manifest.h"
#include "core/unity/bytes.h"

namespace rt_meshtool {
	inline constexpr size_t preview_detail_budget = 32u << 20;

	struct s_saved_figure {
		std::vector<s_image> m_pictures;
		std::vector<s_figure_shape> m_shapes;
		std::vector<const s_figure_shape*> m_drawn;

		// pieces and draw order point into these vectors
		s_saved_figure() = default;
		s_saved_figure(const s_saved_figure&) = delete;
		s_saved_figure& operator=(const s_saved_figure&) = delete;
	};

	/*
	* @brief Loads the preview verified against the model folder's manifest. Call inside guarded.
	*/
	std::shared_ptr<const s_saved_figure> load_saved_figure(const std::filesystem::path& folder, std::stop_token cancel);

	/*
	* @brief Copies a live selection, including shared colours and normal maps. Null outside preview limits. Call inside guarded.
	*/
	std::shared_ptr<const s_saved_figure> snapshot_figure(std::span<const s_figure_shape* const> shapes, std::stop_token cancel);

	/*
	* @brief Saves geometry, small pictures and optional diffuse mip chains. Empty if only the static card can be kept.
	*/
	byte_buffer encode_preview(std::span<const s_figure_shape* const> shapes, std::stop_token cancel);

	// check encoded data with the saved model reader before publishing it
	bool preview_drawable(byte_view data, std::stop_token cancel);
}
