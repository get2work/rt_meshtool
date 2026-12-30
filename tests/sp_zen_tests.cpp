// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include "core/sp/zen.h"
#include "sp_fixtures.h"
#include "system/game_folder.h"

using namespace rt_meshtool;
using sp_fixture::zen;
using sp::read_zen;

namespace rt_meshtool::sp_fixture {
	byte_buffer cooked_mesh(std::string_view path);
}

static uint32_t word(byte_view bytes, size_t at) {
	return c_reader(bytes, at).read<uint32_t>();
}

template <typename type> static void put(byte_buffer& bytes, size_t at, type value) {
	require_data(at <= bytes.size() && sizeof(value) <= bytes.size() - at, "invalid fixture position");
	std::memcpy(bytes.data() + at, &value, sizeof(value));
}

static bool rejected(byte_view bytes) {
	try {
		read_zen(bytes);
		return false;
	} catch (const c_data_error&) {
		return true;
	}
}

static bool rejected_word(byte_buffer bytes, size_t at, uint32_t value) {
	put(bytes, at, value);
	return rejected(bytes);
}

TEST(sp_zen_cooked_mesh) {
	const auto bytes = zen("/Game/Hero/Model");
	const auto package = read_zen(bytes);
	CHECK(package.m_package == "/Game/Hero/Model");
	CHECK(package.m_header_size == bytes.size() - 4);
	CHECK(package.m_cooked_header_size == package.m_header_size + 16);
	CHECK(package.m_package_flags == 0x80000200);
	CHECK(package.m_exports == std::vector<std::string>{ "Model" });
	CHECK(package.m_skeletal_meshes == package.m_exports);
	CHECK(package.m_skeleton_exports.empty() && package.m_material_exports.empty());
	CHECK(package.m_rig.m_bones.empty() && package.m_rig.m_slots.empty());
	CHECK((package.m_imports == std::vector<std::string>{ "/Game/Test/MI_Cloth", "/Game/Test/Unit_Skeleton" }));
	CHECK(package.m_materials == std::vector<std::string>{ "/Game/Test/MI_Cloth" });
	CHECK(package.m_skeletons == std::vector<std::string>{ "/Game/Test/Unit_Skeleton" });
	CHECK(!package.m_external_bulk && package.m_bulk_count == 1);
}

static sp::s_zen_package mesh_with_imports(std::string_view material, std::string_view skeleton) {
	const auto mesh = sp_fixture::cooked_mesh("/Game/Test/SK_UnitDefault_C_Body01");
	const auto exports = word(mesh, 32), packages = word(mesh, 48);
	c_writer out;
	out.add(byte_view(mesh).first(exports));
	out.write<uint64_t>(1);
	out.write<uint64_t>(2);
	const auto imports = static_cast<uint32_t>(out.size());
	out.write<uint64_t>(0x8000000000000000);
	out.write<uint64_t>(0x8000000100000001);
	const auto shift = static_cast<uint32_t>(out.size()) - exports;
	out.add(byte_view(mesh).subspan(exports, packages - exports));
	sp_fixture::names(out, { material, skeleton });
	out.zeros(8);
	const auto header = static_cast<uint32_t>(out.size());
	out.add(byte_view(mesh).subspan(word(mesh, 4)));
	auto bytes = out.take();
	put(bytes, 4, header);
	put(bytes, 20, header + 16);
	put(bytes, 28, imports);
	for (size_t at = 32; at <= 48; at += 4)
		put(bytes, at, word(mesh, at) + shift);
	return read_zen(bytes);
}

TEST(sp_zen_import_case_rig_comparison) {
	const auto installed = mesh_with_imports("/Game/Test/MI_Cloth", "/Game/Test/Unit_Skeleton");
	const auto other = mesh_with_imports("/Game/Test/mi_Cloth", "/Game/Test/Other_skeleton");
	const auto same = mesh_with_imports("/Game/Test/mIc_Cloth", "/Game/TEST/unit_SkElEtOn");
	CHECK(installed.m_rig.m_bones.size() == 1 && installed.m_rig.m_bones.front().m_name == "Root");
	CHECK(other.m_skeletons == std::vector<std::string>{ "/Game/Test/Other_skeleton" });
	CHECK(other.m_materials == std::vector<std::string>{ "/Game/Test/mi_Cloth" });
	CHECK(same.m_skeletons == std::vector<std::string>{ "/Game/TEST/unit_SkElEtOn" });
	CHECK(same.m_materials == std::vector<std::string>{ "/Game/Test/mIc_Cloth" });
	CHECK(sp::compare_rigs(other.m_rig, installed.m_rig).m_match == rig_match::compatible);
	CHECK(sp::compare_rigs(other.m_rig, installed.m_rig, other.m_skeletons, installed.m_skeletons).m_match == rig_match::incompatible);
	CHECK(sp::compare_rigs(same.m_rig, installed.m_rig, same.m_skeletons, installed.m_skeletons).m_match == rig_match::compatible);
}

