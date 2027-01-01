// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/page.h"
#include "app/window.h"
#include "app/layers.h"

#include <cstdio>

using namespace std::chrono_literals;

#define check(test) do { if (!(test)) { std::printf("FAIL turn: %s\n", #test); return 1; } } while (false)

static int layer_checks() {
	using namespace rt_meshtool;
	s_inspection found;
	found.m_variants = {
		{ "Wardrobe", { "Day", "Swim", "Formal" } },
		{ "Belt", { "On", "Off" }, 0, 1, 0b011 },
		{ "Jacket", { "On", "Off" }, 0, 2, 0b100 },
		{ "Pin", { "Gold", "Silver" }, 0, 1, 0b001 },
		{ "Accessories", { "A", "B", "C", "D", "E", "F", "G", "H" } },
		{ "Bad link", { "On", "Off" }, 0, 6, 1 },
		{ "Empty", {} }
	};
	std::vector<int> options{ 0, 1, 0, 1, 7, 1, 0 };
	check(visible_layers(found, {}, true).empty());
	check(visible_layers(found, options, false) == std::vector<size_t>({ 0, 1, 4 }));
	check(visible_layers(found, options, true) == std::vector<size_t>({ 1, 4 }));
	options[0] = 2;
	const auto formal = visible_layers(found, options, true);
	check(formal == std::vector<size_t>({ 2, 3, 4 }));
	const auto before = options;
	const auto count = found.m_variants[formal.back()].m_options.size();
	const int selected = options[formal.back()];
	check(layer_page(count, 3, selected, 0) == 6);
	check(layer_page(count, 3, selected, 1) == 0);
	check(layer_page(count, 3, selected, 4) == 3);
	check(layer_page(count, 5, selected, 4) == 0);
	check(layer_page(count, 5, selected, 0) == 5);
	check(layer_page(count, 8, selected, 0) == 0);
	check(options == before);
	options[4] = 0;
	check(visible_layers(found, options, true) == formal);
	options[2] = 1;
	check(visible_layers(found, options, true) == std::vector<size_t>({ 2, 4 }));
	options[0] = -1;
	check(visible_layers(found, options, true) == std::vector<size_t>({ 4 }));
	check(options == std::vector<int>({ -1, 1, 1, 1, 0, 1, 0 }));
	std::puts("PASS layers: original row indices, hidden parents and retained choices");

	check(layer_page(13, 6, 12, 0) == 12);
	check(layer_page(13, 6, 0, 13) == 12);
	check(layer_page(13, 6, 6, 14) == 6);
	check(layer_page(13, 6, 13, 0) == 0);
	check(layer_page(13, 6, -1, 0) == 0);
	check(layer_page(13, 0, 12, 0) == 0);
	check(layer_page(0, 6, 0, 0) == 0);
	std::puts("PASS strip: pinned browsing, follow selection, resizing and last page");
	return 0;
}

