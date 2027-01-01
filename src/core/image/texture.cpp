// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/image/texture.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>

#include "core/image/parallel.h"
#include "core/image/srgb.h"

#pragma fp_contract (off)

namespace rt_meshtool {
	namespace {
		constexpr size_t old_header = 128, new_header = 148;

		uint32_t number(std::span<const uint8_t> bytes, size_t at) {
			uint32_t value = 0;
			std::memcpy(&value, bytes.data() + at, sizeof(value));
			return value;
		}

		uint32_t level_count(uint32_t width, uint32_t height) {
			return static_cast<uint32_t>(std::bit_width((std::max)(width, height)));
		}

		enum class pixel_format : uint8_t { none, bc1, bc2, bc3, bc7, rgba, rgbx, bgra, bgrx };

		uint64_t level_size(pixel_format format, uint32_t width, uint32_t height) {
			switch (format) {
			case pixel_format::bc1: return bc7_size(width, height) / 2;
			case pixel_format::bc2:
			case pixel_format::bc3:
			case pixel_format::bc7: return bc7_size(width, height);
			default: return uint64_t{ width } * height * 4;
			}
		}

		struct s_dxgi_format {
			uint32_t m_number;
			pixel_format m_format;
			bool m_srgb;
		};
		constexpr s_dxgi_format dxgi_formats[] = {
			{ 28, pixel_format::rgba, false }, { 29, pixel_format::rgba, true },
			{ 71, pixel_format::bc1, false }, { 72, pixel_format::bc1, true },
			{ 74, pixel_format::bc2, false }, { 75, pixel_format::bc2, true },
			{ 77, pixel_format::bc3, false }, { 78, pixel_format::bc3, true },
			{ 87, pixel_format::bgra, false }, { 91, pixel_format::bgra, true },
			{ 88, pixel_format::bgrx, false }, { 93, pixel_format::bgrx, true },
			{ 98, pixel_format::bc7, false }, { 99, pixel_format::bc7, true },
		};

		pixel_format old_format(std::span<const uint8_t> file) {
			const uint32_t flags = number(file, 80);
			if (flags & 4) {
				const std::string_view code(reinterpret_cast<const char*>(file.data()) + 84, 4);
				return code == "DXT1" ? pixel_format::bc1 : code == "DXT3" ? pixel_format::bc2 : code == "DXT5" ? pixel_format::bc3 : pixel_format::none;
			}
			if (!(flags & 0x40) || number(file, 88) != 32 || number(file, 96) != 0xff00)
				return pixel_format::none;
			const uint32_t red = number(file, 92), blue = number(file, 100);
			const bool alpha = flags & 1;
			if (alpha && number(file, 104) != 0xff000000)
				return pixel_format::none;
			if (red == 0xff && blue == 0xff0000)
				return alpha ? pixel_format::rgba : pixel_format::rgbx;
			if (red == 0xff0000 && blue == 0xff)
				return alpha ? pixel_format::bgra : pixel_format::bgrx;
			return pixel_format::none;
		}

		using pixel = std::array<uint8_t, 4>;

		pixel color_565(uint32_t value) {
			const uint32_t red = value >> 11 & 31, green = value >> 5 & 63, blue = value & 31;
			return { static_cast<uint8_t>(red << 3 | red >> 2), static_cast<uint8_t>(green << 2 | green >> 4), static_cast<uint8_t>(blue << 3 | blue >> 2), 255 };
		}

		rgba_block decode_old_block(pixel_format format, const uint8_t* bytes) {
			const uint8_t* const colors = bytes + (format == pixel_format::bc1 ? 0 : 8);
			const uint32_t first = colors[0] | colors[1] << 8, second = colors[2] | colors[3] << 8;
			std::array<pixel, 4> palette{ color_565(first), color_565(second) };
			for (size_t c = 0; c < 3; ++c) {
				const int a = palette[0][c], b = palette[1][c];
				const bool four = first > second || format != pixel_format::bc1;
				palette[2][c] = static_cast<uint8_t>(four ? (2 * a + b) / 3 : (a + b) / 2);
				palette[3][c] = static_cast<uint8_t>(four ? (a + 2 * b) / 3 : 0);
				palette[2][3] = 255;
				palette[3][3] = four ? 255 : 0;
			}
			uint64_t alphas = 0;
			std::memcpy(&alphas, bytes, sizeof(alphas));
			std::array<int, 8> steps{ bytes[0], bytes[1] };
			for (int i = 2; i < 8; ++i) {
				if (steps[0] > steps[1])
					steps[i] = ((8 - i) * steps[0] + (i - 1) * steps[1]) / 7;
				else
					steps[i] = i == 6 ? 0 : i == 7 ? 255 : ((6 - i) * steps[0] + (i - 1) * steps[1]) / 5;
			}
			rgba_block pixels;
			for (size_t i = 0; i < 16; ++i) {
				pixels[i] = palette[colors[4 + i / 4] >> (2 * (i % 4)) & 3];
				if (format == pixel_format::bc2)
					pixels[i][3] = static_cast<uint8_t>((alphas >> (4 * i) & 15) * 17);
				else if (format == pixel_format::bc3)
					pixels[i][3] = static_cast<uint8_t>(steps[alphas >> (16 + 3 * i) & 7]);
			}
			return pixels;
		}

