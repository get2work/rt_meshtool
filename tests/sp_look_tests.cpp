// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <algorithm>
#include <fstream>

#include "core/build/guard.h"
#include "core/build/saved_preview.h"
#include "core/game/hash.h"
#include "core/image/card.h"
#include "core/manifest.h"
#include "core/sp/cooked_geometry.h"
#include "core/sp/cooked_texture.h"
#include "core/sp/look.h"
#include "core/sp/pack_container.h"
#include "core/sp/pack_zen.h"
#include "core/sp/packages.h"
#include "core/sp/sp.h"
#include "core/sp/wearer.h"
#include "sp_fixtures.h"
#include "sp_pack_fixtures.h"

using namespace rt_meshtool;
using namespace rt_meshtool::sp;
namespace fs = std::filesystem;

namespace rt_meshtool::sp_fixture {
	byte_buffer cooked_mesh(std::string_view path);
}

namespace {
	using pixel = std::array<uint8_t, 4>;
	constexpr uint32_t inside = 0x48, streamed = 0x10501, optional_too = 0x10d01;
	const std::string wearer = "/Game/ArtRes/CharRes/Hero/Unit/Default/Role/Meshes/Combat/SK_UnitDefault_C_";

	struct s_made_level {
		uint32_t m_width, m_height, m_flags;
		byte_buffer m_bytes;      // in the package, or in the .ubulk from m_offset on
		int64_t m_offset = 0;
		int64_t m_size = -1;      // -1: that of m_bytes
	};

	byte_buffer texture(const std::string& package, std::string_view format, bool srgb, const std::vector<s_made_level>& levels, uint32_t packed = 1) {
		sp_fixture::s_made_package made;
		made.m_names = { "None", package };
		sp_fixture::c_made_properties properties(made);
		if (!srgb)
			properties.add("SRGB", { { "BoolProperty", 0 } }, 0, {}); // true is never written
		const auto format_index = made.name(format);
		c_writer out;
		out.zeros(1);
		out.add(properties.done());
		out.zeros(8);
		out.write<uint32_t>(1);
		out.write<uint32_t>(1);
		out.write(format_index);
		out.zeros(4 + 24);
		out.write(levels.at(0).m_width);
		out.write(levels[0].m_height);
		out.write(packed);
		out.write(static_cast<int32_t>(format.size() + 1));
		out.add(format);
		out.zeros(1 + 4);
		out.write(static_cast<uint32_t>(levels.size()));
		for (const auto& level : levels) {
			out.write(static_cast<uint32_t>(made.m_bulk.size()));
			const bool here = level.m_flags == inside;
			const auto size = level.m_size < 0 ? static_cast<int64_t>(level.m_bytes.size()) : level.m_size;
			made.m_bulk.push_back({ here ? static_cast<int64_t>(out.size()) : level.m_offset, -1, size, level.m_flags });
			if (here)
				out.add(level.m_bytes);
			out.write(level.m_width);
			out.write(level.m_height);
			out.write<uint32_t>(1);
		}
		out.zeros(4 + 8);
		made.m_data = out.take();
		return sp_fixture::package_file(made);
	}

	// BC1 in one colour. 0xf800: red
	byte_buffer flat(uint32_t width, uint32_t height, uint16_t color) {
		c_writer out;
		for (uint32_t i = 0; i < ((width + 3) / 4) * ((height + 3) / 4); ++i) {
			out.write(color);
			out.write(color);
			out.zeros(4);
		}
		return out.take();
	}

	constexpr auto nothing_streamed = [](uint64_t, uint64_t) -> byte_buffer { refuse_data("no .ubulk", problem_kind::file_missing); };

	std::optional<problem_kind> refusal(const auto& work) {
		try {
			work();
			return std::nullopt;
		} catch (const c_data_error& error) {
			return error.kind();
		}
	}

	void save(const fs::path& path, byte_view bytes) {
		fs::create_directories(path.parent_path());
		std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	}

	fs::path container(const fs::path& folder, const std::string& stem, const std::vector<s_cooked_package>& packages) {
		const auto files = make_container(stem, packages);
		save(folder / (stem + ".utoc"), files.m_toc);
		save(folder / (stem + ".ucas"), files.m_data);
		return fs::absolute(folder / (stem + ".utoc"));
	}

