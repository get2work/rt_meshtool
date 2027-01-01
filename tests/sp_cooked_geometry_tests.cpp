// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <algorithm>
#include <fstream>

#include "core/build/guard.h"
#include "core/sp/cooked_geometry.h"
#include "core/sp/model_mesh.h"
#include "core/sp/sp.h"
#include "sp_fixtures.h"
#include "sp_model_fixtures.h"

using namespace rt_meshtool;

namespace {
	constexpr auto mesh = "SK_UnitDefault_C_Body01";
	constexpr auto package = "/Game/Hero/Unit/Default/SK_UnitDefault_C_Body01";

	struct s_example {
		byte_buffer m_bytes;
		size_t m_export, m_tag_size, m_slot, m_parent, m_last_bone, m_map;
		size_t m_inline, m_vertex_count, m_size, m_indices, m_positions, m_normal, m_uv, m_weights;
	};

	template <typename type> void patch(byte_buffer& data, size_t offset, type value) {
		require_data(offset <= data.size() && sizeof(value) <= data.size() - offset, "invalid test offset");
		std::memcpy(data.data() + offset, &value, sizeof(value));
	}

	void save(const std::filesystem::path& path, byte_view bytes) {
		std::ofstream file(path, std::ios::binary);
		file.exceptions(std::ios::failbit | std::ios::badbit);
		file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
		file.close();
	}