TEST(sp_zen_import_prefixes) {
	const auto package = mesh_with_imports("/Game/Test/m_Cloth", "/Game/Test/sKeL_Unit");
	CHECK(package.m_skeletons == std::vector<std::string>{ "/Game/Test/sKeL_Unit" });
	CHECK(package.m_materials == std::vector<std::string>{ "/Game/Test/m_Cloth" });
	const auto unrelated = mesh_with_imports("/Game/mi_Test/T_m_Cloth", "/Game/skel_Test/Unit_skeleton_old");
	CHECK(unrelated.m_skeletons.empty() && unrelated.m_materials.empty());
}

TEST(sp_zen_optional_layout) {
	auto bytes = zen("/Game/Test/Unit");
	const auto exports = word(bytes, 32);
	put<uint64_t>(bytes, exports, 3);
	bytes.insert(bytes.end(), 3, uint8_t{ 0 });
	bytes.back() = 42;
	const auto metadata = read_zen(bytes);
	CHECK(metadata.m_names.empty() && metadata.m_skeletal_ranges.empty());
	CHECK(!metadata.m_names.capacity() && !metadata.m_skeletal_ranges.capacity());
	const auto package = read_zen(bytes, true);
	CHECK((package.m_names == std::vector<std::string>{ "Unit", "/Game/Test/Unit" }));
	CHECK(package.m_skeletal_ranges.size() == 1 && package.m_skeletal_ranges.size() == package.m_skeletal_meshes.size());
	if (!package.m_skeletal_ranges.empty()) {
		const auto [offset, size] = package.m_skeletal_ranges.front();
		CHECK(offset == 3 && size == 4);
		CHECK(package.m_header_size + offset + size == bytes.size());
	}
}

TEST(sp_zen_class_and_references) {
	auto bytes = zen("/Game/Hero/SK_Prop");
	const auto imports = word(bytes, 28);
	const auto exports = word(bytes, 32);
	put<uint64_t>(bytes, exports + 32, 0x4000000000000001);
	put<uint64_t>(bytes, imports + 8, UINT64_MAX);
	const auto package = read_zen(bytes);
	CHECK(package.m_exports == std::vector<std::string>{ "SK_Prop" });
	CHECK(package.m_skeletal_meshes.empty());
	CHECK(package.m_imports.size() == 2 && package.m_materials.empty());
	CHECK(package.m_skeletons.size() == 1);
}

TEST(sp_zen_typed_exports) {
	auto bytes = zen("/Game/Test/Unit");
	const auto imports = word(bytes, 28);
	const auto exports = word(bytes, 32);
	put<uint32_t>(bytes, exports + 20, 2);
	const auto typed = [&](uint64_t script_class) {
		put(bytes, imports, script_class);
		put(bytes, exports + 32, script_class);
		return read_zen(bytes);
	};
	const auto skeleton = typed(0x6300bfd362d4e28b);
	CHECK(skeleton.m_skeleton_exports == std::vector<std::string>{ "Unit_1" });
	CHECK(skeleton.m_material_exports.empty() && skeleton.m_skeletal_meshes.empty());
	CHECK(skeleton.m_skeletons == std::vector<std::string>{ "/Game/Test/Unit_Skeleton" });
	const uint64_t materials[] = {
		0x4fe1d87d7e8a0413, // MaterialInterface
		0x7d87c25136227324, // Material
		0x469e8b2b82e83574, // MaterialInstance
		0x7f7253ab5570e48f, // MaterialInstanceConstant
		0x6802bf52897b282d  // MaterialInstanceDynamic
	};
	for (const auto script_class : materials) {
		const auto package = typed(script_class);
		CHECK(package.m_material_exports == std::vector<std::string>{ "Unit_1" });
		CHECK(package.m_skeleton_exports.empty() && package.m_skeletal_meshes.empty());
		CHECK(package.m_materials == std::vector<std::string>{ "/Game/Test/MI_Cloth" });
	}
}

