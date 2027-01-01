// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <random>

#include "core/game/hash.h"
#include "core/manifest.h"
#include "core/image/bc5.h"
#include "core/sp/catalog.h"
#include "core/sp/model_source.h"
#include "core/sp/pack_container.h"
#include "core/sp/pack_hash.h"
#include "core/sp/pack_material.h"
#include "core/sp/pack_model.h"
#include "core/sp/pack_texture.h"
#include "core/sp/pack_zen.h"
#include "core/sp/sp.h"
#include "sp_pack_fixtures.h"
#include "system/files.h"
#include "system/game_folder.h"
#include "system/model_store.h"
#include "system/scripts_folder.h"

using namespace rt_meshtool;
using namespace rt_meshtool::sp;
using namespace rt_meshtool::sp_fixture;
namespace fs = std::filesystem;

namespace rt_meshtool::sp_fixture {
	byte_buffer cooked_mesh(std::string_view path);
}

namespace {
	std::string hex(byte_view bytes) {
		std::string text;
		char two[3];
		for (const uint8_t each : bytes) {
			std::snprintf(two, sizeof(two), "%02x", each);
			text += two;
		}
		return text;
	}

	template <typename fn>
	bool refuses(fn&& work) {
		try {
			work();
		} catch (const c_data_error&) {
			return true;
		}
		return false;
	}

	byte_buffer file_bytes(const fs::path& path) {
		const auto text = read_file(path, 1u << 30);
		CHECK(text.has_value());
		return text ? byte_buffer(text->begin(), text->end()) : byte_buffer{};
	}

	void save(const fs::path& path, byte_view bytes) {
		std::ofstream file(path, std::ios::binary);
		file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	}

	struct s_read_chunk {
		std::array<uint8_t, 12> m_id{};
		uint64_t m_offset = 0;
		byte_buffer m_data;
	};

	uint64_t big40(c_reader& in) {
		uint64_t value = 0;
		for (const uint8_t each : in.view(5))
			value = value << 8 | each;
		return value;
	}

	// written from the description of the format, it shares nothing with the writer but the hashes
	std::vector<s_read_chunk> read_container(const s_container_files& files, std::string_view stem) {
		c_reader in(files.m_toc);
		in.skip(16);
		const auto head = in.list<uint32_t>(10);
		CHECK(head[0] == 7 && head[1] == 144 && head[4] == 12 && head[5] == 0 && head[7] == 0x10000 && head[9] == 1);
		const size_t count = head[2], blocks = head[3];
		CHECK(in.read<uint64_t>() == package_id(stem));
		in.skip(16);
		CHECK(in.read<uint32_t>() == 8);
		const auto seeds = in.read<uint32_t>();
		CHECK(in.read<uint64_t>() == UINT64_MAX);
		const auto overflow = in.read<uint32_t>();
		CHECK(in.read<uint32_t>() == 0 && in.read<uint64_t>() == 0xcbf29ce484222325);
		CHECK(hex(in.view(20)) == "da39a3ee5e6b4b0d3255bfef95601890afd80709");
		in.skip(12);
		const auto ids = in.list<std::array<uint8_t, 12>>(count);
		std::vector<s_read_chunk> chunks(count);
		std::vector<uint64_t> sizes;
		for (size_t i = 0; i < count; ++i) {
			chunks[i].m_id = ids[i];
			chunks[i].m_offset = big40(in);
			sizes.push_back(big40(in));
		}
		const auto seed = in.list<int32_t>(seeds), spill = in.list<int32_t>(overflow);
		const auto table = in.view(12 * blocks);
		in.skip(head[8]);
		for (size_t i = 0; i < count; ++i) {
			c_reader rows(table, 12 * static_cast<size_t>(chunks[i].m_offset >> 16));
			CHECK(chunks[i].m_offset % 0x10000 == 0);
			auto& data = chunks[i].m_data;
			while (data.size() < sizes[i]) {
				const auto place = rows.read<uint64_t>();
				const auto raw = rows.read<uint32_t>();
				CHECK(place >> 40 == raw && (place & 15) == 0);
				const auto part = c_reader(files.m_data, static_cast<size_t>(place & 0xffffffffff)).view(raw);
				data.insert(data.end(), part.begin(), part.end());
			}
			CHECK(data.size() == sizes[i]);
			const auto want = in.view(20);
			CHECK(std::ranges::equal(chunk_hash(data), want));
			CHECK(std::ranges::all_of(in.view(13), [](uint8_t each) { return !each; }));

			const auto hash = [&](uint64_t start) {
				for (const uint8_t each : ids[i])
					start = (start * 0x100000001b3) ^ each;
				return start;
			};
			const int32_t found = seed.at(hash(0xcbf29ce484222325) % seeds);
			const auto place = static_cast<int32_t>(i);
			CHECK(found > 0 ? hash(static_cast<uint64_t>(found)) % count == i : -found - 1 == place || (-found - 1 == static_cast<int32_t>(count) && std::ranges::find(spill, place) != spill.end()));
		}
		CHECK(!in.left());
		return chunks;
	}

