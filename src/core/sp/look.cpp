// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/look.h"

#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <set>

#include "core/build/guard.h"
#include "core/image/parallel.h"
#include "core/image/srgb.h"
#include "core/sp/cooked_texture.h"
#include "core/sp/pack_texture.h"
#include "core/sp/pack_zen.h"

namespace rt_meshtool::sp {
	namespace {
		constexpr uint32_t large_side = 1024, small_side = 512; // of a picture. the whole figure is at most 768 pixels high
		constexpr size_t many_pictures = 24;                    // from here on all are small, so that memory has a limit
		constexpr int most_parents = 8;
		constexpr uint8_t is_true = 16;
		constexpr float usual_cutoff = .3333f;

		// of a material and then of its parents, the nearest first
		struct s_parameters {
			std::map<std::string, std::string> m_textures; // empty: set to none
			std::map<std::string, std::array<float, 4>> m_colors;
			std::map<std::string, float> m_numbers;
			std::optional<std::string> m_blend;
			std::optional<bool> m_two_sided;
			std::optional<float> m_cutoff;
			std::string m_parent;
			bool m_read = false; // at least the material itself
		};

		std::string imported(const c_zen_parts& parts, int32_t object) {
			const auto place = static_cast<size_t>(-(static_cast<int64_t>(object) + 1));
			if (object >= 0 || place >= parts.m_imports.size() || parts.m_imports[place] >> 62 != 2)
				return {};
			return parts.imported(static_cast<size_t>(parts.m_imports[place] >> 32 & 0x3fffffff));
		}

		void read_settings(property_list& list, const c_zen_parts& parts, s_parameters& result) {
			for (const auto& property : list) {
				const auto name = parts.text(property.m_name);
				if (name == "TwoSided" && !result.m_two_sided)
					result.m_two_sided = (property.m_flags & is_true) != 0;
				else if (name == "BlendMode" && !result.m_blend && property.m_value.size() == sizeof(s_mapped_name))
					result.m_blend = parts.text(property_value<s_mapped_name>(property));
				else if (name == "OpacityMaskClipValue" && !result.m_cutoff && property.m_value.size() == sizeof(float))
					result.m_cutoff = property_value<float>(property);
			}
		}

		template <typename fn>
		void each_parameter(property_list& properties, const char* kind, const c_zen_parts& parts, const fn& take) {
			auto* const list = find_property(properties, kind, parts);
			if (!list)
				return;
			for (auto& entry : list->m_blocks) {
				auto* const info = find_property(entry, "ParameterInfo", parts);
				auto* const value = find_property(entry, "ParameterValue", parts);
				auto* const name = info && !info->m_blocks.empty() ? find_property(info->m_blocks[0], "Name", parts) : nullptr;
				if (name && value)
					take(parts.text(property_value<s_mapped_name>(*name)), *value);
			}
		}

		void read_material(byte_view file, s_parameters& result) {
			const auto parts = c_zen_parts::to_read(file);
			require_data(!parts.m_data.empty(), "a material package is empty");
			const auto leaf = parts.package().substr(parts.package().rfind('/') + 1);
			size_t place = 0;
			for (size_t i = 0; i < parts.m_exports.size(); ++i)
				if (parts.text(parts.m_exports[i].m_name) == leaf)
					place = i;
			c_reader in(parts.m_data[place]);
			in.skip(1);
			auto properties = read_properties(in, parts);
			each_parameter(properties, "TextureParameterValues", parts, [&](const std::string& name, const s_property& value) {
				result.m_textures.try_emplace(name, imported(parts, property_value<int32_t>(value)));
			});
			each_parameter(properties, "VectorParameterValues", parts, [&](const std::string& name, const s_property& value) {
				result.m_colors.try_emplace(name, property_value<std::array<float, 4>>(value));
			});
			each_parameter(properties, "ScalarParameterValues", parts, [&](const std::string& name, const s_property& value) {
				result.m_numbers.try_emplace(name, property_value<float>(value));
			});
			// an instance repeats there what it has from its parents
			if (auto* const overrides = find_property(properties, "BasePropertyOverrides", parts); overrides && !overrides->m_blocks.empty())
				read_settings(overrides->m_blocks[0], parts, result);
			else
				read_settings(properties, parts, result);
			const auto* const parent = find_property(properties, "Parent", parts);
			result.m_parent = parent ? imported(parts, property_value<int32_t>(*parent)) : std::string();
		}