	s_example example(bool wide, std::string_view path = package, float z_offset = 0) {
		s_example sample{};
		c_writer out;
		const auto word = [&](uint32_t value) { out.write(value); };
		const auto strip = [&] { out.write<uint16_t>(5); };
		const auto bone_list = [&] { word(1); out.write<uint16_t>(0); };
		const auto block = [&](uint32_t width, uint32_t count) { word(width); word(count); };
		const auto offset = [&] { return static_cast<uint32_t>(out.size()); };
		out.zeros(52);
		word(3); word(522); word(1012); word(0);
		const uint32_t versions[][5] = {
			{ 0x12f88b9f, 0x88754afc, 0xa67cd90c, 0x383abd29, 49 },
			{ 0x375ec13c, 0x06e448fb, 0xb50084f0, 0x262a717e, 4 },
			{ 0x5579f886, 0x933a4c1f, 0x83ba087b, 0x6361b92f, 2 },
			{ 0x59da5d52, 0x12324948, 0xb8785978, 0x70b8e98b, 8 },
			{ 0x601d1886, 0xac644f84, 0xaa16d3de, 0x0deac7d6, 135 },
			{ 0x697dd581, 0xe64f41ab, 0xaa4a51ec, 0xbeb7b628, 119 },
			{ 0xaf43a65d, 0x7fd34947, 0x98733e8e, 0xd9c1bb05, 15 },
			{ 0xd78a4a00, 0xe8584697, 0xbaa819b5, 0x487d46b4, 18 },
			{ 0xd89b5e42, 0x24bd4d46, 0x8412aca8, 0xdf641779, 51 },
			{ 0xe4b068ed, 0xf49442e9, 0xa231da0b, 0x2e46bb41, 40 }
		};
		word(10);
		out.write(versions);
		sp_fixture::names(out, { path.substr(path.rfind('/') + 1), path, "Root", "None", "Cloth", "Test", "ArrayProperty", "ByteProperty",
			"bHasVertexColors", "BoolProperty", "Armor", "Joint", "Joint_0", "cloth" });
		out.write<uint64_t>((8 - out.size() % 8) % 8);
		out.align(8);
		out.zeros(8);
		const auto exports = offset();
		sample.m_export = exports;
		out.write<uint64_t>(4); // leave padding before the export
		out.zeros(16);
		out.write<uint64_t>(UINT64_MAX);
		out.write<uint64_t>(0x42d93e6acfce1861);
		out.write<uint64_t>(UINT64_MAX);
		out.write<uint64_t>(UINT64_MAX);
		out.write<uint64_t>(1);
		word(11); word(0);
		const auto commands = offset();
		out.zeros(12); word(1);
		const auto dependencies = offset();
		out.zeros(20);
		const auto packages = offset();
		word(0);
		const auto header = offset();
		word(0);
		const auto start = offset();
		out.zeros(1);
		out.write<uint64_t>(5);
		out.write<uint64_t>(6); word(1);
		out.write<uint64_t>(7); word(0);
		sample.m_tag_size = offset();
		word(12); out.zeros(1);
		word(8); out.write<uint64_t>(3); // None inside a value isn't a terminator
		if (!wide) {
			out.write<uint64_t>(8); out.write<uint64_t>(9);
			word(0); word(0); out.write<uint8_t>(16);
		}
		out.write<uint64_t>(3);
		word(0); // no object GUID
		strip();
		const double bounds[] = { 0, 0, 50.0 + z_offset, 100, 50, 50, 125 };
		out.write(bounds);
		word(wide ? 2 : 1);
		word(0); out.write<uint64_t>(4); out.zeros(28);
		if (wide) {
			word(0);
			sample.m_slot = offset();
			word(10); word(3); out.zeros(28);
		}
		const uint32_t bones = wide ? 3 : 1;
		word(bones); out.write<uint64_t>(2);
		sample.m_parent = offset();
		word(UINT32_MAX);
		if (wide) {
			word(11); word(1); word(0);
			sample.m_last_bone = offset();
			word(11); word(3); word(1);
		}
		word(bones);
		const double transform[] = { 0, 0, 0, 1, 10, 0, 0, 1, 1, 1 };
		for (uint32_t i = 0; i < bones; ++i)
			out.write(transform);
		word(bones);
		sample.m_map = offset();
		if (wide) {
			word(11); word(3); word(2);
			word(11); word(1); word(1);
		}
		out.write<uint64_t>(2); word(0);
		word(1); word(1); // cooked, one LOD
		strip(); word(0);
		sample.m_inline = offset();
		word(1); bone_list(); word(2);
		for (uint32_t i = 0; i < 2; ++i) {
			out.write<uint16_t>(i ? 0x105 : 5);
			out.write<uint16_t>(0); block(i * 3, 1);
			word(0); out.write<uint8_t>(0); word(1); word(1);
			word(i * 3); word(0); bone_list();
			sample.m_vertex_count = offset();
			word(3); word(4);
			out.write<int16_t>(-1); out.zeros(16); word(UINT32_MAX);
			if (!i) {
				word(0); word(3); out.zeros(24);
			}
			word(0);
		}
		bone_list();
		sample.m_size = offset();
		word(0);
		const auto stream = offset();
		strip();
		out.write<uint8_t>(wide ? 4 : 2);
		block(wide ? 4 : 2, 6);
		sample.m_indices = offset();
		for (uint16_t i = 0; i < 6; ++i) {
			if (wide)
				word(i);
			else
				out.write(i);
		}
		block(12, 6); block(12, 6);
		sample.m_positions = offset();
		const float positions[] = {
			-100, 50, z_offset, 0, 50, z_offset, 0, 50, 100 + z_offset,
			0, -50, z_offset, 100, -50, z_offset, 0, -50, 100 + z_offset
		};
		out.write(positions);
		strip(); block(2, 6); word(wide ? 1 : 0); word(0);
		block(8, 6);
		sample.m_normal = offset() + 4;
		for (int i = 0; i < 6; ++i)
			block(0x7f00007f, 0x7f007f00);
		block(wide ? 8 : 4, 12);
		sample.m_uv = offset();
		for (int i = 0; i < 6; ++i) {
			if (wide) {
				out.write(-.5f); out.write(1.f); out.zeros(8);
			} else {
				word(0x3c00b800); word(0);
			}
		}
		strip(); word(0); word(4); word(24); word(6); out.zeros(8);
		block(1, 48);
		sample.m_weights = offset();
		for (int i = 0; i < 6; ++i)
			block(0, 255);
		strip(); word(0); block(4, 0);
		if (!wide) {
			strip(); block(4, 6); block(4, 6); out.zeros(24);
		}
		out.zeros(16); out.write<uint16_t>(0x105);
		const auto length = offset() - stream;
		out.write<uint16_t>(0x101); word(0); // one inline, one non-optional, no dummy objects
		const auto size = offset() - start;
		const uint32_t summary[] = { 1, header, 1, 0, 0x80000200, header + 16, exports, exports, exports, commands, dependencies, packages, packages };
		sample.m_bytes = out.take();
		std::memcpy(sample.m_bytes.data(), summary, sizeof(summary));
		patch<uint64_t>(sample.m_bytes, exports + 8, size);
		patch(sample.m_bytes, sample.m_size, length);
		return sample;
	}
}

