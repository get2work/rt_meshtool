// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <string>

#include "core/json.h"
#include "core/manifest.h"

using namespace rt_meshtool;

TEST(manifest) {
	// fixed bytes from the pre-SP Genshin writer (19813b8)
	constexpr std::string_view format3_text =
		"{\n"
		"\t\"format\": 3,\n"
		"\t\"app\": \"0.1.0\",\n"
		"\t\"name\": \"Demo\",\n"
		"\t\"game\": { \"edition\": \"global\", \"version\": \"1.2.3\", \"index_sha256\": \""
		"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\" },\n"
		"\t\"character\": { \"id\": \"abc\", \"name\": \"Abc\", \"outfit_id\": \"default\", \"outfit\": \"Default\", "
		"\"prefab_hashes\": [\"01234567" "89abcdef\"] },\n"
		"\t\"variants\": [],\n"
		"\t\"files\": [\n"
		"\t\t{ \"name\": \"model.blk\", \"bytes\": 16, \"sha256\": \""
		"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\" }\n"
		"\t],\n"
		"\t\"bundles\": [\n"
		"\t\t{ \"id\": 1, \"role\": \"mesh\", \"offset\": 0, \"bytes\": 16, \"first_read\": 0, "
		"\"game_row\": { \"block\": 1, \"offset\": 0, \"first_read\": 0 }, \"needs\": [] }\n"
		"\t]\n"
		"}\n";
	const auto parsed3 = parse_manifest(format3_text);
	CHECK(parsed3.has_value());
	CHECK(parsed3->m_game_id == game_id::genshin);
	CHECK(parsed3->m_edition == game_edition::global);
	CHECK(parsed3->m_character_id == "abc");
	CHECK(parsed3->m_prefab_hashes.size() == 1);
	CHECK(parsed3->m_prefab_hashes[0] == 0x0123456789abcdefULL);
	CHECK(parsed3->m_files.size() == 1);
	CHECK(parsed3->m_bundles.size() == 1);
	CHECK(parsed3->m_parts.empty());

	const std::string format3_written = manifest_text(*parsed3);
	CHECK(format3_written == format3_text);
	const auto reparsed3 = parse_manifest(format3_written);
	CHECK(reparsed3.has_value());
	const std::string format3_roundtrip = manifest_text(*reparsed3);
	CHECK(format3_written == format3_roundtrip);

	// --- format 4 roundtrip (silver_palace): parse -> serialize -> re-parse
	constexpr std::string_view format4_text =
		"{\n"
		"\t\"format\": 4,\n"
		"\t\"app\": \"0.2.0\",\n"
		"\t\"name\": \"SP Demo\",\n"
		"\t\"game\": { \"id\": \"silver_palace\", \"version\": \"0.8.1\", "
		"\"build_fingerprint\": \"0123456789abcdef0123456789abcdef01234567\" },\n"
		"\t\"character\": { \"id\": \"xyz\", \"name\": \"Xyz\", \"outfit_id\": \"default\", \"outfit\": \"Default\" },\n"
		"\t\"variants\": [],\n"
		"\t\"files\": [\n"
		"\t\t{ \"name\": \"body.blk\", \"bytes\": 128, \"sha256\": \""
		"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\" }\n"
		"\t],\n"
		"\t\"parts\": [\n"
		"\t\t{ \"name\": \"body\", \"file\": \"body.blk\", \"asset_path\": \"Characters/xyz/Body.uasset\", "
		"\"skeleton\": \"xyz_skel\" }\n"
		"\t]\n"
		"}\n";
	const auto parsed4 = parse_manifest(format4_text);
	CHECK(parsed4.has_value());
	CHECK(parsed4->m_game_id == game_id::silver_palace);
	CHECK(parsed4->m_build_fingerprint == "0123456789abcdef0123456789abcdef01234567");
	CHECK(parsed4->m_index_sha256.empty());
	CHECK(parsed4->m_character_id == "xyz");
	CHECK(parsed4->m_files.size() == 1);
	CHECK(parsed4->m_bundles.empty());
	CHECK(parsed4->m_parts.size() == 1);
	CHECK(parsed4->m_parts[0].m_name == "body");
	CHECK(parsed4->m_parts[0].m_asset_path == "Characters/xyz/Body.uasset");

	const std::string format4_written = manifest_text(*parsed4);
	const auto reparsed4 = parse_manifest(format4_written);
	CHECK(reparsed4.has_value());
	CHECK(reparsed4->m_game_id == game_id::silver_palace);
	const std::string format4_roundtrip = manifest_text(*reparsed4);
	CHECK(format4_written == format4_roundtrip);

	// format 3 and format 4 must not cross-parse
	CHECK(!parse_manifest(format3_text)->m_parts.size());
	CHECK(!parse_manifest(format4_text)->m_bundles.size());

	// --- rejects invalid format number
	CHECK(!parse_manifest("{\"format\": 99}").has_value());
	CHECK(!parse_manifest("{\"format\": 2}").has_value());

	// --- rejects invalid game id for format 4 (must be silver_palace)
	constexpr std::string_view bad_game_id =
		"{\"format\": 4, \"app\": \"0.2.0\", \"name\": \"X\", "
		"\"game\": {\"id\": \"wrong_game\", \"version\": \"0.1\", "
		"\"build_fingerprint\": \"0123456789abcdef0123456789abcdef01234567\"}, "
		"\"character\": {\"id\": \"a\", \"name\": \"A\", \"outfit_id\": \"o\", \"outfit\": \"O\", \"prefab_hashes\": []}, "
		"\"variants\": [], \"files\": [], \"parts\": []}";
	CHECK(!parse_manifest(bad_game_id).has_value());

	// --- rejects invalid build_fingerprint (too short, 32 instead of 40)
	constexpr std::string_view bad_fingerprint =
		"{\"format\": 4, \"app\": \"0.2.0\", \"name\": \"X\", "
		"\"game\": {\"id\": \"silver_palace\", \"version\": \"0.1\", "
		"\"build_fingerprint\": \"abcd1234abcd1234abcd1234abcd1234\"}, "
		"\"character\": {\"id\": \"a\", \"name\": \"A\", \"outfit_id\": \"o\", \"outfit\": \"O\", \"prefab_hashes\": []}, "
		"\"variants\": [], \"files\": [], \"parts\": []}";
	CHECK(!parse_manifest(bad_fingerprint).has_value());

	// rejects a drive-qualified asset path in otherwise valid JSON
	constexpr std::string_view bad_path =
		"{\"format\": 4, \"app\": \"0.2.0\", \"name\": \"X\", "
		"\"game\": {\"id\": \"silver_palace\", \"version\": \"0.1\", "
		"\"build_fingerprint\": \"0123456789abcdef0123456789abcdef01234567\"}, "
		"\"character\": {\"id\": \"a\", \"name\": \"A\", \"outfit_id\": \"o\", \"outfit\": \"O\"}, "
		"\"variants\": [], "
		"\"files\": [{\"name\": \"body.blk\", \"bytes\": 1, \"sha256\": \""
		"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\"}], "
		"\"parts\": [{\"name\": \"body\", \"file\": \"body.blk\", \"asset_path\": \"C:" "/bad/path\", \"skeleton\": \"sk\"}]}";
	CHECK(parse_json(bad_path).has_value());
	CHECK(!parse_manifest(bad_path).has_value());

	// --- rejects format 4 part that references a missing file
	constexpr std::string_view missing_file =
		"{\"format\": 4, \"app\": \"0.2.0\", \"name\": \"X\", "
		"\"game\": {\"id\": \"silver_palace\", \"version\": \"0.1\", "
		"\"build_fingerprint\": \"0123456789abcdef0123456789abcdef01234567\"}, "
		"\"character\": {\"id\": \"a\", \"name\": \"A\", \"outfit_id\": \"o\", \"outfit\": \"O\", \"prefab_hashes\": []}, "
		"\"variants\": [], \"files\": [], "
		"\"parts\": [{\"name\": \"body\", \"file\": \"body.blk\", \"asset_path\": \"A/B\", \"skeleton\": \"sk\"}]}";
	CHECK(!parse_manifest(missing_file).has_value());

	// --- rejects format 3 with empty edition
	constexpr std::string_view bad_edition =
		"{\"format\": 3, \"app\": \"0.1.0\", \"name\": \"X\", "
		"\"game\": {\"edition\": \"japan\", \"version\": \"1.0\", "
		"\"index_sha256\": \"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"}, "
		"\"character\": {\"id\": \"a\", \"name\": \"A\", \"outfit_id\": \"o\", \"outfit\": \"O\", \"prefab_hashes\": []}, "
		"\"variants\": [], "
		"\"files\": [{\"name\": \"model.blk\", \"bytes\": 1, \"sha256\": \""
		"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\"}], "
		"\"bundles\": [{\"id\": 1, \"role\": \"mesh\", \"offset\": 0, \"bytes\": 1, \"first_read\": 0, "
		"\"game_row\": {\"block\": 1, \"offset\": 0, \"first_read\": 0}, \"needs\": []}]}";
	CHECK(!parse_manifest(bad_edition).has_value());

	// --- SP format4 rejects character.prefab_hashes presence
	constexpr std::string_view sp_with_prefabs =
		"{\"format\": 4, \"app\": \"0.2.0\", \"name\": \"X\", "
		"\"game\": {\"id\": \"silver_palace\", \"version\": \"0.1\", "
		"\"build_fingerprint\": \"0123456789abcdef0123456789abcdef01234567\"}, "
		"\"character\": {\"id\": \"a\", \"name\": \"A\", \"outfit_id\": \"o\", \"outfit\": \"O\", "
		"\"prefab_hashes\": [\"abcd1234abcd1234\"]}, "
		"\"variants\": [], \"files\": [], \"parts\": []}";
	CHECK(!parse_manifest(sp_with_prefabs).has_value());

	// --- SP format4 rejects root.bundles presence
	constexpr std::string_view sp_with_bundles =
		"{\"format\": 4, \"app\": \"0.2.0\", \"name\": \"X\", "
		"\"game\": {\"id\": \"silver_palace\", \"version\": \"0.1\", "
		"\"build_fingerprint\": \"0123456789abcdef0123456789abcdef01234567\"}, "
		"\"character\": {\"id\": \"a\", \"name\": \"A\", \"outfit_id\": \"o\", \"outfit\": \"O\"}, "
		"\"variants\": [], \"files\": [], \"parts\": [], \"bundles\": []}";
	CHECK(!parse_manifest(sp_with_bundles).has_value());

	// --- SP format4 rejects game.edition presence
	constexpr std::string_view sp_with_edition =
		"{\"format\": 4, \"app\": \"0.2.0\", \"name\": \"X\", "
		"\"game\": {\"id\": \"silver_palace\", \"version\": \"0.1\", "
		"\"build_fingerprint\": \"0123456789abcdef0123456789abcdef01234567\", \"edition\": \"global\"}, "
		"\"character\": {\"id\": \"a\", \"name\": \"A\", \"outfit_id\": \"o\", \"outfit\": \"O\"}, "
		"\"variants\": [], \"files\": [], \"parts\": []}";
	CHECK(!parse_manifest(sp_with_edition).has_value());

	// --- SP format4 rejects game.index_sha256 presence
	constexpr std::string_view sp_with_index =
		"{\"format\": 4, \"app\": \"0.2.0\", \"name\": \"X\", "
		"\"game\": {\"id\": \"silver_palace\", \"version\": \"0.1\", "
		"\"build_fingerprint\": \"0123456789abcdef0123456789abcdef01234567\", "
		"\"index_sha256\": \"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"}, "
		"\"character\": {\"id\": \"a\", \"name\": \"A\", \"outfit_id\": \"o\", \"outfit\": \"O\"}, "
		"\"variants\": [], \"files\": [], \"parts\": []}";
	CHECK(!parse_manifest(sp_with_index).has_value());

	// --- GI format3 rejects game.id == silver_palace
	constexpr std::string_view gi_with_sp_id =
		"{\"format\": 3, \"app\": \"0.1.0\", \"name\": \"X\", "
		"\"game\": {\"edition\": \"global\", \"version\": \"1.0\", "
		"\"index_sha256\": \"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\", "
		"\"id\": \"silver_palace\"}, "
		"\"character\": {\"id\": \"a\", \"name\": \"A\", \"outfit_id\": \"o\", \"outfit\": \"O\", \"prefab_hashes\": []}, "
		"\"variants\": [], "
		"\"files\": [{\"name\": \"model.blk\", \"bytes\": 1, \"sha256\": \""
		"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\"}], "
		"\"bundles\": [{\"id\": 1, \"role\": \"mesh\", \"offset\": 0, \"bytes\": 1, \"first_read\": 0, "
		"\"game_row\": {\"block\": 1, \"offset\": 0, \"first_read\": 0}, \"needs\": []}]}";
	CHECK(!parse_manifest(gi_with_sp_id).has_value());

	// --- SP asset_path rejects leading slash, empty segment, dot, dotdot
	const auto make_sp_with_path = [](std::string_view path) {
		return std::string("{\"format\": 4, \"app\": \"0.2.0\", \"name\": \"X\", "
			"\"game\": {\"id\": \"silver_palace\", \"version\": \"0.1\", "
			"\"build_fingerprint\": \"0123456789abcdef0123456789abcdef01234567\"}, "
			"\"character\": {\"id\": \"a\", \"name\": \"A\", \"outfit_id\": \"o\", \"outfit\": \"O\"}, "
			"\"variants\": [], "
			"\"files\": [{\"name\": \"body.blk\", \"bytes\": 1, \"sha256\": \""
			"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\"}], "
			"\"parts\": [{\"name\": \"body\", \"file\": \"body.blk\", \"asset_path\": \"") +
			std::string(path) + "\"}]}";
	};
	CHECK(parse_manifest(make_sp_with_path("A/B")).has_value());
	CHECK(!parse_manifest(make_sp_with_path("/A/B")).has_value());
	CHECK(!parse_manifest(make_sp_with_path("A//B")).has_value());
	CHECK(!parse_manifest(make_sp_with_path("./B")).has_value());
	CHECK(!parse_manifest(make_sp_with_path("A/./B")).has_value());
	CHECK(!parse_manifest(make_sp_with_path("../B")).has_value());
	CHECK(!parse_manifest(make_sp_with_path("A/../B")).has_value());

	// --- SP serializer omits prefab_hashes entirely
	auto good_sp = make_sp_with_path("A/B");
	const auto parsed_sp2 = parse_manifest(good_sp);
	CHECK(parsed_sp2.has_value());
	const std::string sp_written2 = manifest_text(*parsed_sp2);
	CHECK(sp_written2.find("prefab_hashes") == std::string::npos);
	CHECK(sp_written2.find("\"format\": 4") != std::string::npos);
	CHECK(sp_written2.find("\"game\": { \"id\": \"silver_palace\"") != std::string::npos);

	// --- GI serializer stays byte-identical (round-trip)
	const std::string gi_roundtrip2 = manifest_text(*parse_manifest(format3_text));
	CHECK(gi_roundtrip2 == manifest_text(*parse_manifest(gi_roundtrip2)));
	CHECK(gi_roundtrip2.find("prefab_hashes") != std::string::npos);
	CHECK(gi_roundtrip2.find("index_sha256") != std::string::npos);
	CHECK(gi_roundtrip2.find("\"edition\": \"global\"") != std::string::npos);
}
