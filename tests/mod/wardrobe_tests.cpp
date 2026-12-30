// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/mod/mod.h"

#include <algorithm>
#include <array>
#include <string>

#include "mod/made_mod.h"
#include "test.h"

using namespace rt_meshtool;

namespace {
	std::string wardrobe_ini() {
		std::string constants = "[Constants]\nglobal $active\nglobal $seen\nglobal $swimming\nglobal $powerSeen\n"
			"global $powered\nglobal $context\nglobal $slot\nglobal $look = 1\nglobal $guideMode\n"
			"global $stock\nglobal $shoes\nglobal $showAccess\nglobal $showArms\nglobal $top\nglobal $showSkirt\nglobal $bottom\n";
		std::string keys;
		const auto cycle = [&](const std::string& name, int initial, const char* values) {
			constants += "global persist $" + name + " = " + std::to_string(initial) + "\n";
			keys += "[Key" + name + "]\ntype = cycle\n$" + name + " = " + values + "\n";
		};
		cycle("daySlot", 1, "1,2,3,4");
		cycle("swimSlot", 5, "5,6");
		cycle("honorSlot", 7, "7,8,9,10,11");
		cycle("ears", 1, "0,1");

		std::string list = "[Present]\nrun = CommandListMade\n[CommandListMade]\n$powered = 0\n"
			"$slot = $daySlot\n$context = 0\nif $swimming\n$slot = $swimSlot\n$context = 1\nendif\n"
			"if $seen && $powerSeen\n$slot = $honorSlot\n$context = 2\nendif\n$look = $slot\n";
		for (const int slot : { 1, 2, 3, 5, 6, 7, 8, 9 }) {
			const auto number = std::to_string(slot);
			list += "if $slot == " + number + "\n";
			const auto layer = [&](const std::string& field, const std::string& output, int initial, const char* values) {
				const auto name = "w" + number + field;
				cycle(name, initial, values);
				list += "$" + output + " = $" + name + "\n";
			};
			layer("Stock", "stock", 2, "0,1,2");
			layer("Shoes", "shoes", 0, "0,1");
			layer("Access", "showAccess", 3, "0,1,2,3,4,5,6,7");
			layer("Arms", "showArms", 3, "0,1,2,3");
			if (slot == 1 || slot == 7) {
				layer("Top", "top", 0, "0,1,2,3,6,7");
				layer("Skirt", "showSkirt", 0, "0,1,2,3");
				layer("Bottom", "bottom", 3, "3,4,5,6");
			} else if (slot % 3 == 0) {
				layer("Top", "top", 7, "6,7");
				layer("Bottom", "bottom", 6, "4,6");
			}
			list += "endif\n";
		}
		list += "$guideMode = 0\n$look = 0\n"; // the guide must not change the snapshot
		const auto mesh = made::ini();
		return constants + keys + list + made::replaced(mesh.substr(mesh.find("[TextureOverrideMadePosition]")), "$jacket == 1",
			"$ears && (($look == 1 && $top == 0) || ($look == 6 && $top == 7) || ($look == 7 && $top == 1))");
	}

	std::string layers_ini() {
		const auto base = wardrobe_ini();
		auto ini = made::replaced(base.substr(0, base.find("[TextureOverrideMadePosition]")), "[Constants]",
			"[Constants]\nglobal $original\nglobal $showUpper\nglobal $bow\nglobal $height_active");
		ini = made::replaced(ini, "$guideMode = 0", "$showUpper = $top\n$bow = $showAccess == 0 || $showAccess == 1 || $showAccess == 4 || $showAccess == 5\n$guideMode = 0");
		const auto mesh = [&](const std::string& name, const std::string& digit) {
			const auto start = "[TextureOverrideMadeLayer" + name;
			ini += start + "Position]\nhash = " + digit + "1111111\nvb0 = ResourceMadePosition\n" +
				start + "Blend]\nhash = " + digit + "2222222\nvb1 = ResourceMadeBlend\nhandling = skip\ndraw = 8, 0\n" +
				start + "Texcoord]\nhash = " + digit + "3333333\nvb1 = ResourceMadeTexcoord\n" +
				start + "A]\nhash = " + digit + "4444444\nmatch_first_index = 0\nhandling = skip\nib = ResourceMadeHeadIB\n"
				"ps-t0 = ResourceMadeHeadDiffuse\ndrawindexed = 6, 0, 0\n";
		};
		mesh("Body", "a");
		mesh("Dress", "b");
		const std::string gate = "$original == 0 && $look < 7 && ";
		const auto layer = [&](const std::string& name, const char* hash, int first, const std::string& skip, const char* height) {
			ini += "[TextureOverrideMadeLayer" + name + "]\nhash = " + hash + "\nmatch_first_index = " + std::to_string(first) +
				"\n$seen = 1\n$height_active = 1\nif " + gate + skip + "\nhandling = skip\nendif\nif " + gate +
				"$shoes == 0 && " + height + "\nrun = CommandListMadeBarefootHeight\nendif\npost z169 = 0\n";
		};
		layer("FurA", "abc00001", 0, "$showUpper > 0", "$showUpper == 0");
		layer("CapeA", "abc00002", 0, "$showUpper >= 2", "$showUpper < 2");
		layer("RibbonA", "abc00003", 0, "$bow == 0", "$bow == 1");
		layer("InnerDressB", "abc00004", 882, "$showSkirt > 0", "$showSkirt == 0");
		layer("InnerDressA", "abc00004", 0, "$showSkirt > 0 || " + gate + "$showUpper == 6", "$showSkirt == 0");
		ini += "[CommandListMadeBarefootHeight]\nz169 = 1\n";
		return ini + base.substr(base.find("[ResourceMadePosition]"));
	}
}