	const s_read_chunk* find_chunk(const std::vector<s_read_chunk>& chunks, std::string_view package, uint8_t kind) {
		const uint64_t id = package_id(package);
		const auto found = std::ranges::find_if(chunks, [&](const s_read_chunk& each) { return !std::memcmp(each.m_id.data(), &id, 8) && each.m_id.back() == kind; });
		return found == chunks.end() ? nullptr : &*found;
	}

	rgba_block decode_bc5(const uint8_t* block) {
		rgba_block pixels{};
		for (size_t channel = 0; channel < 2; ++channel, block += 8) {
			uint64_t bits;
			std::memcpy(&bits, block, 8);
			const double a = block[0], b = block[1];
			for (size_t i = 0; i < 16; ++i) {
				const auto index = bits >> (16 + 3 * i) & 7;
				const double value = index == 0 ? a : index == 1 ? b : a > b ? ((8. - index) * a + (index - 1.) * b) / 7. : index == 6 ? 0. : index == 7 ? 255. : ((6. - index) * a + (index - 1.) * b) / 5.;
				pixels[i][channel] = static_cast<uint8_t>(std::lround(value));
			}
		}
		return pixels;
	}

	// mean squared error against what was meant
	double block_error(bool bc7, byte_view blocks, const s_image& meant) {
		double sum = 0;
		const size_t across = (meant.m_width + 3) / 4;
		for (size_t y = 0; y < meant.m_height; ++y)
			for (size_t x = 0; x < meant.m_width; x += 4) {
				const auto* const at = blocks.data() + (y / 4 * across + x / 4) * 16;
				bc7_block block;
				std::memcpy(block.data(), at, 16);
				const auto pixels = bc7 ? decode_bc7(block) : decode_bc5(at);
				for (size_t i = x; i < (std::min)(x + 4, size_t{ meant.m_width }); ++i)
					for (size_t c = 0; c < (bc7 ? 4u : 2u); ++c) {
						const double off = static_cast<double>(pixels[y % 4 * 4 + i - x][c]) - meant.m_pixels[y * meant.m_width + i][c];
						sum += off * off;
					}
			}
		return sum / (static_cast<double>(meant.m_pixels.size()) * (bc7 ? 4 : 2));
	}

	std::shared_ptr<const s_source_image> noise(uint32_t width, uint32_t height, uint32_t start) {
		auto image = std::make_shared<s_source_image>(s_source_image{ width, height, {} });
		std::mt19937 random(start);
		for (uint32_t y = 0; y < height; ++y)
			for (uint32_t x = 0; x < width; ++x)
				for (uint32_t c = 0; c < 4; ++c)
					image->m_rgba.push_back(static_cast<uint8_t>(std::clamp<int>(static_cast<int>(40 + 30 * c + 120 * x / width + random() % 12), 0, 255)));
		return image;
	}
}

