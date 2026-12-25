// SPDX-License-Identifier: GPL-3.0-or-later
// These need the installed game (RT_MESHTOOL_GAME) or results of the python converter (RT_MESHTOOL_VECTORS), and only read them.
// Of the results, all are optional but the first:
//   <name>.json    test vectors of a conversion
//   <name>.blk     its model.blk
//   decoded.txt    the hash of the index, then lines of bundle, size and sha-256 of its unpacked content
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <map>
#include <regex>

#include "core/game/cipher.h"
#include "core/game/game.h"
#include "core/game/hash.h"
#include "core/game/smoothing.h"
#include "core/unity/mesh.h"
#include "core/unity/texture.h"
#include "game/made_data.h"
#include "test.h"

namespace fs = std::filesystem;
using namespace rt_meshtool;

static std::string read_text_file(const fs::path& path) {
	std::ifstream file(path, std::ios::binary);
	return { std::istreambuf_iterator<char>(file), {} };
}

static byte_buffer read_part(const fs::path& path, uint64_t offset, size_t size) {
	byte_buffer data(size);
	std::ifstream file(path, std::ios::binary);
	file.seekg(offset);
	file.read(reinterpret_cast<char*>(data.data()), size);
	data.resize(static_cast<size_t>(file.gcount()));
	return data;
}

static std::map<uint32_t, fs::path> block_files(const fs::path& game) {
	std::map<uint32_t, fs::path> files;
	for (const auto* const place : { "StreamingAssets", "Persistent" }) // the second wins
		if (const auto blocks = game / "GenshinImpact_Data" / place / "AssetBundles" / "blocks"; fs::is_directory(blocks))
			for (const auto& entry : fs::recursive_directory_iterator(blocks))
				if (entry.path().extension() == ".blk")
					files[static_cast<uint32_t>(std::stoul(entry.path().stem().string()))] = entry.path();
	return files;
}

// reads everything in the bundle and builds it again
static void check_round_trip(byte_view raw, uint32_t bundle_id, std::map<std::string, size_t>& counts) {
	const auto bundle = read_bundle(raw);
	const auto& container = bundle.m_container;
	CHECK(container.m_total_size == raw.size());

	byte_buffer changed(raw.begin(), raw.end());
	const auto each_part = [&](const auto& use) {
		use(std::span(changed).subspan(container_start_size, container.m_header_size));
		size_t begin = 0;
		for (const auto& each : container.m_blocks) {
			use(std::span(changed).subspan(container.data_offset() + begin, each.m_end - begin));
			begin = each.m_end;
		}
	};
	each_part([&](std::span<uint8_t> part) { decrypt(container.m_nonce, part); });
	// a few of the game's headers have no table of blocks of their own: the same bytes stand somewhere before by chance
	const auto blocks_at = c_reader(changed, container_start_size + 32).read<int64_t>();
	if (blocks_at == 24) {
		const auto header = build_container_header(container);
		CHECK(std::equal(header.begin(), header.end(), changed.begin() + container_start_size, changed.begin() + container.data_offset()));
	} else {
		++counts["headers with a shared table"];
	}
	each_part([&](std::span<uint8_t> part) { encrypt(container.m_nonce, part); });
	CHECK(std::equal(changed.begin(), changed.end(), raw.begin(), raw.end()));

	const auto again = read_bundle(pack_bundle(container, bundle.m_files).m_data);
	CHECK(again.m_files.size() == bundle.m_files.size());
	for (size_t i = 0; i < bundle.m_files.size(); ++i)
		CHECK(again.m_files[i].m_data == bundle.m_files[i].m_data);

	const auto file = parse_serialized_file(bundle.m_files[0].m_data);
	CHECK(build_serialized_file(file) == bundle.m_files[0].m_data);
	++counts["files"];
	for (const auto& object : file.m_objects) {
		const auto kind = file.class_of(object);
		try {
			if (kind == class_id::mesh) {
				const auto mesh = parse_mesh(object.m_data);
				CHECK(build_mesh(mesh) == object.m_data);
				++counts["meshes"];
				if (!mesh.m_compression && !mesh.m_vertices.empty())
					mesh_hashes(mesh);
			} else if (kind == class_id::texture) {
				CHECK(build_texture(parse_texture(object.m_data)) == object.m_data);
				++counts["textures"];
			} else if (kind == class_id::smoothing) {
				parse_smoothing(object.m_data);
				++counts["smoothing"];
			}
		} catch (const c_data_error& error) {
			std::printf("bundle %u: class %d: %s\n", bundle_id, kind, error.what());
			++counts["refused objects"];
		}
	}
}

TEST(installed_round_trip) {
	const auto folder = path_from_environment("RT_MESHTOOL_GAME");
	if (!folder)
		return;
	const c_game game(*folder);
	const auto blocks = block_files(*folder);
	std::map<std::string, size_t> counts;
	c_random random(73);
	const auto rows = game.bundles();
	for (int i = 0; i < 4000; ++i) {
		const auto& row = rows[(uint64_t{ random.below(1 << 24) } * rows.size()) >> 24];
		const auto block = blocks.find(row.m_block);
		if (block == blocks.end()) {
			++counts["not installed"];
			continue;
		}
		try {
			const auto container = game.container(row.m_bundle);
			if (container.content_size() > 32 << 20) {
				++counts["too large for this test"];
				continue;
			}
			check_round_trip(read_part(block->second, row.m_offset, container.size()), row.m_bundle, counts);
			CHECK(row.m_first_read <= container.size());
		} catch (const c_data_error& error) {
			std::printf("bundle %u: %s\n", row.m_bundle, error.what());
			CHECK(!"every bundle of the game can be read");
		}
	}
	for (const auto& [name, count] : counts)
		std::printf("installed_round_trip: %zu %s\n", count, name.c_str());
	CHECK(counts["files"] > 1000);
	CHECK(counts["refused objects"] == 0);
	CHECK(counts["headers with a shared table"] < 5);
}