namespace rt_meshtool::sp_fixture {
	byte_buffer cooked_mesh(std::string_view path, float z_offset) {
		return example(false, path, z_offset).m_bytes;
	}

	byte_buffer cooked_mesh(std::string_view path) {
		return cooked_mesh(path, 0);
	}
}

TEST(sp_cooked_rig_names) {
	const auto simple = sp::read_zen(sp_fixture::cooked_mesh(package));
	CHECK(simple.m_rig.m_slots == std::vector<std::string>{ "Cloth" });
	CHECK(simple.m_rig.m_bones.size() == 1);
	if (!simple.m_rig.m_bones.empty())
		CHECK(simple.m_rig.m_bones[0].m_name == "Root" && simple.m_rig.m_bones[0].m_parent == -1);

	const auto sample = example(true);
	const auto parsed = sp::read_zen(sample.m_bytes);
	CHECK(parsed.m_materials.empty()); // slots are not inferred from package references or used sections
	CHECK((parsed.m_rig.m_slots == std::vector<std::string>{ "Cloth", "Armor_2" }));
	const auto& bones = parsed.m_rig.m_bones;
	CHECK(bones.size() == 3);
	if (bones.size() == 3) {
		CHECK(bones[0].m_name == "Root" && bones[0].m_parent == -1);
		CHECK(bones[1].m_name == "Joint_0" && bones[1].m_parent == 0);
		CHECK(bones[2].m_name == "Joint_2" && bones[2].m_parent == 1);
	}
}

TEST(sp_cooked_rig_unverified) {
	const auto sample = example(true);
	const auto unverified = [](byte_view bytes) {
		const auto parsed = sp::read_zen(bytes);
		CHECK(parsed.m_package == package && parsed.m_skeletal_meshes == std::vector<std::string>{ mesh });
		CHECK(parsed.m_rig.m_bones.empty() && parsed.m_rig.m_slots.empty());
		const auto layout = sp::read_zen(bytes, true);
		CHECK(layout.m_rig.m_bones.empty() && layout.m_rig.m_slots.empty());
		try {
			sp::read_cooked_rig(bytes, layout);
			return false;
		} catch (const c_data_error&) {
			return true;
		}
	};
	const auto changed = [&](size_t at, uint32_t value) {
		auto bytes = sample.m_bytes;
		patch(bytes, at, value);
		return unverified(bytes);
	};
	CHECK(changed(72 + 16, 0)); // unsupported rendering version
	CHECK(changed(sample.m_export + 8, 64));
	CHECK(changed(sample.m_slot, UINT32_MAX));
	CHECK(changed(sample.m_slot + 4, UINT32_MAX));
	CHECK(changed(sample.m_parent, 0));
	CHECK(changed(sample.m_last_bone + 8, 2));
	CHECK(changed(sample.m_last_bone + 4, UINT32_MAX));
	CHECK(changed(sample.m_map + 4, 1)); // same base name, wrong number
	CHECK(changed(sample.m_map + 8, 1));

	auto bytes = sample.m_bytes;
	std::memcpy(bytes.data() + sample.m_map, bytes.data() + sample.m_map + 12, 12); // repeated bone map entry
	CHECK(unverified(bytes));
	bytes = sample.m_bytes;
	patch<uint64_t>(bytes, sample.m_slot, 13); // cloth vs Cloth
	CHECK(unverified(bytes));
	bytes = sample.m_bytes;
	patch<uint64_t>(bytes, sample.m_slot, 3); // None
	CHECK(unverified(bytes));
	bytes = sample.m_bytes;
	patch<uint64_t>(bytes, sample.m_last_bone, 12); // literal Joint_0 vs numbered Joint
	patch<uint64_t>(bytes, sample.m_map, 12);
	CHECK(unverified(bytes));
}

