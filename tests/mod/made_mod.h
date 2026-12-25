// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/mod/mod.h"

// a small mod that no game has: two parts of 2 triangles, and textures of 4 x 4 pixels
namespace made {
	inline constexpr uint32_t vertices = 8;

	class c_random {
	public:
		explicit c_random(uint64_t seed) : m_state(seed) {}
		uint32_t next(uint32_t below);
		uint8_t byte();

	private:
		uint64_t m_state;
	};

	std::vector<uint8_t> bytes(size_t count, uint64_t seed);
	void write(const std::filesystem::path& file, std::span<const uint8_t> content);
	void write(const std::filesystem::path& file, std::string_view content);
	std::string replaced(std::string text, std::string_view from, std::string_view to); // the first one, which must be there

	std::string ini();                                  // of the mod
	void write_files(const std::filesystem::path& folder); // everything else
	std::vector<uint8_t> dds(uint32_t width, uint32_t height, uint32_t dxgi, std::span<const uint8_t> pixels, uint32_t levels = 1);

	template <typename type> std::span<const uint8_t> view(const std::vector<type>& values) {
		return { reinterpret_cast<const uint8_t*>(values.data()), values.size() * sizeof(type) };
	}
}
