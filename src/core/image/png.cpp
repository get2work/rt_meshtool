// SPDX-License-Identifier: GPL-3.0-or-later
#include <algorithm>
#include <array>
#include <cstdlib>
#include <string_view>

#include "core/image/card.h"

// a small writer of its own: another version of a library could pack the same picture into other bytes
namespace rt_meshtool {
	namespace {
		class c_deflate {
		public:
			std::vector<uint8_t> pack(std::span<const uint8_t> data) {
				put(1, 1); // the last block
				put(1, 2); // fixed codes
				std::vector<uint32_t> last(size_t{ 1 } << hash_bits, none), before(data.size(), none);
				for (size_t at = 0; at < data.size();) {
					size_t best = 0, distance = 0;
					if (at + shortest <= data.size()) {
						uint32_t candidate = last[hash(data, at)];
						for (int tries = 0; candidate != none && at - candidate <= farthest && tries < most_tries; ++tries) {
							const size_t length = common(data, candidate, at);
							if (length > best) {
								best = length;
								distance = at - candidate;
							}
							candidate = before[candidate];
						}
					}
					if (best < shortest)
						best = 0;
					if (best)
						match(best, distance);
					else
						symbol(data[at]);
					for (const size_t end = at + (std::max)(best, size_t{ 1 }); at < end; ++at)
						if (at + shortest <= data.size()) {
							auto& place = last[hash(data, at)];
							before[at] = place;
							place = static_cast<uint32_t>(at);
						}
				}
				symbol(256);
				put(0, 7);
				return std::move(m_bytes);
			}

		private:
			static constexpr int hash_bits = 15, most_tries = 32;
			static constexpr uint32_t none = ~0u;
			static constexpr size_t shortest = 3, longest = 258, farthest = 32768;

			static size_t hash(std::span<const uint8_t> data, size_t at) {
				return ((data[at] | data[at + 1] << 8 | data[at + 2] << 16) * 0x9e3779b1u) >> (32 - hash_bits);
			}

			static size_t common(std::span<const uint8_t> data, size_t a, size_t b) {
				size_t length = 0;
				while (length < longest && b + length < data.size() && data[a + length] == data[b + length])
					++length;
				return length;
			}

			void put(uint32_t value, uint32_t count) {
				m_pending |= uint64_t{ value } << m_count;
				for (m_count += count; m_count >= 8; m_count -= 8) {
					m_bytes.push_back(static_cast<uint8_t>(m_pending));
					m_pending >>= 8;
				}
			}

			// a code is stored from its highest bit
			void put_code(uint32_t value, uint32_t count) {
				uint32_t turned = 0;
				for (uint32_t i = 0; i < count; ++i)
					turned |= (value >> i & 1) << (count - 1 - i);
				put(turned, count);
			}

			void symbol(uint32_t value) {
				if (value < 144)
					put_code(0x30 + value, 8);
				else if (value < 256)
					put_code(0x190 + value - 144, 9);
				else if (value < 280)
					put_code(value - 256, 7);
				else
					put_code(0xc0 + value - 280, 8);
			}

