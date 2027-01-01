// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/pack_texture.h"

#include <algorithm>
#include <bit>
#include <cmath>

#include "core/image/bc5.h"
#include "core/image/srgb.h"
#include "core/image/texture.h"
#include "core/sp/model_image.h"
#include "core/sp/model_math.h"
#include "core/sp/pack_hash.h"
#include "core/sp/pack_zen.h"

namespace rt_meshtool::sp {
	namespace {
		using picture = std::shared_ptr<const s_source_image>;
		using size = std::array<uint32_t, 2>;

		constexpr uint32_t smallest_side = 128, largest_side = 2048;
		constexpr uint32_t largest_inline = 64;
		constexpr uint32_t inline_bulk = 0x48, streamed_bulk = 0x10501; // as in every character texture of the game
		constexpr double game_cutoff = 0.3333; // its materials cut away what has less alpha

		void check_picture(const s_source_image& image) {
			if (!image.m_width || !image.m_height || image.m_width > largest_source_side || image.m_height > largest_source_side ||
				image.m_rgba.size() != size_t{ 4 } * image.m_width * image.m_height)
				refuse_data("a picture in the model is empty, damaged or too large", problem_kind::not_supported);
		}

		// one size for all that go into one texture
		size common_size(std::initializer_list<const s_source_image*> images) {
			size largest{ 1, 1 };
			for (const auto* image : images)
				if (image) {
					check_picture(*image);
					largest = { (std::max)(largest[0], image->m_width), (std::max)(largest[1], image->m_height) };
				}
			return { texture_side(largest[0]), texture_side(largest[1]) };
		}

		s_image scaled(const s_source_image& source, size wanted, bool srgb) {
			s_image image{ source.m_width, source.m_height, std::vector<std::array<uint8_t, 4>>(size_t{ source.m_width } * source.m_height) };
			std::memcpy(image.m_pixels.data(), source.m_rgba.data(), source.m_rgba.size());
			return wanted == size{ source.m_width, source.m_height } ? image : resized(image, wanted[0], wanted[1], srgb);
		}

		std::optional<s_image> scaled(const picture& source, size wanted, bool srgb) {
			return source ? std::optional(scaled(*source, wanted, srgb)) : std::nullopt;
		}

		s_image empty_image(size wanted) {
			return { wanted[0], wanted[1], std::vector<std::array<uint8_t, 4>>(size_t{ wanted[0] } * wanted[1]) };
		}

		uint8_t to_byte(double value) { return round_to_byte(std::clamp(value, 0., 1.)); }

		texture_levels with_smaller(s_image top, bool srgb) {
			auto smaller = smaller_levels(top, srgb);
			texture_levels levels;
			levels.reserve(smaller.size() + 1);
			levels.push_back(std::move(top));
			std::ranges::move(smaller, std::back_inserter(levels));
			return levels;
		}

		double finite(double value) {
			if (!std::isfinite(value))
				refuse_data("a material of the model has a value that is no number", problem_kind::file_damaged);
			return value;
		}

		s_image normal_image(const std::vector<vec3>& normals, uint32_t width, uint32_t height) {
			auto image = empty_image({ width, height });
			for (size_t i = 0; i < normals.size(); ++i) {
				for (size_t c = 0; c < 3; ++c)
					image.m_pixels[i][c] = to_byte((normals[i][c] + 1) * 127.5 / 255.);
				image.m_pixels[i][3] = 255;
			}
			return image;
		}

		struct s_glow {
			s_image m_picture; // empty: the same light everywhere
			vec3 m_factor;

			vec3 light(size_t i) const {
				const auto& curve = srgb_curve();
				vec3 each;
				for (size_t c = 0; c < 3; ++c)
					each[c] = (m_picture.m_pixels.empty() ? 1. : curve.light(m_picture.m_pixels[i][c])) * m_factor[c];
				return each;
			}
		};

		vec3 glow_factor(const s_source_material& material) {
			vec3 factor;
			for (size_t c = 0; c < 3; ++c)
				factor[c] = (std::max)(finite(material.m_emissive_factor[c]), 0.);
			return factor;
		}