	// a material with a texture, and with a parent that says how it lets light through. parent: empty for none
	byte_buffer material(const std::string& package, const std::string& color, const std::string& parent, std::string_view blend, bool two_sided, std::string_view parameter = "BaseMap") {
		sp_fixture::s_made_package made;
		made.m_names = { "None", package };
		const auto import = [&](const std::string& name) {
			const auto place = made.m_packages.size();
			made.m_packages.emplace_back(name, 0);
			made.m_hashes.push_back(package_id(name.substr(name.rfind('/') + 1)));
			made.m_imports.push_back(uint64_t{ 2 } << 62 | place << 32 | place);
			return -static_cast<int32_t>(place) - 1;
		};
		sp_fixture::c_made_properties properties(made);
		if (!parent.empty())
			properties.number("Parent", "ObjectProperty", import(parent));
		if (!color.empty()) {
			sp_fixture::c_made_properties info(made), entry(made);
			info.number("Name", "NameProperty", std::array<uint32_t, 2>{ made.name(parameter), 0 });
			entry.add("ParameterInfo", { { "StructProperty", 1 }, { "MaterialParameterInfo", 0 } }, 0, info.done());
			entry.number("ParameterValue", "ObjectProperty", import(color));
			properties.structs("TextureParameterValues", "TextureParameterValue", { entry.done() });
		}
		if (!blend.empty()) {
			sp_fixture::c_made_properties overrides(made);
			if (two_sided)
				overrides.add("TwoSided", { { "BoolProperty", 0 } }, 16, {});
			overrides.add("BlendMode", { { "ByteProperty", 1 }, { "EBlendMode", 0 } }, 0, [&] {
				static std::array<uint32_t, 2> value;
				value = { made.name(blend), 0 };
				return byte_view(reinterpret_cast<const uint8_t*>(&value), sizeof(value));
			}());
			overrides.number("OpacityMaskClipValue", "FloatProperty", .25f);
			properties.add("BasePropertyOverrides", { { "StructProperty", 1 }, { "MaterialInstanceBasePropertyOverrides", 0 } }, 0, overrides.done());
		}
		c_writer out;
		out.zeros(1);
		out.add(properties.done());
		out.add("shaders, which nobody here can read");
		made.m_data = out.take();
		return sp_fixture::package_file(made);
	}

	// two triangles with one material slot. collapsed: no triangle has an area
	byte_buffer mesh(const std::string& package, const std::string& material_package, bool collapsed = false) {
		auto parts = c_zen_parts::to_read(sp_fixture::cooked_mesh(package));
		auto& data = parts.m_data.at(0);
		constexpr uint32_t slot[] = { 1, 0, 4, 0 }; // one slot, no material, its name
		const auto found = std::ranges::search(data, byte_view(reinterpret_cast<const uint8_t*>(slot), sizeof(slot)));
		require_data(!found.empty(), "the made mesh has no material slot");
		if (!material_package.empty()) {
			parts.m_packages.emplace_back(material_package, 0);
			parts.m_hashes.push_back(package_id(material_package.substr(material_package.rfind('/') + 1)));
			parts.m_imports.push_back(uint64_t{ 2 } << 62);
			const int32_t object = -1;
			std::memcpy(&*found.begin() + 4, &object, sizeof(object));
		}
		if (collapsed) {
			constexpr float first[] = { -100, 50, 0 };
			const auto positions = std::ranges::search(data, byte_view(reinterpret_cast<const uint8_t*>(first), sizeof(first)));
			require_data(!positions.empty(), "the made mesh has no positions");
			std::fill_n(positions.begin(), 6 * sizeof(first), uint8_t{ 0 });
		}
		return parts.bytes();
	}

	s_figure_shape square(float z, bool away = false) {
		s_figure_shape shape;
		shape.m_positions = { { 0, 0, z }, { 1, 0, z }, { 1, 1, z }, { 0, 1, z } };
		shape.m_normals.assign(4, { 0, 0, 1 });
		shape.m_uvs = { { 0, 1 }, { 1, 1 }, { 1, 0 }, { 0, 0 } };
		shape.m_pieces.emplace_back().m_indices = away ? std::vector<uint32_t>{ 0, 2, 1, 0, 3, 2 } : std::vector<uint32_t>{ 0, 1, 2, 0, 2, 3 };
		return shape;
	}

	s_image painted(pixel color) { return { 4, 4, std::vector<pixel>(16, color) }; }

	pixel middle(std::initializer_list<const s_figure_shape*> shapes) {
		const auto image = draw_shapes(std::vector(shapes), 32);
		return image.m_pixels.at(16 * 32 + 16);
	}
}

TEST(sp_texture_levels) {
	const auto name = "/Game/Made/T_Levels";
	// red 16, green 8 and blue 4 pixels wide: only the last one is in the package itself
	const auto red = flat(16, 16, 0xf800), green = flat(8, 8, 0x07e0), blue = flat(4, 4, 0x001f);
	byte_buffer bulk = red;
	bulk.insert(bulk.end(), green.begin(), green.end());
	const auto package = texture(name, "PF_DXT1", true, { { 16, 16, streamed, red, 0 }, { 8, 8, streamed, green, 128 }, { 4, 4, inside, blue } });
	std::vector<uint64_t> asked;
	const auto reader = [&](uint64_t offset, uint64_t size) {
		asked.push_back(offset);
		return byte_buffer(bulk.begin() + static_cast<ptrdiff_t>(offset), bulk.begin() + static_cast<ptrdiff_t>(offset + size));
	};
	const auto read = [&](const streamed_reader& from, uint32_t most) { return read_cooked_texture(package, from, true, most, {}); };
	auto image = read(reader, 1024);
	CHECK(image.m_width == 16 && image.m_pixels.at(0) == (pixel{ 255, 0, 0, 255 }));
	image = read(reader, 8);
	CHECK(image.m_width == 8 && image.m_pixels.at(0) == (pixel{ 0, 255, 0, 255 }));
	CHECK(asked == (std::vector<uint64_t>{ 0, 128 })); // never more of the file than the one level
	image = read(reader, 2); // all are larger
	CHECK(image.m_width == 2 && image.m_pixels.at(0) == (pixel{ 0, 0, 255, 255 }));

	// without its .ubulk, and with one that is too short
	image = read(nothing_streamed, 1024);
	CHECK(image.m_width == 4 && image.m_pixels.at(0) == (pixel{ 0, 0, 255, 255 }));
	CHECK(read([](uint64_t, uint64_t) { return byte_buffer(5); }, 1024).m_width == 4);
	// the largest level is in a file that not everybody has
	const auto large = texture(name, "PF_DXT1", true, { { 16, 16, optional_too, red, 0 }, { 8, 8, streamed, green, 128 } });
	CHECK(read_cooked_texture(large, reader, true, 1024, {}).m_width == 8);
}