TEST(sp_pack_hashes) {
	byte_buffer data(2048);
	for (size_t i = 0; i < data.size(); ++i)
		data[i] = static_cast<uint8_t>(i % 251);
	// the inputs and digests that the authors of blake3 publish
	const std::pair<size_t, const char*> digests[] = {
		{ 0, "af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9" }, { 1, "2d3adedff11b61f14c886e35afa036736dcd87a7" }, { 64, "4eed7141ea4a5cd4b788606bd23f46e212af9cac" },
		{ 65, "de1e5fa0be70df6d2be8fffd0e99ceaa8eb6e8c9" }, { 1024, "42214739f095a406f3fc83deb889744ac00df831" }, { 1025, "d00278ae47eb27b34faecf67b4fe263f82d54129" },
		{ 2048, "e776b6028c7cd22a4d0ba182a8bf62205d2ef576" } };
	for (const auto& [size, digest] : digests)
		CHECK(hex(chunk_hash(byte_view(data).first(size))) == digest);
	const std::pair<size_t, uint64_t> cities[] = { { 0, 0x9ae16a3b2f90404f }, { 1, 0xbe6056edf5e94b54 }, { 3, 0x94a13d22e9eba49a }, { 5, 0xb4bfa9e87732c149 }, { 12, 0x9fd5df33aefc3d7d },
		{ 20, 0x8dd7e7f1bf16a0e9 }, { 40, 0x36f7dd7a65e93d1c }, { 64, 0xe99ab80f5ec7dca5 }, { 65, 0xac589c990483dd2e }, { 1025, 0xb835e8809df9b9b9 } };
	for (const auto& [size, hash] : cities)
		CHECK(city_hash(byte_view(data).first(size)) == hash);
	CHECK(package_id("/Script/Engine/SkeletalMesh") == 0x42d93e6acfce1861 && package_id("/SCRIPT/engine/skeletalmesh") == 0x42d93e6acfce1861);
	CHECK(name_hash("Body") == name_hash("bODY") && name_hash("Body") != package_id("Body") && name_hash("K\xc3\xb6rper") == package_id("k\xc3\x96RPER"));
	CHECK(refuses([] { package_id("\xff\xfe"); }));
}

TEST(sp_pack_zen_same_bytes) {
	auto made = texture_sample("PF_BC7");
	made.m_names.push_back("K\xc3\xb6rper"); // a wide one
	const auto file = package_file(made);
	c_zen_parts parts(file);
	CHECK(parts.bytes() == file && parts.package() == "/Game/Made/T_Sample" && std::ranges::find(parts.m_names, "K\xc3\xb6rper") != parts.m_names.end());
	CHECK(parts.imported(0) == "/Game/Made/Other_4" && parts.m_packages[0].first == "/Game/Made/Other");
	parts.rename("/Game/New/T_Another");
	const c_zen_parts renamed(parts.bytes());
	CHECK(renamed.package() == "/Game/New/T_Another" && renamed.text(renamed.m_exports[0].m_name) == "T_Another" && renamed.m_exports[0].m_hash == package_id("T_Another"));
	CHECK(renamed.m_data == c_zen_parts(file).m_data);
	CHECK(refuses([&] { parts.add_name("\xc3\xb6"); }));

	made.m_export = "T_Else";
	CHECK(refuses([&] { c_zen_parts(package_file(made)).rename("/Game/New/T_Another"); }));
	for (size_t size = 0; size < file.size(); ++size)
		CHECK(refuses([&] { c_zen_parts(byte_view(file).first(size)); }));
	auto longer = file;
	longer.push_back(0);
	CHECK(refuses([&] { c_zen_parts each(longer); }));
}

TEST(sp_pack_hostile_samples) {
	std::mt19937 random(7);
	const auto levels = color_levels({});
	const s_new_material wanted{ "/Game/New/MI_New", { { "BaseMap", "/Game/New/T_New" } }, std::nullopt, false };
	for (const auto& file : { package_file(texture_sample("PF_BC5")), package_file(material_sample()) })
		for (int round = 0; round < 6000; ++round) {
			auto damaged = file;
			for (uint32_t i = 0; i < 1 + random() % 3; ++i)
				damaged[random() % damaged.size()] = static_cast<uint8_t>(random() % 4 ? random() : random() % 2 ? 0 : 255);
			refuses([&] { make_texture(damaged, "/Game/New/T_New", { levels.back() }, {}); });
			refuses([&] { make_material(damaged, wanted); });
		}
	CHECK(refuses([&] { make_material(package_file(texture_sample("PF_BC7")), wanted); }));
	CHECK(refuses([&] { make_texture(package_file(material_sample()), "/Game/New/T_New", levels, {}); }));
	CHECK(refuses([&] { make_texture(package_file(texture_sample("PF_DXT1")), "/Game/New/T_New", levels, {}); }));
}