TEST(installed_as_reference) {
	const auto folder = path_from_environment("RT_MESHTOOL_GAME");
	const auto vectors = path_from_environment("RT_MESHTOOL_VECTORS");
	if (!folder || !vectors || !fs::exists(*vectors / "decoded.txt"))
		return;
	const c_game game(*folder);
	std::ifstream lines(*vectors / "decoded.txt");
	std::string index;
	lines >> index;
	if (index != game.index_sha256()) {
		std::puts("installed_as_reference: decoded.txt is of another version of the game");
		return;
	}
	uint32_t id = 0;
	size_t size = 0, count = 0;
	std::string hash;
	while (lines >> id >> size >> hash) {
		auto content = game.read(id, 0, size);
		CHECK(game.container(id).content_size() == size);
		CHECK(sha256(content) == hash);
		content[size / 2] ^= 1;
		CHECK(sha256(content) != hash);
		++count;
	}
	std::printf("installed_as_reference: %zu bundles unpack to what the python converter reads\n", count);
	CHECK(count > 0);
}

struct s_reference_bundle {
	uint32_t m_id = 0;
	std::string m_role;
	uint64_t m_offset = 0;
	size_t m_size = 0;
	std::string m_sha256;
	uint32_t m_first_read = 0;
};

static std::vector<s_reference_bundle> reference_bundles(const std::string& json) {
	static const std::regex pattern(R"re("bundle":\s*(\d+),\s*"role":\s*"(\w+)",\s*"offset":\s*(\d+),\s*"size":\s*(\d+),\s*"sha256":\s*"([0-9a-f]{64})",\s*"first_read":\s*(\d+))re");
	std::vector<s_reference_bundle> bundles;
	for (std::sregex_iterator found(json.begin(), json.begin() + json.find("\"mod_files\""), pattern), end; found != end; ++found) {
		const auto& match = *found;
		bundles.push_back({ static_cast<uint32_t>(std::stoul(match[1])), match[2], std::stoull(match[3]), std::stoull(match[4]), match[5], static_cast<uint32_t>(std::stoul(match[6])) });
	}
	return bundles;
}

TEST(installed_conversions) {
	const auto folder = path_from_environment("RT_MESHTOOL_GAME");
	const auto vectors = path_from_environment("RT_MESHTOOL_VECTORS");
	if (!folder || !vectors)
		return;
	const c_game game(*folder);
	for (const auto& entry : fs::directory_iterator(*vectors)) {
		if (entry.path().extension() != ".json")
			continue;
		const auto json = read_text_file(entry.path());
		const auto name = entry.path().stem().string();
		const auto references = json.find("\"mod_files\"") == std::string::npos ? std::vector<s_reference_bundle>() : reference_bundles(json);
		if (references.empty() || json.find(game.index_sha256()) == std::string::npos) {
			std::printf("installed_conversions: %s is of another version of the game\n", name.c_str());
			continue;
		}
		const auto check_packed = [](const s_packed_bundle& packed, const s_reference_bundle& reference) {
			CHECK(packed.m_data.size() == reference.m_size && packed.m_first_read == reference.m_first_read);
			CHECK(sha256(packed.m_data) == reference.m_sha256);
			auto changed = packed.m_data;
			changed[changed.size() / 2] ^= 1;
			CHECK(sha256(changed) != reference.m_sha256);
		};

		size_t read_back = 0, emptied = 0;
		const auto model = entry.path().parent_path() / (name + ".blk");
		for (const auto& reference : references) {
			if (reference.m_role == "smoothing") {
				const auto mesh_reference = std::ranges::find(references, std::string("meshes"), &s_reference_bundle::m_role);
				const auto file = parse_serialized_file(game.load(mesh_reference->m_id).m_files[0].m_data);
				std::vector<int64_t> bodies;
				for (const auto& each : file.m_objects)
					if (file.class_of(each) == class_id::mesh && parse_mesh(each.m_data).m_name.starts_with("Body"))
						bodies.push_back(each.m_id);
				for (const auto& each : empty_smoothing(game, mesh_reference->m_id, bodies))
					if (each.m_bundle == reference.m_id) {
						check_packed(pack_bundle(each.m_content.m_container, each.m_content.m_files), reference);
						++emptied;
					}
			}
			if (!fs::exists(model))
				continue;
			// take the converted bundle apart to its fields and put it together again with the game's own container
			auto bundle = read_bundle(read_part(model, reference.m_offset, reference.m_size));
			auto file = parse_serialized_file(bundle.m_files[0].m_data);
			for (auto& object : file.m_objects) {
				if (file.class_of(object) == class_id::mesh)
					object.m_data = build_mesh(parse_mesh(object.m_data));
				else if (file.class_of(object) == class_id::texture)
					object.m_data = build_texture(parse_texture(object.m_data));
			}
			bundle.m_files[0].m_data = build_serialized_file(file);
			check_packed(pack_bundle(game.container(reference.m_id), bundle.m_files), reference);
			++read_back;
		}
		CHECK(emptied == static_cast<size_t>(std::ranges::count(references, std::string("smoothing"), &s_reference_bundle::m_role)));
		std::printf("installed_conversions: %s: %zu smoothing made, %zu of %zu bundles taken apart and rebuilt, all the same bytes\n", name.c_str(), emptied, read_back, references.size());
	}
}
