// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/mod/mod.h"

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