		// bytes holds level_size of the format
		s_image decode_level(pixel_format format, std::span<const uint8_t> bytes, uint32_t width, uint32_t height) {
			s_image image{ width, height, {} };
			image.m_pixels.resize(size_t{ width } * height);
			if (format == pixel_format::bc1 || format == pixel_format::bc2 || format == pixel_format::bc3) {
				const size_t across = (size_t{ width } + 3) / 4, step = format == pixel_format::bc1 ? 8 : 16;
				in_parallel((size_t{ height } + 3) / 4, 0, {}, [&](size_t row) {
					for (size_t column = 0; column < across; ++column) {
						const auto block = decode_old_block(format, bytes.data() + (row * across + column) * step);
						for (size_t i = 0; i < 16; ++i)
							if (row * 4 + i / 4 < height && column * 4 + i % 4 < width)
								image.m_pixels[(row * 4 + i / 4) * width + column * 4 + i % 4] = block[i];
					}
				});
				return image;
			}
			std::memcpy(image.m_pixels.data(), bytes.data(), image.m_pixels.size() * 4);
			for (auto& each : image.m_pixels) {
				if (format == pixel_format::bgra || format == pixel_format::bgrx)
					std::swap(each[0], each[2]);
				if (format == pixel_format::rgbx || format == pixel_format::bgrx)
					each[3] = 255;
			}
			return image;
		}

		bool refuse(s_problem& problem, problem_kind kind, std::string_view name, std::string detail) {
			problem = { kind, std::string(name), 0, std::move(detail) };
			return false;
		}

		struct s_dds_header {
			s_texture m_texture;
			pixel_format m_format = pixel_format::none;
			bool m_other_space = false; // the file is srgb where linear is wanted, or the other way round
			uint32_t m_levels = 1; // to take from the file
			size_t m_pixels = 0;   // where they begin
		};

		bool read_header(std::span<const uint8_t> file, std::string_view name, bool srgb, s_dds_header& header, s_problem& problem) {
			if (file.size() < old_header || number(file, 0) != 0x20534444 || number(file, 4) != 124)
				return refuse(problem, problem_kind::file_damaged, name, "it is not a .dds file");
			auto& texture = header.m_texture;
			texture.m_height = number(file, 12);
			texture.m_width = number(file, 16);
			texture.m_srgb = srgb;
			header.m_pixels = old_header;
			bool flat = !(number(file, 112) & 0x20fe00); // no cube, no volume
			if (number(file, 84) == 0x30315844 && number(file, 80) & 4) {
				if (file.size() < new_header)
					return refuse(problem, problem_kind::file_damaged, name, "it ends inside of its header");
				header.m_pixels = new_header;
				flat &= number(file, 132) == 3 && !(number(file, 136) & 4) && number(file, 140) <= 1;
				const uint32_t dxgi = number(file, 128);
				const auto* const known = std::ranges::find(dxgi_formats, dxgi, &s_dxgi_format::m_number);
				if (known == std::end(dxgi_formats))
					return refuse(problem, problem_kind::not_supported, name, std::string(name) + " has the texture format " + std::to_string(dxgi) + ", save it as BC7 " + (srgb ? "sRGB" : "linear"));
				header.m_other_space = known->m_srgb != srgb;
				header.m_format = known->m_format;
			} else {
				header.m_format = old_format(file); // says nothing about its colour space
				if (header.m_format == pixel_format::none)
					return refuse(problem, problem_kind::not_supported, name, std::string(name) + " has an old texture format, save it as BC7");
			}
			if (!flat)
				return refuse(problem, problem_kind::not_supported, name, std::string(name) + " is not one flat picture");
			const uint32_t width = texture.m_width, height = texture.m_height;
			texture.m_file_width = width;
			texture.m_file_height = height;
			constexpr uint32_t largest_file = 65536;
			if (!width || !height || (std::max)(width, height) > largest_file)
				return refuse(problem, problem_kind::file_damaged, name, std::string(name) + " says it is " + std::to_string(width) + " x " + std::to_string(height) + " pixels");
			if (number(file, 28) == level_count(width, height) && std::has_single_bit(width) && std::has_single_bit(height))
				header.m_levels = level_count(width, height);
			uint64_t wanted = header.m_pixels;
			for (uint32_t i = 0; i < header.m_levels; ++i)
				wanted += level_size(header.m_format, (std::max)(width >> i, 1u), (std::max)(height >> i, 1u));
			if (file.size() < wanted)
				return refuse(problem, problem_kind::file_damaged, name, "it has " + std::to_string(file.size()) + " bytes, " + std::to_string(wanted) + " are needed");
			return true;
		}
	}

