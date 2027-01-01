// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <utility>

#include "core/build/output.h"
#include "core/build/preview_pictures.h"
#include "core/build/saved_preview.h"
#include "core/game/hash.h"
#include "core/image/texture.h"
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

	s_image black_bc1() {
		s_image image{ 4, 4, {} };
		image.m_pixels.assign(16, { 0, 0, 0, 255 });
		image.m_bc = std::make_shared<const s_bc_chain>(s_bc_chain{ 1, 4, 4, byte_buffer(24) });
		return image;
	}

	s_image with_detail(uint32_t width, uint32_t height) {
		s_bc_chain chain{ 7, width, height, {} };
		s_image image;
		size_t bytes = 0;
		for (;;) {
			if (!image.m_width && width <= 512 && height <= 512) {
				image.m_width = width;
				image.m_height = height;
				image.m_pixels.resize(size_t{ width } * height);
			}
			bytes += static_cast<size_t>(bc7_size(width, height));
			if (width == 1 && height == 1)
				break;
			width = (std::max)(1u, width / 2);
			height = (std::max)(1u, height / 2);
		}
		chain.m_blocks.resize(bytes);
		image.m_detail = std::make_shared<const s_bc_chain>(std::move(chain));
		return image;
	}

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

TEST(saved_preview_figure) {
	s_example example;
	example.m_shape.m_pieces.front().m_surface.emplace().m_normal = &example.m_picture;
	const auto bytes = encode_preview(example.m_shapes, {});
	save(work, bytes, description(bytes));
	auto source = open_saved_preview(work, {});
	s_preview report;
	const auto scene = source->figure({}, {}, report);
	CHECK(scene && report.m_problems.empty() && report.m_rgba.empty() && !report.m_width && !report.m_height);
	if (!scene)
		return;
	CHECK(fs::remove(work / "preview.bin"));
	CHECK(!source->figure(std::array<uint32_t, 1>{ 0 }, {}, report) && rejected(report));
	std::stop_source stop;
	stop.request_stop();
	CHECK(!source->figure({}, stop.get_token(), report) && report.m_problems.empty());
	report = source->draw({}, 32, {});
	CHECK(report.m_width == 32);
	CHECK(source->figure({}, {}, report) == scene && !report.m_width && report.m_rgba.empty());
	source.reset();
	CHECK(encode_preview(scene->m_drawn, {}) == bytes);
}

TEST(live_preview_snapshot) {
	s_example example;
	s_image normal{ 1024, 1, {} };
	normal.m_pixels.resize(1024);
	normal.m_pixels[1][0] = 254;
	for (auto& piece : example.m_shape.m_pieces)
		piece.m_surface.emplace().m_normal = &normal;
	const auto scene = snapshot_figure(example.m_shapes, {});
	CHECK(scene && scene->m_drawn.size() == 1 && scene->m_pictures.size() == 2);
	if (!scene || scene->m_drawn.size() != 1 || scene->m_pictures.size() != 2)
		return;
	example.m_picture.m_pixels[0][0] = 0;
	normal.m_pixels[1][0] = 0;
	example.m_shape.m_pieces[0].m_indices[2] = 4;
	CHECK(!snapshot_figure(example.m_shapes, {}));
	example.m_shape.m_pieces[0].m_indices[2] = 2;
	normal.m_width = 512;
	CHECK(!snapshot_figure(example.m_shapes, {})); // wrong pixel count
	normal.m_width = 1024;
	example.m_shape.m_pieces[0].m_surface->m_cutoff = std::numeric_limits<float>::quiet_NaN();
	CHECK(!snapshot_figure(example.m_shapes, {}));
	example.m_shape.m_pieces[0].m_surface->m_cutoff = 0.f;
	CHECK(!snapshot_figure(std::vector<const s_figure_shape*>(257, &example.m_shape), {}));
	example.m_shape.m_pieces.assign(4097, { { 0, 1, 2 } });
	CHECK(!snapshot_figure(example.m_shapes, {}));
	CHECK(scene->m_drawn.front() == &scene->m_shapes.at(0));
	CHECK(scene->m_drawn.front()->m_pieces.at(0).m_indices.at(2) == 2);
	CHECK(scene->m_pictures[0].m_pixels.at(0)[0] == 255);
	CHECK(scene->m_pictures[1].m_width == 512 && scene->m_pictures[1].m_pixels.at(0)[0] == 127);
	for (const auto& piece : scene->m_drawn.front()->m_pieces) {
		CHECK(piece.m_picture == &scene->m_pictures[0]);
		CHECK(piece.m_surface && piece.m_surface->m_normal == &scene->m_pictures[1]);
	}
}