TEST(sp_texture_bc_preview) {
	const auto name = "/Game/Made/T_Blocks";
	const auto top = flat(8, 4, 0xf800), next = flat(4, 2, 0x07e0);
	std::vector<s_made_level> levels{ { 16, 8, optional_too, flat(16, 8, 0) }, { 8, 4, streamed, top, 32 },
		{ 4, 2, streamed, next, 48 }, { 2, 1, inside, flat(2, 1, 0x001f) }, { 1, 1, inside, flat(1, 1, 0xffff) } };
	c_writer expected;
	for (size_t i = 1; i < levels.size(); ++i)
		expected.add(levels[i].m_bytes);
	const auto blocks = expected.take();
	std::vector<uint64_t> asked;
	const auto read = [&](bool colors, bool keep, const streamed_reader& tail) {
		asked.clear();
		return read_cooked_texture(texture(name, "PF_DXT1", true, levels), [&](uint64_t offset, uint64_t size) {
			asked.push_back(offset);
			return offset == 32 && size == top.size() ? top : tail(offset, size);
		}, colors, 8, {}, keep);
	};
	const auto image = read(true, true, [&](uint64_t offset, uint64_t size) {
		CHECK(offset == 48 && size == next.size());
		return next;
	});
	CHECK(asked == (std::vector<uint64_t>{ 32, 48 }));
	CHECK(image.m_bc && valid_bc_chain(*image.m_bc) && image.m_bc->m_format == 1 && image.m_bc->m_width == 8 && image.m_bc->m_height == 4 && image.m_bc->m_blocks == blocks);
	const auto missing = read(true, true, nothing_streamed);
	CHECK(!missing.m_bc && missing.m_pixels == image.m_pixels);
	CHECK(!read(true, true, [](uint64_t, uint64_t) { return byte_buffer(7); }).m_bc);
	CHECK(!read(false, true, nothing_streamed).m_bc && asked.size() == 1);
	CHECK(!read(true, false, nothing_streamed).m_bc && asked.size() == 1);
	levels.back().m_width = 2; // still one block, but not the last level
	CHECK(!read(true, true, nothing_streamed).m_bc && asked.size() == 1);
	levels.pop_back();
	CHECK(!read(true, true, nothing_streamed).m_bc && asked.size() == 1);
}

TEST(sp_texture_formats) {
	const auto name = "/Game/Made/T_Format";
	const auto read = [&](std::string_view format, bool srgb, bool wanted, const byte_buffer& bytes) {
		return read_cooked_texture(texture(name, format, srgb, { { 4, 4, inside, bytes } }), nothing_streamed, wanted, 64, {}).m_pixels.at(0);
	};
	byte_buffer bytes{ 200, 200, 0, 0, 0, 0, 0, 0, 40, 40, 0, 0, 0, 0, 0, 0 };
	CHECK(read("PF_BC5", false, false, bytes) == (pixel{ 200, 40, 0, 255 }));
	CHECK(read("PF_BC4", false, false, byte_buffer(bytes.begin(), bytes.begin() + 8))[0] == 200);
	bytes = { 128, 128, 0, 0, 0, 0, 0, 0, 0, 0xf8, 0, 0xf8, 0, 0, 0, 0 };
	CHECK(read("PF_DXT5", true, true, bytes) == (pixel{ 255, 0, 0, 128 }));
	byte_buffer plain;
	for (int i = 0; i < 16; ++i)
		plain.insert(plain.end(), { 30, 128, 90, 77 });
	CHECK(read("PF_B8G8R8A8", true, true, plain) == (pixel{ 90, 128, 30, 77 }));
	const auto lighter = read("PF_B8G8R8A8", false, true, plain); // linear values, to be shown as colours
	CHECK(lighter[1] == 188 && lighter[3] == 77);
	CHECK(read("PF_G8", true, true, byte_buffer(16, 9)) == (pixel{ 9, 9, 9, 255 }));
}