TEST(sp_cooked_geometry_sections) {
	for (const bool wide : { false, true }) {
		const auto file = work / (wide ? "SK_UnitDefault_C_Body01.zen" : "SK_UnitDefault_C_Body01.uasset");
		save(file, example(wide).m_bytes);
		const auto shapes = sp::read_cooked_geometry(file, {});
		CHECK(shapes.size() == 2);
		if (shapes.size() != 2)
			return;
		for (const auto& shape : shapes) {
			CHECK(shape.m_positions.size() == 3);
			CHECK(shape.m_normals.size() == 3);
			CHECK(shape.m_uvs.size() == 3);
			CHECK(shape.m_pieces.size() == 1);
			if (!shape.m_pieces.empty()) {
				CHECK(!shape.m_pieces[0].m_picture && !shape.m_pieces[0].m_bundle);
				CHECK((shape.m_pieces[0].m_indices == std::vector<uint32_t>{ 0, 1, 2 }));
			}
		}
		CHECK((shapes[0].m_positions.at(0) == std::array<float, 3>{ -1.f, 0.f, .5f }));
		CHECK((shapes[1].m_positions.at(2) == std::array<float, 3>{ 0.f, 1.f, -.5f }));
		CHECK((shapes[1].m_normals.at(2) == std::array<float, 3>{ 0.f, 0.f, 1.f }));
		CHECK((shapes[1].m_uvs.at(1) == std::array<float, 2>{ -.5f, 1.f }));
		const auto picture = sp::open_preview(file, {})->draw({}, 64, {});
		CHECK(picture.m_width == 64 && picture.m_height == 64 && picture.m_rgba.size() == 64 * 64 * 4);
		CHECK(std::ranges::any_of(picture.m_rgba, [](uint8_t b) { return b != 0; }));
	}
}