static int category_checks() {
	using namespace rt_meshtool;
	s_inspection found;
	found.m_variants = {
		{ "Wardrobe", { "Custom", "Frostveil", "Sapphire", "Aurora", "Swim A", "Swim B", "Honor A", "Honor B", "Honor C", "Honor D" } },
		{ "Upper", { "Full outfit", "Bikini top", "Off" }, 0, 1, 0x041 },
		{ "Skirt", { "Full", "Off" }, 0, 2, 0x041 },
		{ "Underwear", { "Original", "Sapphire bottom", "Off" }, 0, 3, 0x041 },
		{ "Sapphire top", { "On", "Off" }, 0, 4, 0x124 },
		{ "Sapphire bottom", { "On", "Off" }, 0, 5, 0x124 },
		{ "Arms & gloves", { "Gloves", "Bare" } }
	};
	for (int state = 0; state < 4; ++state) {
		const auto range = state_versions[state];
		for (int slot = range.m_first; slot < range.m_end; ++slot) {
			const auto category = [&](size_t i) { return layer_category(found, i, slot, range); };
			std::vector<std::string_view> names;
			for (size_t i = 1; i < found.m_variants.size(); ++i)
				if (const auto row = category(i); row.m_key == i)
					names.push_back(row.m_name);
			check(names == std::vector<std::string_view>({ "Top", "Skirt", "Bottom", "Arms & gloves" }));
			const bool sapphire = slot == 2 || slot == 5 || slot == 8 || state == 2;
			check(category(4).m_key == 1 && category(5).m_key == 3);
			check(category(1).m_part == (sapphire ? 4u : 1u) && category(3).m_part == (sapphire ? 5u : 3u));
			for (const auto row : { category(1), category(3) }) {
				check(row.m_paired);
				const int required = compatible_version(found, row.m_part, range);
				check(required == (state == 2 ? 5 : range.m_first + (sapphire ? 2 : 0)));
				check(found.m_variants[row.m_part].applies_to(static_cast<uint32_t>(slot)) == (slot == required));
			}
		}
	}
	std::vector<int> options{ 0, 1, 0, 1, 0, 0, 0 };
	const auto current = [&](size_t key) { return layer_category(found, key, options.front(), state_versions[0]); };
	const auto label = [&](size_t key) {
		const auto row = current(key);
		return row.option(found.m_variants[row.m_part].m_options[options[row.m_part]]);
	};
	check(label(1) == "Bikini top" && label(3) == "Sapphire bottom");
	options.front() = 2;
	check(label(1) == "Top on" && label(3) == "Bottom on");
	options[current(3).m_part] = 1;
	check(label(3) == "Bottom off");
	options.front() = 0;
	check(label(1) == "Bikini top" && label(3) == "Sapphire bottom" && options[5] == 1);
	found.m_variants[5].m_parent_mask = 0x041;
	check(current(4).m_key == 4 && current(1).m_name == "Upper" && current(3).m_name == "Underwear");
	std::puts("PASS categories: stable Top and Bottom, separate Skirt, version locks and retained choices");
	return 0;
}

static int look_checks() {
	using namespace rt_meshtool;
	s_inspection found;
	found.m_variants = {
		{ "Wardrobe", { "Custom", "Frostveil", "Sapphire", "Aurora", "Swim A", "Swim B", "Honor A", "Honor B", "Honor C", "Honor D" } },
		{ "Upper", { "Full", "Off" }, 0, 1, 0x041 },
		{ "Sapphire top", { "On", "Off" }, 0, 2, 0x124 },
		{ "Ears", { "On", "Off" } }
	};
	check(state_for(2, 1) == 1 && state_for(2, 0) == 0);
	check(state_for(4, 1) == 2 && state_for(5, 0) == 2 && state_for(9, 0) == 3);
	check(compatible_version(found, 2, state_versions[0]) == 2);
	check(compatible_version(found, 2, state_versions[1]) == 2);
	check(compatible_version(found, 2, state_versions[2]) == 5);
	check(compatible_version(found, 2, state_versions[3]) == 8);
	check(compatible_version(found, 1, state_versions[2]) == -1 && !state_versions[3].includes(10));
	s_layer_looks looks;
	const std::vector<int> initial{ 0, 1, 0, 1 };
	auto options = initial;
	looks.sync(options, 0, true);
	for (int i = 1; i < 4; ++i) {
		looks.prepare(i, found);
		check(!looks.enabled(i));
		looks.enable(i, true, options);
		check(looks.m_state == i);
	}
	looks.select(0, options);
	looks.current().remember(options);
	options.front() = 2;
	const auto normal = options;
	looks.select(1, options);
	check(options == std::vector<int>({ 0, 0, 0, 0 }));
	looks.current().remember(options);
	options.back() = 1;
	looks.select(2, options);
	check(options.front() == 4);
	options.front() = 5;
	looks.select(3, options);
	check(options.front() == 6);
	looks.select(0, options);
	check(options == normal && looks.current().m_original == initial);
	looks.current().undo(options);
	check(options == initial);
	looks.select(1, options);
	check(options.back() == 1);
	looks.current().undo(options);
	check(!options.back() && looks.current().m_undo.empty());
	looks.select(2, options);
	check(options.front() == 5);
	looks.sync({ 4, 1, 0, 0 }, 2, true);
	check(looks.current().m_original.front() == 4);
	looks.current().undo(options);
	check(options.front() == 5);
	std::puts("PASS editor: independent states, original look, compatible versions, hidden choices and undo");
	return 0;
}