TEST(sp_texture_refuses) {
	const auto name = "/Game/Made/T_Bad";
	const auto good = flat(4, 4, 0xf800);
	const auto refused = [&](const byte_buffer& package) {
		return refusal([&] { read_cooked_texture(package, nothing_streamed, true, 64, {}); });
	};
	CHECK(!refused(texture(name, "PF_DXT1", true, { { 4, 4, inside, good } })));
	CHECK(refused(texture(name, "PF_ASTC_4x4", true, { { 4, 4, inside, good } })) == problem_kind::not_supported);
	CHECK(refused(texture(name, "PF_DXT1", true, { { 4, 4, inside, good } }, 0x80000001)) == problem_kind::not_supported); // a cube
	CHECK(refused(texture(name, "PF_DXT1", true, { { 0, 4, inside, good } })) == problem_kind::file_damaged);
	CHECK(refused(texture(name, "PF_DXT1", true, { { 0x40000000, 0x40000000, inside, good } })) == problem_kind::file_damaged);
	CHECK(refused(texture(name, "PF_DXT1", true, { { 64, 64, inside, good } })) == problem_kind::file_damaged); // says it is larger than it is
	CHECK(refused(texture(name, "PF_DXT1", true, { { 4, 4, inside, good }, { 8, 8, inside, flat(8, 8, 0) } })) == problem_kind::file_damaged); // grows
	CHECK(refused(texture(name, "PF_DXT1", true, { { 4, 4, streamed, {}, 0, 8 } })) == problem_kind::file_damaged); // its only level is missing
	CHECK(refused(texture(name, "PF_DXT1", true, std::vector<s_made_level>(40, { 4, 4, inside, good }))) == problem_kind::file_damaged);
	auto cut = texture(name, "PF_DXT1", true, { { 4, 4, inside, good } });
	for (size_t size = 0; size + 4 < cut.size(); ++size) // the last four bytes are a mark that nobody needs
		CHECK(refused(byte_buffer(cut.begin(), cut.begin() + static_cast<ptrdiff_t>(size))).has_value());
	// one byte after the other: never anything but a refusal or a picture
	for (size_t i = 0; i < cut.size(); ++i) {
		auto changed = cut;
		changed[i] ^= 0xff;
		refused(changed);
	}
}

TEST(sp_packages_order) {
	const auto game = fs::absolute(work) / "game", mods = fs::absolute(work) / "mods";
	const auto paks = game / "Saved" / "PersistentDownloadDir" / "Paks";
	const auto one = [](const char* name, uint16_t color, bool bulk = false) {
		const auto bytes = flat(4, 4, color);
		return s_cooked_package{ name, texture(name, "PF_DXT1", true, { { 4, 4, bulk ? streamed : inside, bytes } }), bulk ? bytes : byte_buffer{} };
	};
	container(paks / "a", "base", { one("/Game/T_Shared", 1), one("/Game/T_Game", 2), one("/Game/T_Streamed", 3, true) });
	container(paks / "b", "base_6_P", { one("/Game/T_Shared", 4) });
	const auto first = container(mods, "First_P", { one("/Game/T_Shared", 5) }), second = container(mods, "Second_P", { one("/Game/T_Shared", 6), one("/Game/T_Own", 7) });
	save(paks / "b" / "broken.utoc", byte_buffer(50, 1)); // passed over

	const auto color = [](const c_packages& packages, const char* name) {
		const auto image = read_cooked_texture(packages.read(name, {}), [&](uint64_t offset, uint64_t size) { return packages.read_streamed(name, offset, size, {}); }, true, 64, {});
		return (image.m_pixels.at(0)[2] * 31 + 127) / 255; // five bits of blue
	};
	const c_packages both(std::array{ second, first }, game, {}), other(std::array{ first, second }, game, {}), alone({}, game, {});
	CHECK(color(both, "/Game/T_Shared") == 6 && color(other, "/Game/T_Shared") == 5 && color(alone, "/Game/T_Shared") == 4);
	CHECK(color(both, "/Game/T_Game") == 2 && color(both, "/Game/T_Streamed") == 3 && color(both, "/Game/T_Own") == 7);
	CHECK(both.has("/Game/T_Own") && !alone.has("/Game/T_Own") && !both.has("/Game/T_None"));
	CHECK(refusal([&] { alone.read("/Game/T_Own", {}); }) == problem_kind::file_missing);
	CHECK(refusal([&] { both.read_streamed("/Game/T_Game", 0, 8, {}); }) == problem_kind::file_missing);
	CHECK(both.read_streamed("/Game/T_Streamed", 4, 100, {}).size() == 4);
	CHECK(refusal([&] { both.read_streamed("/Game/T_Streamed", 8, 1, {}); }).has_value());
	CHECK(refusal([&] { c_packages({}, game / "nowhere", {}); }).has_value());
}

