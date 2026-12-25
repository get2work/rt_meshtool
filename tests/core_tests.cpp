// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <algorithm>
#include <type_traits>

#include "core/convert.h"
#include "core/version.h"

using namespace rt_meshtool;

// a converter that was only declared so far has to fit, the window is written against these types
static s_convert_result cancelled_at_once(const s_convert_request&, const progress_callback& progress, std::stop_token cancel) {
	if (progress)
		progress({ convert_stage::reading_game, 0.f });
	s_convert_result result;
	if (cancel.stop_requested())
		result.m_status = convert_status::cancelled;
	return result;
}
static_assert(std::is_same_v<decltype(cancelled_at_once), convert_function>);
static_assert(std::is_same_v<decltype(convert), convert_function>);

TEST(core) {
	CHECK(std::count(version().begin(), version().end(), '.') == 2);
	CHECK(std::all_of(version().begin(), version().end(), [](char each) { return each == '.' || (each >= '0' && each <= '9'); }));

	// nobody may take a result for a success that was never filled in
	CHECK(s_convert_result{}.m_status == convert_status::failed);
	CHECK(s_problem{}.m_blocks);
	CHECK(s_inspection{}.m_character_id.empty());

	std::stop_source stop;
	CHECK(cancelled_at_once({}, {}, stop.get_token()).m_status == convert_status::failed);
	stop.request_stop();
	CHECK(cancelled_at_once({}, {}, stop.get_token()).m_status == convert_status::cancelled);
}
