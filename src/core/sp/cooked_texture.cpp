// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/cooked_texture.h"

#include <algorithm>
#include <array>
#include <bit>
#include <numeric>
#include <string_view>

#include "core/build/guard.h"
#include "core/image/texture.h"
#include "core/sp/pack_zen.h"

namespace rt_meshtool::sp {
	namespace {
		constexpr uint32_t largest_side = 16384, most_levels = 16;
		constexpr uint32_t is_inline = 0x40, separate_file = 0x100, optional_file = 0x800; // of a bulk entry
		constexpr uint8_t is_true = 16;

		struct s_format {
			std::string_view m_name;
			uint32_t m_block;      // pixels of a side
			uint32_t m_bytes;      // of a block
			uint32_t m_dds[2];     // number for linear and srgb. 0: read here
			uint32_t m_bc = 0;
		};
		constexpr s_format formats[] = {
			{ "PF_DXT1", 4, 8, { 71, 72 }, 1 }, { "PF_DXT3", 4, 16, { 74, 75 }, 2 }, { "PF_DXT5", 4, 16, { 77, 78 }, 3 }, { "PF_BC7", 4, 16, { 98, 99 }, 7 },
			{ "PF_B8G8R8A8", 1, 4, { 87, 91 } }, { "PF_BC4", 4, 8, {}, 4 }, { "PF_BC5", 4, 16, {}, 5 }, { "PF_G8", 1, 1, {} }, { "PF_R8", 1, 1, {} }
		};

		struct s_level {
			uint32_t m_width, m_height;
			s_zen_bulk m_place;
			size_t m_inline = 0;
		};

		struct s_cooked_texture {
			const s_format* m_format = nullptr;
			bool m_srgb = true; // what the engine takes if the file says nothing
			std::vector<s_level> m_levels;
			byte_buffer m_data;     // of the export
			int64_t m_start = 0;    // of the export, in the payload of the package
		};

		void damaged(bool ok, const char* why) {
			if (!ok)
				refuse_data(why, problem_kind::file_damaged);
		}

		uint64_t level_size(const s_format& format, uint32_t width, uint32_t height) {
			const auto blocks = [&](uint32_t side) { return (uint64_t{ side } + format.m_block - 1) / format.m_block; };
			return blocks(width) * blocks(height) * format.m_bytes;
		}

		s_cooked_texture read_layout(byte_view package) {
			auto parts = c_zen_parts::to_read(package);
			damaged(!parts.m_exports.empty(), "a texture package is empty");
			// with more than one export the texture is the one that is called like the package
			const auto leaf = parts.package().substr(parts.package().rfind('/') + 1);
			size_t place = 0;
			for (size_t i = 0; i < parts.m_exports.size(); ++i)
				if (parts.text(parts.m_exports[i].m_name) == leaf)
					place = i;
			s_cooked_texture texture;
			texture.m_data = std::move(parts.m_data[place]);
			texture.m_start = static_cast<int64_t>(parts.m_exports[place].m_offset);

			c_reader in(texture.m_data);
			in.skip(1);
			auto properties = read_properties(in, parts);
			if (const auto* const space = find_property(properties, "SRGB", parts))
				texture.m_srgb = (space->m_flags & is_true) != 0;
			damaged(!in.read<uint32_t>(), "a texture has an object id");
			in.skip(4); // strip flags
			damaged(in.read<uint32_t>() == 1 && in.read<uint32_t>() == 1, "a texture has no cooked pixels");
			const auto name = parts.text(in.read<s_mapped_name>());
			in.skip(8 + 16);
			const auto width = in.read<uint32_t>(), height = in.read<uint32_t>(), packed = in.read<uint32_t>();
			if (packed != 1)
				refuse_data("a texture is no plain picture", problem_kind::not_supported);
			damaged(width && height && width <= largest_side && height <= largest_side, "a texture has no valid size");
			const auto length = in.read<int32_t>();
			damaged(length > 1 && length <= 64, "a texture has no readable pixel format");
			in.skip(static_cast<size_t>(length));
			const auto known = std::ranges::find(formats, name, &s_format::m_name);
			if (known == std::end(formats))
				refuse_data("a texture has an unknown pixel format", problem_kind::not_supported);
			texture.m_format = known;

			in.skip(4); // number of the first level
			const auto count = in.read<uint32_t>();
			damaged(count && count <= most_levels, "a texture has no valid number of levels");
			for (uint32_t i = 0; i < count; ++i) {
				const auto entry = in.read<uint32_t>();
				damaged(entry < parts.m_bulk.size(), "a level of a texture has no place");
				s_level level{ 0, 0, parts.m_bulk[entry], in.position() };
				damaged(level.m_place.m_size >= 0, "a level of a texture has no place");
				if (level.m_place.m_flags & is_inline)
					in.skip(static_cast<size_t>(level.m_place.m_size));
				level.m_width = in.read<uint32_t>();
				level.m_height = in.read<uint32_t>();
				damaged(level.m_width && level.m_height && level.m_width <= width && level.m_height <= height && in.read<uint32_t>() == 1, "a level of a texture has no valid size");
				texture.m_levels.push_back(level);
			}
			return texture;
		}

