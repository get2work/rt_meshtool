// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <map>
#include <numbers>
#include <random>

#include "core/build/guard.h"
#include "core/sp/cooked_geometry.h"
#include "core/sp/model_body.h"
#include "core/sp/model_decimate.h"
#include "core/sp/model_mesh.h"
#include "sp_model_fixtures.h"

using namespace rt_meshtool;
using namespace rt_meshtool::sp;

namespace {
	template <typename fn>
	std::string refusal(const fn& work) {
		try {
			work();
		} catch (const c_data_error& error) {
			return error.what();
		}
		return {};
	}

	s_model_source model(const sp_fixture::s_glb& figure, std::string_view options = "{}") {
		auto result = read_model_source(figure.bytes(), {});
		result.m_options = read_model_options(options);
		return result;
	}

	std::string building(const s_model_source& source) {
		return refusal([&] { build_body(source, sp_fixture::body(), {}); });
	}

	double from_line(const vec3& p, const vec3& a, const vec3& b) {
		return length(cross(p - a, unit(b - a)));
	}

	size_t open_edges(const triangle_list& triangles, const std::vector<uint32_t>& place) {
		std::map<std::pair<uint32_t, uint32_t>, int> uses;
		for (const auto& t : triangles)
			for (size_t k = 0; k < 3; ++k)
				++uses[std::minmax(place[t[k]], place[t[(k + 1) % 3]])];
		return static_cast<size_t>(std::ranges::count_if(uses, [](const auto& each) { return each.second == 1; }));
	}
}

TEST(sp_model_mesh) {
	const auto body = sp_fixture::body();
	c_cooked_mesh mesh(body);
	CHECK(mesh.package() == "/Game/Hero/Unit/SK_UnitDefault_C_Body01" && mesh.m_lods.size() == 2 && mesh.m_slots.size() == 2);
	CHECK(mesh.m_slots[1].m_text == "Skin01" && mesh.m_slots[1].m_package == "/Game/Hero/Unit/MI_Skin");
	const auto joints = sp_fixture::joints(false);
	for (size_t i = 0; i < joints.size(); ++i)
		CHECK(length(mesh.skeleton().m_joints[i] - joints[i].m_at) < 1e-9);

	// the fixture leaves out what hangs on the geometry, one round fills it in. from then on nothing changes
	const auto once = mesh.to_package();
	CHECK(once.size() > body.size());
	CHECK(c_cooked_mesh(once).to_package() == once);
	CHECK(read_cooked_geometry(byte_view(once), {}).size() == 2);

	const auto skin = sp_fixture::geometry(joints, 1, true);
	const uint32_t count = static_cast<uint32_t>(skin.m_triangles.size());
	const auto* first = reinterpret_cast<const uint8_t*>(&count);
	CHECK(!std::ranges::search(once, std::span(first, 4)).empty()); // the sampling region got its triangles
}

TEST(sp_model_mesh_refuses) {
	const auto body = sp_fixture::body();
	std::mt19937 random(11);
	int accepted = 0;
	for (int i = 0; i < 6000; ++i) {
		auto file = body;
		for (int k = random() % 3; k >= 0; --k)
			file[random() % (i % 2 ? file.size() : 9000)] = static_cast<uint8_t>(random() % 2 ? random() : 0xff);
		if (i % 50 == 0)
			file.resize(random() % file.size());
		refusal([&] {
			c_cooked_mesh(file).to_package();
			++accepted;
		});
	}
	CHECK(accepted > 500); // many bytes are only positions
}