	static uint64_t bc_bytes(uint32_t format, uint32_t width, uint32_t height) noexcept {
		const uint32_t divisor = format == 1 || format == 4 ? 2 : 1;
		uint64_t total = 0;
		for (;;) {
			total += bc7_size(width, height) / divisor;
			if (width == 1 && height == 1)
				return total;
			width = (std::max)(width / 2, 1u);
			height = (std::max)(height / 2, 1u);
		}
	}

	static size_t bc_chain_size(uint32_t format, uint32_t width, uint32_t height) noexcept {
		if (!width || !height || width > 512 || height > 512 || width % 4 || height % 4 || !format || (format > 5 && format != 7))
			return 0;
		return static_cast<size_t>(bc_bytes(format, width, height));
	}

	static bool detail_fits(uint32_t format, uint32_t width, uint32_t height, size_t bytes) noexcept {
		return (format == 1 || format == 2 || format == 3 || format == 7) && width && height &&
			width <= largest_texture_side && height <= largest_texture_side && width % 4 == 0 && height % 4 == 0 && bytes <= 32 * 1024 * 1024;
	}

	bool valid_preview_detail(const s_bc_chain& chain) noexcept {
		return detail_fits(chain.m_format, chain.m_width, chain.m_height, chain.m_blocks.size()) &&
			chain.m_blocks.size() == bc_bytes(chain.m_format, chain.m_width, chain.m_height);
	}

	bool valid_bc_chain(const s_bc_chain& chain) noexcept {
		return !chain.m_blocks.empty() && chain.m_blocks.size() == bc_chain_size(chain.m_format, chain.m_width, chain.m_height);
	}

	std::shared_ptr<const s_bc_chain> make_bc_chain(uint32_t format, const s_image& picture, std::span<const uint8_t> blocks) {
		if (blocks.empty() || blocks.size() != bc_chain_size(format, picture.m_width, picture.m_height))
			return {};
		return std::make_shared<const s_bc_chain>(s_bc_chain{ format, picture.m_width, picture.m_height, { blocks.begin(), blocks.end() } });
	}

	// what the shader saw through the mod loader, written in the colour space of the game's texture
	static void change_space(s_image& image, bool to_srgb) {
		image.m_bc.reset();
		const auto& curve = srgb_curve();
		std::array<uint8_t, 256> table;
		for (size_t i = 0; i < 256; ++i)
			table[i] = to_srgb ? curve.to_byte(i / 255.) : round_to_byte(curve.light(static_cast<uint8_t>(i)));
		for (auto& pixel : image.m_pixels)
			for (size_t c = 0; c < 3; ++c)
				pixel[c] = table[pixel[c]];
	}

	// the sides it is scaled to, the same for the header alone
	static std::array<uint32_t, 2> scaled_sides(uint32_t width, uint32_t height, uint32_t most) {
		if (std::has_single_bit(width) && std::has_single_bit(height) && (std::max)(width, height) <= largest_texture_side)
			return { width, height };
		most = most ? (std::min)(most, largest_texture_side) : largest_texture_side;
		const double scale = (std::min)(1., static_cast<double>(most) / (std::max)(width, height)); // both sides alike
		const auto side = [scale](uint32_t each) { return std::bit_floor((std::max)(static_cast<uint32_t>(each * scale), 1u)); };
		return { side(width), side(height) };
	}

