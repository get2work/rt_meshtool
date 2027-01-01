// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <cmath>
#include <initializer_list>
#include <limits>
#include <numbers>

#include "core/build/arm_pose.h"
#include "core/build/saved_preview.h"

using namespace rt_meshtool;

namespace {
	void reference(c_writer& out, int64_t id, int32_t file = 0) {
		out.write(file);
		out.write(id);
	}

	s_serialized_file skeleton(std::string_view finger, int64_t helper_parent, int64_t hand_parent, bool duplicate) {
		s_serialized_file file;
		file.m_types = { { class_id::game_object, {} }, { class_id::transform, {} }, { class_id::skinned_renderer, {} } };
		const auto add = [&](int64_t id, int64_t parent, std::string_view name) {
			c_writer part, node;
			part.zeros(8);
			part.write(static_cast<uint32_t>(name.size()));
			part.add(name);
			part.align(4);
			part.zeros(2);
			part.write(uint8_t{ 1 });
			file.m_objects.push_back({ id + 100, 0, 0, part.take() });
			reference(node, id + 100);
			node.zeros(44); // no children in the forward list; the parent links are authoritative
			reference(node, parent);
			file.m_objects.push_back({ id, 1, 0, node.take() });
		};
		add(1, 0, "Body");
		add(2, 1, "Bip001 L UpperArm");
		add(3, 10, "Bip001 L Forearm");
		add(4, hand_parent, "Bip001 L Hand");
		add(5, 4, finger);
		add(6, 1, "Bip001 R UpperArm");
		add(7, 6, "Bip001 R ForeArm");
		add(8, 7, "Bip001 R Hand");
		add(9, 6, "Bip001 R UpperArmTwist");
		add(10, helper_parent, "Roll"); // not in the palette
		if (duplicate)
			add(2, 1, "Other");
		add(11, 1, "Shell");
		add(12, 1, "Fur");
		add(13, 1, "Cloth01");
		add(14, 10, "+UpperArmTwist L A01");
		add(15, 1, "Bip001 L UpperArm"); // a different chain despite the name
		add(16, 15, "Trim");
		add(17, 1, "Unrelated");
		return file;
	}

	void palette(s_serialized_file& file, int64_t owner, std::initializer_list<int> bones) {
		c_writer renderer;
		reference(renderer, owner + 100);
		renderer.zeros(80 - renderer.size());
		renderer.write(1u);
		reference(renderer, 90, 2);
		reference(renderer, 90 + owner, 1);
		renderer.write(static_cast<uint32_t>(bones.size()));
		for (const int id : bones)
			reference(renderer, id);
		file.m_objects.push_back({ owner + 200, 2, 0, renderer.take() });
	}

	s_renderer renderer_of(std::string_view finger = "Finger", int64_t helper_parent = 2, int64_t hand_parent = 3, bool duplicate = false) {
		auto file = skeleton(finger, helper_parent, hand_parent, duplicate);
		palette(file, 1, { 1, 7, 2, 5, 8, 4, 3, 6, 9 });
		const auto renderers = read_renderers(file);
		CHECK(renderers.size() == 1);
		if (renderers.empty())
			return {};
		const auto& body = renderers.front();
		CHECK(body.m_shown && body.m_name == "Body" && body.m_mesh == (s_reference{ 1, 91 }));
		CHECK(body.m_materials == (std::vector<s_reference>{ { 2, 90 } }));
		return body;
	}

	// scaled quarter turn followed by translation: the bone at (x,y) goes to the origin
	std::array<float, 16> bind_at(float x, float y) {
		return { 0, -2, 0, 2 * y, 3, 0, 0, -3 * x, 0, 0, 4, 0, 0, 0, 0, 1 };
	}

	s_mesh original() {
		s_mesh mesh;
		mesh.m_bind_poses = { bind_at(0, 0), bind_at(.5f, 1.25f), bind_at(-.25f, 1.5f), bind_at(-.8f, 1), bind_at(.75f, 1),
			bind_at(-.75f, 1), bind_at(-.5f, 1.25f), bind_at(.25f, 1.5f), bind_at(.4f, 1.35f) };
		mesh.m_bone_hashes.resize(9);
		mesh.m_vertex_count = 3;
		mesh.m_skin = { { { 1 }, { 3 } }, { { .25f, .75f }, { 1, 8 } }, { { 1 }, { 0 } } };
		return mesh;
	}
}