static int state_checks() {
	using namespace rt_meshtool;
	s_inspection found;
	found.m_variants = {
		{ "Wardrobe", { "Custom", "Frostveil", "Sapphire", "Aurora", "Swim A", "Swim B", "Honor A", "Honor B", "Honor C", "Honor D" } },
		{ "Upper", { "On", "Off" }, 0, 1, 0x041 },
		{ "Sapphire top", { "On", "Off" }, 0, 2, 0x124 },
		{ "Pin", { "Gold", "Silver" }, 0, 1, 0b10 },
		{ "Ears", { "On", "Off" } },
		{ "Normal only", { "On", "Off" }, 0, 5, 0x004 },
		{ "Swim only", { "On", "Off" }, 0, 6, 0x020 }
	};
	const std::vector<int> normal{ 2, 1, 1, 1, 1, 1, 1 };
	const std::vector<uint32_t> saved{ 4, 0, 0, 0, 1, 0, 0 };
	auto options = normal;
	s_layer_looks looks;
	looks.sync(options, 0);
	looks.prepare(1, found);
	looks.prepare(2, found, saved);
	looks.prepare(3, found);
	check(looks.enabled(0) && !looks.enabled(1) && looks.enabled(2) && !looks.enabled(3));
	looks.enable(0, false, options);
	looks.enable(3, true, options);
	looks.select(1, options);
	looks.select(3, options);
	check(looks.enabled(0) && !looks.enabled(3) && looks.m_state == 0 && options == normal);
	check(!looks.copy_normal(found, options));
	looks.select(2, options);
	const auto before = options;
	check(before == std::vector<int>({ 4, 0, 0, 0, 1, 0, 0 }));
	check(looks.copy_normal(found, options));
	const auto swim = options;
	check(swim == std::vector<int>({ 5, 0, 1, 1, 1, 0, 0 }));
	check(!looks.copy_normal(found, options) && looks.current().m_undo.size() == 1);
	looks.enable(2, false, options);
	check(looks.m_state == 0 && options == normal && !looks.enabled(2));
	looks.prepare(2, found, saved);
	check(!looks.enabled(2));
	options.back() = 0;
	options[4] = 0;
	looks.enable(2, true, options);
	check(looks.m_state == 2 && options == swim && looks.current().m_original == before);
	looks.current().undo(options);
	check(options == before && looks.current().m_undo.empty());
	looks.enable(1, true, options);
	looks.enable(2, false, options);
	check(looks.m_state == 1 && !looks.enabled(2));
	check(looks.copy_normal(found, options) && options == std::vector<int>({ 2, 0, 1, 1, 0, 1, 0 }));
	check(looks.m_states[0].m_original == normal && looks.m_states[0].m_undo.empty());
	looks.sync(before, 2);
	check(looks.enabled(2) && looks.m_state == 2);
	std::puts("PASS states: restored tabs, unsupported and hidden states, retained edits and independent undo");

	for (int slot : { -1, 0, 1, 2, 3, 4, 10 }) {
		for (int state = 1; state <= 3; ++state) {
			s_layer_looks editor;
			auto source = normal;
			source.front() = slot;
			editor.sync(source, 0, true);
			editor.prepare(state, found);
			editor.enable(state, true, source);
			const auto original = source;
			const bool valid = slot >= 0 && slot <= 3 && (state != 2 || slot == 1 || slot == 2);
			check(editor.copy_normal(found, source) == valid);
			if (valid) {
				check(source.front() == slot + (state == 3 ? 6 : state == 2 ? 3 : 0));
				check(source[1] == (slot == 0) && source[2] == (slot == 2) && source[3] == (slot == 2) && source[4] == 1);
				check(editor.current().m_undo.size() == 1 && editor.current().m_original == original);
				editor.current().undo(source);
			}
			check(source == original && editor.current().m_undo.empty());
		}
	}
	std::puts("PASS Copy Normal: all version mappings, inapplicable parts, nested choices and invalid slots");
	return 0;
}