	std::optional<s_texture> read_dds(std::span<const uint8_t> file, std::string_view name, bool srgb, s_problem& problem, bool header_only, std::stop_token cancel, uint32_t most_side) {
		s_dds_header header;
		if (!read_header(file, name, srgb, header, problem))
			return std::nullopt;
		auto& texture = header.m_texture;
		const auto [new_width, new_height] = scaled_sides(texture.m_width, texture.m_height, most_side);
		texture.m_space_changed = header.m_other_space;
		if (new_width != texture.m_width || new_height != texture.m_height || header.m_other_space) {
			texture.m_width = new_width;
			texture.m_height = new_height;
			if (header_only)
				return std::move(texture);
			const auto first = file.subspan(header.m_pixels, static_cast<size_t>(level_size(header.m_format, texture.m_file_width, texture.m_file_height)));
			auto picture = header.m_format == pixel_format::bc7 ? decode_bc7(first, texture.m_file_width, texture.m_file_height) : decode_level(header.m_format, first, texture.m_file_width, texture.m_file_height);
			if (header.m_other_space)
				change_space(picture, srgb);
			while (picture.m_width >= 4 * new_width && picture.m_height >= 4 * new_height) // the filter would read many pixels for each
				picture = halved(picture, srgb);
			if (picture.m_width != new_width || picture.m_height != new_height)
				picture = resized(picture, new_width, new_height, srgb);
			texture.m_levels.push_back(encode_bc7(picture, cancel));
			if (cancel.stop_requested())
				return std::nullopt;
			return std::move(texture);
		}
		size_t at = header.m_pixels;
		for (uint32_t i = 0; i < header.m_levels && !header_only; ++i) {
			const uint32_t width = (std::max)(texture.m_width >> i, 1u), height = (std::max)(texture.m_height >> i, 1u);
			const auto level = file.subspan(at, static_cast<size_t>(level_size(header.m_format, width, height)));
			at += level.size();
			if (header.m_format == pixel_format::bc7)
				texture.m_levels.emplace_back(level.begin(), level.end());
			else
				texture.m_levels.push_back(encode_bc7(decode_level(header.m_format, level, width, height), cancel));
			if (cancel.stop_requested())
				return std::nullopt;
		}
		return std::move(texture);
	}

	static uint32_t bc_format(pixel_format format) noexcept {
		switch (format) {
		case pixel_format::bc1: return 1;
		case pixel_format::bc2: return 2;
		case pixel_format::bc3: return 3;
		case pixel_format::bc7: return 7;
		default: return 0;
		}
	}

	static bool has_native_chain(std::span<const uint8_t> file, const s_dds_header& header) {
		if (header.m_other_space || number(file, 76) != 32 || number(file, 24) > 1 || (header.m_pixels == new_header && number(file, 140) != 1))
			return false;
		const uint32_t format = bc_format(header.m_format);
		const auto width = header.m_texture.m_width, height = header.m_texture.m_height;
		// read_header takes only the top for non-power-of-two conversions. Check the entire authored chain here.
		return format && number(file, 28) == level_count(width, height) && file.size() - header.m_pixels == bc_bytes(format, width, height);
	}

	static bool has_native_bc7(std::span<const uint8_t> file, const s_dds_header& header) {
		return header.m_format == pixel_format::bc7 && detail_fits(7, header.m_texture.m_width, header.m_texture.m_height, file.size() - header.m_pixels) &&
			has_native_chain(file, header);
	}

