// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <fstream>

#include "core/build/guard.h"
#include "core/game/input_file.h"

using namespace rt_meshtool;

TEST(proposed_names) {
	CHECK(proposed_name(L"C:" L"/mods/by_the_beach/source") == "by the beach");
	CHECK(proposed_name(L"C:" L"/mods/Crimson Frost/mods") == "Crimson Frost");
	CHECK(proposed_name(L"C:" L"/mods/Neat Aether/12") == "Neat Aether");
	CHECK(proposed_name(L"C:" L"/scripts/rt_genshin/models/_zip-abcdefgh/hoyofair_-_aether") == "hoyofair - aether");
	CHECK(proposed_name(L"C:" L"/scripts/rt_genshin/models/_zip-abcdefgh/mod", L"TravelerBoy.ini") == "TravelerBoy");
	CHECK(proposed_name(L"C:" L"/scripts/rt_genshin/models/_zip-abcdefgh/mod", L"merged.ini") == "Model");
	CHECK(proposed_name(L"C:" L"/x/\u6a21\u578b") == "\xe6\xa8\xa1\xe5\x9e\x8b");
}

TEST(plain_texts) {
	std::vector<s_problem> problems{
		{ problem_kind::not_supported, "Face.ini", 35, "the light map of the face is left out, the game uses it for several characters", false },
		{ problem_kind::not_supported, "Face.ini", 35, "the light map of the face is left out, the game uses it for several characters", false }, // the same once
		{ problem_kind::not_supported, "Body.dds", 0, "Body.dds is 6144 x 6144, it was scaled to 2048 x 2048.", false },
		{ problem_kind::not_supported, "made.ini", 12, "does not understand 'vb2 = ResourceX'" },
		{ problem_kind::file_missing, "Head.ib", 0, "named in made.ini, line 3" },
		{ problem_kind::disk_full, "33 MB" },
		{ problem_kind::unknown_character },
		{ problem_kind::internal, {}, 0, "something" },
	};
	explain(problems);
	CHECK(problems.size() == 7);
	CHECK(problems[0].m_text == "The face's own light map is left out: the look differs slightly.");
	CHECK(problems[1].m_text == "Body.dds is 6144 x 6144 pixels, which the game cannot use. It was scaled down to 2048 x 2048.");
	CHECK(problems[2].m_text == "This mod cannot be converted (made.ini, line 12): Does not understand 'vb2 = ResourceX'.");
	CHECK(problems[3].m_text.find("Head.ib") != std::string::npos);
	CHECK(problems[4].m_text.find("33 MB") != std::string::npos);
	for (const auto& problem : problems)
		CHECK(!problem.m_text.empty() && problem.m_text.back() == '.' && problem.m_text[0] >= 'A' && problem.m_text[0] <= 'Z');
	s_problem eyes{ problem_kind::not_supported, "MadeEyes", 0, "MadeEyes stays the game's, the mod has new vertices for it but no triangles, and those of the game do not fit", false };
	explain(eyes);
	CHECK(eyes.m_text == "MadeEyes stays the game's own: the mod changes it only in part, and that part does not fit the installed Genshin.");
	s_problem body{ problem_kind::not_supported, "Made", 0, "it is incomplete, it replaces the vertices of the body but has no section for its triangles" };
	explain(body);
	CHECK(body.m_text.starts_with("This mod is incomplete: it changes the points of the body"));
	s_problem written{ problem_kind::internal, {}, 0, "x", true, "Kept as it is." };
	explain(written);
	CHECK(written.m_text == "Kept as it is.");
}

TEST(plain_access_paths) {
	for (const std::string name : { "somebody", "O'Brien" }) {
		const auto path = "C:" "\\Us" "ers\\" + name + "\\file.dat";
		for (const std::string quote : { "'", "\"", "" }) {
			s_problem failure{ problem_kind::no_access, {}, 0, "cannot open " + quote + path + quote + ", Windows error 5" };
			explain(failure);
			CHECK(failure.m_text == "File access failed: cannot open " + quote + "(path)" + quote + ", Windows error 5.");
		}
	}
}