		s_parameters read_chain(const c_packages& packages, const std::string& material, std::stop_token cancel) {
			s_parameters result;
			std::set<std::string> seen;
			auto next = material;
			for (int i = 0; i < most_parents && !next.empty() && seen.insert(next).second; ++i) {
				try {
					const auto file = packages.read(next, cancel);
					if (cancel.stop_requested())
						throw s_cancelled{};
					result.m_parent.clear();
					read_material(file, result);
					result.m_read = true;
				} catch (const c_data_error&) {
					break; // what is known so far
				}
				next = result.m_parent;
			}
			return result;
		}

		s_surface::blend blend_of(const std::string& mode) {
			using blend = s_surface::blend;
			return mode == "BLEND_Masked" ? blend::cutout : mode == "BLEND_Translucent" || mode == "BLEND_AlphaComposite" ? blend::sheer :
				mode == "BLEND_Modulate" ? blend::multiplied : mode == "BLEND_Additive" ? blend::added : blend::closed;
		}

		// the textures of one look by their packages, empty: none
		struct s_wanted {
			std::string m_color, m_normal, m_masks;
		};

		std::string first_of(const s_parameters& parameters, std::initializer_list<const char*> names) {
			for (const auto* const name : names)
				if (const auto found = parameters.m_textures.find(name); found != parameters.m_textures.end() && !found->second.empty())
					return found->second;
			return {};
		}

		// the game darkens with it what light from everywhere hardly reaches
		void add_occlusion(s_image& color, const s_image& masks) {
			color.m_bc.reset();
			constexpr double strength = .7;
			const auto& curve = srgb_curve();
			for (uint32_t y = 0; y < color.m_height; ++y)
				for (uint32_t x = 0; x < color.m_width; ++x) {
					const auto& mask = masks.m_pixels[size_t{ y * uint64_t{ masks.m_height } / color.m_height } * masks.m_width + x * uint64_t{ masks.m_width } / color.m_width];
					auto& pixel = color.m_pixels[size_t{ y } * color.m_width + x];
					const double open = 1. - strength * (1. - mask[2] / 255.);
					for (size_t c = 0; c < 3; ++c)
						pixel[c] = curve.to_byte(curve.light(pixel[c]) * open);
				}
		}
	}