TEST(sp_cooked_preview_arms) {
	sp::c_cooked_mesh body(sp_fixture::body());
	auto& lod = body.m_lods.at(0);
	auto& skin = lod.m_sections.at(1);
	const auto bone = [&](const char* name) { return static_cast<uint16_t>(body.skeleton().at(name)); };
	skin.m_bones = { bone("hand_r"), bone("index_03_r"), bone("lowerarm_twist_01_r"), bone("spine_03"), bone("upperarm_l") };
	skin.m_influences = 4;
	auto weights = std::span(lod.m_weights).subspan(skin.m_first_vertex, skin.m_vertices);
	for (auto& row : weights)
		row = { 3, 0, 0, 0, 255, 0, 0, 0 };
	weights[0] = { 0, 1, 2, 3, 50, 60, 70, 75 };
	weights[1] = { 4, 0, 0, 0, 255, 0, 0, 0 };
	const auto bytes = body.to_package();
	const auto model = sp::read_cooked_model(bytes, {});
	CHECK(model.m_shapes.size() == 2 && model.m_hidden == 0);
	const auto& cloth = model.m_shapes.at(0);
	const auto& arms = model.m_shapes.at(1).m_arms;
	CHECK(cloth.m_arms.size() == cloth.m_positions.size() && arms.size() == skin.m_vertices);
	if (arms.size() != skin.m_vertices || cloth.m_arms.empty())
		return;
	CHECK(cloth.m_arms.at(0)[2] == 0);
	CHECK(cloth.m_arms.at(2 * sp_fixture::tube_rings * sp_fixture::tube_sides)[0] == .15f);
	CHECK(arms[0][0] == -.15f && arms[0][1] == 1.35f && arms[0][2] == 180 / 255.f);
	CHECK(arms[1][0] == .15f && arms[1][1] == 1.35f && arms[1][2] == 1.f);
	CHECK(std::abs(arms[0][3] - std::atan2(-.8, .6)) < 1e-6 && arms[0][3] == arms[1][3]);
	CHECK(arms[2][2] == 0 && arms[3][2] == 0);

	std::vector<uint32_t> slots;
	const auto strict = sp::read_cooked_geometry(bytes, {}, &slots);
	CHECK((slots == std::vector<uint32_t>{ 0, 1 }));
	CHECK(strict.at(1).m_arms == arms && strict.at(1).m_positions == model.m_shapes.at(1).m_positions);
	CHECK(sp::c_cooked_mesh(bytes).to_package() == bytes);

	std::fill_n(lod.m_indices.begin(), 3 * lod.m_sections.at(0).m_triangles, 0u);
	const auto visible = sp::read_cooked_model(body.to_package(), {});
	CHECK(visible.m_hidden == 1 && visible.m_shapes.size() == 1 && visible.m_shapes.at(0).m_arms == arms);
	CHECK(visible.m_materials.at(0) == model.m_materials.at(1));

	weights[2] = { 0, 4, 0, 0, 127, 128, 0, 0 };
	CHECK(sp::read_cooked_model(body.to_package(), {}).m_shapes.at(0).m_arms.empty());
	weights[3][4] = 254; // still validate the rest of an unsupported skin
	bool damaged = false;
	try {
		sp::read_cooked_model(body.to_package(), {});
	} catch (const c_data_error& error) {
		damaged = error.kind() == problem_kind::file_damaged;
	}
	CHECK(damaged);
}

TEST(sp_cooked_preview_arms_reference) {
	auto bytes = sp_fixture::body();
	c_writer root;
	root.write(std::array<double, 10>{ 0, 0, 0, 1, 0, 0, 90, 1, 1, 1 });
	const auto pattern = root.take();
	const auto found = std::ranges::search(bytes, pattern);
	CHECK(!found.empty());
	if (found.empty())
		return;
	const auto offset = static_cast<size_t>(found.begin() - bytes.begin());
	patch(bytes, offset, std::array<double, 10>{ 1, 0, 0, 0, 0, 0, 90, 2, 1, 1 });
	const auto transformed = sp::read_cooked_model(bytes, {});
	const auto& left = transformed.m_shapes.at(0).m_arms.at(2 * sp_fixture::tube_rings * sp_fixture::tube_sides);
	CHECK(left[0] == .3f && left[1] == .45f && std::abs(left[3] - std::atan2(.8, 1.2)) < 1e-6);
	patch(bytes, offset, 0.); // finite but no rotation quaternion
	const auto unsupported = sp::read_cooked_model(bytes, {});
	CHECK(unsupported.m_shapes.at(0).m_arms.empty() && unsupported.m_shapes.at(1).m_arms.empty());
	CHECK(unsupported.m_shapes.at(0).m_positions == transformed.m_shapes.at(0).m_positions);
}

TEST(sp_cooked_preview_arms_unverified) {
	auto bytes = sp_fixture::body();
	const auto hand = std::ranges::search(bytes, std::string_view("hand_l"));
	CHECK(!hand.empty());
	if (hand.empty())
		return;
	CHECK(!sp::read_cooked_model(bytes, {}).m_shapes.at(0).m_arms.empty());
	hand.back() = 'x';
	CHECK(!sp::read_zen(bytes).m_rig.m_bones.empty());
	CHECK(sp::read_cooked_model(bytes, {}).m_shapes.at(0).m_arms.empty());
	hand.back() = 'r'; // duplicate name: no verified rig even though the geometry is readable
	CHECK(sp::read_zen(bytes).m_rig.m_bones.empty());
	const auto shapes = sp::read_cooked_geometry(bytes, {});
	CHECK(shapes.size() == 2 && shapes[0].m_arms.empty() && shapes[1].m_arms.empty());
}