	bool is_same_texture(std::span<const uint8_t> a, std::span<const uint8_t> b, bool srgb, bool first_level) {
		std::array<s_dds_header, 2> headers;
		const std::array files{ a, b };
		s_problem ignored;
		for (size_t i = 0; i < 2; ++i)
			if (!read_header(files[i], {}, srgb, headers[i], ignored))
				return false;
		const uint32_t file_width = headers[0].m_texture.m_width, file_height = headers[0].m_texture.m_height;
		if (file_width != headers[1].m_texture.m_width || file_height != headers[1].m_texture.m_height)
			return false;
		const bool scaled = scaled_sides(file_width, file_height, 0) != std::array{ file_width, file_height };
		// direct replacements keep native BC7 levels even when read_dds would scale the top
		if (!first_level && scaled && (std::max)(file_width, file_height) > 512) {
			const bool native_a = has_native_bc7(a, headers[0]), native_b = has_native_bc7(b, headers[1]);
			if (native_a || native_b)
				return native_a && native_b && std::ranges::equal(a.subspan(headers[0].m_pixels), b.subspan(headers[1].m_pixels));
		}
		const auto one_level = [&](const s_dds_header& header) { return first_level || scaled || header.m_other_space ? 1u : header.m_levels; };
		const uint32_t levels = one_level(headers[0]);
		if (levels != one_level(headers[1]))
			return false;

		constexpr uint32_t strip = 64;
		std::array<size_t, 2> at{ headers[0].m_pixels, headers[1].m_pixels };
		for (uint32_t level = 0; level < levels; ++level) {
			const uint32_t width = (std::max)(file_width >> level, 1u), height = (std::max)(file_height >> level, 1u);
			for (uint32_t y = 0; y < height; y += strip) {
				const uint32_t rows = (std::min)(strip, height - y);
				std::array<std::span<const uint8_t>, 2> bytes;
				for (size_t i = 0; i < 2; ++i) {
					bytes[i] = files[i].subspan(at[i], static_cast<size_t>(level_size(headers[i].m_format, width, rows)));
					at[i] += bytes[i].size();
				}
				if (headers[0].m_format == headers[1].m_format && headers[0].m_other_space == headers[1].m_other_space && std::ranges::equal(bytes[0], bytes[1]))
					continue;
				const auto is_taken = [&](const s_dds_header& header) { return header.m_format == pixel_format::bc7 && !header.m_other_space && !scaled; };
				if (is_taken(headers[0]) && is_taken(headers[1]))
					return false;
				std::array<s_image, 2> pictures;
				for (size_t i = 0; i < 2; ++i) {
					pictures[i] = headers[i].m_format == pixel_format::bc7 ? decode_bc7(bytes[i], width, rows) : decode_level(headers[i].m_format, bytes[i], width, rows);
					if (headers[i].m_other_space)
						change_space(pictures[i], srgb);
				}
				if (!is_taken(headers[0]) && !is_taken(headers[1]) && pictures[0].m_pixels == pictures[1].m_pixels)
					continue;
				if (scaled)
					return false;
				std::array<std::vector<uint8_t>, 2> blocks;
				for (size_t i = 0; i < 2; ++i)
					blocks[i] = is_taken(headers[i]) ? std::vector<uint8_t>(bytes[i].begin(), bytes[i].end()) : encode_bc7(pictures[i]);
				if (blocks[0] != blocks[1])
					return false;
			}
		}
		return true;
	}

	std::optional<s_texture> read_native_bc7(std::span<const uint8_t> file, bool srgb) {
		s_dds_header header;
		s_problem ignored;
		if (!read_header(file, {}, srgb, header, ignored) || !has_native_bc7(file, header))
			return std::nullopt;
		auto& texture = header.m_texture;
		auto blocks = file.subspan(header.m_pixels);
		header.m_levels = level_count(texture.m_width, texture.m_height);
		texture.m_levels.reserve(header.m_levels);
		for (uint32_t i = 0; i < header.m_levels; ++i) {
			const auto width = (std::max)(texture.m_width >> i, 1u), height = (std::max)(texture.m_height >> i, 1u);
			const auto level = blocks.first(static_cast<size_t>(bc7_size(width, height)));
			texture.m_levels.emplace_back(level.begin(), level.end());
			blocks = blocks.subspan(level.size());
		}
		return std::move(texture);
	}

	std::shared_ptr<const s_bc_chain> read_dds_detail(std::span<const uint8_t> file, size_t budget) {
		s_dds_header header;
		s_problem ignored;
		if (!budget || !read_header(file, {}, true, header, ignored) || !has_native_chain(file, header))
			return {};
		const uint32_t format = bc_format(header.m_format);
		auto width = header.m_texture.m_width, height = header.m_texture.m_height;
		auto blocks = file.subspan(header.m_pixels);
		while ((std::max)(width, height) > 512) {
			if (blocks.size() <= budget && detail_fits(format, width, height, blocks.size()))
				return std::make_shared<const s_bc_chain>(s_bc_chain{ format, width, height, { blocks.begin(), blocks.end() } });
			blocks = blocks.subspan(static_cast<size_t>(level_size(header.m_format, width, height)));
			width = (std::max)(width / 2, 1u);
			height = (std::max)(height / 2, 1u);
		}
		return {};
	}