static int saved_state_checks() {
	using namespace rt_meshtool;
	s_inspection found;
	found.m_character_id = "anastasya";
	found.m_variants = {
		{ "Wardrobe", { "Everyday: Custom", "Everyday: Frostveil", "Everyday: Sapphire", "Everyday: Aurora",
			"Swim: Frostveil", "Swim: Sapphire", "Honor: Custom", "Honor: Frostveil", "Honor: Sapphire", "Honor: Aurora" } },
		{ "Upper", { "Full outfit", "Fur and sleeves off", "Cape off", "Sash off", "Bikini top", "Off" }, 0, 1, 0x41 },
		{ "Skirt", { "Full", "Narrow train", "Short", "Off" }, 0, 2, 0x41 },
		{ "Underwear", { "Original", "Ice Star", "Sapphire bottom", "Off" }, 0, 3, 0x41 },
		{ "Sapphire top", { "On", "Off" }, 0, 4, 0x124 },
		{ "Sapphire bottom", { "On", "Off" }, 0, 5, 0x124 },
		{ "Arms & gloves", { "Gloves and wraps", "Gloves only", "Wraps only", "Bare arms" }, 3, 6, 0x1f7 },
		{ "Stockings", { "With trim", "Plain", "Off" }, 2, 7, 0x1f7 },
		{ "Shoes", { "On", "Off" }, 1, 8, 0x1f7 },
		{ "Accessories", { "All", "Bow and jewelry", "Jewelry", "None", "Bow", "Crown and bow", "Crown", "Crown and jewelry" }, 3, 9, 0x1f7 },
		{ "Ears", { "On", "Off" } }
	};
	s_form form;
	auto& plan = form.m_wardrobe;
	plan.m_presets = {
		{ "full_kit", "Full Kit", { "combat", "honor" }, { 0, 2, 0, 0, 0, 0, 0, 2, 0, 3, 0 } },
		{ "swimming", "Swimming", { "swimming" }, { 0, 4, 3, 2, 0, 0, 3, 2, 1, 3, 0 } },
		{ "chilling", "Chilling", { "everyday" }, { 0, 0, 2, 1, 0, 0, 3, 2, 0, 3, 0 } }
	};
	plan.m_defaults = { { "combat", "full_kit" }, { "swimming", "swimming" }, { "honor", "@original" } };
	const auto saved = plan;
	const auto choices = [&](size_t i) {
		const auto& options = saved.m_presets[i].m_options;
		return std::vector<int>(options.begin(), options.end());
	};
	const auto combat = choices(0), swim = choices(1), normal = choices(2);
	auto& options = form.m_options;
	s_layer_looks looks;
	std::optional<s_layer_looks> before;
	s_preview_turn turn;
	const auto draw = [&] { looks.sync_wardrobe(found, form, true, before ? &*before : nullptr); };
	const auto next_frame = [&] {
		form.m_wardrobe_state = looks.m_state;
		looks.current().m_choices = options;
		draw();
	};
	form.m_wardrobe_state = 1;
	options = combat;
	draw();
	check(looks.m_state == 1 && looks.current().m_original == combat && looks.current().m_undo.empty());
	check(looks.enabled(0) && looks.enabled(1) && looks.enabled(2) && !looks.enabled(3));
	looks.select(0, options);
	check(options == normal && looks.current().m_original == normal);
	looks.select(2, options);
	next_frame();
	check(looks.m_state == 2 && options == swim && looks.current().m_original == swim);
	const auto range = looks.versions(options.front());
	check(range.m_first == 0 && range.m_end == 4 && compatible_version(found, 1, range) == 0);
	check(layer_category(found, 1, options.front(), range).m_part == 1 && layer_defaults(found, range).front() == 0);
	check(looks.copy_normal(found, options) && options == normal);
	looks.current().undo(options);
	check(options == swim);
	looks.current().remember(options);
	options.front() = 2;
	next_frame();
	check(looks.m_state == 2 && looks.versions(options.front()).m_first == 0 && looks.current().m_undo.size() == 1);
	looks.select(1, options);
	check(options == combat && looks.current().m_undo.empty());
	looks.select(2, options);
	check(options.front() == 2);
	looks.current().undo(options);
	check(options == swim && looks.current().m_undo.empty());

	// A preset edit opens its own saved tabs, not the previous working copy of Normal.
	looks.select(0, options);
	looks.current().remember(options);
	options[8] = 1;
	const auto manual = options;
	next_frame();
	for (int context : { 1, 2 }) {
		update_layer_edit(looks, before, turn, false, true);
		form.m_wardrobe_state = context;
		options = context == 1 ? combat : swim;
		draw();
		check(looks.m_state == context && looks.current().m_original == options && looks.current().m_undo.empty());
		check(looks.m_states[0].m_choices == normal && looks.m_states[2].m_choices == swim && !looks.enabled(3));
		looks.current().remember(options);
		options[6] = 1;
		next_frame();
		check(looks.m_state == context && options[6] == 1 && looks.current().m_undo.size() == 1);
		update_layer_edit(looks, before, turn, false, false);
		form.m_wardrobe_state = 0;
		options = manual;
		draw();
		check(looks.current().m_choices == manual && looks.current().m_undo.size() == 1);
	}
	looks.current().undo(options);
	check(options == normal && plan == saved);

	// Transformation defaults to Original even when a checked model is assigned.
	plan.m_defaults.erase("honor");
	looks = {};
	draw();
	check(!looks.enabled(3) && looks.m_states[1].m_choices == combat);
	form.m_wardrobe_state = 3;
	options = combat;
	looks = {};
	draw();
	check(looks.m_state == 3 && looks.enabled(3) && looks.current().m_original == combat);
	form.m_wardrobe_state = 0;
	options = normal;
	plan.m_defaults["honor"] = "swimming";
	looks = {};
	draw();
	check(!looks.enabled(3));
	plan.m_presets[1].m_contexts.push_back("honor");
	plan.m_presets[1].m_selected = false;
	looks = {};
	draw();
	check(!looks.enabled(3));
	plan = saved;

	// A pin beats row order, not an explicit active choice. Reject out-of-range saved indices.
	plan.m_presets[2].m_contexts.push_back("swimming");
	std::reverse(plan.m_presets.begin(), plan.m_presets.end());
	plan.m_defaults["honor"] = "full_kit";
	looks = {};
	draw();
	check(looks.m_states[2].m_choices == swim && looks.enabled(3) && looks.m_states[3].m_choices == combat);
	plan.m_presets[1].m_options.front() = 10;
	looks = {};
	draw();
	check(looks.m_states[2].m_choices == normal);
	form.m_wardrobe_state = 1;
	options.front() = 5;
	draw();
	check(looks.m_state == 1 && looks.versions(options.front()).m_first == 4 && !looks.copy_normal(found, options));
	looks.current().undo(options);
	check(options == combat && looks.versions(options.front()).m_first == 0);
	std::puts("PASS saved states: shared Custom source, pinned IDs, independent versions, original outfit and re-entering Edit");
	return 0;
}

