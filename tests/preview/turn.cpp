// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/page.h"

#include <cstdio>

using namespace std::chrono_literals;

#define check(test) do { if (!(test)) { std::printf("FAIL turn: %s\n", #test); return 1; } } while (false)

int main() {
	s_preview_turn turn;
	const s_preview_turn::clock::time_point start{};
	int changes = 0;
	for (int ms = 0; ms <= 1000; ms += 5) {
		const float previous = turn.m_yaw;
		const float after = turn.advance(start + std::chrono::milliseconds(ms), false, 0.f, 0.f);
		check(after >= 0.f && after <= 1.f / 60.f);
		if (turn.m_yaw != previous)
			++changes;
	}
	check(changes == 60 && turn.m_yaw == 15.f);
	turn.advance(start + 1010ms, true, 100.f, 100.f);
	check(turn.m_yaw == 15.f);
	check(turn.advance(start + 1020ms, true, -660.f, 100.f) < 0.f);
	check(std::abs(turn.m_yaw + 21.f) < .001f && turn.m_pitch == -35.f);
	const float yaw = turn.m_yaw;
	check(turn.advance(start + 1030ms, false, 0.f, 0.f) == 2.5f);
	turn.advance(start + 3530ms, false, 0.f, 0.f);
	check(turn.m_yaw == yaw);
	turn.advance(start + 3550ms, false, 0.f, 0.f);
	check(turn.m_yaw == yaw + .25f);
	turn.pause();
	turn.advance(start + 120s, false, 0.f, 0.f);
	check(turn.m_yaw == yaw + .25f);
	for (int i = 1; i <= 600; ++i) {
		turn.advance(start + 120s + std::chrono::seconds(i), false, 0.f, 0.f);
		check(std::abs(turn.m_yaw) <= 180.f);
	}
	const float before_cover = turn.m_yaw;
	for (int i = 1; i <= 10; ++i) {
		const float recheck = turn.advance(start + 720s + std::chrono::seconds(i), false, 0.f, 0.f, true);
		check(recheck >= .05f && recheck <= .25f);
		check(turn.m_yaw == before_cover);
	}
	check(turn.advance(start + 731s, false, 0.f, 0.f) > 0.f);
	check(turn.m_yaw == before_cover);
	turn.advance(start + 731s + 20ms, false, 0.f, 0.f);
	check(turn.m_yaw != before_cover);
	std::printf("PASS turn: %d distinct steps at 15 degrees/s, pause, drag, wrap, cover and resume\n", changes);
	check(turn.resolution(740.f, 1.5f) * 1.5f <= 320.f);
	turn.m_playing = false;
	check(turn.resolution(740.f, 1.5f) == 512.f);
	const float stopped = turn.m_yaw;
	check(turn.advance(start + 1000s, false, 0.f, 0.f) < 0.f && turn.m_yaw == stopped);
	turn.advance(start + 1001s, true, 0.f, 0.f);
	turn.advance(start + 1002s, true, 10.f, -25.f);
	check(turn.advance(start + 1003s, false, 0.f, 0.f) < 0.f);
	check(turn.m_yaw != stopped && turn.m_pitch == -25.f);
	check(turn.resolution(500.f, 1.f) == 500.f);
	const float turned = turn.m_yaw;
	turn.m_pan = true;
	turn.advance(start + 1004s, true, 0.f, 0.f);
	turn.advance(start + 1005s, true, 50.f, -25.f, false, 500.f);
	check(turn.m_offset.m_x == .1f && turn.m_offset.m_y == -.05f);
	check(turn.m_pitch == -25.f && turn.m_yaw == turned);
	turn.zoom(500);
	check(turn.m_zoom == 400 && turn.resolution(400.f, 2.f) == 384.f);
	turn.move(100.f, -100.f);
	check(turn.m_offset.m_x < 2.f && turn.m_offset.m_y > -2.f);
	turn.zoom(-500);
	check(turn.m_zoom == 50 && turn.m_offset.m_x < .25f && turn.m_offset.m_y > -.25f);
	turn.reset();
	check(!turn.m_playing && !turn.m_dragging && turn.m_yaw == 0.f && turn.m_pitch == 0.f && turn.m_zoom == 100);
	check(turn.m_offset.m_x == 0.f && turn.m_offset.m_y == 0.f);
	std::puts("PASS controls: pause, manual drag, pan, zoom limits and reset");

	rt_meshtool::s_manifest saved;
	rt_meshtool::s_inspection mod;
	check(!linked_options(saved, mod));
	mod.m_character_id = saved.m_character_id = "sample";
	mod.m_outfit_id = saved.m_outfit_id = "default";
	check(linked_options(saved, mod).value().empty());
	saved.m_variants = { { "Jacket", "Off" }, { "Belt", "On" } };
	mod.m_variants = { { "Belt", { "On", "Off" } }, { "Jacket", { "On", "Off" } } };
	const auto matched = linked_options(saved, mod);
	check(matched && *matched == std::vector<int>({ 0, 1 }));
	mod.m_character_id = "different";
	check(!linked_options(saved, mod));
	mod.m_character_id = saved.m_character_id;
	mod.m_outfit_id = "other";
	check(!linked_options(saved, mod));
	mod.m_outfit_id = saved.m_outfit_id;
	mod.m_variants[0].m_name = "Jacket";
	check(!linked_options(saved, mod));
	mod.m_variants[0].m_name = "Belt";
	mod.m_variants[0].m_options = { "on", "Off" };
	check(!linked_options(saved, mod));
	mod.m_variants[0].m_options = { "On", "On" };
	check(!linked_options(saved, mod));
	mod.m_variants.pop_back();
	check(!linked_options(saved, mod));
	std::puts("PASS old model: matching saved choices without positional or ambiguous guesses");

	mod.m_variants = {
		{ "Wardrobe", { "Day", "Swim", "Formal" } },
		{ "Belt", { "On", "Off" }, 1, 1, 0b011 },
		{ "Jacket", { "On", "Off" }, 0, 2, 0b100 },
		{ "Hair", { "Short", "Long" } }
	};
	saved.m_variants = { { "Jacket", "Off" }, { "Hair", "Long" }, { "Wardrobe", "Formal" } };
	const auto formal = linked_options(saved, mod);
	check(formal && *formal == std::vector<int>({ 2, 1, 1, 1 }));
	saved.m_variants.emplace_back("Belt", "On");
	check(!linked_options(saved, mod));
	saved.m_variants.back() = { "Unknown", "On" };
	check(!linked_options(saved, mod));
	saved.m_variants.back() = { "Jacket", "On" };
	check(!linked_options(saved, mod));

	saved.m_variants = { { "Wardrobe", "Swim" }, { "Hair", "Short" } };
	check(!linked_options(saved, mod));
	saved.m_variants.back() = { "Belt", "On" };
	check(!linked_options(saved, mod));
	saved.m_variants.emplace_back("Hair", "Short");
	const auto swim = linked_options(saved, mod);
	check(swim && *swim == std::vector<int>({ 1, 0, 0, 0 }));
	mod.m_variants[2].m_default = 2;
	check(!linked_options(saved, mod));
	mod.m_variants[2].m_default = 0;
	mod.m_variants[2].m_parent_distance = 3;
	check(!linked_options(saved, mod));
	std::puts("PASS wardrobe: only applicable saved choices, hidden defaults and invalid links");
	return 0;
}
