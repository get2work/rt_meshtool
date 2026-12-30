// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "core/convert.h"
#include "system/library.h"

namespace rt_meshtool {
	/*
	* @brief The stable model folder name for a wardrobe and preset ID, independent of the display name and choices.
	*/
	std::string wardrobe_model_id(std::string_view wardrobe_id, std::string_view preset_id);

	struct s_preset_choice {
		std::string m_id, m_name;
		std::vector<std::string> m_contexts;
		std::vector<uint32_t> m_options;
		bool m_selected = true;

		bool has_context(std::string_view context) const {
			return std::ranges::find(m_contexts, context) != m_contexts.end();
		}

		bool operator==(const s_preset_choice&) const = default;
	};

	struct s_wardrobe_plan {
		std::string m_id, m_name, m_character_id, m_outfit_id;
		std::vector<s_preset_choice> m_presets;
		std::map<std::string, std::string> m_defaults;

		bool operator==(const s_wardrobe_plan&) const = default;
	};

	struct s_wardrobe_request {
		s_wardrobe_plan m_plan;
		s_convert_request m_source;
		s_library_request m_library;
		convert_function* m_convert = nullptr;
		library_function* m_rebuild = nullptr;
	};

	class c_wardrobe_batch;

	struct s_wardrobe_review {
		std::shared_ptr<c_wardrobe_batch> m_batch; // empty on cancellation or failure. discard the last copy to drop the work
		uint64_t m_bytes = 0; // of the proposed library, including its host
		std::vector<s_problem> m_problems;
		size_t m_removal_count = 0; // leading problems for verified removals
	};

	/*
	* @brief Converts only the selected presets on a worker. No model or library is replaced until publication.
	*/
	s_wardrobe_review prepare_wardrobe(const s_wardrobe_request& request, const progress_callback& progress, std::stop_token cancel);

	/*
	* @brief Consumes a reviewed batch once, also on cancellation or failure. Call on a worker.
	*/
	s_library_result publish_wardrobe(c_wardrobe_batch& batch, const progress_callback& progress, std::stop_token cancel);
}