	static s_image dds_picture(std::span<const uint8_t> file, const s_dds_header& header, bool srgb, uint32_t most_side, uint32_t mip_side) {
		auto width = header.m_texture.m_width, height = header.m_texture.m_height;
		uint32_t level = 0;
		// the file's own smaller levels, if it has them
		size_t at = header.m_pixels;
		while (level + 1 < header.m_levels && (std::max)(width, height) > mip_side) {
			at += static_cast<size_t>(level_size(header.m_format, width, height));
			width = (std::max)(width / 2, 1u);
			height = (std::max)(height / 2, 1u);
			++level;
		}
		const auto bytes = file.subspan(at, static_cast<size_t>(level_size(header.m_format, width, height)));
		s_image picture;
		if (header.m_format == pixel_format::bc7 && width % 4 == 0 && height % 4 == 0 && width / 4 >= most_side) {
			// one pixel for each block, a large picture is never held whole
			const auto& curve = srgb_curve();
			picture = { width / 4, height / 4, std::vector<std::array<uint8_t, 4>>(size_t{ width / 4 } * (height / 4)) };
			in_parallel(picture.m_height, 0, {}, [&](size_t y) {
				for (size_t x = 0; x < picture.m_width; ++x) {
					bc7_block block;
					std::memcpy(block.data(), bytes.data() + (y * picture.m_width + x) * 16, 16);
					std::array<double, 4> sum{};
					for (const auto& pixel : decode_bc7(block))
						for (size_t c = 0; c < 4; ++c)
							sum[c] += srgb && c < 3 ? curve.light(pixel[c]) : pixel[c] / 255.;
					auto& pixel = picture.m_pixels[y * picture.m_width + x];
					for (size_t c = 0; c < 4; ++c)
						pixel[c] = srgb && c < 3 ? curve.to_byte(sum[c] / 16.) : round_to_byte(sum[c] / 16.);
				}
			});
		} else {
			picture = header.m_format == pixel_format::bc7 ? decode_bc7(bytes, width, height) : decode_level(header.m_format, bytes, width, height);
		}
		if (header.m_other_space)
			change_space(picture, srgb);
		while ((std::max)(picture.m_width, picture.m_height) > most_side && picture.m_width > 1 && picture.m_height > 1)
			picture = halved(picture, srgb);
		// A filtered top need not match the file's next mip, even at the same size.
		if (!header.m_other_space && picture.m_width == width && picture.m_height == height && number(file, 28) == level + level_count(width, height))
			picture.m_bc = make_bc_chain(bc_format(header.m_format), picture, file.subspan(at));
		return picture;
	}

	std::optional<s_image> read_dds_picture(std::span<const uint8_t> file, bool srgb, uint32_t most_side) {
		s_dds_header header;
		s_problem problem;
		if (!read_header(file, {}, srgb, header, problem))
			return std::nullopt;
		return dds_picture(file, header, srgb, most_side, 2 * most_side);
	}

	std::optional<s_image> read_dds_normal(std::span<const uint8_t> file, uint32_t most_side) {
		s_dds_header header;
		s_problem problem;
		if (!most_side || most_side > 2048 || !read_header(file, {}, false, header, problem) || header.m_other_space)
			return std::nullopt;
		// bound a decode without a mip tail and leave the pixels intact for checking the normal encoding
		const auto side = (std::max)(header.m_texture.m_width, header.m_texture.m_height);
		if (header.m_levels == 1 && side > 2048)
			return std::nullopt;
		return dds_picture(file, header, false, side, most_side);
	}

	namespace {
		using light_sum = std::array<float, 4>;

		// mitchell and netravali's filter with b = c = 1/3
		double mitchell(double x) {
			constexpr double b = 1. / 3., c = 1. / 3.;
			x = std::fabs(x);
			if (x < 1.)
				return ((12. - 9. * b - 6. * c) * x * x * x + (-18. + 12. * b + 6. * c) * x * x + (6. - 2. * b)) / 6.;
			if (x < 2.)
				return ((-b - 6. * c) * x * x * x + (6. * b + 30. * c) * x * x + (-12. * b - 48. * c) * x + (8. * b + 24. * c)) / 6.;
			return 0.;
		}

		// which pixels of a row make each new one, and how much
		struct s_taps {
			std::vector<uint32_t> m_first, m_count;
			std::vector<float> m_weights; // m_widest for each new pixel
			uint32_t m_widest = 0;
		};

		s_taps find_taps(uint32_t from, uint32_t to) {
			s_taps taps;
			const double scale = static_cast<double>(from) / to, width = (std::max)(scale, 1.), reach = 2. * width;
			taps.m_widest = static_cast<uint32_t>(std::ceil(2. * reach)) + 2;
			taps.m_weights.resize(size_t{ to } * taps.m_widest);
			for (uint32_t i = 0; i < to; ++i) {
				const double center = (i + .5) * scale;
				const int64_t first = (std::max)(int64_t{ 0 }, static_cast<int64_t>(std::floor(center - reach))), last = (std::min)(int64_t{ from } - 1, static_cast<int64_t>(std::ceil(center + reach)));
				std::vector<double> weights;
				double sum = 0.;
				for (int64_t j = first; j <= last; ++j)
					sum += weights.emplace_back(mitchell((j + .5 - center) / width));
				taps.m_first.push_back(static_cast<uint32_t>(first));
				taps.m_count.push_back(static_cast<uint32_t>(weights.size()));
				for (size_t j = 0; j < weights.size(); ++j)
					taps.m_weights[size_t{ i } * taps.m_widest + j] = static_cast<float>(weights[j] / sum);
			}
			return taps;
		}
	}