TEST(sp_pack_texture_package) {
	s_source_material look;
	look.m_base = look.m_normal = noise(250, 130, 1); // no powers of two
	const auto color = color_levels(look);
	const auto normal = normal_levels(look);
	CHECK(color.size() == 9 && color[0].m_width == 256 && color[0].m_height == 128 && color.back().m_pixels.size() == 1 && color[0].m_pixels[0][3] == 255);
	CHECK(normal && normal->size() == 9);
	if (!normal)
		return;
	for (const bool bc7 : { true, false }) {
		const auto& levels = bc7 ? color : *normal;
		const auto made = make_texture(package_file(texture_sample(bc7 ? "PF_BC7" : "PF_BC5")), "/Game/New/T_New", levels, {});
		CHECK(made && made->m_package == "/Game/New/T_New" && made->m_bulk.size() == (256 * 128 + 128 * 64));
		if (!made)
			continue;
		const c_zen_parts parts(made->m_bytes);
		CHECK(parts.package() == "/Game/New/T_New" && parts.m_bulk.size() == 9);
		c_reader in(parts.m_data[0]);
		in.skip(1);
		auto properties = read_properties(in, parts);
		CHECK((property_value<std::array<uint32_t, 2>>(need_property(properties, "ImportedSize", parts)) == std::array<uint32_t, 2>{ 256, 128 }));
		for (size_t i = 0; i < parts.m_bulk.size(); ++i) {
			const auto& row = parts.m_bulk[i];
			const bool streamed = i < 2;
			CHECK(row.m_flags == (streamed ? 0x10501u : 0x48u) && row.m_duplicate == -1 && row.m_size == static_cast<int64_t>(bc7_size(levels[i].m_width, levels[i].m_height)));
			const auto blocks = c_reader(streamed ? made->m_bulk : parts.m_data[0], static_cast<size_t>(row.m_offset)).view(static_cast<size_t>(row.m_size));
			CHECK(block_error(bc7, blocks, levels[i]) < 12.);
		}
	}
	std::stop_source stop;
	stop.request_stop();
	CHECK(!make_texture(package_file(texture_sample("PF_BC7")), "/Game/New/T_New", color, stop.get_token()));
}

TEST(sp_pack_picture_rules) {
	s_source_material look;
	const auto pixel = [](std::array<uint8_t, 4> value) {
		auto image = std::make_shared<s_source_image>(s_source_image{ 128, 128, {} });
		for (int i = 0; i < 128 * 128; ++i)
			image->m_rgba.insert(image->m_rgba.end(), value.begin(), value.end());
		return image;
	};
	look.m_base = pixel({ 100, 150, 200, 128 });
	CHECK((color_levels(look)[0].m_pixels[0] == std::array<uint8_t, 4>{ 100, 150, 200, 255 }));
	look.m_cutout = true;
	look.m_cutoff = 128 / 255.f;
	CHECK(color_levels(look)[0].m_pixels[0][3] == 85); // on the limit of the file is on that of the game
	look.m_normal = pixel({ 128, 200, 220, 255 });
	const auto normal = normal_levels(look);
	CHECK(normal && normal->at(0).m_pixels[0][1] < 70); // turned around
	look.m_metal_rough = pixel({ 9, 100, 200, 255 });
	look.m_occlusion = pixel({ 50, 9, 9, 255 });
	look.m_emissive = pixel({ 255, 0, 0, 255 });
	look.m_emissive_factor = { 2, 2, 2 };
	auto masks = mask_levels(look, false);
	CHECK((masks.m_levels[0].m_pixels[0] == std::array<uint8_t, 4>{ 200, 100, 50, 255 }));
	CHECK(masks.m_glow && std::abs((*masks.m_glow)[0] - 2) < 1e-5 && (*masks.m_glow)[1] == 0);
	masks = mask_levels(look, true);
	CHECK((masks.m_levels[0].m_pixels[0] == std::array<uint8_t, 4>{ 0, 100, 50, 0 }) && !masks.m_glow);
	look.m_emissive_factor[1] = NAN;
	CHECK(refuses([&] { mask_levels(look, false); }));
	look.m_base = std::make_shared<s_source_image>(s_source_image{ 4, 4, { 1, 2, 3 } });
	CHECK(refuses([&] { color_levels(look); }));
}