TEST(sp_looks_bc_preview) {
	const std::string color = "/Game/T_Color", normal = "/Game/T_Normal";
	const auto cooked = [](const std::string& name, const char* format, bool srgb, const byte_buffer& block) {
		return s_cooked_package{ name, texture(name, format, srgb, { { 4, 4, inside, block }, { 2, 2, inside, block }, { 1, 1, inside, block } }), {} };
	};
	const byte_buffer rg{ 200, 200, 0, 0, 0, 0, 0, 0, 40, 40, 0, 0, 0, 0, 0, 0 };
	const auto toc = container(fs::absolute(work), "Blocks_P", {
		cooked(color, "PF_BC7", true, byte_buffer(16, 64)), cooked(normal, "PF_BC5", false, rg),
		{ "/Game/MI_Color", material("/Game/MI_Color", color, "/Game/MI_Normal", "", false), {} },
		{ "/Game/MI_Normal", material("/Game/MI_Normal", normal, "", "", false, "NormalMap"), {} },
		{ "/Game/MI_Shadow", material("/Game/MI_Shadow", normal, "/Game/MI_Color", "", false, "MRA Map"), {} },
	});
	const c_packages packages(std::array{ toc }, {}, {});
	const auto look = [&](const char* name) { return read_looks(packages, std::array<std::string, 1>{ name }, {}).at(0); };
	const auto plain = look("/Game/MI_Color"), shaded = look("/Game/MI_Shadow");
	CHECK(plain.m_color && plain.m_color->m_bc && plain.m_color->m_bc->m_format == 7 && plain.m_color->m_bc->m_blocks == byte_buffer(48, 64));
	CHECK(plain.m_normal && plain.m_normal->m_bc && plain.m_normal->m_bc->m_format == 5 && plain.m_normal->m_pixels.at(0) == (pixel{ 200, 40, 0, 255 }));
	CHECK(shaded.m_color && !shaded.m_color->m_bc && plain.m_color && shaded.m_color->m_pixels != plain.m_color->m_pixels);
	CHECK(shaded.m_normal && shaded.m_normal->m_bc && shaded.m_surface.m_normal == shaded.m_normal.get());
}

TEST(sp_looks_from_materials) {
	const auto bytes = flat(4, 4, 0xf800);
	const std::string color = "/Game/T_Color", bad = "/Game/T_Bad";
	const auto toc = container(fs::absolute(work), "Looks_P", {
		{ color, texture(color, "PF_DXT1", true, { { 4, 4, inside, bytes } }), {} },
		{ bad, texture(bad, "PF_ASTC_4x4", true, { { 4, 4, inside, bytes } }), {} },
		{ "/Game/MI_Parent", material("/Game/MI_Parent", color, "/Game/M_Gone", "BLEND_Masked", false), {} },
		{ "/Game/MI_Child", material("/Game/MI_Child", "", "/Game/MI_Parent", "", false), {} },
		{ "/Game/MI_Cloth", material("/Game/MI_Cloth", color, "/Game/MI_Cloth", "BLEND_Translucent", true), {} }, // its own parent
		{ "/Game/MI_Fire", material("/Game/MI_Fire", "", "", "BLEND_Additive", true), {} },
		{ "/Game/MI_Bad", material("/Game/MI_Bad", bad, "", "BLEND_Opaque", false), {} },
	});
	const c_packages packages(std::array{ toc }, {}, {});
	const auto looks = read_looks(packages, std::array<std::string, 7>{ "/Game/MI_Child", "", "/Game/MI_Cloth", "/Game/MI_Fire", "/Game/MI_Bad", "/Game/MI_Gone", "/Game/MI_Parent" }, {});
	CHECK(looks.size() == 7);
	using blend = s_surface::blend;
	const auto& child = looks.at(0);
	CHECK(child.m_color && child.m_color->m_pixels.at(0) == (pixel{ 255, 0, 0, 255 }));
	CHECK(child.m_surface.m_blend == blend::cutout && child.m_surface.m_cutoff == .25f && child.m_surface.m_one_sided && !child.m_hidden);
	CHECK(looks[6].m_color == child.m_color && looks[2].m_color == child.m_color); // held once
	CHECK(!looks[1].m_color && looks[1].m_surface.m_blend == blend::closed && !looks[1].m_surface.m_one_sided);
	CHECK(looks[2].m_surface.m_blend == blend::sheer && !looks[2].m_surface.m_one_sided);
	CHECK(looks[3].m_hidden && !looks[2].m_hidden);
	CHECK(!looks[4].m_color && looks[4].m_surface.m_blend == blend::closed && !looks[4].m_hidden);
	CHECK(!looks[5].m_color && !looks[5].m_hidden && !looks[5].m_surface.m_one_sided);

	std::stop_source stop;
	stop.request_stop();
	bool cancelled = false;
	try {
		read_looks(packages, std::array<std::string, 1>{ "/Game/MI_Child" }, stop.get_token());
	} catch (const s_cancelled&) {
		cancelled = true;
	}
	CHECK(cancelled);
}