static int edit_checks() {
	using namespace rt_meshtool;
	s_inspection found;
	found.m_variants = {
		{ "Wardrobe", { "Custom", "Frostveil", "Sapphire", "Aurora" } },
		{ "Shoes", { "On", "Off" } }
	};
	const std::vector<int> day{ 0, 0 }, custom{ 2, 1 }, combat{ 1, 0 };
	s_layer_looks looks;
	std::optional<s_layer_looks> before;
	s_preview_turn turn;
	looks.sync(day, 0);
	looks.sync(custom, 0);
	turn.zoom(25);
	update_layer_edit(looks, before, turn, false, true);
	check(before && looks.current().m_choices.empty());
	auto options = combat;
	looks.sync(options, 1);
	looks.seed_normal(*before);
	check(looks.current().m_undo.empty() && looks.m_states[0].m_undo.empty());
	check(looks.copy_normal(found, options) && options == custom);
	looks.current().undo(options);
	check(options == combat);
	looks.select(0, options);
	options[1] = 0;
	looks.select(1, options);
	// A working frame and a return to Edit must keep the original snapshot.
	update_layer_edit(looks, before, turn, false, true);
	check(before && looks.m_state == 1);
	looks.seed_normal(*before);
	check(looks.copy_normal(found, options) && options == std::vector<int>({ 2, 0 }));
	turn.zoom(50);
	update_layer_edit(looks, before, turn, false, false);
	looks.sync(custom, 0);
	check(!before && turn.m_zoom == 125 && !looks.enabled(1));
	check(looks.current().m_original == day && looks.current().m_undo.size() == 1 && looks.current().m_undo.back() == day);

	// A new serial can arrive with Edit already on screen. Cancel returns to a clean source.
	update_layer_edit(looks, before, turn, false, true);
	looks.sync(custom, 0);
	update_layer_edit(looks, before, turn, true, true);
	check(before && before->current().m_choices.empty() && looks.current().m_choices.empty());
	options = day;
	looks.sync(options, 0);
	looks.prepare(1, found);
	looks.enable(1, true, options);
	looks.current().remember(options);
	options[1] = 1;
	looks.current().m_choices = options;
	update_layer_edit(looks, before, turn, false, false);
	looks.sync(day, 0);
	looks.prepare(1, found);
	check(!before && !looks.enabled(1) && looks.m_states[1].m_undo.empty() && looks.m_states[1].m_choices == day);
	check(looks.current().m_original == day && looks.current().m_undo.empty());
	std::puts("PASS Edit: live Normal copy, working frames, source changes and clean Cancel");
	return 0;
}