		bool glows(const s_source_material& material) { return std::ranges::max(glow_factor(material)) > 0; }

		size mask_size(const s_source_material& material) {
			return common_size({ material.m_metal_rough.get(), material.m_occlusion.get(), glows(material) ? material.m_emissive.get() : nullptr });
		}

		s_glow glow_of(const s_source_material& material, size wanted) {
			auto picture = scaled(material.m_emissive, wanted, true);
			return { picture ? std::move(*picture) : s_image{}, glow_factor(material) };
		}

		struct s_glow_color {
			std::array<float, 3> m_color{};
			double m_strongest = 0.; // too weak to see: it does not glow
		};

		s_glow_color color_of(const s_glow& glow, size_t pixels) {
			s_glow_color result;
			double squares = 0.;
			vec3 sum{};
			for (size_t i = 0; i < pixels; ++i) {
				const auto each = glow.light(i);
				const double strength = std::ranges::max(each);
				result.m_strongest = (std::max)(result.m_strongest, strength);
				squares += strength * strength;
				for (size_t c = 0; c < 3; ++c)
					sum[c] += each[c] * strength;
			}
			if (result.m_strongest > 0.01)
				for (size_t c = 0; c < 3; ++c)
					result.m_color[c] = static_cast<float>(sum[c] / squares * result.m_strongest);
			else
				result.m_strongest = 0.;
			return result;
		}

		// what comes before and after the pixels in the one export of a texture package
		struct s_texture_layout {
			property_list m_properties;
			uint8_t m_control = 0;
			std::array<uint8_t, 4> m_strip{};
			s_mapped_name m_format{}, m_last{};
			uint32_t m_packed = 0;
			std::string m_format_text;
		};

		std::string read_text(c_reader& in) {
			const auto length = in.read<int32_t>();
			require_data(length > 1 && length <= 64, "a texture of the game has no readable pixel format");
			const auto bytes = in.view(static_cast<size_t>(length));
			require_data(!bytes.back(), "a texture of the game has no readable pixel format");
			return { bytes.begin(), bytes.end() - 1 };
		}

		s_texture_layout read_layout(const c_zen_parts& package) {
			require_data(package.m_data.size() == 1, "a texture package of the game has more than one export");
			c_reader in(package.m_data[0]);
			s_texture_layout layout;
			layout.m_control = in.read<uint8_t>();
			layout.m_properties = read_properties(in, package);
			require_data(!in.read<uint32_t>(), "a texture of the game has an object id");
			layout.m_strip = in.read<std::array<uint8_t, 4>>();
			require_data(in.read<uint32_t>() == 1 && in.read<uint32_t>() == 1, "a texture of the game has no cooked pixels");
			layout.m_format = in.read<s_mapped_name>();
			const size_t start = in.position();
			const auto skip = in.read<int64_t>();
			require_data(skip > 0 && static_cast<uint64_t>(skip) <= in.left() + 8, "a texture of the game ends too early");
			const auto placeholder = in.view(16);
			require_data(std::ranges::all_of(placeholder, [](uint8_t each) { return !each; }), "a texture of the game has derived data");
			in.skip(8); // its size
			layout.m_packed = in.read<uint32_t>();
			require_data(layout.m_packed == 1, "a texture of the game is no plain picture");
			layout.m_format_text = read_text(in);
			require_data(package.text(layout.m_format) == layout.m_format_text, "a texture of the game has more than one pixel format");
			c_reader end(package.m_data[0], start + static_cast<size_t>(skip));
			layout.m_last = end.read<s_mapped_name>();
			require_data(package.text(layout.m_last) == "None" && !end.left(), "a texture of the game has more than one pixel format");
			return layout;
		}
	}

	uint32_t texture_side(uint32_t side) {
		const double exponent = std::nearbyint(std::log2(static_cast<double>((std::max)(side, 1u))));
		return std::clamp(1u << static_cast<uint32_t>(exponent), smallest_side, largest_side);
	}