TEST(mod_wardrobe) {
	const auto offline_warning = [](const std::vector<s_problem>& problems) {
		return problems.size() == 1 && !problems[0].m_blocks && problems[0].m_kind == problem_kind::not_supported &&
			problems[0].m_detail.find("cannot switch automatically offline") != std::string::npos;
	};
	made::write_files(work);
	made::write(work / "made.ini", wardrobe_ini());
	constexpr std::array<uint32_t, 11> defaults{ 0, 0, 0, 0, 0, 0, 3, 2, 1, 3, 0 };
	constexpr const char* names[]{ "Wardrobe", "Upper", "Skirt", "Underwear", "Sapphire top", "Sapphire bottom",
		"Arms & gloves", "Stockings", "Shoes", "Accessories", "Ears" };
	constexpr uint32_t counts[]{ 10, 6, 4, 4, 2, 2, 4, 3, 2, 8, 2 };
	constexpr uint32_t masks[]{ 0, 0x41, 0x41, 0x41, 0x124, 0x124, 0x1f7, 0x1f7, 0x1f7, 0x1f7, 0 };
	s_mod_cache files;
	for (s_mod_cache* cache : std::array<s_mod_cache*, 2>{ nullptr, &files }) {
		const auto info = inspect_mod(work, cache);
		const auto& rows = info.m_variants;
		CHECK(offline_warning(info.m_problems));
		CHECK(info.m_meshes.size() == 1 && rows.size() == defaults.size());
		if (rows.size() != defaults.size())
			continue;
		for (size_t i = 0; i < rows.size(); ++i) {
			CHECK(rows[i].m_name == names[i]);
			CHECK(rows[i].m_options.size() == counts[i] && rows[i].m_default == defaults[i]);
			CHECK(rows[i].m_parent_distance == (masks[i] ? i : 0));
			for (uint32_t parent = 0; parent < counts[0]; ++parent)
				CHECK(rows[i].applies_to(parent) == (!masks[i] || (masks[i] & (1u << parent))));
		}

		const auto draw = [&](std::span<const uint32_t> options, size_t body_indices) {
			s_problem problem;
			const auto mod = read_mod(work, options, {}, problem, cache);
			CHECK(mod && mod->m_meshes.size() == 1);
			if (!mod || mod->m_meshes.size() != 1)
				return;
			CHECK(offline_warning(mod->m_warnings));
			const auto mesh = drawn_mesh(mod->m_meshes[0], std::array<uint32_t, 2>{ 0, 6 }, problem);
			CHECK(mesh && mesh->m_sub_meshes.size() == 2 && mesh->m_sub_meshes[1].m_indices.size() == body_indices);
		};
		auto options = defaults;
		draw({}, 6);
		options[1] = 1;
		draw(options, 3);
		options[0] = 5; // swim, Sapphire
		draw(options, 6);
		options[4] = 1;
		draw(options, 3);
		options[0] = 6; // honor, custom upper still selected
		draw(options, 6);
		options[10] = 1;
		draw(options, 3);
		draw({}, 6);
	}
}

TEST(mod_wardrobe_incomplete) {
	made::write_files(work);
	made::write(work / "made.ini", made::replaced(wardrobe_ini(), "$w9Bottom = 4,6", "$w9Bottom = 6"));
	const auto info = inspect_mod(work);
	CHECK(info.m_problems.empty() && info.m_meshes.size() == 1);
	CHECK(info.m_variants.size() == 1 && info.m_variants[0].m_name == "Ears" && info.m_variants[0].m_default == 1);
	s_problem problem;
	const auto mod = read_mod(work, std::array<uint32_t, 1>{ 0 }, {}, problem);
	CHECK(mod && mod->m_warnings.empty());
}