TEST(sp_wearer_gets_the_rest) {
	CHECK(wearer_of(wearer + "Body01") == wearer && wearer_of(wearer + "Hair02") == wearer);
	CHECK(wearer_of("/Game/ArtRes/CharRes/Hero/Unit/Default/Weapon/Meshes/Combat/SK_UnitDefault_C_Sword01").empty());
	CHECK(wearer_of("/Game/ArtRes/Body01").empty() && wearer_of("").empty());

	const auto game = fs::absolute(work) / "game", mod = fs::absolute(work) / "mod";
	sp_fixture::game(game);
	const std::string color = "/Game/T_Color", look = "/Game/MI_Look";
	const auto red = s_cooked_package{ color, texture(color, "PF_DXT1", true, { { 4, 4, inside, flat(4, 4, 0xf800) } }), {} };
	const auto blue = s_cooked_package{ color, texture(color, "PF_DXT1", true,
		{ { 4, 4, inside, flat(4, 4, 0x001f) }, { 2, 2, inside, flat(2, 2, 0x001f) }, { 1, 1, inside, flat(1, 1, 0x001f) } }), {} };
	const auto part = [&](const char* name, bool collapsed = false) { return s_cooked_package{ wearer + name, mesh(wearer + name, look, collapsed), {} }; };
	auto broken = part("Hair01");
	constexpr uint32_t weights[] = { 1, 48, 0, 255 };
	const auto found = std::ranges::search(broken.m_bytes, byte_view(reinterpret_cast<const uint8_t*>(weights), sizeof(weights)));
	CHECK(!found.empty());
	if (found.empty())
		return;
	*(found.begin() + 12) = 128; // the weights of a vertex are less than one
	container(game / "Saved" / "PersistentDownloadDir" / "Paks", "base",
		{ part("Body01"), part("Face01"), part("Hat01"), red, { look, material(look, color, "", "BLEND_Masked", false), {} } });
	const auto made = read_cooked_model(part("Body01").m_bytes, {});
	CHECK(made.m_shapes.size() == 2 && made.m_hidden == 0 && made.m_materials == std::vector<std::string>(2, look));
	const auto gone = read_cooked_model(part("Hat01", true).m_bytes, {});
	CHECK(gone.m_shapes.empty() && gone.m_hidden == 2);
	CHECK(refusal([&] { read_cooked_geometry(part("Hat01", true).m_bytes, {}); }) == problem_kind::file_damaged); // for converting it stays an error
	CHECK(refusal([&] { read_cooked_model(broken.m_bytes, {}); }).has_value());

	// the mod brings the body and a texture, and takes the hat away: the face is the game's with the mod's colour
	container(mod, "Mod_P", { part("Body01"), part("Hat01", true), blue });
	const auto info = sp::inspect(mod, game, {});
	CHECK(info.m_character_id == "unit" && info.m_parts.size() == 2);
	auto source = sp::open_preview(mod, game);
	const auto with_face = source->draw({}, 64, {});
	CHECK(with_face.m_width == 64 && with_face.m_partial_warning.empty() && with_face.m_problems.size() <= 1);
	const auto colored = [](const s_preview& picture, size_t channel) {
		size_t count = 0;
		for (size_t i = 0; i < picture.m_rgba.size(); i += 4)
			count += picture.m_rgba[i + 3] && picture.m_rgba[i + channel] > 100 && picture.m_rgba[i + (channel ? 0 : 2)] < 50;
		return count;
	};
	CHECK(colored(with_face, 2) > 100 && !colored(with_face, 0));
	s_preview report;
	const auto scene = source->figure({}, {}, report);
	source.reset();
	CHECK(scene && scene->m_drawn.size() == 4 && scene->m_pictures.size() == 1);
	if (scene && scene->m_pictures.size() == 1) {
		const auto& blocks = scene->m_pictures.front().m_bc;
		CHECK(blocks && blocks->m_format == 1 && blocks->m_blocks.size() == 24);
		for (const auto* shape : scene->m_drawn)
			CHECK(shape->m_pieces.at(0).m_picture == &scene->m_pictures.front());
		const auto image = draw_shapes(scene->m_drawn, 64);
		CHECK(image.m_pixels.size() * 4 == with_face.m_rgba.size() && !std::memcmp(image.m_pixels.data(), with_face.m_rgba.data(), with_face.m_rgba.size()));
	}

	const c_packages packages(std::array{ mod / "Mod_P.utoc" }, game, {});
	const auto dressed = dress(made.m_shapes, made.m_materials, wearer, { "body01", "hat01" }, packages, {});
	CHECK(dressed.m_shapes.size() == 4 && dressed.m_missing.empty() && !dressed.m_effects); // body and face, two sections each
	CHECK(dress(made.m_shapes, made.m_materials, "", {}, packages, {}).m_shapes.size() == 2);
	for (const auto& shape : dressed.m_shapes)
		CHECK(shape.m_pieces.at(0).m_picture && shape.m_pieces[0].m_surface && shape.m_pieces[0].m_surface->m_one_sided);

	// without a mesh: the game's own figure in the colours of the mod
	const auto paint = fs::absolute(work) / "paint";
	const std::string extra = "/Game/ArtRes/CharRes/Hero/Unit/Default/Role/Materials/MI_Extra";
	container(paint, "Paint_P", { blue, { extra, material(extra, color, "", "", false), {} } });
	const auto painted_only = sp::open_preview(paint, game)->draw({}, 64, {});
	CHECK(painted_only.m_width == 64 && colored(painted_only, 2) > 100 && !colored(painted_only, 0));
	CHECK(!sp::open_preview(paint, {})->draw({}, 64, {}).m_width);

	// a part that is there but cannot be read: everything else is shown, and one line says so
	container(game / "Saved" / "PersistentDownloadDir" / "Paks", "more", { broken });
	const auto partial = sp::open_preview(mod, game)->draw({}, 64, {});
	CHECK(partial.m_rgba == with_face.m_rgba && partial.m_partial_warning == "Without the hair: the game's files could not be read.");
}