		// nothing: this level lies where it cannot be read
		byte_buffer level_bytes(const s_cooked_texture& texture, const s_level& level, const streamed_reader& streamed) {
			const auto& place = level.m_place;
			const auto size = level_size(*texture.m_format, level.m_width, level.m_height);
			if (static_cast<uint64_t>(place.m_size) != size || place.m_offset < 0 || (place.m_flags & optional_file))
				return {};
			if (place.m_flags & separate_file) {
				try {
					auto bytes = streamed(static_cast<uint64_t>(place.m_offset), size);
					return bytes.size() == size ? std::move(bytes) : byte_buffer{};
				} catch (const c_data_error&) {
					return {};
				}
			}
			const auto offset = place.m_offset - texture.m_start;
			if (offset < 0 || static_cast<uint64_t>(offset) > texture.m_data.size() || size > texture.m_data.size() - static_cast<uint64_t>(offset))
				return {};
			const auto first = texture.m_data.begin() + static_cast<ptrdiff_t>(offset);
			return { first, first + static_cast<ptrdiff_t>(size) };
		}

		// Only the selected level and its original, complete suffix can describe these pixels.
		void keep_blocks(s_image& image, const s_cooked_texture& texture, size_t first, byte_view top, const streamed_reader& streamed, std::stop_token cancel) {
			const auto levels = std::span(texture.m_levels).subspan(first);
			const auto side = (std::max)(image.m_width, image.m_height);
			if (side > 512 || image.m_width % 4 || image.m_height % 4 || levels.size() != static_cast<size_t>(std::bit_width(side)))
				return;

			// Check every level before asking for any more of the file. The streamed levels precede the inline ones.
			size_t total = 0;
			uint64_t offset = 0, bulk = 0;
			for (size_t i = 0; i < levels.size(); ++i) {
				const auto& level = levels[i];
				const auto& place = level.m_place;
				if (level.m_width != (std::max)(image.m_width >> i, 1u) || level.m_height != (std::max)(image.m_height >> i, 1u) ||
					place.m_offset < 0 || (place.m_flags & optional_file) || place.m_cooked_index ||
					static_cast<uint64_t>(place.m_size) != level_size(*texture.m_format, level.m_width, level.m_height))
					return;
				if (place.m_flags & separate_file) {
					if (!i)
						offset = static_cast<uint64_t>(place.m_offset);
					if ((place.m_flags & is_inline) || total != bulk || static_cast<uint64_t>(place.m_offset) != offset + bulk)
						return;
					bulk += static_cast<uint64_t>(place.m_size);
				} else if (!(place.m_flags & is_inline) || static_cast<uint64_t>(place.m_offset) != static_cast<uint64_t>(texture.m_start) + level.m_inline) {
					return;
				}
				total += static_cast<size_t>(place.m_size);
			}

			auto chain = std::make_shared<s_bc_chain>();
			chain->m_format = texture.m_format->m_bc;
			chain->m_width = image.m_width;
			chain->m_height = image.m_height;
			auto& blocks = chain->m_blocks;
			blocks.reserve(total);
			blocks.insert(blocks.end(), top.begin(), top.end());
			if (bulk > top.size()) {
				if (cancel.stop_requested())
					throw s_cancelled{};
				byte_buffer tail;
				const auto length = bulk - top.size();
				const auto error = guarded([&] { tail = streamed(offset + top.size(), length); });
				if (cancel.stop_requested())
					throw s_cancelled{};
				if (error || tail.size() != length)
					return;
				blocks.insert(blocks.end(), tail.begin(), tail.end());
			}
			for (const auto& level : levels.subspan(1)) {
				if (level.m_place.m_flags & separate_file)
					continue;
				const auto bytes = byte_view(texture.m_data).subspan(level.m_inline, static_cast<size_t>(level.m_place.m_size));
				blocks.insert(blocks.end(), bytes.begin(), bytes.end());
			}
			if (valid_bc_chain(*chain))
				image.m_bc = std::move(chain);
		}