TEST(sp_pack_material_package) {
	const auto sample = package_file(material_sample());
	s_new_material wanted{ "/Game/Made/MI_Replaced", { { "BaseMap", "/Game/New/T_A" }, { "NormalMap", "/Game/New/T_B" } }, std::array{ 1.f, .5f, 0.f }, false };
	const auto made = make_material(sample, wanted);
	const c_zen_parts parts(made.m_bytes);
	CHECK(parts.package() == wanted.m_package && parts.m_exports[0].m_hash == package_id("MI_Replaced") && made.m_bulk.empty());
	c_reader in(parts.m_data[0]);
	in.skip(1);
	auto properties = read_properties(in, parts);
	CHECK(in.left() == 6); // what is behind them is kept
	const auto target = [&](s_property& reference) {
		const auto object = parts.m_imports.at(static_cast<size_t>(-property_value<int32_t>(reference) - 1));
		CHECK(object >> 62 == 2);
		const auto name = parts.imported(static_cast<size_t>(object >> 32 & 0x3fffffff));
		CHECK(parts.m_hashes.at(static_cast<uint32_t>(object)) == package_id(name.substr(name.rfind('/') + 1)));
		return name;
	};
	CHECK(target(need_property(properties, "Parent", parts)) == "/Game/Made/M_Parent");
	auto& textures = need_property(properties, "TextureParameterValues", parts).m_blocks;
	CHECK(textures.size() == 2);
	std::vector<std::string> found;
	for (auto& each : textures)
		found.push_back(target(need_property(each, "ParameterValue", parts)));
	CHECK((found == std::vector<std::string>{ "/Game/New/T_B", "/Game/New/T_A" })); // the order of the sample
	CHECK(need_property(properties, "ScalarParameterValues", parts).m_blocks.size() == 1);
	auto& colors = need_property(properties, "VectorParameterValues", parts).m_blocks;
	CHECK(colors.size() == 1 && (property_value<std::array<float, 4>>(need_property(colors[0], "ParameterValue", parts)) == std::array{ 1.f, .5f, 0.f, 1.f }));
	CHECK(need_property(properties, "TextureStreamingData", parts).m_blocks.size() == 2);
	CHECK(parts.m_packages.size() == 3 && parts.m_entries.size() == 3 && parts.m_dependencies[0].m_counts[2] == 3);
	CHECK(std::ranges::is_sorted(parts.m_packages, {}, [](const auto& each) { return package_id(each.first); }));
	CHECK(std::ranges::count(parts.m_imports, no_object) == 1);
	auto silent = material_sample(); // glows, but does not say in which colour
	*std::ranges::find(silent.m_names, "Emissive Color") = "Drips";
	const c_zen_parts lit(make_material(package_file(silent), wanted).m_bytes);
	c_reader again(lit.m_data[0]);
	again.skip(1);
	auto with_glow = read_properties(again, lit);
	auto& added = need_property(with_glow, "VectorParameterValues", lit).m_blocks;
	CHECK(added.size() == 1);
	if (added.size() == 1) {
		auto& info = need_property(added[0], "ParameterInfo", lit).m_blocks.at(0);
		CHECK(lit.text(property_value<s_mapped_name>(need_property(info, "Name", lit))) == "Emissive Color");
		CHECK((property_value<std::array<float, 4>>(need_property(added[0], "ParameterValue", lit)) == std::array{ 1.f, .5f, 0.f, 1.f }));
	}
	wanted.m_textures.push_back({ "Not There", "/Game/New/T_C" });
	CHECK(refuses([&] { make_material(sample, wanted); }));
	auto compiled = material_sample();
	compiled.m_data.resize(compiled.m_data.size() + 200);
	wanted.m_textures.pop_back();
	CHECK(refuses([&] { make_material(package_file(compiled), wanted); }));
}

