// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include "core/build/guard.h"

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
