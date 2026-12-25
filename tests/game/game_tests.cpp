// SPDX-License-Identifier: GPL-3.0-or-later
#include <algorithm>
#include <fstream>

#include "core/game/game.h"
#include "core/game/hash.h"
#include "core/game/smoothing.h"
#include "game/made_data.h"
#include "test.h"

using namespace rt_meshtool;

// a game of four bundles in two blocks
static constexpr uint32_t mesh_bundle = 10, smoothing_bundle = 11, prefab_bundle = 12, missing_bundle = 13;
static constexpr uint32_t first_block = 100, second_block = 200;
static constexpr int64_t mesh_id = -5; // in made_file

static byte_buffer made_smoothing_object(int32_t sub_meshes) {
	c_writer out;
	out.write(uint32_t{ 5 });
	out.add("Made ");
	out.align(4);
	out.write(sub_meshes);
	out.zeros(48);
	out.write(uint32_t{ 7 });
	out.add("packed!");
	out.align(4);
	out.write(uint32_t{ 0x3f800000 });
	out.write(int32_t{ 1 }); // the first external file
	out.write(mesh_id);
	out.write(uint32_t{ 1 });
	return out.take();
}

static s_serialized_file made_smoothing_file() {
	auto file = made_file();
	auto& type = file.m_types[2];
	type.m_class = class_id::smoothing;
	std::memcpy(type.m_raw.data(), &type.m_class, sizeof(type.m_class));
	file.find(mesh_id)->m_data = made_smoothing_object(3);
	return file;
}

static byte_buffer made_bundle(const char* name, const s_serialized_file& file) {
	const std::vector<s_bundle_file> files = { { name, build_serialized_file(file), true } };
	return pack_bundle(made_original(), files).m_data;
}

static byte_buffer made_index(uint32_t second_offset) {
	c_writer out;
	const auto add = [&out](std::initializer_list<uint32_t> values) {
		for (const uint32_t each : values)
			out.write(each);
	};
	add({ 1, 3 }); // one pair of a type and its kind
	out.add("abc");
	add({ 0 });

	add({ 2 }); // paths
	out.write(uint64_t{ 0xfedcba9876543210 });
	out.write(uint8_t{ 1 });
	out.write(uint8_t{ 0 });
	add({ prefab_bundle });
	out.write(uint64_t{ 0x0123456789abcdef });
	out.write(uint8_t{ 2 });
	out.write(uint8_t{ 0 });
	add({ mesh_bundle });
	out.write(uint8_t{ 1 });
	add({ prefab_bundle });

	add({ 2, 3, 0 }); // dependencies
	add({ smoothing_bundle, 1, mesh_bundle });
	add({ prefab_bundle, 2, 99, mesh_bundle });
	add({ 1, first_block, 0 }); // two lists of blocks

	add({ 2 }); // folders
	add({ 3, 1, first_block });
	out.zeros(2);
	add({ 4, 1, second_block });
	out.zeros(2);

	add({ 2 }); // where the bundles are
	add({ second_block, 1, missing_bundle, 0, 28 });
	add({ first_block, 3, prefab_bundle, 0, 28, mesh_bundle, second_offset, 28, smoothing_bundle, 0, 28 });
	add({ 2, 0, 0 });
	return out.take();
}

static byte_buffer made_index_bundle(byte_view index) {
	auto file = made_file();
	auto& type = file.m_types[2];
	type.m_class = class_id::binary_data;
	std::memcpy(type.m_raw.data(), &type.m_class, sizeof(type.m_class));
	c_writer object;
	object.write(static_cast<uint32_t>(index.size()));
	object.add(index);
	file.find(mesh_id)->m_data = object.take();
	return made_bundle("CAB-index", file);
}

static std::filesystem::path index_path(const std::filesystem::path& game, const char* place) {
	return game / "GenshinImpact_Data" / place / "AssetBundles" / "blocks" / "00" / "31049740.blk";
}

static void write_index(const std::filesystem::path& game, byte_view index) {
	write_file(index_path(game, "StreamingAssets"), made_index_bundle(index));
}

// the second bundle of the first block begins where the smoothing ends. the prefab's row points to the smoothing too
static uint32_t write_game(const std::filesystem::path& game) {
	auto block = made_bundle("CAB-Smoothing", made_smoothing_file());
	const auto second = static_cast<uint32_t>(block.size());
	const auto mesh = made_bundle("CAB-Other", made_file());
	block.insert(block.end(), mesh.begin(), mesh.end());
	write_file(game / "GenshinImpact_Data" / "StreamingAssets" / "AssetBundles" / "blocks" / "03" / "00000100.blk", block);
	write_index(game, made_index(second));
	std::ofstream(game / "config.ini") << "[General]\r\ngame_version=7.3.0\r\nother=1\r\n";
	return second;
}

static problem_kind refusal(const std::filesystem::path& folder) {
	try {
		const c_game game(folder);
	} catch (const c_data_error& error) {
		return error.kind();
	}
	return problem_kind::internal;
}