TEST(sp_pack_container_made) {
	constexpr auto stem = "pakchunk2-Made-WindowsClient_99_P";
	constexpr auto mesh = "/Game/ArtRes/CharRes/Hero/Unit/Default/SK_UnitDefault_C_Body01";
	std::vector<s_cooked_package> packages{ { mesh, cooked_mesh(mesh), {} } };
	for (int i = 0; i < 40; ++i) {
		auto made = texture_sample("PF_BC7");
		made.m_names[1] = "/Game/Made/Folder" + std::to_string(i % 3) + "/T_Sample" + std::to_string(i) + "_A";
		packages.push_back({ made.m_names[1], package_file(made), byte_buffer(i % 2 ? 70000 + i : 0, static_cast<uint8_t>(i)) });
		const auto files = make_container(stem, packages);
		const auto chunks = read_container(files, stem);
		size_t bulks = 0;
		for (const auto& each : packages) {
			const auto *package = find_chunk(chunks, each.m_package, 1), *bulk = find_chunk(chunks, each.m_package, 2);
			CHECK(package && package->m_data == each.m_bytes && (bulk ? bulk->m_data == each.m_bulk : each.m_bulk.empty()));
			bulks += bulk != nullptr;
		}
		CHECK(chunks.size() == packages.size() + bulks + 1);
		const auto* const header = find_chunk(chunks, stem, 6);
		size_t imports = 0;
		for (const auto& each : packages)
			imports += read_zen(each.m_bytes).m_imports.size();
		CHECK(header && header->m_data.size() == 56 + 24 * packages.size() + 8 * imports);
	}
	const auto files = make_container(stem, packages);
	save(work / (std::string(stem) + ".utoc"), files.m_toc);
	save(work / (std::string(stem) + ".ucas"), files.m_data);
	const auto read = read_mod_meshes(work / (std::string(stem) + ".utoc"), {});
	CHECK(read.size() == 1 && read[0].m_bytes == packages[0].m_bytes && read[0].m_path == file_of_package(mesh) + ".uasset");

	std::stop_source stop;
	stop.request_stop();
	CHECK(make_container(stem, packages, stop.get_token()).m_toc.empty());
	packages[1].m_package += "x";
	CHECK(refuses([&] { make_container(stem, packages); }));
	packages[1] = packages[0];
	CHECK(refuses([&] { make_container(stem, packages); }));
	CHECK(refuses([] { file_of_package("/Engine/A"); }));
}

// an update deletes archives and makes new ones while the folder looks like any other
TEST(sp_pack_packages_during_update) {
	const auto paks = fs::absolute(work) / "Saved" / "PersistentDownloadDir" / "Paks";
	const auto add = [&](const char* folder, const std::string& stem, uint8_t content) {
		auto made = texture_sample("PF_BC7");
		made.m_data.back() = content;
		const auto package = package_file(made);
		const auto files = make_container(stem, std::vector<s_cooked_package>{ { made.m_names[1], package, {} } });
		fs::create_directories(paks / folder);
		save(paks / folder / (stem + ".utoc"), files.m_toc);
		save(paks / folder / (stem + ".ucas"), files.m_data);
		return package;
	};
	const auto settle = [&] {
		const auto then = fs::file_time_type::clock::now() - std::chrono::minutes(5);
		for (const auto& entry : fs::recursive_directory_iterator(paks))
			fs::last_write_time(entry.path(), then);
		fs::last_write_time(paks, then);
	};
	const std::vector<std::string> wanted{ "/Game/Made/T_Sample" };
	const auto why_not = [&]() -> std::string {
		try {
			read_packages(work, wanted, {});
		} catch (const c_data_error& error) {
			return error.what();
		}
		return {};
	};
	const auto old = add("Normal-1", "pakchunk1-WindowsClient", 0);
	CHECK(why_not().find("is being updated") != std::string::npos);
	settle();
	CHECK(read_packages(work, wanted, {}) == std::vector<byte_buffer>{ old });
	const auto patched = add("Normal-2", "pakchunk1-WindowsClient_1_P", 1);
	CHECK(why_not().find("is being updated") != std::string::npos);
	settle();
	CHECK(patched != old && read_packages(work, wanted, {}) == std::vector<byte_buffer>{ patched });
	fs::remove_all(paks / "Normal-2"); // gone, and its successor is not there yet: the old one must not be taken
	CHECK(why_not().find("is being updated") != std::string::npos);
	settle();
	fs::remove(paks / "Normal-1" / "pakchunk1-WindowsClient.ucas");
	settle();
	CHECK(!why_not().empty() && why_not().find("is being updated") == std::string::npos); // just damaged
}

