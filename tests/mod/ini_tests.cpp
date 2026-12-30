// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/mod/ini.h"

#include <cmath>
#include <string>

#include "mod/made_mod.h"
#include "test.h"

using namespace rt_meshtool;

TEST(ini_sections) {
	s_problem problem;
	const auto ini = parse_ini("\xef\xbb\xbfnamespace = Made\r\n[One]\r\nKey   Two = a = b \r\n; text\n# note (3)\n\tdrawindexed = auto\n[one]\nrun=X\r[Two] ; more\nalone\n", "made.ini", problem);
	CHECK(ini);
	if (!ini)
		return;
	CHECK(ini->m_sections.size() == 2);
	const auto* const one = ini->find("one");
	CHECK(one && one->m_name == "One" && one->m_line == 2 && one->m_body.size() == 3);
	CHECK(one->m_body[0].m_key == "key two" && one->m_body[0].m_value == "a = b" && one->m_body[0].m_line == 3);
	CHECK(one->m_body[1].m_comment == "note (3)" && one->m_body[1].m_line == 6);
	CHECK(one->m_body[2].m_key == "run" && one->m_body[2].m_comment.empty() && one->m_body[2].m_line == 8);
	CHECK(ini->find("two")->m_body[0].m_key == "alone");
	CHECK(!ini->find("three"));
}

TEST(ini_ifs) {
	s_problem problem;
	const auto ini = parse_ini("[A]\nif $a\nx = 1\nelse if $b\nif($c)\ny = 2\nendif\nELIF $d == 1\nelse\nz = 3\nendif\niffy = 1\nelsewhere = 2", "made.ini", problem);
	CHECK(ini);
	if (!ini)
		return;
	const auto& body = ini->find("a")->m_body;
	CHECK(body.size() == 3 && body[1].m_key == "iffy" && body[2].m_key == "elsewhere");
	const auto& branches = body[0].m_branches;
	CHECK(branches.size() == 4);
	CHECK(branches[0].m_condition == "$a" && branches[1].m_condition == "$b" && branches[2].m_condition == "$d == 1" && !branches[3].m_condition);
	CHECK(branches[1].m_line == 4 && branches[1].m_body[0].m_branches[0].m_condition == "($c)");
	CHECK(branches[3].m_body[0].m_key == "z");
}

TEST(ini_refusals) {
	const struct {
		std::string m_text;
		uint32_t m_line;
	} cases[] = {
		{ "x = 1", 1 }, { "[A]\nendif", 2 }, { "[A]\nelse", 2 }, { "[A]\nelse if $a", 2 }, { "[A]\n\nif $a\nx = 1", 3 }, { "[A]\nif $a\n[B]", 3 }, { "[A", 1 },
		{ "[A]\nif $a\nelse\nelse\nendif", 4 }, { "[A]\nif $a\nelse\nelse if $b\nendif", 4 }, { "[ResourceA]\n[resourcea]", 2 }, { "[A]\nx = \1\n[B]\n[TextureOverrideX]\n[TextureOverrideX]", 5 },
		{ std::string("[A]\0", 4), 0 }, { "\xff\xfe[A]", 1 },
	};
	for (const auto& each : cases) {
		s_problem problem;
		CHECK(!parse_ini(each.m_text, "made.ini", problem));
		CHECK(problem.m_subject == "made.ini" && problem.m_line == each.m_line && !problem.m_detail.empty() && problem.m_blocks);
	}
	std::string deep = "[A]\n";
	for (int i = 0; i < 100; ++i)
		deep += "if 1\n";
	s_problem problem;
	CHECK(!parse_ini(deep, "made.ini", problem) && problem.m_line == 34);
}