// several sets of one author, for the outfit and for the hair
TEST(sp_mod_of_several_sets) {
	const auto mod = fs::absolute(work) / "mod";
	const auto part = [&](const char* name) { return s_cooked_package{ wearer + name, mesh(wearer + name, ""), {} }; };
	container(mod / "Outfit", "Outfit_P", { part("Body01") });
	container(mod / "Hair", "Hair_P", { part("Hair01") });
	const auto info = sp::inspect(mod, {}, {});
	CHECK(info.m_mods.size() == 2 && info.m_finished.size() == 2 && std::ranges::none_of(info.m_problems, &s_problem::m_blocks));
	const auto both = sp::open_preview(mod, {})->draw({}, 64, {});
	CHECK(both.m_width == 64 && sp::open_preview(mod / "Hair" / "Hair_P.utoc", {})->draw({}, 64, {}).m_width == 64);
	save(mod / "Hair" / "Other.ucas", byte_buffer(4)); // belongs to nothing
	CHECK(std::ranges::any_of(sp::inspect(mod, {}, {}).m_problems, &s_problem::m_blocks));
	fs::remove(mod / "Hair" / "Other.ucas");
	// two of which only one can be used
	container(mod / "Other", "Other_P", { part("Hair01") });
	const auto rivals = sp::open_preview(mod, {})->draw({}, 64, {});
	CHECK(!rivals.m_width && !rivals.m_problems.empty() && rivals.m_problems.front().m_text.find("Choose one of them") != std::string::npos);
	fs::remove_all(mod / "Other");
	fs::remove_all(mod / "Hair");
	// the older layout of the table that some tools write
	auto toc = make_container("Outfit_P", std::vector{ part("Body01") }).m_toc;
	for (const auto [version, good] : { std::pair{ 5, false }, std::pair{ 6, true }, std::pair{ 7, true }, std::pair{ 8, false } }) {
		toc[16] = static_cast<uint8_t>(version);
		save(mod / "Outfit" / "Outfit_P.utoc", toc);
		CHECK(std::ranges::none_of(sp::inspect(mod, {}, {}).m_problems, &s_problem::m_blocks) == good);
	}
}

TEST(sp_card_surfaces) {
	using blend = s_surface::blend;
	const auto green = painted({ 0, 255, 0, 255 }), faint = painted({ 255, 0, 0, 60 }), half = painted({ 255, 0, 0, 128 }), grey = painted({ 188, 188, 188, 255 });
	auto back = square(0), front = square(.1f);
	back.m_pieces[0].m_picture = &green;
	auto& piece = front.m_pieces[0];
	piece.m_picture = &faint;
	const auto plain = middle({ &back, &front });
	CHECK(plain[0] > 200 && plain[1] == 0); // without a surface alpha does not count
	piece.m_surface.emplace();
	CHECK(middle({ &back, &front })[1] == 0);
	piece.m_surface->m_blend = blend::cutout;
	piece.m_surface->m_cutoff = .3333f;
	const auto cut = middle({ &back, &front });
	CHECK(cut[0] == 0 && cut[1] > 200);
	piece.m_picture = &half;
	CHECK(middle({ &back, &front })[1] == 0);

	piece.m_surface->m_blend = blend::sheer;
	const auto sheer = middle({ &back, &front }), other_order = middle({ &front, &back });
	CHECK(sheer[0] > 150 && sheer[1] > 150 && sheer == other_order && sheer[3] == 255);
	const auto alone = middle({ &front });
	CHECK(alone[3] > 110 && alone[3] < 145 && alone[0] > 200);
	piece.m_surface->m_opacity = 0;
	CHECK(middle({ &front })[3] == 0);
	piece.m_surface->m_opacity = 1;

	piece.m_picture = &grey;
	piece.m_surface->m_blend = blend::multiplied;
	const auto darker = middle({ &front, &back });
	CHECK(darker[1] < cut[1] - 30 && darker[0] == 0 && middle({ &front })[3] == 0); // onto what is there, whatever comes first
	piece.m_surface->m_blend = blend::added;
	const auto brighter = middle({ &back, &front });
	CHECK(brighter[0] > 150 && brighter[1] >= cut[1]);

	auto away = square(.1f, true);
	away.m_pieces[0].m_picture = &grey;
	CHECK(middle({ &away })[3] == 255);
	away.m_pieces[0].m_surface.emplace().m_one_sided = true;
	CHECK(middle({ &away })[3] == 0 && middle({ &back, &away }) == middle({ &back }));
	auto toward = square(.1f);
	toward.m_pieces[0].m_picture = &grey;
	toward.m_pieces[0].m_surface = away.m_pieces[0].m_surface;
	CHECK(middle({ &toward })[3] == 255);

	// a slope to the light is brighter than one away from it. red goes to the right, green down
	const auto lit = [&](pixel normal) {
		const auto map = painted(normal);
		toward.m_pieces[0].m_surface->m_normal = &map;
		return middle({ &toward })[0];
	};
	const auto even = lit({ 128, 128, 0, 255 });
	CHECK(lit({ 36, 128, 0, 255 }) < even && lit({ 36, 128, 0, 255 }) < lit({ 220, 128, 0, 255 }));
	CHECK(lit({ 128, 36, 0, 255 }) > even && lit({ 128, 220, 0, 255 }) < even);
	toward.m_pieces[0].m_surface->m_normal = nullptr;
	toward.m_pieces[0].m_surface->m_unlit = true;
	CHECK(middle({ &toward })[0] == 188);
	toward.m_pieces[0].m_surface->m_gain = 1.5f;
	CHECK(middle({ &toward })[0] > 210);
}

