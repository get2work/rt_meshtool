// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/card_pictures.h"
#include "system/files.h"

#include <csignal>
#include <cstdio>
#include <cstdlib>

static int reads = 0;

namespace rt_meshtool {
	std::string to_text(const std::filesystem::path& path) { return path.string(); }

	std::optional<std::string> read_file(const std::filesystem::path&, size_t) {
		++reads;
		return std::nullopt;
	}
}

#define check(test) do { if (!(test)) { std::printf("FAIL cards: %s\n", #test); return 1; } } while (false)

int main() {
	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
	_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
	std::signal(SIGABRT, [](int) { std::_Exit(4); });
	fgui::c_renderer renderer;
	c_card_pictures cards(renderer);
	const auto thumbnail = [&] { return cards.get("model/card.png", "unchanged", 104.f); };
	const auto viewer = [&] { return cards.large("model/card.png", "unchanged"); };
	check(!thumbnail() && !thumbnail() && reads == 1);
	check(!viewer() && !viewer() && reads == 2);
	cards.retry_failed();
	check(reads == 2);
	check(!thumbnail() && !thumbnail() && reads == 3);
	check(!viewer() && !viewer() && reads == 4);
	check(!renderer.m_attempts);
	std::puts("PASS cards: one read per cache, retry on refresh with unchanged path and hash");
}
