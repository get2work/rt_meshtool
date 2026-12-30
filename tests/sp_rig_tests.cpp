// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include "core/sp/rig.h"

using namespace rt_meshtool;

namespace {
	const sp::s_rig target{ { { "Root" }, { "Arm", 0 }, { "Hand_1", 1 } }, { "Cloth" } };

	void expect(const sp::s_rig& source, rig_match expected) {
		const auto forward = sp::compare_rigs(source, target);
		const auto reverse = sp::compare_rigs(target, source);
		CHECK(forward.m_match == expected && reverse.m_match == expected);
		CHECK(forward.m_warning.empty() == (expected == rig_match::compatible));
		CHECK(reverse.m_warning.empty() == (expected == rig_match::compatible));
	}
}

TEST(sp_rig_named_parents) {
	sp::s_rig source{ { { "HAND_1", 2 }, { "root" }, { "aRm", 1 } }, { "Other" } };
	expect(source, rig_match::compatible);
	source.m_bones[0].m_parent = 1; // same numeric parent as in target, but root instead of arm
	expect(source, rig_match::incompatible);
	source.m_bones[0].m_parent = 2;
	source.m_bones[0].m_name = "Hand_2";
	expect(source, rig_match::incompatible);
	source = target;
	source.m_bones.pop_back();
	expect(source, rig_match::incompatible);
	source = target;
	source.m_bones[0].m_parent = 1;
	source.m_bones[1].m_parent = -1;
	expect(source, rig_match::incompatible);
}

TEST(sp_rig_unicode_names) {
	const sp::s_rig indexed{ { { "Root" }, { "\xc3\x89paule", 0 }, { "Main", 1 } }, {} };
	sp::s_rig source{ { { "main", 2 }, { "ROOT" }, { "\xc3\xa9paule", 1 } }, {} };
	CHECK(sp::compare_rigs(source, indexed).m_match == rig_match::compatible);
	CHECK(sp::compare_rigs(indexed, source).m_match == rig_match::compatible);
	source.m_bones[0].m_parent = 1;
	CHECK(sp::compare_rigs(source, indexed).m_match == rig_match::incompatible);
	source.m_bones[0].m_name = "\xc3\x89PAULE";
	CHECK(sp::compare_rigs(source, source).m_match == rig_match::unknown);
	CHECK(sp::compare_rigs(indexed, source).m_match == rig_match::unknown);
}

TEST(sp_rig_invalid_utf8) {
	auto source = target;
	source.m_bones[1].m_name = "Arm\xc3";
	CHECK(sp::compare_rigs(source, source).m_match == rig_match::unknown);
	expect(source, rig_match::unknown);
	const std::vector<std::string> invalid{ "/Game/Unit\xff" };
	CHECK(sp::compare_rigs(target, target, invalid, invalid).m_match == rig_match::unknown);
	CHECK(sp::compare_rigs(target, target, invalid, {}).m_match == rig_match::unknown);
	CHECK(sp::compare_rigs(target, target, {}, invalid).m_match == rig_match::unknown);
}

TEST(sp_rig_missing_or_ambiguous) {
	expect({}, rig_match::unknown);
	auto source = target;
	for (const auto* name : { "", " ", "NoNe", "ROOT" }) {
		source.m_bones[1].m_name = name;
		expect(source, rig_match::unknown);
		CHECK(sp::compare_rigs(source, source).m_match == rig_match::unknown);
	}
	source = target;
	for (int32_t parent : { -2, -1, 1, 2, 3 }) {
		source.m_bones[1].m_parent = parent;
		expect(source, rig_match::unknown);
		CHECK(sp::compare_rigs(source, source).m_match == rig_match::unknown);
	}
}

TEST(sp_rig_skeleton_references) {
	const std::vector<std::string> one{ "/Game/Hero/Unit_Skeleton" }, same{ "/game/HERO/Unit_Skeleton" };
	const std::vector<std::string> other{ "/Game/Other/Unit_Skeleton" }, both{ one.front(), other.front() };
	const std::vector<std::string> upper{ "/Game/\xc3\x89paule" }, lower{ "/game/\xc3\xa9paule" };
	CHECK(sp::compare_rigs(target, target, upper, lower).m_match == rig_match::compatible);
	CHECK(sp::compare_rigs(target, target, upper, one).m_match == rig_match::incompatible);
	CHECK(sp::compare_rigs({}, {}, one, same).m_match == rig_match::unknown);
	CHECK(sp::compare_rigs(target, {}, one, same).m_match == rig_match::unknown);
	CHECK(sp::compare_rigs({}, {}, one, other).m_match == rig_match::incompatible);
	CHECK(sp::compare_rigs(target, target, one, other).m_match == rig_match::incompatible);
	CHECK(sp::compare_rigs(target, target, one, same).m_match == rig_match::compatible);
	CHECK(sp::compare_rigs(target, target, {}, one).m_match == rig_match::compatible);
	CHECK(sp::compare_rigs(target, target, both, one).m_match == rig_match::unknown);
	CHECK(sp::compare_rigs(target, target, one, both).m_match == rig_match::unknown);
}