	s_image resized(const s_image& image, uint32_t width, uint32_t height, bool srgb, uint32_t threads) {
		s_image result{ width, height, std::vector<std::array<uint8_t, 4>>(size_t{ width } * height) };
		if (!width || !height || image.m_pixels.size() != size_t{ image.m_width } * image.m_height || image.m_pixels.empty())
			return {};
		const auto& curve = srgb_curve();
		std::array<float, 256> colors, plain;
		for (size_t i = 0; i < 256; ++i) {
			plain[i] = static_cast<float>(i / 255.);
			colors[i] = srgb ? static_cast<float>(curve.light(static_cast<uint8_t>(i))) : plain[i];
		}
		const auto across = find_taps(image.m_width, width), down = find_taps(image.m_height, height);

		// a strip of new rows at a time: all rows of the old picture at once in floats would be large
		constexpr uint32_t strip = 32;
		in_parallel((size_t{ height } + strip - 1) / strip, threads, {}, [&](size_t number) {
			const uint32_t top = static_cast<uint32_t>(number) * strip, bottom = (std::min)(top + strip, height);
			const uint32_t first = down.m_first[top], last = down.m_first[bottom - 1] + down.m_count[bottom - 1];
			std::vector<light_sum> rows(size_t{ last - first } * width);
			for (uint32_t y = first; y < last; ++y)
				for (uint32_t x = 0; x < width; ++x) {
					light_sum sum{};
					const float* const weights = &across.m_weights[size_t{ x } * across.m_widest];
					const auto* const source = &image.m_pixels[size_t{ y } * image.m_width + across.m_first[x]];
					for (uint32_t i = 0; i < across.m_count[x]; ++i)
						for (size_t c = 0; c < 4; ++c)
							sum[c] += weights[i] * (c < 3 ? colors : plain)[source[i][c]];
					rows[size_t{ y - first } * width + x] = sum;
				}
			for (uint32_t y = top; y < bottom; ++y)
				for (uint32_t x = 0; x < width; ++x) {
					light_sum sum{};
					const float* const weights = &down.m_weights[size_t{ y } * down.m_widest];
					for (uint32_t i = 0; i < down.m_count[y]; ++i)
						for (size_t c = 0; c < 4; ++c)
							sum[c] += weights[i] * rows[size_t{ down.m_first[y] - first + i } * width + x][c];
					auto& pixel = result.m_pixels[size_t{ y } * width + x];
					for (size_t c = 0; c < 4; ++c) {
						const double value = (std::min)((std::max)(static_cast<double>(sum[c]), 0.), 1.);
						pixel[c] = srgb && c < 3 ? curve.to_byte(value) : round_to_byte(value);
					}
				}
		});
		return result;
	}

	s_image halved(const s_image& image, bool srgb) {
		const auto& curve = srgb_curve();
		const uint32_t width = (std::max)(image.m_width / 2, 1u), height = (std::max)(image.m_height / 2, 1u);
		s_image result{ width, height, std::vector<std::array<uint8_t, 4>>(size_t{ width } * height) };
		const uint32_t across = image.m_width > 1 ? 2 : 1, down = image.m_height > 1 ? 2 : 1;
		in_parallel(height, 0, {}, [&](size_t y) {
			for (uint32_t x = 0; x < width; ++x) {
				std::array<double, 4> sum{};
				for (uint32_t dy = 0; dy < down; ++dy)
					for (uint32_t dx = 0; dx < across; ++dx) {
						const auto& pixel = image.m_pixels[(y * down + dy) * image.m_width + x * across + dx];
						for (size_t c = 0; c < 4; ++c)
							sum[c] += srgb && c < 3 ? curve.light(pixel[c]) : pixel[c] / 255.;
					}
				auto& pixel = result.m_pixels[y * width + x];
				for (size_t c = 0; c < 4; ++c) {
					const double value = sum[c] / (across * down);
					pixel[c] = srgb && c < 3 ? curve.to_byte(value) : round_to_byte(value);
				}
			}
		});
		return result;
	}