TEST(sp_model_body_fits) {
	const auto figure = sp_fixture::figure();
	const auto source = model(figure);
	s_body_report report;
	const auto made = build_body(source, sp_fixture::body(), {}, &report);
	CHECK(made.m_package == "/Game/Hero/Unit/SK_UnitDefault_C_Body01" && made.m_bulk.empty());
	CHECK(!report.m_own_skeleton && std::abs(report.m_scale - 100) < .5 && report.m_bones.at("lowerarm_l") == "mixamorig:LeftForeArm");
	CHECK(report.m_bones.at("thumb_02_r") == "mixamorig:RightHandThumb2" && report.m_bones.at("spine:0") == "mixamorig:Spine1");
	CHECK(report.m_slots.size() == 2 && report.m_slots[0].m_material == 0u && report.m_slots[1].m_material == 1u);
	CHECK(report.m_slots[1].m_skin && !report.m_slots[0].m_skin && report.m_slots[1].m_package == "/Game/Hero/Unit/MI_Skin");
	CHECK(report.m_most_weight_lost < .2 && report.m_lods.size() == 2 && report.m_lods[1].first < report.m_lods[0].first * 6 / 10);

	// the arms were level and hang down now: every ring lies around its bone again, as thick as before
	const c_cooked_mesh mesh(made.m_bytes);
	const auto& lod = mesh.m_lods[0];
	const auto joints = sp_fixture::joints(false);
	size_t vertex = 0;
	for (uint32_t slot = 0; slot < 2; ++slot)
		for (const auto& tube : sp_fixture::tubes()) {
			if (tube.m_material != slot)
				continue;
			const auto a = joints[sp_fixture::find(joints, tube.m_from)].m_at, b = joints[sp_fixture::find(joints, tube.m_to)].m_at;
			for (int i = 0; i < sp_fixture::tube_rings * sp_fixture::tube_sides; ++i, ++vertex) {
				const auto& p = lod.m_positions[vertex];
				const vec3 at{ p[0], p[1], p[2] };
				const double t = dot(at - a, b - a) / dot(b - a, b - a), ring = double(i / sp_fixture::tube_sides) / (sp_fixture::tube_rings - 1);
				if (tube.m_from.starts_with("upperarm") || tube.m_from.starts_with("lowerarm") || tube.m_from.starts_with("calf")) {
					CHECK(std::abs(from_line(at, a, b) - tube.m_radius) < .05);
					CHECK(std::abs(t - ring) < .01);
				}
				// the file has no helper bones, the game's body shows where they belong
				if (tube.m_from == "lowerarm_l" && (ring < .3 || ring > .7)) {
					const auto& bones = mesh.m_lods[0].m_sections[slot].m_bones;
					const auto& w = lod.m_weights[vertex];
					CHECK(w[4] > 240 && mesh.skeleton().m_names[bones[w[0]]] == (ring > .5 ? "lowerarm_twist_01_l" : "lowerarm_l"));
				}
			}
		}
	CHECK(vertex == lod.m_positions.size());
	CHECK(lod.m_needed_bones.size() == joints.size());
	CHECK(build_body(source, sp_fixture::body(), {}).m_bytes == made.m_bytes);
}

TEST(sp_model_body_own_skeleton) {
	auto figure = sp_fixture::figure();
	figure.m_joints = sp_fixture::joints(false);
	for (uint32_t i = 0; i < 2; ++i)
		figure.m_parts[i] = sp_fixture::geometry(figure.m_joints, i, true);
	s_body_report report;
	const auto made = build_body(model(figure), sp_fixture::body(), {}, &report);
	CHECK(report.m_own_skeleton && report.m_most_weight_lost == 0);
	const c_cooked_mesh a(made.m_bytes), b(sp_fixture::body());
	CHECK(a.m_lods[0].m_indices == b.m_lods[0].m_indices && a.m_lods[0].m_positions.size() == b.m_lods[0].m_positions.size());
	for (size_t i = 0; i < a.m_lods[0].m_positions.size(); ++i)
		for (size_t c = 0; c < 3; ++c)
			CHECK(std::abs(a.m_lods[0].m_positions[i][c] - b.m_lods[0].m_positions[i][c]) < 2e-5);
}

// one of the game's bodies has more UV sets in a coarse LOD than in the first one, and materials that count on them
TEST(sp_model_body_uv_channels) {
	const auto source = model(sp_fixture::figure());
	const c_cooked_mesh plain(build_body(source, sp_fixture::body(), {}).m_bytes);
	for (const auto& channels : { std::array<uint32_t, 2>{ 2, 4 }, std::array<uint32_t, 2>{ 3, 1 } }) {
		const c_cooked_mesh mesh(build_body(source, sp_fixture::body(channels), {}).m_bytes);
		for (size_t i = 0; i < 2; ++i) {
			const auto& lod = mesh.m_lods[i];
			CHECK(lod.m_channels == channels[i] && lod.m_uvs.size() == lod.m_positions.size() * channels[i]);
			for (size_t v = 0; v < lod.m_positions.size(); ++v)
				CHECK(lod.m_uvs[v * channels[i]] == plain.m_lods[i].m_uvs[v * 2]);
		}
	}
}

