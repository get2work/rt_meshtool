// SPDX-License-Identifier: GPL-3.0-or-later
// Build-time regression for the Traveler element-variant converter fix. Drop into tests/build/ (unit target
// links session->core, so convert()/traveler_variants are callable). Needs the installed game
// (RT_MESHTOOL_GAME); skips without it (Debug -Made). Pinned to 7.3 global by the index sha guard.
//
// RED without the fix: the variant mesh/smoothing rows are absent. GREEN with it: 466291 mesh + its smoothing
// are emitted with the variant's own cab/path-ids and the mod geometry; gun forms stay out; non-Traveler unchanged.
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <span>

#include "core/build/model_search.h"
#include "core/build/new_mesh.h"
#include "core/build/prefab.h"
#include "core/convert.h"
#include "core/game/game.h"
#include "core/manifest.h"
#include "core/unity/mesh.h"
#include "test.h"

namespace fs = std::filesystem;
using namespace rt_meshtool;

namespace {
	constexpr uint64_t base_prefab_hash = 0xd34fcd7e474564fd; // Aether sword prefab
	constexpr uint32_t base_mesh = 46534, variant_mesh = 466291;
	constexpr int64_t variant_body_id = 0x26290ca9815907ee; // variant Body path-id
	constexpr uint32_t variant_block = 193472, variant_offset = 11382780, variant_first = 494022;
	constexpr const char* index_sha = "139794288bc238304a884eaa99472d87cd1b4d48602e097d7d0208d781eecd6f";
	constexpr const char* variant_cab = "cab-3d98828fd79a057a09e389ca73d30347";