static int drag_checks() {
	const s_preview_turn::clock::time_point start{};
	for (float direction : { -1.f, 1.f }) {
		s_preview_turn turn;
		turn.advance(start, true, 0.f, 0.f);
		turn.drag(0.f, direction * 25.f, 500.f, false);
		check(turn.m_pitch == direction * 10.f && turn.m_yaw == 0.f);
		turn.drag(0.f, direction * 100.f, 500.f, false);
		check(turn.m_pitch == direction * 35.f);
		check(turn.advance(start + 20ms, false, 0.f, 0.f) == 2.5f);
		check(!turn.m_dragging && turn.m_pitch == direction * 35.f);

		turn.drag(50.f, direction * 25.f, 500.f, true);
		check(turn.m_offset.m_x == .1f && turn.m_offset.m_y == direction * .05f);
		check(turn.m_pitch == direction * 35.f && turn.m_yaw == 0.f);
	}
	std::puts("PASS drag: up and down orbit, pitch limits, release and right-button pan");
	return 0;
}

static int canvas_checks() {
	s_preview_turn source, saved;
	const s_preview_turn::clock::time_point start{};
	const auto finish = [&] {
		source.end_frame(true);
		saved.end_frame(true);
	};
	saved.advance(start, false, 0.f, 0.f);
	finish();
	check(saved.m_last && !source.m_last);
	// Edit reuses the source while the library model stays selected.
	source.advance(start + 20ms, false, 0.f, 0.f);
	finish();
	check(source.m_last && !saved.m_last);
	source.advance(start + 40ms, false, 0.f, 0.f);
	finish();
	check(source.m_yaw > 0.f);
	for (int button : { 0, 1 }) {
		source.m_pointer = button;
		source.advance(start + 60ms + button * 20ms, true, 0.f, 0.f);
		finish();
		check(source.m_pointer == button && source.m_dragging);
	}
	finish();
	check(source.m_pointer == -1 && !source.m_dragging && !source.m_last);
	std::puts("PASS canvas: only the active camera keeps capture and rotation time");
	return 0;
}

