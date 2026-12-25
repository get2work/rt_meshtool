// SPDX-License-Identifier: GPL-3.0-or-later
#include <algorithm>

#include "core/game/cipher.h"
#include "core/game/container.h"
#include "core/game/hash.h"
#include "game/made_data.h"
#include "game/oodle_samples.h"
#include "test.h"

using namespace rt_meshtool;

// the hashes are those of what the python converter makes of the same data

TEST(cipher) {
	const auto plain = made_bytes(5, 6, 300);
	for (const size_t size : { 0, 1, 15, 16, 17, 31, 127, 128, 129, 300 }) {
		byte_buffer data(plain.begin(), plain.begin() + size);
		encrypt(made_nonce(), data);
		CHECK(std::equal(data.begin(), data.end(), plain.begin()) == (size < 16));
		if (size == 300)
			CHECK(sha256(data) == "8e3bc5bf9edfcf051b50a56d199ebf44fd870e9e8c32ec24916467c637591266");
		if (size > 128)
			CHECK(std::equal(data.begin() + 128, data.end(), plain.begin() + 128));
		decrypt(made_nonce(), data);
		CHECK(std::equal(data.begin(), data.end(), plain.begin()));
	}
}

static std::vector<s_bundle_file> made_files() {
	std::vector<s_bundle_file> files(2);
	files[0] = { "CAB-made", build_serialized_file(made_file()), true };
	files[1] = { "CAB-made.resS", made_bytes(6, 2, 10000), false };
	return files;
}

TEST(container) {
	const auto files = made_files();
	const auto packed = pack_bundle(made_original(), files);
	CHECK(sha256(packed.m_data) == "1ec41cf033521b386fb92ac3d3489a30e0fd690a8b493b6b32ab940b0bd63fe9");

	const auto bundle = read_bundle(packed.m_data);
	const auto& container = bundle.m_container;
	CHECK(container.size() == packed.m_data.size() && container.m_total_size == packed.m_data.size());
	CHECK(container.m_nonce == made_nonce() && container.m_blocks.size() == (container.content_size() + 4095) / 4096);
	CHECK(bundle.m_files.size() == 2);
	for (size_t i = 0; i < 2; ++i)
		CHECK(bundle.m_files[i].m_name == files[i].m_name && bundle.m_files[i].m_data == files[i].m_data && bundle.m_files[i].m_serialized == files[i].m_serialized);
	CHECK(pack_bundle(container, bundle.m_files).m_data == packed.m_data);

	// up to the end of the asset bundle object, in whole blocks
	const auto table = parse_object_table(files[0].m_data);
	const auto* const object = table.find(1);
	CHECK(packed.m_first_read == container.data_offset() + (object->m_offset + object->m_size + 4095) / 4096 * 4096);

	const auto head = byte_view(packed.m_data).first(container.data_offset());
	CHECK(container_head_size(head, head.size()) == head.size());
	CHECK(refuses([&] { container_head_size(head, head.size() - 1); }));
	byte_buffer header(head.begin() + container_start_size, head.end());
	decrypt(container.m_nonce, header);
	CHECK(build_container_header(container) == header);
	byte_buffer stored(packed.m_data.begin() + container.data_offset() + 4096, packed.m_data.begin() + container.data_offset() + 2 * 4096);
	const auto second = unpack_blocks(container, 1, 1, stored);
	auto content = files[0].m_data;
	content.insert(content.end(), files[1].m_data.begin(), files[1].m_data.end());
	CHECK(second.size() == 4096 && std::equal(second.begin(), second.end(), content.begin() + 4096));

	CHECK(refuses([&] { read_bundle(byte_view(packed.m_data).first(packed.m_data.size() - 1)); }));
	auto changed = files;
	changed[1].m_data[9999] ^= 1;
	CHECK(pack_bundle(made_original(), changed).m_data != packed.m_data);
}

// one file and one block: the flags are found in the number of blocks, as in the game's own bundles
TEST(container_of_one_block) {
	const std::vector<s_bundle_file> files = { { "CAB-1", build_serialized_file(made_file()), true } };
	auto original = made_original();
	original.m_block_shift = 18;
	const auto packed = pack_bundle(original, files);
	CHECK(sha256(packed.m_data) == "f584269c6464ac8936919673d0e04b458af7193af1dd5388e1510f76046d94e7");
	CHECK(packed.m_first_read == packed.m_data.size());
	CHECK(read_bundle(packed.m_data).m_files[0].m_serialized);
}

// the start and the header are encrypted here, stored is so already
static byte_buffer joined_bundle(byte_buffer header, byte_view stored) {
	c_writer out;
	out.write(std::array<uint8_t, 4>{ 'B', 'l', 'b', 3 });
	out.write(static_cast<uint32_t>(header.size()));
	out.write(made_original().m_version);
	out.write(made_nonce());
	encrypt(made_nonce(), header);
	out.add(header);
	out.add(stored);
	return out.take();
}

static byte_buffer encrypted_sample() {
	auto stored = from_base64(oodle_samples[0].m_packed);
	encrypt(made_nonce(), stored);
	return stored;
}

static byte_buffer made_header(uint8_t compression, uint32_t raw_size) {
	s_container container = made_original();
	container.m_compression = compression;
	container.m_block_shift = 18;
	container.m_blocks = { { static_cast<uint32_t>(encrypted_sample().size()), raw_size } };
	container.m_files = { { "made", 0, raw_size, false } };
	return build_container_header(container);
}

TEST(container_with_packed_blocks) {
	const auto& sample = oodle_samples[0];
	const auto size = static_cast<uint32_t>(sample.m_size);
	CHECK(read_bundle(joined_bundle(made_header(9, size), encrypted_sample())).m_files[0].m_data == made_bytes(sample.m_kind, sample.m_seed, sample.m_size));
	CHECK(refuses([&] { read_bundle(joined_bundle(made_header(9, size + 1), encrypted_sample())); }));
	CHECK(refuses([&] { read_bundle(joined_bundle(made_header(1, size), encrypted_sample())); }));
}

TEST(container_damaged) {
	const auto read = [](byte_view damaged) { read_bundle(damaged); };
	const auto header = made_header(9, static_cast<uint32_t>(oodle_samples[0].m_size));
	const auto stored = encrypted_sample();
	damage(pack_bundle(made_original(), made_files()).m_data, 5000, read);
	damage(joined_bundle(header, stored), 5000, read);
	// the cipher makes noise of a changed header, so it is changed before it is encrypted
	damage(header, 50000, [&](byte_view damaged) { read(joined_bundle({ damaged.begin(), damaged.end() }, stored)); });
}
