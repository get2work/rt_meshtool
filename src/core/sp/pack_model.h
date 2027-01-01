// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <functional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "core/image/bc7.h"
#include "core/sp/cooked_package.h"
#include "core/sp/model_body.h"
#include "core/sp/model_source.h"
#include "core/sp/pack_texture.h"

// everything around the body: which packages of the game are read, and the textures and materials of the new model
namespace rt_meshtool::sp {
	inline constexpr std::string_view body_package = "/Game/ArtRes/CharRes/Hero/Susan/Default/Role/Meshes/Combat/SK_SusanDefault_C_Body01"; // the only one so far
	inline constexpr size_t body_slots = 5; // of its materials. known before the game is

	std::span<const std::string> sample_packages(); // for dress_body, in this order

	s_image card_picture(const texture_levels& levels); // the level that is large enough for a picture of the whole model

	struct s_dressed_model {
		std::vector<s_cooked_package> m_packages; // the body first
		std::vector<s_image> m_pictures;          // base colour for each slot of the body, small, for the card. empty: keeps the game's material
		std::vector<size_t> m_samples;            // indices in sample_packages actually used for the model
	};

	/*
	* @brief Throws what dress_body would throw for this model, without making its textures.
	*/
	void check_dress(const s_model_source& source, const s_body_report& report, std::span<const byte_buffer> samples, std::stop_token cancel);

	/*
	* @param word - letters and digits that no other model has: the new textures are called by it.
	* @param samples - what the game has for sample_packages.
	* @param progress - 0 to 1, can be empty.
	* @brief The materials keep the names of the game's, because its levels refer to them by name. The textures are new. Throws s_cancelled after a cancel.
	*/
	s_dressed_model dress_body(s_cooked_package body, const s_model_source& source, const s_body_report& report, std::string_view word,
		std::span<const byte_buffer> samples, std::stop_token cancel, const std::function<void(float)>& progress = {});
}