static int preference_checks() {
	using namespace rt_meshtool;
	s_window_options options;
	s_status status;
	status.m_scripts = { std::filesystem::current_path().root_path() / "fixture", folder_state::good };
	check(options.uses_settings(status.m_scripts));
	options.m_snapshot = true;
	check(!options.uses_settings(status.m_scripts));
	options.m_snapshot = false;
	options.m_instead = [](fgui::c_ui_context&, s_status&, s_form&) { return false; };
	check(!options.uses_settings(status.m_scripts));
	options.m_instead = {};
	check(!options.uses_settings({ "relative", folder_state::good }));
	check(!options.uses_settings({ status.m_scripts.m_path, folder_state::wrong }));
	std::puts("PASS settings: no snapshot, demo, relative or unconfirmed settings storage");

	status.m_games.resize(2);
	status.m_games.back().m_id = game_id::silver_palace;
	status.m_game = 1;
	status.m_models.resize(2);
	status.m_models[0].m_model.m_folder = "library/other/frost";
	status.m_models[1].m_model.m_folder = "library/hero/frost";
	for (auto& row : status.m_models)
		row.m_model.m_manifest.m_game_id = game_id::silver_palace;
	const auto& selected = status.m_models[1].m_model;
	check(studio_model_key(selected.m_folder) == "hero/frost");
	check(studio_model_key(std::filesystem::path(u8"library/hero/雪")) == "hero/雪");
	s_studio_settings settings;
	settings.m_game = game_id::silver_palace;
	settings.m_model = "hero/frost";
	s_preview_turn saved;
	saved.face(turned_front);
	saved.m_playing = false;
	saved.zoom(75);
	saved.drag(40.f, -25.f, 300.f, false);
	saved.move(.12f, -.2f);
	saved.m_pose = 2;
	saved.save_camera(settings);
	const s_studio_restore initial{ settings, status.m_scripts.m_path, true };
	auto pending = initial;
	status.m_refreshing_models = true;
	check(!pending.take(status) && pending.m_pending);
	status.m_refreshing_models = false;
	check(pending.take(status) == &selected && !pending.take(status));
	s_status retry;
	retry.m_scripts = status.m_scripts;
	retry.m_games = status.m_games;
	retry.m_game = status.m_game;
	retry.m_models_message.m_text = "Busy";
	pending = initial;
	check(!pending.take(retry) && pending.m_pending);
	check(pending.take(status) == &selected);
	s_preview_turn turn;
	turn.face(turned_front);
	pending.apply(turn);
	check(turn.m_yaw == saved.m_yaw && turn.m_pitch == saved.m_pitch && turn.m_zoom == 175 && !turn.m_playing);
	check(turn.m_offset.m_x == .12f && turn.m_offset.m_y == -.2f && turn.m_pose == 0);
	turn.reset();
	check(turn.m_yaw == turned_front);
	pending = initial;
	pending.m_settings.m_model = "../hero/frost";
	check(!pending.take(status));
	pending = initial;
	status.m_game = 0;
	check(!pending.take(status));
	status.m_game = 1;
	check(!pending.take(status));
	pending = initial;
	status.m_mod_state = mod_state::reading;
	check(!pending.take(status));
	status.m_mod_state = mod_state::none;
	check(!pending.take(status));
	pending = initial;
	status.m_scripts.m_path /= "another";
	check(!pending.take(status));
	std::puts("PASS restore: deferred exact library selection, camera round trip, source and game changes win");
	return 0;
}

static int presentation_checks() {
	const s_layer_layout normal(1120.f), compact(680.f);
	check(normal.m_stage >= 560.f && compact.m_stage >= 310.f && compact.m_options >= 140.f);
	s_preview_turn turn;
	turn.m_accelerated = true;
	const s_preview_turn::clock::time_point start{};
	check(turn.advance(start, false, 0.f, 0.f) == 0.f);
	for (int i = 1; i <= 200; ++i) {
		const auto before = turn.m_yaw;
		check(turn.advance(start + i * 5ms, false, 0.f, 0.f) == 0.f && turn.m_yaw > before);
	}
	check(std::abs(turn.m_yaw - 15.f) < .001f);
	turn.m_pose = 1;
	turn.reset();
	check(turn.m_pose == 1);
	turn.m_playing = false;
	check(turn.advance(start + 2s, false, 0.f, 0.f) < 0.f);
	turn.m_playing = true;
	turn.m_accelerated = false;
	check(turn.advance(start + 2s + 5ms, false, 0.f, 0.f) > 0.f && turn.m_yaw == 0.f);
	std::puts("PASS preview: usable stage, display-paced motion, persistent pose, rest and CPU cadence");
	return 0;
}