	std::vector<s_look> read_looks(const c_packages& packages, std::span<const std::string> materials, std::stop_token cancel) {
		std::vector<std::string> names(materials.begin(), materials.end());
		std::ranges::sort(names);
		names.erase(std::unique(names.begin(), names.end()), names.end());
		std::erase(names, std::string());

		constexpr uint32_t threads = 8; // the decoders start more of their own
		std::vector<s_parameters> chains(names.size());
		if (!in_parallel(names.size(), threads, cancel, [&](size_t i) { chains[i] = read_chain(packages, names[i], cancel); }))
			throw s_cancelled{};

		std::vector<s_wanted> wanted;
		using texture = std::pair<std::string, bool>; // and if it holds colours
		std::map<texture, std::shared_ptr<const s_image>> pictures;
		for (const auto& chain : chains) {
			auto& each = wanted.emplace_back(s_wanted{ first_of(chain, { "BaseMap", "Base Texture", "BaseColorMap", "BaseColor", "DiffuseMap", "Diffuse" }),
				first_of(chain, { "NormalMap", "Normal Map", "Normal" }), first_of(chain, { "MRA Map", "Skin Mask" }) });
			if (!each.m_color.empty())
				pictures[{ each.m_color, true }];
			if (!each.m_normal.empty())
				pictures[{ each.m_normal, false }];
		}
		const uint32_t side = pictures.size() > many_pictures ? small_side : large_side;
		const auto read = [&](const std::string& package, bool colors, uint32_t most, bool keep_bc = true) -> std::shared_ptr<s_image> {
			try {
				const auto file = packages.read(package, cancel);
				if (cancel.stop_requested())
					throw s_cancelled{};
				const auto streamed = [&](uint64_t offset, uint64_t size) { return packages.read_streamed(package, offset, size, cancel); };
				return std::make_shared<s_image>(read_cooked_texture(file, streamed, colors, most, cancel, keep_bc));
			} catch (const c_data_error&) {
				return nullptr;
			}
		};
		std::vector<std::pair<const texture*, std::shared_ptr<const s_image>*>> jobs;
		for (auto& [what, place] : pictures)
			jobs.emplace_back(&what, &place);
		if (!in_parallel(jobs.size(), threads, cancel, [&](size_t i) {
			const auto& [package, colors] = *jobs[i].first;
			auto picture = read(package, colors, side);
			if (picture && colors) {
				const auto user = std::ranges::find(wanted, package, &s_wanted::m_color);
				if (const auto masks = user->m_masks.empty() ? nullptr : read(user->m_masks, false, small_side, false))
					add_occlusion(*picture, *masks);
			}
			*jobs[i].second = std::move(picture);
		}))
			throw s_cancelled{};

		std::vector<s_look> looks(names.size());
		for (size_t i = 0; i < names.size(); ++i) {
			auto& look = looks[i];
			const auto& chain = chains[i];
			if (!wanted[i].m_color.empty())
				look.m_color = pictures.at({ wanted[i].m_color, true });
			if (!wanted[i].m_normal.empty())
				look.m_normal = pictures.at({ wanted[i].m_normal, false });
			auto& surface = look.m_surface;
			surface.m_normal = look.m_normal.get();
			surface.m_blend = blend_of(chain.m_blend.value_or(std::string()));
			surface.m_cutoff = chain.m_cutoff.value_or(usual_cutoff);
			surface.m_one_sided = chain.m_read && !chain.m_two_sided.value_or(false); // only true is written down
			surface.m_unlit = chain.m_textures.contains("SDF Shadow Map"); // faces and eyes: the game shades them by a drawing, not by their form
			if (surface.m_unlit || chain.m_textures.contains("Skin Mask"))
				surface.m_gain = 1.2f; // the painted skin is greyish, its shaders lift it
			if (const auto opacity = chain.m_numbers.find("Opacity"); opacity != chain.m_numbers.end())
				surface.m_opacity = std::clamp(opacity->second, 0.f, 1.f);
			look.m_hidden = !look.m_color && surface.m_blend != s_surface::blend::closed && surface.m_blend != s_surface::blend::cutout;
		}
		std::vector<s_look> result;
		for (const auto& material : materials) {
			const auto found = std::ranges::lower_bound(names, material);
			result.push_back(found != names.end() && *found == material ? looks[static_cast<size_t>(found - names.begin())] : s_look{});
		}
		return result;
	}

	s_look look_of(const s_source_material& material) {
		const auto fitting = [](texture_levels levels, uint32_t side) {
			const auto found = std::ranges::find_if(levels, [&](const s_image& level) { return (std::max)(level.m_width, level.m_height) <= side; });
			return std::make_shared<s_image>(found == levels.end() ? s_image{} : std::move(*found));
		};
		s_look look;
		auto color = fitting(color_levels(material), large_side);
		if (material.m_occlusion && !color->m_pixels.empty())
			add_occlusion(*color, *fitting(mask_levels(material, false).m_levels, small_side));
		look.m_color = std::move(color);
		if (auto normals = normal_levels(material))
			look.m_normal = fitting(std::move(*normals), large_side);
		look.m_surface.m_normal = look.m_normal.get();
		look.m_surface.m_blend = material.m_cutout ? s_surface::blend::cutout : s_surface::blend::closed;
		look.m_surface.m_cutoff = usual_cutoff; // color_levels puts the file's own limit there
		look.m_surface.m_one_sided = !material.m_two_sided;
		return look;
	}
}