TEST(sp_saved_preview_surfaces) {
	const auto red = painted({ 255, 0, 0, 100 }), map = painted({ 200, 90, 0, 255 });
	auto back = square(0), front = square(.1f);
	front.m_pieces[0].m_picture = &red;
	const std::array<const s_figure_shape*, 2> shapes{ &back, &front };
	const auto before = encode_preview(shapes, {});
	CHECK(before.size() > 8 && before[4] == 1); // what was always written stays as it was
	front.m_pieces[0].m_surface = s_surface{ s_surface::blend::cutout, .5f, 1.f, false, 1.25f, false, &map };
	const auto data = encode_preview(shapes, {});
	CHECK(data.size() > before.size() && data[4] == 2);

	const auto opened = [&](const byte_buffer& bytes) {
		s_manifest manifest;
		manifest.m_app = "test";
		manifest.m_name = "Surfaces";
		manifest.m_game_id = game_id::silver_palace;
		manifest.m_version = "12345678_ABCDEF01";
		manifest.m_build_fingerprint = std::string(40, 'a');
		manifest.m_character_id = manifest.m_outfit_id = "unit";
		manifest.m_character = manifest.m_outfit = "Unit";
		const byte_buffer part(3);
		manifest.m_files = { { "a.utoc", part.size(), sha256(part) }, { std::string(saved_preview_name), bytes.size(), sha256(bytes) } };
		manifest.m_parts = { { "c_body01", "a.utoc", "SilverPalace/Content/A.uasset", {} } };
		const auto text = manifest_text(manifest);
		save(work / manifest_name, byte_view(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
		save(work / saved_preview_name, bytes);
		return open_saved_preview(work, {})->draw({}, 64, {});
	};
	const auto same = [](const s_preview& picture, const s_image& image) {
		return picture.m_rgba.size() == image.m_pixels.size() * 4 && !std::memcmp(picture.m_rgba.data(), image.m_pixels.data(), picture.m_rgba.size());
	};
	CHECK(same(opened(data), draw_shapes(shapes, 64)));
	front.m_pieces[0].m_surface.reset();
	CHECK(same(opened(before), draw_shapes(shapes, 64)));
	// any byte can be wrong: a refusal or a picture, never more
	size_t refused = 0;
	for (size_t i = 4; i < data.size(); i += 3) {
		auto changed = data;
		changed[i] ^= 0xff;
		refused += opened(changed).m_rgba.empty();
	}
	CHECK(refused > 20);
}

// needs the game and the user's own key file: every part of a figure, with its pictures
TEST(sp_look_installed) {
	const auto folder = path_from_environment("RT_MESHTOOL_SP_GAME");
	if (!folder)
		return;
	const c_packages packages({}, *folder, {});
	for (const auto* hero : { "Ashley", "Susan", "Hugin" }) {
		const auto name = "/Game/ArtRes/CharRes/Hero/" + std::string(hero) + "/Default/Role/Meshes/Combat/SK_" + hero + "Default_C_";
		const auto dressed = dress({}, {}, name, {}, packages, {});
		size_t pictures = 0, normals = 0, vertices = 0, bytes = 0;
		std::set<const s_image*> held;
		for (const auto& shape : dressed.m_shapes) {
			const auto& piece = shape.m_pieces.at(0);
			pictures += piece.m_picture != nullptr;
			normals += piece.m_surface && piece.m_surface->m_normal;
			vertices += shape.m_positions.size();
			held.insert({ piece.m_picture, piece.m_surface ? piece.m_surface->m_normal : nullptr });
		}
		held.erase(nullptr);
		for (const auto* image : held)
			bytes += image->m_pixels.size() * 4;
		std::printf("  %s: %zu pieces, %zu with a picture, %zu with a normal map, %zu vertices, %zu MB of pictures\n", hero, dressed.m_shapes.size(), pictures, normals, vertices, bytes >> 20);
		CHECK(dressed.m_missing.empty() && !dressed.m_locked && dressed.m_shapes.size() >= 12 && pictures >= 12 && normals >= 5) /* Hugin's glow has no picture of its own */;
		CHECK(bytes < (128 << 20));
	}
}