TEST(plain_game_problems) {
	s_problem missing{ problem_kind::game_unreadable };
	explain(missing);
	CHECK(missing.m_text == "Genshin's files could not be read.");
	s_problem changed{ problem_kind::game_unreadable, {}, 0, "the game was updated meanwhile" };
	explain(changed);
	CHECK(changed.m_text == "Genshin was updated while this app was open. Choose the mod again.");

	const std::string path = "C:" "\\Us" "ers\\somebody\\game\\config.ini";
	s_problem bad{ problem_kind::game_unreadable, path, 7, "unexpected entry in \"" + path + "\" (error 13)" };
	explain(bad);
	CHECK(bad.m_text == "Genshin (config.ini, line 7): unexpected entry in \"(path)\" (error 13).");
	s_problem denied{ problem_kind::no_access, "probe.blk", 0, "probe.blk cannot be opened, error 5." };
	explain(denied);
	CHECK(denied.m_text == "File access failed: probe.blk cannot be opened, error 5.");

	CHECK(!material_slots_note("Body", "Body", 1, 1));
	auto fewer = material_slots_note("Outfit", "Body", 2, 3);
	CHECK(fewer && !fewer->m_blocks && fewer->m_kind == problem_kind::not_supported && fewer->m_subject == "Outfit");
	if (fewer) {
		explain(*fewer);
		CHECK(fewer->m_text.find("Body") != std::string::npos && fewer->m_text.find("2 material slots") != std::string::npos && fewer->m_text.find("3 mesh parts") != std::string::npos);
		CHECK(fewer->m_text.find("last material") != std::string::npos && fewer->m_text.find("updat") == std::string::npos);
	}
	auto extra = material_slots_note("Outfit", "Body", 4, 2);
	CHECK(extra && !extra->m_blocks && extra->m_kind == problem_kind::not_supported);
	if (extra) {
		explain(*extra);
		CHECK(extra->m_text.find("4 material slots") != std::string::npos && extra->m_text.find("2 mesh parts") != std::string::npos && extra->m_text.find("extra slots stay unused") != std::string::npos);
	}
	auto none = guarded([] { material_slots_note("Outfit", "Body", 0, 2); });
	CHECK(none && none->m_blocks && none->m_kind == problem_kind::game_unreadable);
}

TEST(plain_game_file) {
	const auto path = work / "probe.blk";
	auto missing = guarded([&] { c_input_file file(path); });
	CHECK(missing && missing->m_kind == problem_kind::game_unreadable);
	if (missing) {
		explain(*missing);
		CHECK(missing->m_text.find("probe.blk") != std::string::npos && missing->m_text.find("error 2") != std::string::npos);
		CHECK(missing->m_detail.find("plain_game_file") == std::string::npos);
	}
	std::ofstream(path) << "x";
	auto short_read = guarded([&] { c_input_file(path).read(0, 2); });
	CHECK(short_read && short_read->m_kind == problem_kind::game_unreadable);
	if (short_read) {
		explain(*short_read);
		CHECK(short_read->m_text.find("probe.blk") != std::string::npos && short_read->m_text.find("shorter than expected") != std::string::npos);
	}
}

TEST(plain_game_preview) {
	const auto mod = work / "mod", game = work / "game";
	std::filesystem::create_directories(game / "StreamingAssets" / "AssetBundles" / "blocks");
	std::filesystem::create_directory(mod);
	std::ofstream(mod / "mod.ini") <<
		"[TextureOverrideBodyPosition]\nhash = 11111111\nvb0 = ResourcePosition\n"
		"[TextureOverrideBodyBlend]\nhash = 22222222\nvb1 = ResourceBlend\ndraw = 3, 0\n"
		"[TextureOverrideBodyTexcoord]\nhash = 33333333\nvb1 = ResourceTexcoord\n"
		"[TextureOverrideBodyIB]\nhash = abcdef01\nhandling = skip\n"
		"[TextureOverrideBody]\nhash = abcdef01\nmatch_first_index = 0\nib = ResourceIB\ndrawindexed = 3, 0, 0\n"
		"[ResourcePosition]\nstride = 40\nfilename = Position.buf\n"
		"[ResourceBlend]\nstride = 32\nfilename = Blend.buf\n"
		"[ResourceTexcoord]\nstride = 12\nfilename = Texcoord.buf\n"
		"[ResourceIB]\nformat = DXGI_FORMAT_R16_UINT\nfilename = Body.ib\n";
	std::ofstream(mod / "Position.buf", std::ios::binary) << std::string(3 * 40, '\0');
	std::ofstream(mod / "Texcoord.buf", std::ios::binary) << std::string(3 * 12, '\0');
	const float blends[3][8] = { { 1.f }, { 1.f }, { 1.f } };
	std::ofstream(mod / "Blend.buf", std::ios::binary).write(reinterpret_cast<const char*>(blends), sizeof(blends));
	std::ofstream(mod / "Body.ib", std::ios::binary).write("\0\0\1\0\2\0", 6);
	const auto source = open_preview(mod, game);
	s_preview report;
	std::stop_source stop;
	stop.request_stop();
	CHECK(!source->figure({}, stop.get_token(), report) && report.m_problems.empty());
	CHECK(!source->figure({}, {}, report) && report.m_problems.size() == 1 && report.m_rgba.empty());
	const auto picture = source->draw({}, 32, {});
	if (!report.m_problems.empty() && !picture.m_problems.empty())
		CHECK(report.m_problems.front().m_text == picture.m_problems.front().m_text);
	CHECK(!picture.m_width && picture.m_problems.size() == 1);
	if (!picture.m_problems.empty()) {
		const auto& failure = picture.m_problems.front();
		CHECK(failure.m_kind == problem_kind::game_unreadable && failure.m_blocks);
		CHECK(failure.m_text.find("asset index of the game is missing") != std::string::npos);
	}
}