			void match(size_t length, size_t distance) {
				static constexpr std::array<uint16_t, 29> lengths{ 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
				static constexpr std::array<uint16_t, 30> distances{ 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
				const auto step = [](const auto& list, size_t value) { return static_cast<uint32_t>(std::ranges::upper_bound(list, value) - list.begin() - 1); };
				const uint32_t a = step(lengths, length), b = step(distances, distance);
				symbol(257 + a);
				put(static_cast<uint32_t>(length - lengths[a]), a < 8 || a == 28 ? 0 : (a - 4) / 4);
				put_code(b, 5);
				put(static_cast<uint32_t>(distance - distances[b]), b < 4 ? 0 : (b - 2) / 2);
			}

			std::vector<uint8_t> m_bytes;
			uint64_t m_pending = 0;
			uint32_t m_count = 0;
		};

		void add_number(std::vector<uint8_t>& bytes, uint32_t value) {
			for (int shift = 24; shift >= 0; shift -= 8)
				bytes.push_back(static_cast<uint8_t>(value >> shift));
		}

		uint32_t crc32(std::span<const uint8_t> bytes) {
			uint32_t crc = ~0u;
			for (const uint8_t each : bytes) {
				crc ^= each;
				for (int bit = 0; bit < 8; ++bit)
					crc = crc >> 1 ^ (crc & 1 ? 0xedb88320u : 0u);
			}
			return ~crc;
		}

		void add_chunk(std::vector<uint8_t>& file, std::string_view name, std::span<const uint8_t> content) {
			add_number(file, static_cast<uint32_t>(content.size()));
			const size_t start = file.size();
			file.insert(file.end(), name.begin(), name.end());
			file.insert(file.end(), content.begin(), content.end());
			add_number(file, crc32(std::span(file).subspan(start)));
		}

		// each row as differences to its neighbours, in the way that leaves the smallest numbers
		std::vector<uint8_t> filtered_rows(const s_image& image) {
			const size_t row_size = size_t{ image.m_width } * 4;
			const auto* const bytes = reinterpret_cast<const uint8_t*>(image.m_pixels.data());
			std::vector<uint8_t> rows, tried(row_size), best;
			rows.reserve((row_size + 1) * image.m_height);
			for (size_t y = 0; y < image.m_height; ++y) {
				uint64_t least = ~uint64_t{};
				uint8_t chosen = 0;
				for (uint8_t filter = 0; filter < 5; ++filter) {
					uint64_t sum = 0;
					for (size_t i = 0; i < row_size; ++i) {
						const int left = i >= 4 ? bytes[y * row_size + i - 4] : 0, up = y ? bytes[(y - 1) * row_size + i] : 0, corner = y && i >= 4 ? bytes[(y - 1) * row_size + i - 4] : 0;
						int guess = 0;
						if (filter == 4) {
							const int a = std::abs(up - corner), b = std::abs(left - corner), c = std::abs(left + up - 2 * corner);
							guess = a <= b && a <= c ? left : b <= c ? up : corner;
						} else {
							guess = filter == 1 ? left : filter == 2 ? up : filter == 3 ? (left + up) / 2 : 0;
						}
						tried[i] = static_cast<uint8_t>(bytes[y * row_size + i] - guess);
						sum += static_cast<uint64_t>(std::abs(static_cast<int8_t>(tried[i])));
					}
					if (sum < least) {
						least = sum;
						chosen = filter;
						best = tried;
					}
				}
				rows.push_back(chosen);
				rows.insert(rows.end(), best.begin(), best.end());
			}
			return rows;
		}
	}

	std::vector<uint8_t> write_png(const s_image& image) {
		constexpr uint32_t largest_side = 16384; // offsets in the packed rows are 32 bit
		std::vector<uint8_t> file;
		if (!image.m_width || !image.m_height || (std::max)(image.m_width, image.m_height) > largest_side || image.m_pixels.size() != size_t{ image.m_width } * image.m_height)
			return file;
		const auto rows = filtered_rows(image);
		std::vector<uint8_t> packed{ 0x78, 0x9c };
		const auto blocks = c_deflate().pack(rows);
		packed.insert(packed.end(), blocks.begin(), blocks.end());
		uint32_t a = 1, b = 0;
		for (const uint8_t each : rows) {
			a = (a + each) % 65521;
			b = (b + a) % 65521;
		}
		add_number(packed, b << 16 | a);

		std::vector<uint8_t> header;
		add_number(header, image.m_width);
		add_number(header, image.m_height);
		header.insert(header.end(), { 8, 6, 0, 0, 0 }); // 8 bits, colour with alpha
		static constexpr uint8_t intent = 0;
		file = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
		add_chunk(file, "IHDR", header);
		add_chunk(file, "sRGB", { &intent, 1 });
		add_chunk(file, "IDAT", packed);
		add_chunk(file, "IEND", {});
		return file;
	}
}
