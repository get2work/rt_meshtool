// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/pack_model.h"

#include <algorithm>
#include <array>

#include "core/build/guard.h"
#include "core/sp/pack_material.h"

namespace rt_meshtool::sp {
	namespace {
		// places in sample_packages. a material: + 1 has a parent that glows, + 2 is two-sided
		enum sample : size_t { color_texture, normal_texture, mask_texture, skin_material, material };

		const std::array<std::string, 8> samples_of_game{
			"/Game/ArtRes/CharRes/Hero/Alf/Default/Role/Textures/T_AlfDefault_Face01_A_D",     // BC7, srgb
			"/Game/ArtRes/CharRes/Hero/Susan/Default/Role/Textures/T_SusanDefault_Body01_A_N", // BC5
			"/Game/ArtRes/CharRes/Hero/Alf/Default/Role/Textures/T_AlfDefault_Face01_A_DynAO", // BC7, linear
			"/Game/ArtRes/CharRes/Hero/Susan/Default/Role/Materials/Combat/MI_SusanDefault_C_Skin01_A",
			"/Game/ArtRes/CharRes/Hero/Ashley/Assistant/Role/Materials/Combat/MI_AshleyAssistant_C_Body01_B",
			"/Game/ArtRes/CharRes/Hero/Susan/Default/Role/Materials/Combat/MI_SusanDefault_C_Body01_A",
			"/Game/ArtRes/CharRes/Hero/Susan/Default/Role/Materials/Combat/MI_SusanDefault_C_Hat01_A",
			"/Game/ArtRes/CharRes/Hero/Tinsley/Default/Role/Materials/Combat/MI_TinsleyDefault_C_Body01_A",
		};

		// "Body01_A" of ".../MI_SusanDefault_C_Body01_A"
		std::string short_name(std::string_view material) {
			constexpr std::string_view mark = "_C_";
			const auto leaf = material.substr(material.rfind('/') + 1);
			const auto at = leaf.find(mark);
			return std::string(at == leaf.npos ? leaf : leaf.substr(at + mark.size()));
		}
	}

	s_image card_picture(const texture_levels& levels) {
		constexpr uint32_t side = 512;
		const auto fits = std::ranges::find_if(levels, [](const s_image& level) { return (std::max)(level.m_width, level.m_height) <= side; });
		return fits == levels.end() ? s_image{} : *fits;
	}

	std::span<const std::string> sample_packages() { return samples_of_game; }

	/*
	* @param check - true: the packages are made from the game's samples as always, but with a few pixels instead of the pictures, and thrown away.
	*/
	static void dress(const s_model_source& source, const s_body_report& report, std::string_view word, std::span<const byte_buffer> samples,
		std::stop_token cancel, const std::function<void(float)>& progress, bool check, s_dressed_model& result) {
		require_data(samples.size() == samples_of_game.size(), "the samples from the game are not complete");
		const auto& slots = report.m_slots;
		result.m_pictures.resize(slots.size());
		size_t done = 0;
		const size_t all = 4 * static_cast<size_t>(std::ranges::count_if(slots, [](const s_body_slot& slot) { return slot.m_material.has_value(); }));
		const auto step = [&] {
			if (cancel.stop_requested())
				throw s_cancelled{};
			if (progress)
				progress(static_cast<float>((std::min)(++done, all)) / static_cast<float>(all));
		};
		const auto add = [&](s_cooked_package package) {
			if (!check)
				result.m_packages.push_back(std::move(package));
		};
		const auto use = [&](size_t index) -> byte_view {
			if (!check && std::ranges::find(result.m_samples, index) == result.m_samples.end())
				result.m_samples.push_back(index);
			return samples[index];
		};
		const texture_levels few{ { 4, 4, std::vector<std::array<uint8_t, 4>>(16) } };
		for (size_t i = 0; i < slots.size(); ++i) {
			const auto& slot = slots[i];
			if (!slot.m_material)
				continue;
			const auto& look = source.m_materials.at(*slot.m_material);
			s_new_material wanted{ slot.m_package, {}, std::nullopt, slot.m_skin };
			const auto add_texture = [&](sample kind, std::string_view ending, const char* parameter, const texture_levels& levels) {
				const auto name = std::string(word) + "/T_" + std::string(word) + "_" + short_name(slot.m_package) + std::string(ending);
				auto texture = make_texture(use(kind), "/Game/ModelChanger/" + name, levels, cancel);
				if (!texture)
					throw s_cancelled{};
				wanted.m_textures.push_back({ parameter, texture->m_package });
				add(std::move(*texture));
			};
			{
				const auto levels = check ? few : color_levels(look);
				result.m_pictures[i] = card_picture(levels);
				add_texture(color_texture, "_D", "BaseMap", levels);
				step();
			}
			if (look.m_normal)
				add_texture(normal_texture, "_N", "NormalMap", check ? few : normal_levels(look).value());
			step();
			// without one the game's skin has good values of its own, but everything else would be metal
			if (!slot.m_skin || look.m_metal_rough || look.m_occlusion) {
				const auto masks = check ? s_mask_levels{ few, glow_color(look, slot.m_skin) } : mask_levels(look, slot.m_skin);
				wanted.m_glow = masks.m_glow;
				add_texture(mask_texture, "_MRA", slot.m_skin ? "Skin Mask" : "MRA Map", masks.m_levels);
			}
			step();
			const size_t like = slot.m_skin ? size_t{ skin_material } : size_t{ material } + (wanted.m_glow ? 1 : 0) + (look.m_two_sided ? 2 : 0);
			add(make_material(use(like), wanted));
			step();
		}
	}

	void check_dress(const s_model_source& source, const s_body_report& report, std::span<const byte_buffer> samples, std::stop_token cancel) {
		s_dressed_model unused;
		dress(source, report, "Check", samples, cancel, {}, true, unused);
	}

	s_dressed_model dress_body(s_cooked_package body, const s_model_source& source, const s_body_report& report, std::string_view word,
		std::span<const byte_buffer> samples, std::stop_token cancel, const std::function<void(float)>& progress) {
		s_dressed_model result;
		result.m_packages.push_back(std::move(body));
		dress(source, report, word, samples, cancel, progress, false, result);
		return result;
	}
}