TEST(sp_model_body_head) {
	auto figure = sp_fixture::figure();
	for (auto& bone : figure.m_parts[1].m_bones)
		if (figure.m_joints[bone].m_name == "mixamorig:Neck")
			bone = static_cast<uint32_t>(sp_fixture::find(figure.m_joints, "mixamorig:Head"));
	s_body_report dropped, kept;
	build_body(model(figure), sp_fixture::body(), {}, &dropped);
	build_body(model(figure, R"({"head":"keep"})"), sp_fixture::body(), {}, &kept);
	CHECK(dropped.m_head_triangles == 2 * sp_fixture::tube_sides * (sp_fixture::tube_rings - 1) && !kept.m_head_triangles);
	CHECK(kept.m_lods[0].first - dropped.m_lods[0].first == sp_fixture::tube_sides * sp_fixture::tube_rings);
}

TEST(sp_model_body_without_normals) {
	auto figure = sp_fixture::figure();
	const c_cooked_mesh with(build_body(model(figure), sp_fixture::body(), {}).m_bytes);
	figure.m_normals = false;
	const c_cooked_mesh without(build_body(model(figure), sp_fixture::body(), {}).m_bytes);
	size_t near = 0;
	const auto& a = with.m_lods[0].m_tangents;
	const auto& b = without.m_lods[0].m_tangents;
	for (size_t i = 0; i < a.size(); ++i)
		near += a[i][4] * b[i][4] + a[i][5] * b[i][5] + a[i][6] * b[i][6] > 127 * 127 * .8;
	CHECK(near > a.size() * 9 / 10);
}

TEST(sp_model_body_slots) {
	const auto figure = sp_fixture::figure();
	const std::vector<std::string> slots{ "A", "B", "Skin01" };
	using result = std::vector<std::optional<uint32_t>>;
	CHECK(assign_slots(model(figure), slots) == (result{ 0u, std::nullopt, 1u }));
	CHECK(assign_slots(model(figure, R"({"materials":{"Coat":1}})"), slots) == (result{ std::nullopt, 0u, 1u }));
	CHECK(assign_slots(model(figure, R"({"skin":["Coat"]})"), slots) == (result{ 1u, std::nullopt, 0u }));
	CHECK(assign_slots(model(figure, R"({"skin":[]})"), slots) == (result{ 0u, 1u, std::nullopt })); // the larger one first
	auto same = figure;
	same.m_materials[0] = R"({"name":"B"})";
	CHECK(assign_slots(model(same), slots) == (result{ std::nullopt, 0u, 1u }));

	CHECK(refusal([&] { assign_slots(model(figure), { "A" }); }).find("2 materials, the body has 1 slots: join some of Body Skin, Coat") != std::string::npos);
	CHECK(refusal([&] { assign_slots(model(figure, R"({"materials":{"Coat":1,"Body Skin":1}})"), slots); }).find("each needs its own") != std::string::npos);
	CHECK(refusal([&] { assign_slots(model(figure, R"({"materials":{"Coat":9}})"), slots); }).find("slots 0 to 2") != std::string::npos);
	CHECK(refusal([&] { assign_slots(model(figure, R"({"materials":{"Goat":1}})"), slots); }).find("Goat") != std::string::npos);
}

TEST(sp_model_body_refuses) {
	const auto figure = sp_fixture::figure();
	const auto renamed = [&](std::string_view from, std::string to) {
		auto other = figure;
		other.m_joints[sp_fixture::find(other.m_joints, from)].m_name = std::move(to);
		return other;
	};
	CHECK(building(model(figure)).empty());
	const auto odd = renamed("mixamorig:LeftArm", "Glied_7");
	CHECK(building(model(odd)).find("not recognised: upperarm_l") != std::string::npos);
	CHECK(building(model(odd, R"({"bones":{"upperarm_l":"Glied_7"}})")).empty());
	CHECK(building(model(odd, R"({"bones":{"upperarm_l":"Glied_8"}})")).find("Glied_8") != std::string::npos);
	CHECK(building(model(odd, R"({"bones":{"arm":"Glied_7"}})")).find("no bone it can set") != std::string::npos);

	auto other = figure;
	for (auto& joint : other.m_joints)
		if (const auto at = joint.m_name.find("Left"); at != std::string::npos)
			joint.m_name.replace(at, 4, "Wrong");
		else if (const auto right = joint.m_name.find("Right"); right != std::string::npos)
			joint.m_name.replace(right, 5, "Left");
	for (auto& joint : other.m_joints)
		if (const auto at = joint.m_name.find("Wrong"); at != std::string::npos)
			joint.m_name.replace(at, 5, "Right");
	CHECK(building(model(other)).find("left and right are swapped") != std::string::npos);

	other = figure;
	for (auto& joint : other.m_joints)
		joint.m_at = {};
	CHECK(!building(model(other)).empty());

	std::stop_source stop;
	stop.request_stop();
	bool cancelled = false;
	try {
		build_body(model(figure), sp_fixture::body(), stop.get_token());
	} catch (const s_cancelled&) {
		cancelled = true;
	}
	CHECK(cancelled);
}