TEST(game) {
	write_game(work);
	const c_game game(work);
	CHECK(game.version() == "7.3.0");
	CHECK(game.index_sha256().size() == 64);
	CHECK(c_game(work / "GenshinImpact_Data").index_sha256() == game.index_sha256());

	CHECK(game.bundles().size() == 4 && game.bundles()[0].m_bundle == mesh_bundle && game.bundles()[3].m_bundle == missing_bundle);
	CHECK(game.row(mesh_bundle) && game.row(mesh_bundle)->m_block == first_block && !game.row(99));
	CHECK(game.bundle_of(0xfedcba9876543210) == prefab_bundle && game.bundle_of(0x0123456789abcdef) == mesh_bundle && !game.bundle_of(1));
	CHECK((game.path_hashes(prefab_bundle) == std::vector<uint64_t>{ 0xfedcba9876543210, 0x0123456789abcdef }));
	CHECK(game.path_hashes(99).empty());
	CHECK(std::ranges::equal(game.dependencies(prefab_bundle), std::array{ 99u, mesh_bundle }));
	CHECK(std::ranges::equal(game.dependents(mesh_bundle), std::array{ smoothing_bundle, prefab_bundle }));
	CHECK(std::ranges::equal(game.dependents(99), std::array{ prefab_bundle }));
	CHECK(game.dependencies(mesh_bundle).empty() && game.dependents(prefab_bundle).empty());

	const auto file = build_serialized_file(made_file());
	const auto bundle = game.load(mesh_bundle);
	CHECK(bundle.m_files.size() == 1 && bundle.m_files[0].m_data == file);
	CHECK(game.cab(mesh_bundle) == "cab-other" && game.cab(mesh_bundle) == "cab-other");
	CHECK(game.container(mesh_bundle).m_files == bundle.m_container.m_files);
	for (const auto& [offset, size] : { std::pair<size_t, size_t>(0, 1), { 4095, 2 }, { 4096, 10 }, { 0, file.size() }, { file.size() - 1, 1 }, { 5, 0 } }) {
		const auto part = game.read(mesh_bundle, offset, size);
		CHECK(part.size() == size && std::equal(part.begin(), part.end(), file.begin() + offset));
	}
	CHECK(refuses([&] { game.read(mesh_bundle, file.size(), 1); }));
	CHECK(refuses([&] { game.read(mesh_bundle, 1, file.size()); }));
	CHECK(refuses([&] { game.read(mesh_bundle, ~size_t{ 0 }, 2); }));
	CHECK(game.objects(mesh_bundle).find(mesh_id)->m_class == class_id::mesh);
	CHECK(refuses([&] { game.load(missing_bundle); })); // in the index, but its block is not installed
	CHECK(refuses([&] { game.load(99); }));
}

TEST(game_updated) {
	const auto second = write_game(work);
	auto index = made_index(second);
	const c_game before(work);
	index[4 + 4] = 'x';
	write_file(index_path(work, "Persistent"), made_index_bundle(index)); // what was downloaded later wins
	const c_game after(work);
	CHECK(after.index_sha256() != before.index_sha256() && after.bundles().size() == 4);
	CHECK(after.index_sha256() == sha256(made_index_bundle(index)));
}

TEST(game_refused) {
	CHECK(refusal(work) == problem_kind::game_unknown);
	std::filesystem::create_directories(work / "GenshinImpact_Data" / "StreamingAssets" / "AssetBundles" / "blocks");
	CHECK(refusal(work) == problem_kind::game_unreadable); // without an index

	const auto index = made_index(0);
	write_index(work, index);
	CHECK(refusal(work) == problem_kind::internal); // that is: none
	auto longer = index;
	longer.push_back(0);
	write_index(work, longer);
	CHECK(refusal(work) == problem_kind::game_unknown); // tables this program does not know

	for (size_t size = 0; size < index.size(); ++size) {
		write_index(work, byte_view(index).first(size));
		CHECK(refuses([&] { const c_game game(work); }));
	}
	damage(index, 400, [&](byte_view damaged) {
		write_index(work, damaged);
		const c_game game(work);
		for (const auto& each : game.bundles())
			refuses([&] { game.objects(each.m_bundle); });
	});
	write_file(index_path(work, "StreamingAssets"), {});
	CHECK(refusal(work) == problem_kind::game_unreadable);
}

TEST(smoothing) {
	write_game(work);
	const c_game game(work);
	const std::array<int64_t, 2> replaced = { 7, mesh_id };
	const auto emptied = empty_smoothing(game, mesh_bundle, replaced);
	CHECK(emptied.size() == 1);
	if (emptied.size() != 1)
		return;
	CHECK(emptied[0].m_bundle == smoothing_bundle && emptied[0].m_mesh == mesh_id && emptied[0].m_sub_meshes == 3 && emptied[0].m_name == "Made ");
	auto expected = made_smoothing_file();
	expected.find(mesh_id)->m_data = made_smoothing_object(0);
	CHECK(emptied[0].m_content.m_files[0].m_data == build_serialized_file(expected));

	CHECK(empty_smoothing(game, mesh_bundle, std::array{ int64_t{ 7 } }).empty()); // of another mesh
	CHECK(empty_smoothing(game, prefab_bundle, replaced).empty());

	const auto object = made_smoothing_object(3);
	const auto parsed = parse_smoothing(object);
	CHECK(parsed.m_sub_meshes == 3 && parsed.m_count_offset == 12 && parsed.m_mesh_offset == 76);
	for (size_t size = 0; size < parsed.m_mesh_offset; ++size)
		CHECK(refuses([&] { parse_smoothing(byte_view(object).first(size)); }));
	CHECK(refuses([] { parse_smoothing(made_smoothing_object(-1)); }));
	CHECK(refuses([] { parse_smoothing(made_smoothing_object(65)); }));
	damage(object, 20000, [](byte_view damaged) { parse_smoothing(damaged); });
}
