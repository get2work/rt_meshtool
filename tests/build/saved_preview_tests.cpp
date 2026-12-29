// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <algorithm>
#include <cstring>
#include <limits>

#include "core/build/output.h"
#include "core/build/saved_preview.h"
#include "core/game/hash.h"
#include "core/manifest.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

namespace {
	struct s_example {
		s_image m_picture{ 2, 1, { { 255, 0, 0, 255 }, { 0, 0, 255, 255 } } };
		s_figure_shape m_shape{
			{ { -1.f, -1.f, 0.f }, { .7f, -.5f, .2f }, { .2f, 1.f, -.6f }, { -.6f, .2f, .4f } },
			std::vector<std::array<float, 3>>(4, { 0.f, 0.f, 1.f }),
			{ { .25f, .5f }, { .75f, .5f }, { .6f, .5f }, { .4f, .5f } },
			{ { { 0, 1, 2 }, 0, &m_picture }, { { 2, 3, 0 }, 0, &m_picture } }
		};
		const s_figure_shape* m_shapes[1]{ &m_shape };
	};

	s_manifest description(byte_view bytes) {
		s_manifest manifest;
		manifest.m_name = manifest.m_character = manifest.m_character_id = "test";
		manifest.m_outfit = manifest.m_outfit_id = "default";
		manifest.m_app = manifest.m_version = "1.0";
		manifest.m_index_sha256 = std::string(64, '0');
		manifest.m_files = { { "model.blk", 1, std::string(64, '0') }, { "card.png", 1, std::string(64, '0') }, { "preview.bin", bytes.size(), sha256(bytes) } };
		manifest.m_bundles = { { 1, "mesh", 0, 1 } };
		return manifest;
	}

	// no model.blk, card, mod or game: only these two files can be used
	void save(const fs::path& folder, byte_view bytes, const s_manifest& manifest) {
		fs::create_directories(folder);
		const auto text = manifest_text(manifest);
		c_output output(folder);
		CHECK(!output.prepare(bytes.size() + text.size()));
		CHECK(!output.write("preview.bin", bytes));
		CHECK(!output.write("manifest.json", { reinterpret_cast<const uint8_t*>(text.data()), text.size() }));
		output.keep();
	}

	bool rejected(const s_preview& result) {
		return !result.m_width && !result.m_height && result.m_rgba.empty() && result.m_problems.size() == 1 &&
			result.m_problems.front().m_blocks && !result.m_problems.front().m_text.empty();
	}
}

TEST(saved_preview_turn) {
	s_example example;
	const auto bytes = encode_preview(example.m_shapes, {});
	CHECK(!bytes.empty() && bytes == encode_preview(example.m_shapes, {}));
	if (bytes.empty())
		return;
	c_reader in(bytes, 8);
	CHECK(in.read<uint32_t>() == 1); // two pieces share a picture
	const auto source = open_saved_preview(work, work / "unused");
	std::stop_source stop;
	stop.request_stop();
	const auto cancelled = source->draw({}, 64, stop.get_token());
	CHECK(!cancelled.m_width && cancelled.m_problems.empty());
	save(work, bytes, description(bytes));
	const auto front = source->draw({}, 64, {});
	const auto expected = draw_shapes(example.m_shapes, 64);
	CHECK(front.m_width == 64 && front.m_height == 64 && front.m_problems.empty());
	CHECK(front.m_rgba.size() == 64 * 64 * 4 && !std::memcmp(front.m_rgba.data(), expected.m_pixels.data(), front.m_rgba.size()));
	CHECK(std::ranges::any_of(expected.m_pixels, [](auto p) { return p[3] && p[0] > p[2]; }));
	CHECK(std::ranges::any_of(expected.m_pixels, [](auto p) { return p[3] && p[2] > p[0]; }));
	const auto reopened = open_saved_preview(work, {});
	const auto yaw = reopened->draw({}, 64, 45.f, 0.f, {});
	CHECK(yaw.m_width == 64 && yaw.m_rgba != front.m_rgba);
	CHECK(fs::remove(work / "preview.bin") && fs::remove(work / "manifest.json"));
	CHECK(source->draw({}, 64, 45.f, 0.f, {}).m_rgba == yaw.m_rgba);
	const auto pitch = source->draw({}, 64, 0.f, -30.f, {});
	CHECK(pitch.m_width == 64 && pitch.m_rgba != front.m_rgba && pitch.m_rgba != yaw.m_rgba);
	CHECK(reopened->draw({}, 64, stop.get_token()).m_rgba.empty());
	CHECK(reopened->draw({}, 64, {}).m_rgba == front.m_rgba);
	CHECK(rejected(source->draw(std::array<uint32_t, 1>{ 0 }, 64, {})));
	CHECK(rejected(source->draw({}, 64, std::numeric_limits<float>::infinity(), 0.f, {})));
}