TEST(preview_arms_follow_bind_pose_and_skin) {
	const auto renderer = renderer_of();
	CHECK(renderer.m_arm_rig.m_sides == (std::vector<uint8_t>{ 0, 2, 1, 1, 2, 1, 1, 2, 2 }));
	const auto mesh = parse_mesh(build_mesh(original()));
	s_figure_shape shape;
	shape.m_positions = { { .5f, 1.25f, 0 }, { -.5f, 1.25f, 0 }, { .5f, 1.25f, 0 } };
	shape.m_pieces.push_back({ { 0, 1, 2 } });
	const s_figure_shape* shapes[]{ &shape };
	const auto before = encode_preview(shapes, {});
	bind_preview_arms(shape, renderer, mesh);
	CHECK(!before.empty() && before == encode_preview(shapes, {}));
	CHECK(shape.m_arms.size() == 3);
	if (shape.m_arms.size() != 3)
		return;
	CHECK(shape.m_arms[2][2] == 0.f); // same position as the first vertex but attached to the body
	for (size_t i = 0; i < 2; ++i) {
		const auto [x, y, weight, rest] = shape.m_arms[i];
		const float sign = i ? -1.f : 1.f;
		CHECK(x == sign * .25f && y == 1.5f && weight == 1.f);
		CHECK(std::abs(rest + std::numbers::pi_v<float> / 4) < 1e-5f);
		for (const float target : { -1.22f, -.035f }) {
			const float angle = sign * (target - rest);
			const float dy = std::sin(angle) * (shape.m_positions[i][0] - x) + std::cos(angle) * (shape.m_positions[i][1] - y);
			CHECK(std::abs(dy - std::sqrt(.125f) * std::sin(target)) < 1e-5f);
		}
	}
	const auto live = snapshot_figure(shapes, {});
	CHECK(live && live->m_drawn.size() == 1 && live->m_drawn.front()->m_arms == shape.m_arms);
}

TEST(preview_arms_use_mod_weights_with_compact_original) {
	auto mesh = original();
	mesh.m_skin.clear();
	mesh.m_vertex_count = 0;
	s_figure_shape shape;
	shape.m_positions.resize(2);
	const auto renderer = renderer_of();
	const s_blend_vertex blends[]{ { { 1, 2, 1 }, { 2, 6, 0, -1 } }, { { 2, 2 }, { 0, 4 } } };
	bind_preview_arms(shape, renderer, mesh, blends);
	CHECK(shape.m_arms.size() == 2);
	if (shape.m_arms.size() == 2) {
		CHECK(shape.m_arms[0][0] == .25f && shape.m_arms[0][2] == .75f);
		CHECK(shape.m_arms[1][0] == -.25f && shape.m_arms[1][2] == .5f);
	}
	bind_preview_arms(shape, renderer, mesh, std::span(blends).first(1));
	CHECK(shape.m_arms.empty());
}

TEST(preview_arms_unsupported_stays_original) {
	const auto renderer = renderer_of();
	s_figure_shape shape;
	shape.m_positions.resize(3);
	for (const auto& invalid : { s_renderer{}, renderer_of("Bip001 L UpperArm"), renderer_of("Finger", 10), renderer_of("Finger", 99),
		renderer_of("Finger", 6), renderer_of("Finger", 2, 2), renderer_of("Finger", 2, 3, true) }) {
		CHECK(invalid.m_arm_rig.m_sides.empty());
		bind_preview_arms(shape, invalid, original());
		CHECK(shape.m_arms.empty());
	}
	const auto reject = [&](auto change) {
		auto mesh = original();
		change(mesh);
		shape.m_arms.resize(3);
		bind_preview_arms(shape, renderer, mesh);
		CHECK(shape.m_arms.empty());
	};
	reject([](auto& m) { m.m_skin.clear(); });
	reject([](auto& m) { m.m_bone_hashes.pop_back(); });
	reject([](auto& m) { m.m_bind_poses.pop_back(); });
	reject([](auto& m) { m.m_bind_poses[2][1] = 0; });
	reject([](auto& m) { m.m_bind_poses[1][13] = 1; });
	reject([](auto& m) { m.m_bind_poses[2][3] = std::numeric_limits<float>::infinity(); });
	reject([](auto& m) { m.m_bind_poses[2] = { 0, 3, 0, 0, -2, 0, 0, 0, 0, 0, 4, 0, 3, .75f, 0, 1 }; }); // transposed
	reject([](auto& m) { m.m_bind_poses[7] = m.m_bind_poses[2]; });
	reject([](auto& m) { m.m_bind_poses[1] = bind_at(.125f, 1.25f); });
	reject([](auto& m) { m.m_skin.back().m_bones[0] = -1; });
	reject([](auto& m) { m.m_skin.back().m_bones[0] = 9; });
	reject([](auto& m) { m.m_skin.back().m_weights[0] = std::numeric_limits<float>::quiet_NaN(); });
	reject([](auto& m) { m.m_skin.back().m_weights[0] = -1; });
	reject([](auto& m) { m.m_skin.back().m_weights[0] = 0; });
	reject([](auto& m) { m.m_skin[1].m_bones[0] = 3; });
}