TEST(sp_zen_unrelated_exports) {
	auto bytes = zen("/Game/Test/MI_Unit_Skeleton");
	const auto exports = word(bytes, 32);
	put<uint64_t>(bytes, word(bytes, 28), 0x6300bfd362d4e28b); // imported Skeleton
	put<uint64_t>(bytes, exports + 48, 0x7d87c25136227324); // Material template
	const uint64_t classes[] = { 0x65f4e73761a89602, 0x407cde1a593e47cf, 0x8000000000000000, UINT64_MAX };
	for (const auto other : classes) { // MaterialFunction, StaticMesh, package import, null
		put(bytes, exports + 32, other);
		const auto package = read_zen(bytes, true);
		CHECK(package.m_skeleton_exports.empty() && package.m_material_exports.empty());
		CHECK(package.m_skeletal_meshes.empty() && package.m_skeletal_ranges.empty());
		CHECK(package.m_rig.m_bones.empty() && package.m_rig.m_slots.empty());
	}
	put<uint64_t>(bytes, exports + 32, 0x6300bfd362d4e28b);
	CHECK(rejected_word(bytes, exports + 8, 5));
}

TEST(sp_zen_catalog_metadata) {
	for (const auto* stem : { "sk_unit", "skm_unit", "skel_unit", "unit_skeleton", "m_test", "mi_test", "mic_test",
		"Sk_Unit", "SKM_Unit", "sKeL_Unit", "Unit_Skeleton", "MiC_Test" })
		CHECK(sp::hero_asset_stem(stem));
	CHECK(!sp::hero_asset_stem("t_unit") && !sp::hero_asset_stem("unit_skeleton_old"));
	sp::s_zen_package package;
	const auto initial = sp::zen_metadata_size(package);
	package.m_material_exports.emplace_back(128, 'm');
	package.m_skeleton_exports.emplace_back(128, 's');
	package.m_rig.m_slots.emplace_back(128, 'u');
	package.m_rig.m_bones.push_back({ std::string(128, 'b'), -1 });
	CHECK(sp::zen_metadata_size(package) >= initial + 4 * 128 + 3 * sizeof(std::string) + sizeof(sp::s_bone));
}

TEST(sp_zen_names_and_numbers) {
	auto bytes = zen("/Game/Test/AB");
	// replace two narrow bytes with one UTF-16 code unit, keeping the batch size
	bytes[104] = 0x80;
	bytes[105] = 1;
	put<uint16_t>(bytes, 108, 0x00e9);
	put<uint32_t>(bytes, 12, 2);
	put<uint32_t>(bytes, word(bytes, 32) + 20, 1);
	put<uint32_t>(bytes, word(bytes, 4) - 8, 4);
	const auto package = read_zen(bytes);
	CHECK(package.m_package == "/Game/Test/AB_1");
	CHECK(package.m_exports == std::vector<std::string>{ "\xc3\xa9_0" });
	CHECK(package.m_materials == std::vector<std::string>{ "/Game/Test/MI_Cloth_3" });
	put<uint16_t>(bytes, 108, 0xd800);
	CHECK(rejected(bytes));
	CHECK(rejected(zen("/Game/Test/../SK_X")));
	CHECK(rejected(zen("/Game/Test//SK_X")));
	CHECK(rejected(zen("/Game/Test/SK_X.uasset")));
	CHECK(rejected(zen("/Engine/Test/SK_X")));
}

TEST(sp_zen_custom_versions) {
	auto bytes = zen("/Game/Test/Unit");
	bytes.insert(bytes.begin() + 72, 40, uint8_t{ 0 });
	put<uint32_t>(bytes, 68, 2);
	put(bytes, 4, word(bytes, 4) + 40);
	for (size_t at = 24; at <= 48; at += 4)
		put(bytes, at, word(bytes, at) + 40);
	CHECK(read_zen(bytes).m_package == "/Game/Test/Unit");
	CHECK(rejected_word(bytes, 68, 3));
}

TEST(sp_zen_unversioned_empty_tables) {
	const auto original = zen("/Game/Test/Unit");
	c_writer out;
	out.zeros(52);
	sp_fixture::names(out, { "Unit", "/Game/Test/Unit" });
	out.write<uint64_t>((8 - out.size() % 8) % 8);
	out.align(8);
	out.zeros(8); // no bulk
	const auto imports = static_cast<uint32_t>(out.size());
	out.add(byte_view(original).subspan(word(original, 28), 8)); // script import
	const auto exports = static_cast<uint32_t>(out.size());
	out.add(byte_view(original).subspan(word(original, 32), 72 + 16));
	out.zeros(20); // no dependencies
	const auto packages = static_cast<uint32_t>(out.size());
	out.zeros(4 + 4); // zero package names, then the export
	auto bytes = out.take();
	const uint32_t summary[] = { 0, packages + 4, 1, 0, 0x80000200, 256, imports, imports, exports,
		exports + 72, exports + 88, packages, packages };
	std::memcpy(bytes.data(), summary, sizeof(summary));
	const auto package = read_zen(bytes);
	CHECK(package.m_skeletal_meshes == std::vector<std::string>{ "Unit" });
	CHECK(package.m_imports.empty() && package.m_bulk_count == 0 && !package.m_external_bulk);
}