TEST(saved_preview_damaged) {
	s_example example;
	const auto bytes = encode_preview(example.m_shapes, {});
	CHECK(bytes.size() > 48);
	if (bytes.size() <= 48)
		return;
	const auto refused = [&](const char* name, byte_view data, const s_manifest& manifest) {
		save(work / name, data, manifest);
		CHECK(rejected(open_saved_preview(work / name, {})->draw({}, 32, {})));
	};
	auto manifest = description(bytes);
	manifest.m_files.back().m_sha256[0] = manifest.m_files.back().m_sha256[0] == '0' ? '1' : '0';
	refused("hash", bytes, manifest);
	manifest = description(bytes);
	++manifest.m_files.back().m_bytes;
	refused("size", bytes, manifest);
	manifest.m_files.pop_back();
	refused("legacy", bytes, manifest); // unlisted file
	const auto damage = [&](const char* name, size_t offset, uint32_t value) {
		auto changed = bytes;
		std::memcpy(changed.data() + offset, &value, sizeof(value));
		refused(name, changed, description(changed)); // valid digest, invalid data
	};
	damage("magic", 0, 0);
	damage("version", 4, 2);
	damage("pictures", 8, UINT32_MAX);
	damage("width", 12, 0);
	damage("vertices", 32, UINT32_MAX);
	damage("nan", 36, 0x7fc00000);
	damage("picture", bytes.size() - 20, 2);
	damage("count", bytes.size() - 16, UINT32_MAX);
	damage("index", bytes.size() - 4, 4);
	auto changed = bytes;
	changed.pop_back();
	refused("short", changed, description(changed));
	changed = bytes;
	changed.push_back(1);
	refused("trailing", changed, description(changed));
	const auto retry = open_saved_preview(work, {});
	CHECK(rejected(retry->draw({}, 32, {})));
	save(work / "retry", bytes, description(bytes));
	for (const char* name : { "manifest.json", "preview.bin" })
		fs::rename(work / "retry" / name, work / name);
	CHECK(retry->draw({}, 32, {}).m_width == 32);
}

TEST(saved_preview_limits) {
	s_example example;
	std::stop_source stop;
	stop.request_stop();
	CHECK(encode_preview(example.m_shapes, stop.get_token()).empty());
	example.m_picture.m_width = 1024;
	example.m_picture.m_pixels.resize(1024);
	const auto bytes = encode_preview(example.m_shapes, {});
	c_reader in(bytes, 12);
	CHECK(in.read<uint32_t>() == 512 && in.read<uint32_t>() == 1);
	auto& shape = example.m_shape;
	shape.m_pieces.resize(1);
	shape.m_normals.clear();
	shape.m_uvs.clear();
	shape.m_pieces.front().m_picture = nullptr;
	auto& indices = shape.m_pieces.front().m_indices;
	for (size_t i = 0; i < 4096; ++i)
		indices.insert(indices.end(), { 0, 1, 2 });
	const auto heavy = encode_preview(example.m_shapes, {});
	save(work, heavy, description(heavy));
	CHECK(rejected(open_saved_preview(work, {})->draw({}, 64, {})));
	indices.pop_back();
	CHECK(encode_preview(example.m_shapes, {}).empty());
	shape.m_pieces.assign(4097, { { 0, 1, 2 } });
	CHECK(encode_preview(example.m_shapes, {}).empty());
}