TEST(preview_arms_partial_palettes_follow_body_transforms) {
	auto file = skeleton("Finger", 2, 3, false);
	palette(file, 11, { 14, 1 }); // helper and spine, no joint in this palette
	palette(file, 12, { 5 });     // below the hand
	palette(file, 13, { 1, 9, 14 });
	palette(file, 17, { 1, 16 });
	palette(file, 1, { 1, 7, 2, 5, 8, 4, 3, 6, 9 });
	s_prefab prefab;
	prefab.m_renderers = read_renderers(file);
	const auto* shell = prefab.find("Shell");
	const auto* fur = prefab.find("Fur");
	const auto* cloth = prefab.find("Cloth01");
	const auto* unrelated = prefab.find("Unrelated");
	CHECK(shell && fur && cloth && unrelated && prefab.find("Body"));
	if (!shell || !fur || !cloth || !unrelated)
		return;
	CHECK(unrelated->m_arm_rig.m_sides.empty());
	s_mesh mesh;
	mesh.m_bind_poses = { bind_at(-.4f, 1.35f), bind_at(0, 0) };
	mesh.m_bone_hashes.resize(2);
	mesh.m_vertex_count = 1;
	mesh.m_skin = { { { .75f, .25f }, { 0, 1 } } };
	s_figure_shape shape;
	shape.m_positions = { { .4f, 1.35f, 0.f } };
	bind_preview_arms(shape, *shell, mesh);
	CHECK(shape.m_arms.empty());
	auto body = original();
	// an A pose with a different shoulder width, slope and height from the regular fixture
	body.m_bind_poses[2] = bind_at(-.12f, 1.42f);
	body.m_bind_poses[7] = bind_at(.12f, 1.42f);
	body.m_bind_poses[6] = bind_at(-.25f, 1.23f);
	body.m_bind_poses[1] = bind_at(.25f, 1.23f);
	body.m_bind_poses[5] = bind_at(-.39f, 1.03f);
	body.m_bind_poses[4] = bind_at(.39f, 1.03f);
	body.m_skin.clear();
	body.m_vertex_count = 0;
	share_body_arms(prefab, body);
	bind_preview_arms(shape, *shell, mesh);
	CHECK(shape.m_arms.size() == 1 && std::abs(shape.m_arms[0][0] - .12f) < 1e-6f && shape.m_arms[0][1] == 1.42f && shape.m_arms[0][2] == .75f);
	mesh.m_bind_poses[0][13] = 1;
	bind_preview_arms(shape, *shell, mesh);
	CHECK(shape.m_arms.empty());
	mesh.m_bind_poses = { bind_at(-.8f, 1) };
	mesh.m_bone_hashes.resize(1);
	mesh.m_skin = { { { 1 }, { 0 } } };
	bind_preview_arms(shape, *fur, mesh);
	CHECK(shape.m_arms.size() == 1 && std::abs(shape.m_arms[0][0] - .12f) < 1e-6f && shape.m_arms[0][2] == 1.f);
	mesh.m_bind_poses = { bind_at(0, 0), bind_at(.4f, 1.35f), bind_at(-.4f, 1.35f) };
	mesh.m_bone_hashes.resize(3);
	shape.m_positions.push_back({ -.4f, 1.35f, 0.f });
	s_blend_vertex blends[]{ { { 3, 1 }, { 2, 0 } }, { { 2 }, { 1 } } };
	bind_preview_arms(shape, *cloth, mesh, blends);
	CHECK(shape.m_arms.size() == 2 && std::abs(shape.m_arms[0][0] - .12f) < 1e-6f && shape.m_arms[0][2] == .75f && std::abs(shape.m_arms[1][0] + .12f) < 1e-6f);
	CHECK(shape.m_arms.size() == 2 && std::abs(shape.m_arms[1][3] - std::atan2(-.19f, .13f)) < 1e-5f);
	blends[0].m_bones[1] = 1;
	bind_preview_arms(shape, *cloth, mesh, blends);
	CHECK(shape.m_arms.empty()); // both arms on the same vertex
	blends[0].m_bones[1] = 0;
	body.m_bind_poses[2][1] = 0;
	share_body_arms(prefab, body);
	bind_preview_arms(shape, *cloth, mesh, blends);
	CHECK(shape.m_arms.empty()); // no stale rest pose after a singular Body bind
}