int main() {
	if (preference_checks() || presentation_checks() || drag_checks())
		return 1;
	if (category_checks() || look_checks() || state_checks() || saved_state_checks() || edit_checks() || canvas_checks())
		return 1;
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
	check(std::abs(turn.m_yaw + 21.f) < .001f && turn.m_pitch == 35.f);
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
	turn.m_playing = false;
	check(turn.resolution(740.f, 1.5f) == 512.f);
	const float stopped = turn.m_yaw;
	check(turn.advance(start + 1000s, false, 0.f, 0.f) < 0.f && turn.m_yaw == stopped);
	turn.advance(start + 1001s, true, 0.f, 0.f);
	turn.advance(start + 1002s, true, 10.f, -25.f);
	check(turn.advance(start + 1003s, false, 0.f, 0.f) < 0.f);
	check(turn.m_yaw != stopped && turn.m_pitch == 25.f);
	check(turn.resolution(500.f, 1.f) == 500.f);
	const float turned = turn.m_yaw;
	turn.m_pan = true;
	turn.advance(start + 1004s, true, 0.f, 0.f);
	turn.advance(start + 1005s, true, 50.f, -25.f, false, 500.f);
	check(turn.m_offset.m_x == .1f && turn.m_offset.m_y == -.05f);
	check(turn.m_pitch == 25.f && turn.m_yaw == turned);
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

	s_preview_turn camera;
	camera.wheel(.5f);
	camera.wheel(.5f);
	check(camera.m_zoom == 125);
	camera.drag(25.f, 50.f, 500.f, true);
	check(camera.m_offset.m_x == .05f && camera.m_offset.m_y == .1f && camera.m_yaw == 0.f && !camera.m_turned);
	camera.drag(25.f, 50.f, 500.f, false);
	check(std::abs(camera.m_yaw - 15.f) < .001f && camera.m_pitch == 20.f && camera.m_turned);
	check(camera.m_offset.m_x == .05f && camera.m_offset.m_y == .1f);
	camera.m_pointer = 1;
	camera.pause();
	check(camera.m_pointer == -1 && !camera.m_dragging);
	rt_meshtool::s_layer_looks views;
	std::vector<int> version{ 0 };
	views.sync(version, 0);
	views.sync({ 4 }, 2);
	version.front() = 4;
	camera.m_pose = 2;
	camera.switch_view(views, 0);
	check(camera.m_pose == 2);
	check(camera.m_zoom == 125);
	camera.reset();
	camera.m_playing = false;
	camera.m_pointer = 0;
	views.enable(2, false, version);
	camera.switch_view(views, 2);
	check(camera.m_pointer == -1 && camera.m_playing && camera.m_zoom == 125 && camera.m_turned);
	check(std::abs(camera.m_yaw - 15.f) < .001f && camera.m_pitch == 20.f);
	check(camera.m_offset.m_x == .05f && camera.m_offset.m_y == .1f);
	views.enable(2, true, version);
	camera.switch_view(views, 0);
	check(camera.m_pose == 2);
	check(!camera.m_playing && camera.m_zoom == 100 && camera.m_yaw == 0.f && camera.m_pitch == 0.f);
	std::puts("PASS camera: fractional wheel, separate gestures and per-state views");

	s_preview_turn faced;
	faced.face(turned_front);
	check(faced.m_yaw == turned_front && faced.m_pitch == 0.f);
	faced.advance(start, false, 0.f, 0.f);
	faced.advance(start + 20ms, false, 0.f, 0.f);
	check(faced.m_yaw > turned_front);
	faced.reset();
	check(faced.m_yaw == turned_front);
	std::puts("PASS front: begins there, turns on and comes back to it");

	for (const int zoom : { 100, 200 }) {
		s_preview_turn preview;
		preview.zoom(zoom - 100);
		const float side = zoom == 100 ? 360.f : 180.f;
		const auto full_resolution = [&] {
			for (const float scale : { 1.f, 1.5f, 2.f }) {
				const float fitted = preview.resolution(side, scale);
				const float capped = preview.resolution(zoom == 100 ? 800.f : 400.f, scale) * scale;
				if (fitted != 360.f || capped != 768.f) {
					std::printf("zoom %d%%, scale %.1f: fitted %.1f (expected 360), capped %.1f px (expected 768)\n", zoom, scale, fitted, capped);
					return false;
				}
			}
			return true;
		};
		preview.advance(start, false, 0.f, 0.f);
		preview.advance(start + 20ms, false, 0.f, 0.f);
		check(preview.m_yaw != 0.f && full_resolution());
		preview.m_playing = false;
		preview.advance(start + 40ms, false, 0.f, 0.f);
		check(full_resolution());
		preview.advance(start + 60ms, true, 0.f, 0.f);
		preview.advance(start + 80ms, true, 10.f, -25.f);
		check(preview.m_dragging && preview.m_pitch != 0.f && full_resolution());
	}
	std::puts("PASS resolution: auto, pause and manual rotation at both zoom levels and all three DPI scales");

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
	return layer_checks();
}