	texture_levels color_levels(const s_source_material& material) {
		const auto wanted = common_size({ material.m_base.get() });
		const auto base = scaled(material.m_base, wanted, true);
		const auto& curve = srgb_curve();
		const double cutoff = std::clamp(finite(material.m_cutoff), 0., 1.);
		std::array<double, 4> factor;
		for (size_t c = 0; c < 4; ++c)
			factor[c] = finite(material.m_base_factor[c]);
		auto image = empty_image(wanted);
		for (size_t i = 0; i < image.m_pixels.size(); ++i) {
			const auto source = base ? base->m_pixels[i] : std::array<uint8_t, 4>{ 255, 255, 255, 255 };
			auto& pixel = image.m_pixels[i];
			for (size_t c = 0; c < 3; ++c)
				pixel[c] = curve.to_byte(curve.light(source[c]) * factor[c]);
			double alpha = 1.;
			if (material.m_cutout) { // the file's own limit goes to where the game has its
				alpha = source[3] / 255. * factor[3];
				alpha = alpha < cutoff ? alpha / (std::max)(cutoff, 1e-6) * game_cutoff
					: game_cutoff + (alpha - cutoff) / (std::max)(1 - cutoff, 1e-6) * (1 - game_cutoff);
			}
			pixel[3] = to_byte(alpha);
		}
		return with_smaller(std::move(image), true);
	}

	std::optional<texture_levels> normal_levels(const s_source_material& material) {
		if (!material.m_normal)
			return std::nullopt;
		auto [width, height] = common_size({ material.m_normal.get() });
		auto source = scaled(*material.m_normal, { width, height }, false);
		if (const double scale = finite(material.m_normal_scale); scale != 1)
			for (auto& p : source.m_pixels) {
				const vec3 n = unit({ (p[0] / 127.5 - 1) * scale, (p[1] / 127.5 - 1) * scale, p[2] / 127.5 - 1 });
				for (size_t c = 0; c < 3; ++c)
					p[c] = static_cast<uint8_t>(std::lround((n[c] + 1) * 127.5));
			}
		std::vector<vec3> normals(source.m_pixels.size());
		for (size_t i = 0; i < normals.size(); ++i) {
			const auto part = [&](size_t c) { return source.m_pixels[i][c] / 255. * 2 - 1; };
			normals[i] = unit({ part(0), -part(1), part(2) });
		}
		texture_levels levels{ normal_image(normals, width, height) };
		while (width > 1 || height > 1) {
			const size_t from = width, down = height > 1 ? 1 : 0, across = width > 1 ? 1 : 0;
			width = (std::max)(width / 2, 1u);
			height = (std::max)(height / 2, 1u);
			std::vector<vec3> smaller(size_t{ width } * height);
			for (size_t y = 0; y < height; ++y)
				for (size_t x = 0; x < width; ++x) {
					const size_t first = (y << down) * from + (x << across);
					const auto &a = normals[first], &b = normals[first + down * from], &c = normals[first + across], &d = normals[first + down * from + across];
					smaller[y * width + x] = unit((a + b) + (c + d)); // a mean, the length is made 1 anyway
				}
			normals = std::move(smaller);
			levels.push_back(normal_image(normals, width, height));
		}
		return levels;
	}

	std::optional<std::array<float, 3>> glow_color(const s_source_material& material, bool skin) {
		if (skin || !glows(material))
			return std::nullopt;
		const auto wanted = mask_size(material);
		const auto [color, strongest] = color_of(glow_of(material, wanted), size_t{ wanted[0] } * wanted[1]);
		return strongest > 0 ? std::optional(color) : std::nullopt;
	}