// needs the game, the user's own key file and figure.glb
TEST(sp_pack_installed_output) {
	const auto folder = path_from_environment("RT_MESHTOOL_SP_GAME"), vectors = path_from_environment("RT_MESHTOOL_SP_PACKS");
	if (!folder || !vectors)
		return;
	const auto game = read_game(*folder);
	CHECK(game.has_value());
	if (!game)
		return;
	const auto models = models_folder(fs::absolute(work) / "scripts", game_id::silver_palace);
	fs::create_directories(models);
	s_convert_request request;
	request.m_mod = *vectors / "figure.glb";
	request.m_game = game->m_folder;
	request.m_game_version = game->m_version;
	request.m_name = "Made Figure";
	const auto manifest = [&] {
		const auto text = read_file(request.m_output / manifest_name, 65536);
		return text ? std::string(text->begin(), text->end()) : std::string();
	};
	request.m_output = make_work_folder(models);
	CHECK(sp::convert(request, {}, {}).m_status == convert_status::done);
	const auto usual = manifest();

	// the c library takes another way through its functions on a processor without these instructions
	_set_FMA3_enable(0);
	request.m_output = make_work_folder(models);
	CHECK(sp::convert(request, {}, {}).m_status == convert_status::done);
	_set_FMA3_enable(1);
	CHECK(!usual.empty() && manifest() == usual);

	// a byte that is another one on the drive than in memory
	for (const auto* kind : { ".utoc", ".ucas", ".pak", ".png", ".bin" }) {
		request.m_output = make_work_folder(models);
		bool changed = false;
		const auto result = sp::convert(request, [&](const s_progress&) {
			for (const auto& entry : fs::directory_iterator(request.m_output))
				if (!changed && entry.path().extension() == kind) {
					std::fstream file(entry.path(), std::ios::binary | std::ios::in | std::ios::out);
					file.seekg(-40, std::ios::end);
					const auto byte = static_cast<char>(file.get() ^ 4);
					file.seekp(-40, std::ios::end);
					file.put(byte);
					changed = true;
				}
		}, {});
		CHECK(changed && result.m_status == convert_status::failed && result.m_problems.size() == 1 && result.m_problems[0].m_text.find("Nothing was kept") != std::string::npos);
		CHECK(fs::is_empty(request.m_output));
	}
}