TEST(ini_conditions) {
	const ini_variables variables{ { "$a", 1. }, { "$b", 0. }, { "$c_2", 2.5 } };
	const struct {
		const char* m_text;
		double m_value;
	} good[] = {
		{ "$a", 1. }, { "$A == 1", 1. }, { "$b==1", 0. }, { "$a == 1 && $b == 0", 1. }, { "$b || $a", 1. }, { "!$b", 1. }, { "!$a == 1", 0. }, { "!($a && $b)", 1. },
		{ "$c_2 > 2", 1. }, { "$c_2 >= 2.5", 1. }, { "$c_2 < 2.5", 0. }, { "$c_2 <= 2.5", 1. }, { "$c_2 != 2.5", 0. }, { "1 + 2 * 3 == 7", 1. }, { "(1 + 2) * 3", 9. },
		{ "10 - 3 - 2", 5. }, { "7 % 4", 3. }, { "-$c_2 + 3", .5 }, { "1 / 0", 0. }, { "$a == 1 || $nowhere == 1 && 0", -1. }, { ".5", .5 },
	};
	for (const auto& each : good) {
		std::string error;
		const auto value = evaluate(each.m_text, variables, error);
		if (each.m_value < 0.)
			CHECK(!value && error.find("$nowhere") != error.npos);
		else
			CHECK(value && *value == each.m_value);
	}
	for (const char* const each : { "", "$", "$a ==", "== 1", "($a", "$a)", "$a $b", "$a = 1", "1x", "a", "$a === 1", "time > 1", "\xff", "$a &", "1e999" }) {
		std::string error;
		CHECK(!evaluate(each, variables, error) && !error.empty());
	}
	std::string error;
	CHECK(!evaluate(std::string(100'000, '('), variables, error));
	CHECK(!evaluate(std::string(100'000, '!') + "1", variables, error));
	CHECK((variables_in("$Skirt == 1 && !$top_2 $") == std::vector<std::string>{ "$Skirt", "$top_2" }));
}

TEST(ini_filter_values) {
	const ini_variables variables{ { "ps-t0", 675101. }, { "ps-t1", 675103. }, { "ps-t127", 0. }, { "$offset", 2. } };
	std::string error;
	CHECK(evaluate("Ps-T0", variables, error) == 675101.);
	CHECK(evaluate("ps-t0 == 675101 || ps-t1 == 675103", variables, error) == 1.);
	CHECK(evaluate("ps-t0 == 0 || PS-t1 == 675103", variables, error) == 1.);
	CHECK(evaluate("ps-t0 == 0 || ps-t1 == 0", variables, error) == 0.);
	CHECK(evaluate("PS-T127 == 0 && ps-t1-$Offset==ps-t0", variables, error) == 1.);
	CHECK((variables_in("ps-t1-$Offset==ps-t0") == std::vector<std::string>{ "$Offset" }));
}

TEST(ini_filter_unknown) {
	const ini_variables variables{ { "ps-t0", 675101. } };
	for (const char* const each : { "PS-T1 == 0", "ps-t0 == 675101 || ps-t1 == 675103" }) {
		std::string error;
		CHECK(!evaluate(each, variables, error) && error.find("ps-t1") != error.npos);
	}
}

TEST(ini_filter_bad_tokens) {
	const auto overflow = "ps-t" + std::to_string(1ULL << 32);
	for (const char* const each : { "ps-t", "ps-t-1", "ps-t+1", "ps-t 1", "ps-t01", "ps-t128", overflow.c_str(), "ps-t1x", "ps-t1_", "ps-t1.0", "ps-t1e2", "vs-t1", "xps-t1" }) {
		const ini_variables variables{ { "ps-t0", 1. }, { "ps-t1", 1. }, { each, 1. } };
		std::string error;
		CHECK(!evaluate(each, variables, error) && !error.empty());
	}
}

TEST(ini_text) {
	CHECK(lower_case("ABC-\xc3\x84") == "abc-\xc3\x84");
	CHECK(trimmed(" \t a b \r") == "a b" && trimmed(" \t").empty());
	CHECK(number_in(" +1.5 ") == 1.5 && number_in("-2") == -2. && !number_in("1,2") && !number_in("") && !number_in("nan") && !number_in("inf"));
	CHECK(whole_number_in(" 12 ") == 12u && !whole_number_in("-1") && !whole_number_in("1.5") && !whole_number_in("99999999" "999"));
	CHECK(shortened("aaaa", 4) == "aaaa" && shortened("aaa\xc3\x84x", 4) == "aaa...");
	s_problem problem;
	const auto ini = parse_ini("[A]\nx = a\xff\xc3(\xed\xa0\x80\xe5\xa5\xbd", "made.ini", problem);
	CHECK(ini && ini->m_sections[0].m_body[0].m_value == "a\xef\xbf\xbd\xef\xbf\xbd(\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd\xe5\xa5\xbd");
}

// whatever a file holds, there is a result or a reason
TEST(ini_damaged) {
	const auto whole = made::ini();
	made::c_random random(5);
	for (int round = 0; round < 20'000; ++round) {
		auto text = whole;
		for (uint32_t i = random.next(6); i-- > 0 && !text.empty();) {
			const size_t at = random.next(static_cast<uint32_t>(text.size()));
			switch (random.next(4)) {
			case 0: text[at] = static_cast<char>(random.byte()); break;
			case 1: text.erase(at, random.next(40)); break;
			case 2: text.insert(at, text.substr(random.next(static_cast<uint32_t>(text.size())), random.next(40))); break;
			default: text.resize(at + 1); break;
			}
		}
		s_problem problem{ problem_kind::internal };
		const auto ini = parse_ini(text, "made.ini", problem);
		if (!ini && problem.m_detail.empty())
			CHECK(!"refused without a reason");
	}
}