TEST(live_preview_bc) {
	s_example example;
	auto& image = example.m_picture;
	image = black_bc1();
	const std::weak_ptr<const s_bc_chain> blocks = image.m_bc;
	for (auto& piece : example.m_shape.m_pieces)
		piece.m_surface.emplace().m_normal = &image;
	auto scene = snapshot_figure(example.m_shapes, {});
	CHECK(scene && scene->m_pictures.size() == 1);
	if (!scene || scene->m_pictures.size() != 1)
		return;
	const auto& copy = scene->m_pictures.front();
	CHECK(copy.m_bc == image.m_bc);
	image = {};
	CHECK(!blocks.expired() && blocks.lock() == copy.m_bc);
	CHECK(copy.m_pixels.size() == 16 && copy.m_pixels.front()[3] == 255);
	for (const auto& piece : scene->m_shapes.at(0).m_pieces)
		CHECK(piece.m_picture == &copy && piece.m_surface && piece.m_surface->m_normal == &copy);
	scene.reset();
	CHECK(blocks.expired());
}

TEST(live_preview_bc_fallback) {
	s_example example;
	auto& image = example.m_picture;
	image.m_width = 8;
	image.m_height = 4;
	image.m_pixels.assign(32, { 0, 0, 0, 255 });
	const auto fallback = [&] {
		const auto scene = snapshot_figure(example.m_shapes, {});
		CHECK(scene && scene->m_pictures.size() == 1);
		if (scene && scene->m_pictures.size() == 1) {
			const auto& copy = scene->m_pictures.front();
			CHECK(!copy.m_bc && copy.m_pixels == image.m_pixels);
			CHECK(image.m_bc);
		}
	};
	image.m_bc = std::make_shared<const s_bc_chain>(s_bc_chain{ 1, 4, 8, byte_buffer(40) });
	CHECK(valid_bc_chain(*image.m_bc)); // same pixel count, different shape
	fallback();
	image.m_bc = std::make_shared<const s_bc_chain>(s_bc_chain{ 1, 8, 4, byte_buffer(32) }); // missing 1 x 1
	fallback();

	image.m_bc.reset();
	image.m_width = 1024;
	image.m_pixels.resize(1024 * 4);
	image.m_pixels[0][0] = image.m_pixels[1][0] = 254;
	image.m_bc = std::make_shared<const s_bc_chain>(s_bc_chain{ 1, 1024, 4, byte_buffer(513 * 8) });
	example.m_shape.m_pieces.front().m_surface.emplace().m_normal = &image;
	const auto reduced = snapshot_figure(example.m_shapes, {});
	CHECK(reduced && reduced->m_pictures.size() == 2);
	if (reduced && reduced->m_pictures.size() == 2) {
		const auto& color = reduced->m_pictures[0];
		const auto& normal = reduced->m_pictures[1];
		CHECK(!color.m_bc && !normal.m_bc && color.m_width == 512 && normal.m_width == 512);
		CHECK(color.m_pixels.at(0)[0] > 127 && normal.m_pixels.at(0)[0] == 127);
	}
	image.m_bc.reset();
	image.m_width = 2048;
	image.m_pixels.resize(2048 * 4);
	CHECK(!snapshot_figure(example.m_shapes, {}));
}

TEST(live_preview_detail) {
	s_example example;
	auto& image = example.m_picture;
	image = black_bc1();
	image.m_detail = std::make_shared<const s_bc_chain>(s_bc_chain{ 1, 8, 8, byte_buffer(56) });
	const std::weak_ptr<const s_bc_chain> blocks = image.m_detail;
	for (auto& piece : example.m_shape.m_pieces)
		piece.m_surface.emplace().m_normal = &image;
	auto scene = snapshot_figure(example.m_shapes, {});
	CHECK(scene && scene->m_pictures.size() == 2);
	if (!scene || scene->m_pictures.size() != 2)
		return;
	const auto& color = scene->m_pictures[0];
	const auto& normal = scene->m_pictures[1];
	CHECK(color.m_detail == image.m_detail && color.m_bc == image.m_bc && color.m_pixels == image.m_pixels);
	CHECK(!normal.m_detail && normal.m_bc == image.m_bc && normal.m_pixels == image.m_pixels);
	for (const auto& piece : scene->m_shapes.at(0).m_pieces)
		CHECK(piece.m_picture == &color && piece.m_surface && piece.m_surface->m_normal == &normal);
	image = {};
	CHECK(!blocks.expired() && blocks.lock() == color.m_detail);
	scene.reset();
	CHECK(blocks.expired());
}