	std::vector<s_image> smaller_levels(const s_image& top, bool srgb, uint32_t threads) {
		const auto& curve = srgb_curve();
		using light = std::array<double, 4>;

		std::vector<s_image> levels;
		uint32_t width = top.m_width, height = top.m_height;
		if (!std::has_single_bit(width) || !std::has_single_bit(height) || top.m_pixels.size() != size_t{ width } * height)
			return levels;
		std::array<double, 256> plain;
		for (size_t i = 0; i < plain.size(); ++i)
			plain[i] = static_cast<double>(i) / 255.;
		const auto& colors = srgb ? curve.lights() : plain;
		const auto light_of = [&](const std::array<uint8_t, 4>& pixel) { return light{ colors[pixel[0]], colors[pixel[1]], colors[pixel[2]], plain[pixel[3]] }; };

		std::vector<light> above; // not rounded, unlike the levels
		while (width > 1 || height > 1) {
			const size_t from = width, down = height > 1 ? 1 : 0, across = width > 1 ? 1 : 0;
			width = (std::max)(width / 2, 1u);
			height = (std::max)(height / 2, 1u);
			s_image level{ width, height, std::vector<std::array<uint8_t, 4>>(size_t{ width } * height) };
			std::vector<light> sums(level.m_pixels.size());
			const auto make_rows = [&](const auto& source) {
				in_parallel(height, threads, {}, [&](size_t y) {
					for (size_t x = 0; x < width; ++x) {
						const size_t first = (y << down) * from + (x << across);
						const light a = source(first), b = source(first + down * from), c = source(first + across), d = source(first + down * from + across);
						auto& sum = sums[y * width + x];
						auto& pixel = level.m_pixels[y * width + x];
						for (size_t i = 0; i < 4; ++i) {
							// a side that has ended adds a value to itself, which changes nothing
							sum[i] = ((a[i] + b[i]) / 2 + (c[i] + d[i]) / 2) / 2;
							pixel[i] = srgb && i < 3 ? curve.to_byte(sum[i]) : round_to_byte(sum[i]);
						}
					}
				});
			};
			if (levels.empty())
				make_rows([&](size_t i) { return light_of(top.m_pixels[i]); });
			else
				make_rows([&](size_t i) { return above[i]; });
			above = std::move(sums);
			levels.push_back(std::move(level));
		}
		return levels;
	}

	bool complete_levels(s_texture& texture, uint32_t largest_side, std::stop_token cancel, uint32_t threads) {
		if (texture.m_levels.empty())
			return !cancel.stop_requested();
		const auto dropped = [largest_side](uint32_t width, uint32_t height) { return largest_side && (std::max)(width, height) > (std::max)(largest_side, 1u); };
		if (texture.m_levels.size() == 1 && (std::max)(texture.m_width, texture.m_height) > 1) {
			auto pictures = smaller_levels(decode_bc7(texture.m_levels[0], texture.m_width, texture.m_height), texture.m_srgb, threads);
			for (auto& picture : pictures) {
				std::vector<uint8_t> blocks;
				if (!dropped(picture.m_width, picture.m_height))
					blocks = encode_bc7(picture, cancel, threads);
				if (cancel.stop_requested()) {
					texture.m_levels.resize(1);
					return false;
				}
				texture.m_levels.push_back(std::move(blocks));
				picture = {};
			}
		}
		while (dropped(texture.m_width, texture.m_height) && texture.m_levels.size() > 1) {
			texture.m_levels.erase(texture.m_levels.begin());
			texture.m_width = (std::max)(texture.m_width / 2, 1u);
			texture.m_height = (std::max)(texture.m_height / 2, 1u);
		}
		return !cancel.stop_requested();
	}

	std::vector<uint8_t> write_dds(const s_texture& texture) {
		std::array<uint32_t, new_header / 4> header{};
		const bool several = texture.m_levels.size() > 1;
		header[0] = 0x20534444;
		header[1] = 124;
		header[2] = several ? 0xa1007 : 0x81007;
		header[3] = texture.m_height;
		header[4] = texture.m_width;
		header[5] = static_cast<uint32_t>(bc7_size(texture.m_width, texture.m_height));
		header[7] = static_cast<uint32_t>(texture.m_levels.size());
		header[19] = 32;
		header[20] = 4;
		header[21] = 0x30315844;
		header[27] = several ? 0x401008 : 0x1000;
		header[32] = texture.m_srgb ? 99 : 98;
		header[33] = 3;
		header[35] = 1;
		std::vector<uint8_t> file(new_header);
		std::memcpy(file.data(), header.data(), new_header);
		for (const auto& level : texture.m_levels)
			file.insert(file.end(), level.begin(), level.end());
		return file;
	}
}