		// one channel of BC4 and BC5
		void decode_channel(const uint8_t* block, size_t channel, rgba_block& pixels) {
			std::array<int, 8> steps{ block[0], block[1] };
			for (int i = 2; i < 8; ++i) {
				if (steps[0] > steps[1])
					steps[i] = ((8 - i) * steps[0] + (i - 1) * steps[1]) / 7;
				else
					steps[i] = i == 6 ? 0 : i == 7 ? 255 : ((6 - i) * steps[0] + (i - 1) * steps[1]) / 5;
			}
			uint64_t bits = 0;
			std::memcpy(&bits, block, sizeof(bits));
			for (size_t i = 0; i < 16; ++i)
				pixels[i][channel] = static_cast<uint8_t>(steps[bits >> (16 + 3 * i) & 7]);
		}

		s_image decode_plain(const s_format& format, byte_view bytes, uint32_t width, uint32_t height) {
			s_image image{ width, height, std::vector<std::array<uint8_t, 4>>(size_t{ width } * height, { 0, 0, 0, 255 }) };
			if (format.m_block == 1) { // grey
				for (size_t i = 0; i < image.m_pixels.size(); ++i)
					image.m_pixels[i] = { bytes[i], bytes[i], bytes[i], 255 };
				return image;
			}
			const uint32_t across = (width + 3) / 4;
			for (uint32_t y = 0; y < height; y += 4)
				for (uint32_t x = 0; x < width; x += 4) {
					const auto* const block = bytes.data() + (size_t{ y / 4 } * across + x / 4) * format.m_bytes;
					rgba_block pixels{};
					decode_channel(block, 0, pixels);
					if (format.m_bytes == 16)
						decode_channel(block + 8, 1, pixels);
					for (uint32_t i = 0; i < 16; ++i)
						if (y + i / 4 < height && x + i % 4 < width) {
							auto& pixel = image.m_pixels[size_t{ y + i / 4 } * width + x + i % 4];
							pixel = { pixels[i][0], pixels[i][1], 0, 255 };
						}
				}
			return image;
		}

		// the reader of the mods' .dds files knows the other formats
		byte_buffer dds_of(uint32_t number, byte_view bytes, uint32_t width, uint32_t height) {
			std::array<uint32_t, 37> header{ 0x20534444, 124, 0x1007, height, width };
			header[19] = 32;
			header[20] = 4;
			header[21] = 0x30315844;
			header[27] = 0x1000;
			header[32] = number;
			header[33] = 3;
			header[35] = 1;
			c_writer out;
			out.reserve(sizeof(header) + bytes.size());
			out.write(header);
			out.add(bytes);
			return out.take();
		}
	}

	s_image read_cooked_texture(byte_view package, const streamed_reader& streamed, bool srgb, uint32_t most_side, std::stop_token cancel, bool keep_bc) {
		const auto texture = read_layout(package);
		const auto side = [](const s_level& level) { return (std::max)(level.m_width, level.m_height); };
		// from the largest that fits down, and if there is none, the larger ones from the smallest up
		std::vector<size_t> order(texture.m_levels.size());
		std::iota(order.begin(), order.end(), size_t{ 0 });
		std::ranges::stable_sort(order, [&](size_t a, size_t b) {
			const auto x = side(texture.m_levels[a]), y = side(texture.m_levels[b]);
			const bool a_fits = x <= most_side, b_fits = y <= most_side;
			return a_fits != b_fits ? a_fits : a_fits ? x > y : x < y;
		});
		for (const auto index : order) {
			const auto& level = texture.m_levels[index];
			if (cancel.stop_requested())
				throw s_cancelled{};
			const auto bytes = level_bytes(texture, level, streamed);
			if (bytes.empty())
				continue;
			const auto& format = *texture.m_format;
			s_image image;
			if (const auto number = format.m_dds[texture.m_srgb]) {
				auto picture = read_dds_picture(dds_of(number, bytes, level.m_width, level.m_height), srgb, (std::max)(most_side, side(level)));
				if (picture)
					image = std::move(*picture);
			} else {
				image = decode_plain(format, bytes, level.m_width, level.m_height);
			}
			if (image.m_pixels.empty())
				continue;
			while ((std::max)(image.m_width, image.m_height) > (std::max)(most_side, 1u))
				image = halved(image, srgb);
			image.m_bc.reset();
			if (keep_bc && format.m_bc && texture.m_srgb == srgb && (!srgb || format.m_dds[1]))
				keep_blocks(image, texture, index, bytes, streamed, cancel);
			return image;
		}
		refuse_data("no level of a texture can be read", problem_kind::file_damaged);
	}
}