TEST(live_preview_detail_fallback) {
	s_example example;
	auto& image = example.m_picture;
	image = black_bc1();
	const auto legacy = encode_preview(example.m_shapes, {});
	const auto fallback = [&](s_bc_chain chain) {
		image.m_detail = std::make_shared<const s_bc_chain>(std::move(chain));
		const auto scene = snapshot_figure(example.m_shapes, {});
		CHECK(scene && scene->m_pictures.size() == 1);
		if (scene && scene->m_pictures.size() == 1) {
			const auto& copy = scene->m_pictures.front();
			CHECK(!copy.m_detail && copy.m_bc == image.m_bc && copy.m_pixels == image.m_pixels);
		}
		CHECK(image.m_detail && encode_preview(example.m_shapes, {}) == legacy);
	};
	fallback({ 1, 8, 8, byte_buffer(48) }); // no 1 x 1
	fallback({ 1, 8, 8, byte_buffer(56, 1) }); // conflicts with the small BC tail
	fallback({ 1, 4, 4, byte_buffer(24) }); // not higher resolution
	image.m_bc.reset();
	fallback({ 1, 8, 4, byte_buffer(40) }); // valid chain, wrong shape
	fallback({ 5, 8, 8, byte_buffer(112) }); // linear only
}

TEST(saved_preview_detail) {
	s_example example;
	auto& image = example.m_picture;
	image = black_bc1();
	image.m_detail = std::make_shared<const s_bc_chain>(s_bc_chain{ 1, 8, 8, byte_buffer(56) });
	const auto normal = image;
	const auto round_trip = [&](const char* name, uint32_t base) {
		const auto bytes = encode_preview(example.m_shapes, {});
		CHECK(preview_drawable(bytes, {}));
		c_reader header(bytes, 4);
		CHECK(header.read<uint32_t>() == 3 && header.read<uint32_t>() == base);
		const auto folder = work / name;
		save(folder, bytes, description(bytes));
		const auto source = open_saved_preview(folder, {});
		s_preview report;
		const auto scene = source->figure({}, {}, report);
		CHECK(scene && report.m_problems.empty() && scene->m_pictures.size() == base);
		if (!scene || scene->m_pictures.size() != base)
			return;
		const auto& copy = scene->m_pictures[0];
		CHECK(copy.m_detail && copy.m_detail->m_width == 8 && copy.m_detail->m_height == 8 && copy.m_detail->m_format == 1);
		CHECK(copy.m_detail && copy.m_detail->m_blocks == image.m_detail->m_blocks);
		CHECK(!copy.m_bc && copy.m_pixels == image.m_pixels);
		if (base == 2)
			CHECK(!scene->m_pictures[1].m_detail);
		CHECK(encode_preview(scene->m_drawn, {}) == bytes);
		CHECK(source->draw({}, 32, {}).m_width == 32);
	};
	round_trip("color", 1);
	example.m_shape.m_pieces.front().m_surface.emplace().m_normal = &normal;
	round_trip("surface", 2);
}

TEST(saved_preview_detail_damaged) {
	s_example example;
	auto& image = example.m_picture;
	image = black_bc1();
	const auto normal = image;
	example.m_shape.m_pieces.front().m_surface.emplace().m_normal = &normal;
	const auto legacy = encode_preview(example.m_shapes, {});
	image.m_detail = std::make_shared<const s_bc_chain>(s_bc_chain{ 1, 8, 8, byte_buffer(56) });
	const auto bytes = encode_preview(example.m_shapes, {});
	const auto at = legacy.size() + 4; // v3 inserts a version before the legacy body
	CHECK(bytes.size() == at + 24 + 56 && preview_drawable(bytes, {}));
	if (bytes.size() != at + 24 + 56)
		return;
	const auto damage = [&](size_t offset, uint32_t value) {
		auto changed = bytes;
		std::memcpy(changed.data() + offset, &value, sizeof(value));
		CHECK(!preview_drawable(changed, {}));
	};
	damage(8, 3); // nested extension
	damage(at, 0);
	damage(at, UINT32_MAX);
	damage(at + 4, 0);
	damage(at + 4, 2); // normal
	damage(at + 8, 4); // BC4 has the same byte count
	damage(at + 12, 0);
	damage(at + 20, UINT32_MAX);
	auto changed = bytes;
	changed[at + 12] = 4;
	changed[at + 16] = 12;
	CHECK(!preview_drawable(changed, {})); // complete 4 x 12 BC1 also takes 56 bytes, but has no 4 x 4 mip
	changed = bytes;
	changed[at] = 2;
	changed.insert(changed.end(), bytes.begin() + static_cast<ptrdiff_t>(at + 4), bytes.end());
	CHECK(!preview_drawable(changed, {})); // duplicate target
	changed = bytes;
	changed.pop_back();
	CHECK(!preview_drawable(changed, {}));
	changed[at + 20] = 55;
	CHECK(!preview_drawable(changed, {})); // count fits, chain does not
	changed = bytes;
	changed.push_back(0);
	CHECK(!preview_drawable(changed, {}));
	save(work, changed, description(changed));
	s_preview report;
	CHECK(!open_saved_preview(work, {})->figure({}, {}, report) && rejected(report));
}