TEST(mod_wardrobe_attachments) {
	made::write_files(work);
	made::write(work / "made.ini", layers_ini() +
		"[TextureOverrideMadeLayerHatA]\nhash = abc00005\nmatch_first_index = 0\nif $seen\nhandling = skip\nendif\n"
		"[TextureOverrideOtherLayerFurA]\nhash = abc00006\nmatch_first_index = 0\nif $seen\nhandling = skip\nendif\n");
	s_mod_cache files;
	for (s_mod_cache* cache : std::array<s_mod_cache*, 2>{ nullptr, &files }) {
		const auto info = inspect_mod(work, cache);
		CHECK(info.m_meshes.size() == 2 && info.m_variants.size() == 11 && info.m_variants[0].m_name == "Wardrobe");
		using ranges = std::vector<uint32_t>;
		const auto draw = [&](uint32_t upper, uint32_t skirt, uint32_t accessories, ranges fur, ranges cape, ranges ribbon, ranges dress, uint32_t outfit = 0) {
			const std::array<uint32_t, 11> options{ outfit, upper, skirt, 0, 0, 0, 3, 2, 1, accessories, 0 };
			s_problem problem;
			const auto mod = read_mod(work, options, {}, problem, cache);
			CHECK(mod && mod->m_meshes.size() == 2 && mod->m_attachments.size() == 4);
			if (!mod)
				return;
			const auto check_layer = [&](const char* name, uint32_t hash, ranges first, const ranges& hidden) {
				const auto& layers = mod->m_attachments;
				const auto it = std::ranges::find(layers, name, &s_attachment::m_name);
				CHECK(it != layers.end() && it->m_hash == hash && it->m_first_indices == first && it->m_hidden == hidden);
			};
			check_layer("Fur", 0xabc00001, { 0 }, fur);
			check_layer("Cape", 0xabc00002, { 0 }, cape);
			check_layer("Ribbon", 0xabc00003, { 0 }, ribbon);
			check_layer("InnerDress", 0xabc00004, { 0, 882 }, dress);
		};
		draw(0, 0, 0, {}, {}, {}, {});
		draw(0, 3, 0, {}, {}, {}, { 0, 882 });
		draw(0, 0, 0, {}, {}, {}, {});
		draw(1, 0, 0, { 0 }, {}, {}, {});
		draw(2, 0, 0, { 0 }, { 0 }, {}, {});
		draw(0, 0, 2, {}, {}, { 0 }, {});
		draw(0, 1, 0, {}, {}, {}, { 0, 882 });
		draw(4, 0, 0, { 0 }, { 0 }, {}, {}); // bikini top maps to 7, not 6
		draw(5, 0, 4, { 0 }, { 0 }, {}, { 0 }); // upper off, skirt full: only A
		draw(5, 3, 3, {}, {}, {}, {}, 6); // Honor
	}
}

TEST(mod_wardrobe_attachments_unsupported) {
	made::write_files(work);
	const auto ini = layers_ini();
	made::write(work / "made.ini", made::replaced(ini, "$w9Bottom = 4,6", "$w9Bottom = 6"));
	s_problem problem;
	const auto ordinary = read_mod(work, {}, {}, problem);
	CHECK(ordinary && ordinary->m_meshes.size() == 2 && ordinary->m_attachments.empty());

	// a redraw in B is not a hide: don't guess the rest of that attachment either
	made::write(work / "made.ini", made::replaced(ini, "$showSkirt > 0\nhandling = skip", "$showSkirt > 0\nhandling = skip\ndrawindexed = 3, 882, 0"));
	for (const auto skirt : { 0u, 3u }) {
		const auto mod = read_mod(work, std::array<uint32_t, 11>{ 0, 0, skirt }, {}, problem);
		CHECK(mod && mod->m_meshes.size() == 2 && mod->m_attachments.size() == 3 &&
			std::ranges::find(mod->m_attachments, "InnerDress", &s_attachment::m_name) == mod->m_attachments.end());
	}
}

TEST(mod_wardrobe_attachments_competing_overrides) {
	made::write_files(work);
	const auto ini = layers_ini();
	const auto check_overrides = [&](const char* omitted, const char* kept) {
		s_problem problem;
		const auto mod = read_mod(work, {}, {}, problem);
		CHECK(mod && mod->m_meshes.size() == 2 && mod->m_attachments.size() == 3);
		if (!mod)
			return;
		const auto& layers = mod->m_attachments;
		CHECK(std::ranges::find(layers, omitted, &s_attachment::m_name) == layers.end());
		CHECK(std::ranges::find(layers, kept, &s_attachment::m_name) != layers.end());
		CHECK(std::ranges::any_of(mod->m_warnings, [&](const s_problem& warning) {
			return !warning.m_blocks && warning.m_kind == problem_kind::not_supported && warning.m_subject == omitted;
		}));
	};
	made::write(work / "made.ini", ini + "[TextureOverrideAlternateRibbon]\nhash = abc00003\nmatch_first_index = 0\nhandling = skip\n");
	check_overrides("Ribbon", "InnerDress");

	made::write(work / "made.ini", ini);
	made::write(work / "other.ini", "[TextureOverrideAlternateSkirt]\nhash = ABC00004\nmatch_first_index = 882\nhandling = skip\n");
	check_overrides("InnerDress", "Ribbon");
}
