// SPDX-License-Identifier: GPL-3.0-or-later
#include <algorithm>

#include "core/game/lz4.h"
#include "core/game/oodle.h"
#include "game/made_data.h"
#include "game/oodle_samples.h"
#include "test.h"

using namespace rt_meshtool;

static byte_buffer unpack(byte_view packed, size_t size) {
	byte_buffer raw(size);
	unpack_oodle(packed, raw);
	return raw;
}

TEST(oodle_samples) {
	for (const auto& sample : oodle_samples) {
		const auto packed = from_base64(sample.m_packed);
		const auto raw = made_bytes(sample.m_kind, sample.m_seed, sample.m_size);
		CHECK(unpack(packed, raw.size()) == raw);

		CHECK(refuses([&] { unpack(byte_view(packed).first(packed.size() - 1), raw.size()); }));
		CHECK(refuses([&] { unpack(packed, raw.size() - 1); }));
		CHECK(refuses([&] { unpack(packed, raw.size() + 1); }));
		auto longer = packed;
		longer.push_back(0);
		CHECK(refuses([&] { unpack(longer, raw.size()); }));

		auto changed = packed;
		changed[changed.size() / 2] ^= 1;
		bool noticed = false;
		noticed = refuses([&] { noticed = unpack(changed, raw.size()) != raw; }) || noticed;
		CHECK(noticed);
	}
}

TEST(oodle_damaged) {
	for (const auto& sample : oodle_samples)
		damage(from_base64(sample.m_packed), sample.m_size > 50000 ? 300 : 3000, [&](byte_view damaged) { unpack(damaged, sample.m_size); });
}

TEST(oodle_without_matches) {
	CHECK(unpack({}, 0).empty());

	// two quanta: one is stored, one has a single value
	const auto start = made_bytes(5, 1, 0x40000);
	c_writer out;
	out.write(std::array<uint8_t, 2>{ 0xcc, 6 });
	out.add(start);
	out.write(std::array<uint8_t, 6>{ 0x0c, 6, 7, 0xff, 0xff, 42 });
	const auto packed = out.take();
	auto expected = start;
	expected.resize(0x40000 + 1000, 42);
	CHECK(unpack(packed, expected.size()) == expected);
	CHECK(refuses([&] { unpack(byte_view(packed).first(packed.size() - 1), expected.size()); }));
}

// code lengths as differences to a running mean, which the packer of ooz never writes
TEST(oodle_huffman_by_differences) {
	auto raw = made_bytes(5, 8, 5000);
	for (uint8_t& each : raw)
		each |= 0x80; // the upper 128 symbols, with 7 bits each

	std::vector<bool> bits = { false, true, false, false, false }; // this kind of table, no extra bits, a gap first
	const auto add = [&bits](uint32_t value, int count) {
		while (count--)
			bits.push_back(value >> count & 1);
	};
	add(129, 14); // 128 symbols are not used
	add(129, 14); // 128 are
	for (int i = 0; i < 128; ++i)
		add(1, 2); // one less than the mean, which stays at 8
	byte_buffer table((bits.size() + 7) / 8);
	for (size_t i = 0; i < bits.size(); ++i)
		if (bits[i])
			table[i / 8] |= 0x80 >> i % 8;

	// every third symbol is in the same stream. the lowest bit of a byte is read first, the highest bit of a code
	std::array<byte_buffer, 3> streams;
	for (size_t stream = 0; stream < 3; ++stream) {
		std::vector<bool> stream_bits;
		for (size_t i = stream; i < raw.size(); i += 3)
			for (int bit = 6; bit >= 0; --bit)
				stream_bits.push_back(raw[i] >> bit & 1);
		streams[stream].resize((stream_bits.size() + 7) / 8);
		for (size_t i = 0; i < stream_bits.size(); ++i)
			if (stream_bits[i])
				streams[stream][i / 8] |= 1 << i % 8;
	}
	std::reverse(streams[1].begin(), streams[1].end());

	c_writer list;
	list.add(table);
	list.write(static_cast<uint16_t>(streams[0].size()));
	list.add(streams[0]);
	list.add(streams[2]);
	list.add(streams[1]);
	const auto content = list.take();

	c_writer out;
	const auto add_big = [&out](uint64_t value, int count) {
		while (count--)
			out.write(static_cast<uint8_t>(value >> 8 * count));
	};
	add_big(0x8c06, 2);
	add_big(5 + content.size() - 1, 3);
	add_big(uint64_t{ 2 } << 36 | uint64_t{ raw.size() - 1 } << 18 | content.size(), 5);
	out.add(content);
	const auto packed = out.take();
	CHECK(unpack(packed, raw.size()) == raw);
	damage(packed, 3000, [&](byte_view damaged) { unpack(damaged, raw.size()); });
}

TEST(lz4) {
	const byte_buffer packed = { 0x35, 'a', 'b', 'c', 3, 0, 0x4f, 'd', 'e', 'f', 'g', 1, 0, 0, 0x10, 'z' };
	const std::string expected = "abcabcabcabcdefg" + std::string(19, 'g') + "z";
	byte_buffer raw(expected.size());
	unpack_lz4(packed, raw);
	CHECK(std::equal(raw.begin(), raw.end(), expected.begin()));

	for (size_t size = 0; size < packed.size(); ++size)
		CHECK(refuses([&] { unpack_lz4(byte_view(packed).first(size), raw); }));
	raw.pop_back();
	CHECK(refuses([&] { unpack_lz4(packed, raw); }));
	raw.resize(expected.size());
	const byte_buffer too_far = { 0x10, 'a', 2, 0, 0x00 };
	CHECK(refuses([&] { unpack_lz4(too_far, raw); }));
	damage(packed, 20000, [&](byte_view damaged) { unpack_lz4(damaged, raw); });
}