// names of other programs, each with the same bones
TEST(sp_model_body_bone_names) {
	using pairs = std::vector<std::pair<const char*, const char*>>;
	const pairs styles[] = {
		{ { "Arm", "Bip001 L UpperArm" }, { "ForeArm", "Bip001 L Forearm" }, { "Hand", "Bip001 L Hand" }, { "UpLeg", "Bip001 L Thigh" }, { "Leg", "Bip001 L Calf" }, { "Foot", "Bip001 L Foot" } },
		{ { "Arm", "ValveBiped.Bip01_L_UpperArm" }, { "ForeArm", "ValveBiped.Bip01_L_Forearm" }, { "Hand", "ValveBiped.Bip01_L_Hand" }, { "UpLeg", "ValveBiped.Bip01_L_Thigh" },
			{ "Leg", "ValveBiped.Bip01_L_Calf" }, { "Foot", "ValveBiped.Bip01_L_Foot" } },
		{ { "Arm", "DEF-upper_arm.L" }, { "ForeArm", "DEF-forearm.L" }, { "Hand", "DEF-hand.L" }, { "UpLeg", "DEF-thigh.L" }, { "Leg", "DEF-shin.L" }, { "Foot", "DEF-foot.L" } },
		{ { "Arm", "J_Bip_L_UpperArm" }, { "ForeArm", "J_Bip_L_LowerArm" }, { "Hand", "J_Bip_L_Hand" }, { "UpLeg", "J_Bip_L_UpperLeg" }, { "Leg", "J_Bip_L_LowerLeg" }, { "Foot", "J_Bip_L_Foot" } }
	};
	const auto plain = build_body(model(sp_fixture::figure()), sp_fixture::body(), {}).m_bytes;
	for (const auto& style : styles) {
		auto figure = sp_fixture::figure();
		for (const auto& [from, to] : style)
			figure.m_joints[sp_fixture::find(figure.m_joints, std::string("mixamorig:Left") + from)].m_name = to;
		CHECK(build_body(model(figure), sp_fixture::body(), {}).m_bytes == plain);
	}
}

// a ball with a seam: it gets coarser, stays closed and keeps its shape
TEST(sp_model_decimate) {
	constexpr uint32_t columns = 48, rows = 32;
	std::vector<vec3> points, normals;
	triangle_list triangles;
	for (uint32_t r = 0; r <= rows; ++r)
		for (uint32_t c = 0; c <= columns; ++c) {
			const double u = 2 * std::numbers::pi * (c % columns) / columns, v = std::numbers::pi * r / rows;
			const vec3 out{ std::cos(u) * std::sin(v), std::sin(u) * std::sin(v), std::cos(v) };
			normals.push_back(out);
			points.push_back(out * 10);
		}
	for (uint32_t r = 0; r < rows; ++r)
		for (uint32_t c = 0; c < columns; ++c) {
			const auto a = r * (columns + 1) + c, b = a + columns + 1;
			triangles.push_back({ a, a + 1, b });
			triangles.push_back({ b, a + 1, b + 1 });
		}
	const auto place = places_of(points);
	CHECK(place[0] == place[1] && place[columns + 1] == place[2 * columns + 1]);
	const size_t targets[] = { 600, 150 };
	const auto levels = fewer_triangles(points, normals, triangles, targets, {});
	CHECK(levels.size() == 2 && !open_edges(triangles, place));
	for (size_t i = 0; i < levels.size(); ++i) {
		std::vector<uint8_t> used(points.size());
		double most = 0;
		for (const auto& t : levels[i]) {
			const auto face = cross(points[t[1]] - points[t[0]], points[t[2]] - points[t[0]]);
			CHECK(dot(face, normals[t[0]] + normals[t[1]] + normals[t[2]]) < 0);
			most = (std::max)(most, 10 - length((points[t[0]] + points[t[1]] + points[t[2]]) * (1. / 3)));
			for (const auto v : t)
				used[v] = 1;
		}
		CHECK(std::ranges::count(used, 1) <= static_cast<ptrdiff_t>(targets[i]) && !open_edges(levels[i], place));
		CHECK(most < (i ? 1.2 : .4));
	}
	CHECK(fewer_triangles(points, normals, {}, targets, {}) == std::vector<triangle_list>(2));
}