	s_mask_levels mask_levels(const s_source_material& material, bool skin) {
		const auto wanted = mask_size(material);
		const auto metal_rough = scaled(material.m_metal_rough, wanted, false), occlusion = scaled(material.m_occlusion, wanted, false);
		const double metallic = finite(material.m_metallic), roughness = finite(material.m_roughness), strength = finite(material.m_occlusion_strength);
		auto image = empty_image(wanted);
		for (size_t i = 0; i < image.m_pixels.size(); ++i) {
			auto& pixel = image.m_pixels[i];
			pixel[0] = skin ? 0 : to_byte(metallic * (metal_rough ? metal_rough->m_pixels[i][2] / 255. : 1.));
			pixel[1] = to_byte(roughness * (metal_rough ? metal_rough->m_pixels[i][1] / 255. : 1.));
			pixel[2] = occlusion ? occlusion->m_pixels[i][0] : uint8_t{ 255 };
			if (strength != 1)
				pixel[2] = static_cast<uint8_t>(std::lround(255 + strength * (pixel[2] - 255)));
		}
		s_mask_levels result;
		if (glows(material) && !skin) {
			const auto glow = glow_of(material, wanted);
			const auto [color, strongest] = color_of(glow, image.m_pixels.size());
			if (strongest > 0) {
				for (size_t i = 0; i < image.m_pixels.size(); ++i)
					image.m_pixels[i][3] = to_byte(std::ranges::max(glow.light(i)) / strongest);
				result.m_glow = color;
			}
		}
		result.m_levels = with_smaller(std::move(image), false);
		return result;
	}

	std::optional<s_cooked_package> make_texture(byte_view sample, const std::string& package, const texture_levels& levels, std::stop_token cancel) {
		c_zen_parts parts(sample);
		auto layout = read_layout(parts);
		const bool bc7 = layout.m_format_text == "PF_BC7";
		if (!bc7 && layout.m_format_text != "PF_BC5")
			refuse_data("a texture of the game that serves as a sample has another pixel format than expected", problem_kind::not_supported);
		require_data(!levels.empty() && levels.size() <= 16 && std::has_single_bit(levels[0].m_width) && std::has_single_bit(levels[0].m_height), "a new texture has no valid size");
		const size measured{ levels[0].m_width, levels[0].m_height };
		if (auto* const imported = find_property(layout.m_properties, "ImportedSize", parts))
			set_property(*imported, measured);
		if (auto* const id = find_property(layout.m_properties, "LightingGuid", parts)) // any, but its own
			set_property(*id, std::array{ package_id(package), package_id(package + "#") });

		c_writer out, bulk;
		out.write(layout.m_control);
		write_properties(out, layout.m_properties, parts);
		out.zeros(4); // no object id
		out.write(layout.m_strip);
		out.write<uint32_t>(1);
		out.write<uint32_t>(1);
		out.write(layout.m_format);
		const size_t start = out.size();
		out.zeros(8 + 16);
		out.write(measured);
		out.write(layout.m_packed);
		out.write(static_cast<int32_t>(layout.m_format_text.size() + 1));
		out.add(layout.m_format_text);
		out.zeros(1 + 4); // and the first level
		out.write(static_cast<uint32_t>(levels.size()));
		parts.m_bulk.clear();
		for (const auto& level : levels) {
			const auto blocks = bc7 ? encode_bc7(level, cancel) : encode_bc5(level, cancel);
			if (cancel.stop_requested())
				return std::nullopt;
			require_data(blocks.size() == bc7_size(level.m_width, level.m_height), "a level of a new texture is not valid");
			const bool inside = (std::max)(level.m_width, level.m_height) <= largest_inline;
			out.write(static_cast<uint32_t>(parts.m_bulk.size()));
			parts.m_bulk.push_back({ static_cast<int64_t>(inside ? out.size() : bulk.size()), -1, static_cast<int64_t>(blocks.size()), inside ? inline_bulk : streamed_bulk, 0 });
			(inside ? out : bulk).add(blocks);
			out.write(level.m_width);
			out.write(level.m_height);
			out.write<uint32_t>(1);
		}
		out.zeros(4); // not virtual
		const auto skip = static_cast<int64_t>(out.size() - start);
		out.write(layout.m_last);
		parts.m_data[0] = out.take();
		std::memcpy(parts.m_data[0].data() + start, &skip, sizeof(skip));
		parts.rename(package);
		return s_cooked_package{ package, parts.bytes(), bulk.take() };
	}
}