	void put(const fs::path& file, std::span<const uint8_t> bytes) {
		fs::create_directories(file.parent_path());
		std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	}
	void put(const fs::path& file, std::string_view text) {
		put(file, std::span(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
	}
	std::string hex8(uint32_t v) {
		char b[9];
		std::snprintf(b, sizeof(b), "%08x", v);
		return b;
	}

	// the Body mesh of the base Aether prefab, parsed
	s_mesh base_body(const c_game& game, uint32_t& bundle) {
		const auto prefab_bundle = *game.bundle_of(base_prefab_hash);
		const auto prefab = read_prefab(game, prefab_bundle);
		const auto* const body = prefab.find("Body");
		bundle = *prefab.bundle_of(body->m_mesh);
		const auto content = game.load(bundle);
		const auto file = parse_serialized_file(content.m_files.at(0).m_data);
		return parse_mesh(file.find(body->m_mesh.m_id)->m_data);
	}

	s_replaced_mesh body_description(const s_mesh& mesh) {
		const auto h = mesh_hashes(mesh);
		s_replaced_mesh body;
		body.m_name = "Body";
		body.m_hashes = { h.m_position ? std::optional(h.m_position) : std::nullopt,
			h.m_blend ? std::optional(h.m_blend) : std::nullopt,
			h.m_texcoord ? std::optional(h.m_texcoord) : std::nullopt, std::nullopt };
		body.m_first_indices = first_indices(mesh);
		return body;
	}

	// an identity mod: the game's own Body buffers, so recognise matches PlayerBoy without a downloaded mod
	void make_identity_mod(const c_game& game, const fs::path& folder) {
		uint32_t bundle = 0;
		const auto mesh = base_body(game, bundle);
		const auto streams = mesh_streams(mesh);
		const size_t v = mesh.m_vertex_count;
		const auto& vb = mesh.m_vertices;
		put(folder / "Position.buf", std::span(vb).subspan(streams[0].m_offset, streams[0].m_stride * v));
		put(folder / "Blend.buf", std::span(reinterpret_cast<const uint8_t*>(mesh.m_skin.data()), mesh.m_skin.size() * sizeof(s_skin_weight)));
		put(folder / "Texcoord.buf", std::span(vb).subspan(streams[1].m_offset, streams[1].m_stride * v));
		put(folder / "Body.ib", mesh.m_indices);
		const auto h = mesh_hashes(mesh);
		const size_t isz = mesh.index_size();
		std::string parts;
		for (size_t i = 0; i < mesh.m_sub_meshes.size(); ++i) {
			const auto& sub = mesh.m_sub_meshes[i];
			const uint32_t first = sub.m_first_byte / static_cast<uint32_t>(isz);
			parts += "[TextureOverrideBody" + (i ? std::to_string(i + 1) : std::string()) + "]\nhash = abcdef01\nmatch_first_index = " +
				std::to_string(first) + "\nib = ResourceBodyIB\ndrawindexed = " + std::to_string(sub.m_index_count) + ", " + std::to_string(first) + ", 0\n\n";
		}
		std::string ini = "[TextureOverrideBodyPosition]\nhash = " + hex8(h.m_position) + "\nvb0 = ResourceBodyPosition\n\n"
			"[TextureOverrideBodyBlend]\nhash = " + hex8(h.m_blend) + "\nvb1 = ResourceBodyBlend\ndraw = " + std::to_string(v) + ", 0\n\n"
			"[TextureOverrideBodyTexcoord]\nhash = " + hex8(h.m_texcoord) + "\nvb1 = ResourceBodyTexcoord\n\n"
			"[TextureOverrideBodyIB]\nhash = abcdef01\nhandling = skip\n\n" + parts +
			"[ResourceBodyPosition]\ntype = Buffer\nstride = 40\nfilename = Position.buf\n"
			"[ResourceBodyBlend]\ntype = Buffer\nstride = 32\nfilename = Blend.buf\n"
			"[ResourceBodyTexcoord]\ntype = Buffer\nstride = " + std::to_string(streams[1].m_stride) + "\nfilename = Texcoord.buf\n"
			"[ResourceBodyIB]\ntype = Buffer\nformat = DXGI_FORMAT_R16_UINT\nfilename = Body.ib\n";
		put(folder / "mod.ini", ini);
	}

	std::string read_text(const fs::path& file) {
		std::ifstream f(file, std::ios::binary);
		return { std::istreambuf_iterator<char>(f), {} };
	}
	byte_buffer read_bytes(const fs::path& file) {
		std::ifstream f(file, std::ios::binary);
		return { std::istreambuf_iterator<char>(f), {} };
	}
	const s_manifest_bundle* find_bundle(const s_manifest& m, uint32_t id) {
		const auto at = std::find_if(m.m_bundles.begin(), m.m_bundles.end(), [&](const s_manifest_bundle& b) { return b.m_id == id; });
		return at == m.m_bundles.end() ? nullptr : &*at;
	}
}

TEST(traveler_variants_finds_element_form) {
	const auto game_path = path_from_environment("RT_MESHTOOL_GAME");
	if (!game_path)
		return;
	const c_game game(*game_path);
	if (game.index_sha256() != index_sha) {
		std::printf("skipped: another game build\n");
		return;
	}
	uint32_t bundle = 0;
	const auto body = body_description(base_body(game, bundle));
	CHECK(bundle == base_mesh);
	const auto found = traveler_variants(game, "playerboy", body, { base_mesh }, {});
	CHECK(found.size() == 1 && found[0] == variant_mesh); // gun forms (different hashes) and PlayerGirl excluded
	CHECK(traveler_variants(game, "shenhe", body, { bundle }, {}).empty()); // non-Traveler gate
}

TEST(traveler_conversion_emits_variant_rows) {
	const auto game_path = path_from_environment("RT_MESHTOOL_GAME");
	if (!game_path)
		return;
	const c_game game(*game_path);
	if (game.index_sha256() != index_sha) {
		std::printf("skipped: another game build\n");
		return;
	}
	const auto mod = work / "mod";
	make_identity_mod(game, mod);
	s_convert_request request;
	request.m_mod = mod;
	request.m_game = *game_path;
	request.m_game_version = game.version();
	request.m_output = work / "out";
	request.m_name = "playerboy_identity";
	fs::create_directories(request.m_output); // convert wants an existing empty folder
	const auto result = convert(request, {}, {});
	CHECK(result.m_status == convert_status::done);
	const auto manifest = parse_manifest(read_text(work / "out" / "manifest.json"));
	CHECK(manifest.has_value());
	if (!manifest)
		return;
	CHECK(manifest->m_character_id == "playerboy");
	const auto* const vm = find_bundle(*manifest, variant_mesh);
	CHECK(vm != nullptr); // RED without the fix
	CHECK(find_bundle(*manifest, base_mesh) != nullptr);
	CHECK(find_bundle(*manifest, 1364330) == nullptr && find_bundle(*manifest, 1299825) == nullptr); // gun forms
	if (vm) {
		CHECK(vm->m_role == "mesh");
		CHECK(vm->m_alternative_of == base_mesh); // form-alternative of the base: either mesh loads
		CHECK(find_bundle(*manifest, base_mesh)->m_alternative_of == 0);
		CHECK(vm->m_game_block == variant_block && vm->m_game_offset == variant_offset && vm->m_game_first_read == variant_first);
		CHECK(vm->m_offset != find_bundle(*manifest, base_mesh)->m_offset); // own content, not an alias
		// the variant content keeps the variant cab + Body path-id + the mod geometry
		const auto block = read_bytes(work / "out" / "model.blk");
		const auto bundle = read_bundle(std::span(block).subspan(vm->m_offset, vm->m_bytes));
		CHECK(cab_name(bundle.m_files.at(0).m_name) == variant_cab);
		const auto file = parse_serialized_file(bundle.m_files.at(0).m_data);
		const auto* const body = file.find(variant_body_id);
		CHECK(body != nullptr && file.class_of(*body) == class_id::mesh);
		if (body)
			CHECK(parse_mesh(body->m_data).m_vertex_count == 12896);
	}
	bool smoothing = false;
	for (const auto& b : manifest->m_bundles)
		if (b.m_role == "smoothing" && (b.m_id == 216571 || b.m_id == 216572 || b.m_id == 216573) &&
			std::find(b.m_needs.begin(), b.m_needs.end(), variant_mesh) != b.m_needs.end())
			smoothing = true;
	CHECK(smoothing);
	CHECK(std::find(manifest->m_prefab_hashes.begin(), manifest->m_prefab_hashes.end(), 0x4d022907e7ce59c4) != manifest->m_prefab_hashes.end());
}