TEST(sp_cooked_geometry_bytes) {
	auto sample = example(false);
	patch(sample.m_bytes, sample.m_normal, std::array<int8_t, 4>{ -74, -82, -67, 127 }); // length 129.19
	const auto shapes = sp::read_cooked_geometry(sample.m_bytes, {});
	CHECK(shapes.size() == 2);
	const auto [x, y, z] = shapes.at(0).m_normals.at(0);
	CHECK(z < x && x < y && y < 0);
	const auto squared = x * x + y * y + z * z;
	CHECK(squared > .99999f && squared < 1.00001f);

	const auto damaged = [](byte_view bytes) {
		try {
			sp::read_cooked_geometry(bytes, {});
			return false;
		} catch (const c_data_error& error) {
			return error.kind() == problem_kind::file_damaged;
		}
	};
	CHECK(damaged(byte_view(sample.m_bytes).first(sample.m_export)));
	patch(sample.m_bytes, sample.m_normal, std::array<int8_t, 4>{ -74, -82, -68, 127 });
	CHECK(damaged(sample.m_bytes));
}

TEST(sp_cooked_geometry_refuses_bad_layout) {
	const auto file = work / "SK_UnitDefault_C_Body01.uasset";
	const auto sample = example(false);
	const auto rejected = [&](size_t at, uint32_t value) {
		auto bytes = sample.m_bytes;
		patch(bytes, at, value);
		save(file, bytes);
		try {
			sp::read_cooked_geometry(file, {});
			return false;
		} catch (const c_data_error&) {
			return true;
		}
	};
	CHECK(rejected(16, 0x80002200)); // unversioned properties
	CHECK(rejected(72 + 16, 0)); // rendering version
	CHECK(rejected(sample.m_export + 8, 64)); // bytes exist outside the export
	CHECK(rejected(sample.m_tag_size, UINT32_MAX));
	CHECK(rejected(sample.m_parent, 0));
	CHECK(rejected(sample.m_inline, 0));
	CHECK(rejected(sample.m_vertex_count, UINT32_MAX));
	CHECK(rejected(sample.m_size, 256)); // stream stops before the skin weights
	CHECK(rejected(sample.m_size, UINT32_MAX));
	CHECK(rejected(sample.m_indices - 4, UINT32_MAX));
	CHECK(rejected(sample.m_indices, 0x00010003)); // cross-section reference
	CHECK(rejected(sample.m_indices, 0)); // degenerate
	CHECK(rejected(sample.m_positions - 8, 16));
	CHECK(rejected(sample.m_positions, 0x7fc00000));
	CHECK(rejected(sample.m_normal, 0));
	CHECK(rejected(sample.m_uv, 0x7c00));
	CHECK(rejected(sample.m_weights, 1));
	CHECK(rejected(sample.m_weights + 4, 128));
	CHECK(sp::open_preview(file, {})->draw({}, 64, {}).m_rgba.empty());
}

TEST(sp_cooked_geometry_cancel) {
	std::stop_source stop;
	stop.request_stop();
	bool cancelled = false;
	try {
		sp::read_cooked_geometry(work / "absent.uasset", stop.get_token());
	} catch (const s_cancelled&) {
		cancelled = true;
	}
	CHECK(cancelled);
	cancelled = false;
	try {
		sp::read_cooked_geometry(byte_view{}, stop.get_token());
	} catch (const s_cancelled&) {
		cancelled = true;
	}
	CHECK(cancelled);
}