// files that cannot be in this repository: samples from the game, a figure of our own and what the python reference made of both
TEST(sp_pack_reference) {
	const auto vectors = path_from_environment("RT_MESHTOOL_SP_PACKS");
	if (!vectors)
		return;
	struct s_pack {
		std::string m_stem;
		s_container_files m_files;
		std::vector<s_cooked_package> m_packages;
	};
	const auto read_pack = [&](const fs::path& folder) {
		s_pack pack;
		for (const auto& entry : fs::directory_iterator(*vectors / "mount_set" / folder)) {
			pack.m_stem = entry.path().stem().string();
			const auto kind = entry.path().extension();
			(kind == ".pak" ? pack.m_files.m_pak : kind == ".utoc" ? pack.m_files.m_toc : pack.m_files.m_data) = file_bytes(entry.path());
		}
		auto chunks = read_container(pack.m_files, pack.m_stem);
		std::ranges::sort(chunks, {}, &s_read_chunk::m_offset);
		for (auto& chunk : chunks) {
			if (chunk.m_id.back() == 1)
				pack.m_packages.push_back({ read_zen(chunk.m_data).m_package, std::move(chunk.m_data), {} });
			else if (chunk.m_id.back() == 2)
				pack.m_packages.back().m_bulk = std::move(chunk.m_data);
		}
		return pack;
	};
	for (const auto* name : { "1_unchanged", "2_sphere_coat", "3_foreign_figure", "spare_figure_with_susans_materials" }) {
		const auto pack = read_pack(name);
		for (const auto& each : pack.m_packages)
			CHECK(c_zen_parts(each.m_bytes).bytes() == each.m_bytes);
		const auto again = make_container(pack.m_stem, pack.m_packages);
		CHECK(again.m_pak == pack.m_files.m_pak && again.m_toc == pack.m_files.m_toc && again.m_data == pack.m_files.m_data);
		std::printf("  %s: %zu packages, .utoc %zu and .ucas %zu bytes are the same\n", name, pack.m_packages.size(), again.m_toc.size(), again.m_data.size());
	}

	// the body is the reference's own, everything else is made here
	const auto pack = read_pack("3_foreign_figure");
	const auto source = read_model_source(*vectors / "figure.glb", *vectors / "figure.json", {});
	s_body_report report;
	const std::string folder = "/Game/ArtRes/CharRes/Hero/Susan/Default/Role/Materials/Combat/MI_SusanDefault_C_";
	for (const auto* name : { "Body01_A", "Body01_B01", "Body01_B02", "Body01_B03", "Skin01_A" }) {
		s_body_slot slot{ name, folder + name, std::nullopt, std::string_view(name) == "Skin01_A" };
		for (const auto& [material, number] : source.m_options.m_materials)
			if (number == report.m_slots.size())
				slot.m_material = static_cast<uint32_t>(std::ranges::find(source.m_materials, material, &s_source_material::m_name) - source.m_materials.begin());
		report.m_slots.push_back(slot);
	}
	std::vector<byte_buffer> samples;
	for (const auto& name : sample_packages())
		samples.push_back(file_bytes(*vectors / (name.substr(name.rfind('/') + 1) + ".uasset")));
	const auto made = dress_body(pack.m_packages.front(), source, report, "figure", samples, {});
	CHECK(made.m_packages.size() == pack.m_packages.size());
	if (made.m_packages.size() != pack.m_packages.size())
		return;
	size_t blocks = 0, other = 0;
	for (size_t i = 0; i < made.m_packages.size(); ++i) {
		const auto &ours = made.m_packages[i], &theirs = pack.m_packages[i];
		CHECK(ours.m_package == theirs.m_package && ours.m_bytes.size() == theirs.m_bytes.size() && ours.m_bulk.size() == theirs.m_bulk.size());
		const auto leaf = ours.m_package.substr(ours.m_package.rfind('/') + 1);
		if (!leaf.starts_with("T_")) {
			CHECK(ours.m_bytes == theirs.m_bytes);
			continue;
		}
		// outside of the blocks every byte has to be the same
		c_zen_parts a(ours.m_bytes), b(theirs.m_bytes);
		const s_source_material* look = nullptr;
		for (const auto& slot : report.m_slots)
			if (slot.m_material && leaf.starts_with("T_figure_" + slot.m_name))
				look = &source.m_materials[*slot.m_material];
		if (!look || a.m_bulk.size() != b.m_bulk.size())
			continue;
		const bool bc7 = !leaf.ends_with("_N");
		const auto levels = leaf.ends_with("_D") ? color_levels(*look) : bc7 ? mask_levels(*look, leaf.find("Skin01") != leaf.npos).m_levels : *normal_levels(*look);
		size_t different = 0;
		double error = 0, reference_error = 0;
		for (size_t k = 0; k < a.m_bulk.size(); ++k) {
			const auto at = static_cast<size_t>(a.m_bulk[k].m_offset), size = static_cast<size_t>(a.m_bulk[k].m_size);
			const bool inside = a.m_bulk[k].m_flags == 0x48;
			const auto x = byte_view(inside ? a.m_data[0] : ours.m_bulk).subspan(at, size), y = byte_view(inside ? b.m_data[0] : theirs.m_bulk).subspan(at, size);
			for (size_t o = 0; o < size; o += 16)
				different += !std::ranges::equal(x.subspan(o, 16), y.subspan(o, 16));
			blocks += size / 16;
			if (!k) {
				error = std::sqrt(block_error(bc7, x, levels[k]));
				reference_error = std::sqrt(block_error(bc7, y, levels[k]));
			}
			CHECK(block_error(bc7, x, levels[k]) <= block_error(bc7, y, levels[k]) + 0.01);
			if (inside)
				std::memcpy(a.m_data[0].data() + at, y.data(), size);
		}
		CHECK(a.bytes() == theirs.m_bytes);
		other += different;
		std::printf("  %s: %zu blocks differ, error %.3f of 255, the reference's %.3f\n", leaf.c_str(), different, error, reference_error);
	}
	std::printf("  %zu of %zu blocks differ from the reference\n", other, blocks);
}