TEST(sp_zen_bulk) {
	auto bytes = zen("/Game/Test/Unit");
	const auto bulk = word(bytes, 24) - 32;
	CHECK(rejected_word(bytes, bulk - 8, 31));
	CHECK(rejected_word(bytes, bulk - 8, UINT32_MAX));
	put<uint64_t>(bytes, bulk + 16, 4);
	CHECK(!read_zen(bytes).m_external_bulk);
	CHECK(rejected_word(bytes, bulk, 1));
	put<uint64_t>(bytes, bulk + 16, 1000);
	CHECK(rejected(bytes));
	put<uint32_t>(bytes, bulk + 24, 0x100);
	CHECK(read_zen(bytes).m_external_bulk);
	put<int64_t>(bytes, bulk, INT64_MAX);
	CHECK(rejected(bytes));
}

TEST(sp_zen_bounds) {
	const auto bytes = zen("/Game/Test/Unit");
	for (size_t length = 0; length < bytes.size(); ++length)
		CHECK(rejected(byte_view(bytes).first(length)));
	CHECK(rejected_word(bytes, 0, 2));
	CHECK(rejected_word(bytes, 4, UINT32_MAX));
	CHECK(rejected_word(bytes, 4, word(bytes, 4) - 1));
	CHECK(rejected_word(bytes, 8, 0x40000001));
	CHECK(rejected_word(bytes, 16, 0x80000000));
	CHECK(rejected_word(bytes, 52, 4));
	CHECK(rejected_word(bytes, 60, 1013));
	CHECK(rejected_word(bytes, 68, UINT32_MAX));
	CHECK(rejected_word(bytes, 72, UINT32_MAX));
	CHECK(rejected_word(bytes, 76, UINT32_MAX));
	CHECK(rejected_word(bytes, 104, 0));
	CHECK(rejected_word(bytes, 108, 0));
	for (size_t at = 24; at <= 48; at += 4) {
		CHECK(rejected_word(bytes, at, UINT32_MAX));
		CHECK(rejected_word(bytes, at, word(bytes, at) + 1));
	}
	CHECK(rejected_word(bytes, word(bytes, 48), UINT32_MAX));
	CHECK(rejected_word(bytes, word(bytes, 48) + 4, UINT32_MAX));
	CHECK(rejected_word(bytes, word(bytes, 4) - 4, UINT32_MAX));
}

TEST(sp_zen_references_and_serial_ranges) {
	const auto bytes = zen("/Game/Test/Unit");
	const auto imports = word(bytes, 28);
	const auto exports = word(bytes, 32);
	CHECK(rejected_word(bytes, imports + 8, 2)); // hash index
	CHECK(rejected_word(bytes, imports + 12, 0x80000002)); // package index
	CHECK(rejected_word(bytes, exports, 1));
	CHECK(rejected_word(bytes, exports + 12, UINT32_MAX));
	CHECK(rejected_word(bytes, exports + 16, 2));
	CHECK(rejected_word(bytes, exports + 28, 0)); // invalid local outer
	CHECK(rejected_word(bytes, word(bytes, 36), 1));
	CHECK(rejected_word(bytes, word(bytes, 36) + 12, 0));
	CHECK(rejected_word(bytes, word(bytes, 40), 1));
	CHECK(rejected_word(bytes, word(bytes, 40) + 12, UINT32_MAX));
	CHECK(rejected_word(bytes, word(bytes, 44), 0));
	CHECK(rejected_word(bytes, word(bytes, 44), 2));
	CHECK(rejected_word(bytes, word(bytes, 44), 0x80000000));
}

TEST(sp_zen_fixture_root) {
	sp_fixture::game(work);
	const auto game = read_game(work);
	CHECK(game && game->m_id == game_id::silver_palace && game->m_version == "12345678_ABCDEF01");
	CHECK(std::filesystem::is_empty(work / "Saved" / "PersistentDownloadDir" / "Paks"));
}