TEST(live_preview_detail_selections) {
	const auto write = [&](const char* file, uint32_t width) {
		uint32_t height = 2048;
		s_texture texture{ width, height, true };
		for (;;) {
			texture.m_levels.emplace_back(static_cast<size_t>(bc7_size(width, height)));
			if (width == 1 && height == 1)
				break;
			width = (std::max)(1u, width / 2);
			height = (std::max)(1u, height / 2);
		}
		const auto bytes = write_dds(texture);
		std::ofstream out(work / file, std::ios::binary);
		CHECK(out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())));
	};
	write("a.dds", 6144);
	write("b.dds", 6144);
	write("head.dds", 4096);

	diffuse_cache cache;
	s_example example;
	auto& pieces = example.m_shape.m_pieces;
	s_figure_shape::s_piece shared;
	const auto select = [&](const char* first, const char* second, uint32_t second_width) {
		c_diffuse_bindings bindings;
		bindings.add(pieces[0], first);
		bindings.add(shared, first);
		bindings.add(pieces[1], second);
		bindings.bind(cache, work, true, {});
		CHECK(shared.m_picture == pieces[0].m_picture);
		const auto& a = pieces[0].m_picture->m_detail;
		const auto& b = pieces[1].m_picture->m_detail;
		CHECK(a && a->m_width == 6144 && b && b->m_width == second_width);
		CHECK(a && b && a->m_blocks.size() + b->m_blocks.size() <= preview_detail_budget);
		return snapshot_figure(example.m_shapes, {});
	};
	{
		c_diffuse_bindings cpu;
		cpu.add(shared, "head.dds");
		cpu.bind(cache, work, false, {});
		CHECK(shared.m_picture && !shared.m_picture->m_detail);
	}
	auto first = select("a.dds", "head.dds", 4096);
	CHECK(!shared.m_picture && !pieces[0].m_picture && !pieces[1].m_picture);
	CHECK(first && first->m_pictures.size() == 2);
	if (!first || first->m_pictures.size() != 2)
		return;
	const std::weak_ptr<const s_bc_chain> old = first->m_pictures[0].m_detail;
	{
		auto fork = cache;
		s_figure_shape::s_piece card;
		c_diffuse_bindings cpu;
		cpu.add(card, "a.dds");
		cpu.bind(fork, work, false, {});
		const auto next = select("b.dds", "head.dds", 4096);
		CHECK(next && next->m_pictures.size() == 2 && next->m_pictures[1].m_detail == first->m_pictures[1].m_detail);
		CHECK(!cache.contains("a.dds") && card.m_picture && card.m_picture->m_detail == old.lock());
	}
	CHECK(!old.expired() && first->m_shapes.at(0).m_pieces[0].m_picture->m_detail == old.lock());
	first.reset();
	CHECK(old.expired());
	// Two full bodies just exceed the cap. The reduced one must recover on its next selection.
	const auto reduced = select("b.dds", "a.dds", 3072);
	const auto again = select("b.dds", "a.dds", 3072);
	CHECK(reduced && again && reduced->m_pictures.at(1).m_detail == again->m_pictures.at(1).m_detail);
	select("a.dds", "head.dds", 4096);
}

