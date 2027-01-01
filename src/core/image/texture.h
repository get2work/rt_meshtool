// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <optional>
#include <span>
#include <stop_token>
#include <string_view>
#include <vector>

#include "core/convert.h"
#include "core/image/bc7.h"

namespace rt_meshtool {
	// only for an unmodified decode of the first level. incomplete chains stay on the pixel path
	std::shared_ptr<const s_bc_chain> make_bc_chain(uint32_t format, const s_image& picture, std::span<const uint8_t> blocks);

	// bc7, as the game stores its textures
	struct s_texture {
		uint32_t m_width = 0; // of the first level. powers of two except for native BC7 chains
		uint32_t m_height = 0;
		bool m_srgb = false;
		std::vector<std::vector<uint8_t>> m_levels; // largest first: all down to 1 x 1, or only the first
		uint32_t m_file_width = 0; // as the file has it. other than above: the picture was scaled
		uint32_t m_file_height = 0;
		bool m_space_changed = false; // the file was saved in the other colour space, its values were converted
	};

	/*
	* @param name - for problem, never a full path.
	* @param srgb - the colour space of the game's texture: true for a diffuse one. A file that says something else is converted, as the graphics card
	* reads it with the mod loader: the shader then sees the same values as before.
	* @param header_only - checks everything but leaves m_levels empty.
	* @param most_side - for a picture that is scaled anyway: its largest side at most. 0: largest_texture_side.
	* @brief Reads a .dds. BC7 is taken as it is, BC1, BC2, BC3 and 8 bit RGBA or BGRA are encoded to BC7. The file's smaller levels are taken only if it has them all.
	* A side that is no power of two, or larger than largest_texture_side, is scaled down to the next power of two, then there is only one level.
	*/
	std::optional<s_texture> read_dds(std::span<const uint8_t> file, std::string_view name, bool srgb, s_problem& problem, bool header_only = false, std::stop_token cancel = {}, uint32_t most_side = 0);

	inline constexpr uint32_t largest_texture_side = 8192;

	/*
	* @return All authored BC7 levels unchanged, including non-power-of-two sizes, or empty if the chain is incomplete,
	* exceeds 8192 per side or 32 MiB, is not block-aligned at the top, or needs colour conversion.
	*/
	std::optional<s_texture> read_native_bc7(std::span<const uint8_t> file, bool srgb);

	/*
	* @return The first level as pixels, for a picture of the model: decoded and halved until no side is larger than most_side. Empty: not readable.
	*/
	std::optional<s_image> read_dds_picture(std::span<const uint8_t> file, bool srgb, uint32_t most_side);

	/*
	* @param budget - bytes of compressed blocks, including all smaller levels.
	* @return The largest authored diffuse mip above 512 that fits, with its complete tail. Empty if the pixel path is needed.
	*/
	std::shared_ptr<const s_bc_chain> read_dds_detail(std::span<const uint8_t> file, size_t budget);

	// linear DDS only, the first authored mip that fits or the bounded original for validation before filtering
	std::optional<s_image> read_dds_normal(std::span<const uint8_t> file, uint32_t most_side);

	/*
	* @param srgb - as in read_dds.
	* @param first_level - only this one is compared.
	* @return If read_dds makes the same texture of both files. Of what differs only the first rows are decoded, so this is quick.
	* Two files that are scaled count as different if their pixels differ at all.
	*/
	bool is_same_texture(std::span<const uint8_t> a, std::span<const uint8_t> b, bool srgb, bool first_level = false);

	/*
	* @param srgb - colours are mixed in linear light. Alpha is mixed as it is and does not weigh the colours.
	* @brief Any sizes, with a Mitchell-Netravali filter. The same bytes on every pc, whatever the number of threads.
	*/
	s_image resized(const s_image& image, uint32_t width, uint32_t height, bool srgb, uint32_t threads = 0);
	s_image halved(const s_image& image, bool srgb); // each side at least 1, a mean of up to 2 x 2 pixels in linear light

	/*
	* @param largest_side - larger levels are dropped, the picture that is left is then encoded here. 0: keep all.
	* @brief Makes the levels that are missing: each is the mean of 2 x 2 pixels of the one above, colours in linear light.
	* @param threads - 0: one for each processor. Their number does not change the bytes.
	* @return False after a cancel.
	*/
	bool complete_levels(s_texture& texture, uint32_t largest_side, std::stop_token cancel = {}, uint32_t threads = 0);

	std::vector<s_image> smaller_levels(const s_image& top, bool srgb, uint32_t threads = 0); // down to 1 x 1, without the top. both sides have to be powers of two
	std::vector<uint8_t> write_dds(const s_texture& texture);           // for tests and for looking at the result
}