TEST(preview_detail_budget_limits) {
	s_example example;
	auto& body = example.m_picture;
	body = with_detail(6144, 2048);
	const auto head = with_detail(4096, 2048);
	const auto extra = head;
	example.m_shape.m_pieces[1].m_picture = &head;
	example.m_shape.m_pieces.push_back({ { 0, 1, 2 }, 0, &extra });
	const auto check_scene = [&](const std::shared_ptr<const s_saved_figure>& scene) {
		CHECK(scene && scene->m_pictures.size() == 3);
		if (!scene || scene->m_pictures.size() != 3)
			return;
		const auto& pictures = scene->m_pictures;
		CHECK(pictures[0].m_detail && pictures[0].m_detail->m_width == 6144 && pictures[0].m_width == 384);
		CHECK(pictures[1].m_detail && pictures[1].m_detail->m_width == 4096 && pictures[1].m_width == 512);
		CHECK(!pictures[2].m_detail && pictures[2].m_pixels == extra.m_pixels);
	};
	check_scene(snapshot_figure(example.m_shapes, {}));
	auto bytes = encode_preview(example.m_shapes, {});
	save(work, bytes, description(bytes));
	s_preview report;
	check_scene(open_saved_preview(work, {})->figure({}, {}, report));

	// Add a third individually valid record within the file limit but beyond the block budget.
	const size_t head_record = 20 + head.m_detail->m_blocks.size();
	const size_t extension = 4 + 20 + body.m_detail->m_blocks.size() + head_record;
	if (bytes.size() < extension)
		return;
	const auto end = bytes.size();
	bytes[end - extension] = 3;
	bytes.resize(end + head_record);
	std::memcpy(bytes.data() + end, bytes.data() + end - head_record, head_record);
	bytes[end] = 3;
	CHECK(!preview_drawable(bytes, {}));
}

TEST(saved_preview_detail_file_limit) {
	s_example example;
	example.m_picture = with_detail(4992, 4992);
	auto& shape = example.m_shape;
	shape.m_positions.resize(60 << 10);
	shape.m_normals.resize(shape.m_positions.size());
	shape.m_uvs.resize(shape.m_positions.size());
	std::vector<s_image> others(31);
	for (auto& image : others) {
		image.m_width = image.m_height = 512;
		image.m_pixels.resize(512 * 512);
		shape.m_pieces.push_back({ { 0, 1, 2 }, 0, &image });
	}
	CHECK(valid_preview_detail(*example.m_picture.m_detail));
	const auto bytes = encode_preview(example.m_shapes, {});
	CHECK(!bytes.empty() && bytes.size() + example.m_picture.m_detail->m_blocks.size() > (64u << 20));
	CHECK(c_reader(bytes, 4).read<uint32_t>() == 1 && preview_drawable(bytes, {}));
}

TEST(saved_preview_bc_bytes) {
	s_example example;
	auto& image = example.m_picture;
	image = black_bc1();
	const auto legacy = [&](const char* name, const char* digest) {
		const auto bytes = encode_preview(example.m_shapes, {});
		CHECK(sha256(bytes) == digest);
		const auto folder = work / name;
		save(folder, bytes, description(bytes));
		s_preview report;
		const auto scene = open_saved_preview(folder, {})->figure({}, {}, report);
		CHECK(scene && report.m_problems.empty() && scene->m_pictures.size() == 1);
		if (scene && scene->m_pictures.size() == 1) {
			const auto& copy = scene->m_pictures.front();
			CHECK(!copy.m_detail && !copy.m_bc && copy.m_pixels == image.m_pixels);
			CHECK(encode_preview(scene->m_drawn, {}) == bytes);
		}
	};
	legacy("v1", "d2b23a14c6e86cd032d205f1e320a3ba86da8a3ec8c76ce89bd45ec8df4e8bf9");
	for (auto& piece : example.m_shape.m_pieces)
		piece.m_surface.emplace().m_normal = &image;
	legacy("v2", "577a29e3560ef6f5d66e6fa6fbf626361e26d8340358ba2bd6f828d3c08b6097");
}

TEST(saved_preview_damaged) {
	s_example example;
	const auto bytes = encode_preview(example.m_shapes, {});
	CHECK(bytes.size() > 48);
	if (bytes.size() <= 48)
		return;
	const auto refused = [&](const char* name, byte_view data, const s_manifest& manifest) {
		save(work / name, data, manifest);
		const auto source = open_saved_preview(work / name, {});
		s_preview report;
		CHECK(!source->figure({}, {}, report) && rejected(report));
		const auto picture = source->draw({}, 32, {});
		CHECK(rejected(picture));
		if (rejected(report) && rejected(picture))
			CHECK(report.m_problems.front().m_text == picture.m_problems.front().m_text);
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
