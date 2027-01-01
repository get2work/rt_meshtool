// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/card_pictures.h"
#include "system/files.h"

#include <Windows.h>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <semaphore>

using namespace std::chrono_literals;

static const auto ui_thread = std::this_thread::get_id();
static std::atomic_int reads = 0;
static std::atomic_bool error = false;
static std::binary_semaphore started{ 0 }, resume_read{ 0 };

namespace rt_meshtool {
	std::optional<std::string> read_file(const std::filesystem::path& file, size_t most) {
		if (std::this_thread::get_id() == ui_thread || most != 16 * 1024 * 1024)
			error = true;
		++reads;
		if (file == "missing")
			return std::nullopt;
		if (file == "blocked") {
			started.release();
			if (!resume_read.try_acquire_for(3s))
				error = true;
		}
		// One red pixel. Real WIC stream, decode, scale and conversion, no files.
		std::string bmp(58, '\0');
		bmp[0] = 'B';
		bmp[1] = 'M';
		bmp[2] = 58;
		bmp[10] = 54;
		bmp[14] = 40;
		bmp[18] = bmp[22] = bmp[26] = 1;
		bmp[28] = 24;
		bmp[34] = 4;
		bmp[56] = file == "latest" ? 81 : 37;
		return bmp;
	}
}

#define check(test) do { if (!(test)) { std::printf("FAIL cards line %d: %s\n", __LINE__, #test); return 1; } } while (false)

int main() {
	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
	_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
	std::signal(SIGABRT, [](int) { std::_Exit(4); });
	fgui::c_renderer renderer;
	const auto wake = [&] { return renderer.m_wakes.try_acquire_for(3s); };
	{
		c_card_pictures cards(renderer);
		const auto missing = [&](bool large) {
			return large ? cards.large("missing", "unchanged") : cards.get("missing", "unchanged", 104.f);
		};
		for (int pass = 0; pass < 2; ++pass) {
			cards.retry_failed();
			check(reads == 2 * pass);
			for (bool large : { false, true }) {
				const int before = reads;
				cards.begin_frame();
				check(!missing(large) && !missing(large) && reads == before);
				check(!cards.end_frame() && wake());
				cards.begin_frame();
				check(!missing(large) && cards.end_frame());
				cards.begin_frame();
				check(!missing(large) && !cards.loading_large() && !cards.end_frame());
				check(reads == before + 1 && !renderer.m_attempts);
			}
		}

		cards.begin_frame();
		check(!cards.get("queued", "queued", 64.f));
		check(!cards.large("blocked", "old") && cards.loading_large());
		check(!cards.end_frame() && started.try_acquire_for(3s));
		check(reads == 5); // full view first
		for (int i = 0; i < 20; ++i) {
			cards.begin_frame();
			check(!cards.get("queued", std::to_string(i), 64.f));
			check(!cards.end_frame());
		}
		cards.begin_frame();
		check(!cards.large("latest", "new") && !cards.end_frame());
		resume_read.release();
		check(wake() && reads == 6 && !renderer.m_attempts);
		cards.begin_frame();
		check(!cards.large("latest", "new") && cards.end_frame());
		cards.begin_frame();
		const auto full = cards.large("latest", "new");
		check(full && renderer.m_live.at(full) == 81 && !cards.loading_large() && !cards.end_frame());

		cards.begin_frame();
		check(!cards.get("gone", "1", 10.f) && !cards.end_frame() && wake());
		cards.begin_frame();
		check(!cards.end_frame() && renderer.m_attempts == 1); // scrolled out before upload

		const auto thumbnail = [&] { return cards.get("model", "1", 10.f); };
		cards.begin_frame();
		check(!thumbnail() && !cards.end_frame() && wake());
		renderer.m_stats.m_pending_releases = 245;
		cards.begin_frame();
		check(!thumbnail() && cards.end_frame() && renderer.m_attempts == 1);
		renderer.m_stats.m_pending_releases = 0;
		cards.begin_frame();
		check(!thumbnail() && cards.end_frame());
		cards.begin_frame();
		const auto first = thumbnail();
		check(first && !cards.end_frame() && reads == 8);
		renderer.m_scale = 2.f;
		cards.begin_frame();
		check(!thumbnail() && !cards.end_frame() && wake());
		renderer.m_refuse = true;
		cards.begin_frame();
		check(!thumbnail() && cards.end_frame());
		renderer.m_refuse = false;
		cards.begin_frame();
		check(!thumbnail() && cards.end_frame());
		cards.begin_frame();
		const auto second = thumbnail();
		check(second && second != first && !cards.end_frame() && reads == 9 && renderer.m_attempts == 4);

		for (int i = 0; i < 47; ++i) {
			const auto hash = std::to_string(i + 2);
			cards.begin_frame();
			check(!cards.get("model", hash, 10.f) && !cards.end_frame() && wake());
			cards.begin_frame();
			check(!cards.get("model", hash, 10.f) && cards.end_frame());
			cards.begin_frame();
			check(cards.get("model", hash, 10.f) && !cards.end_frame());
		}
		check(!renderer.m_live.contains(first) && renderer.m_live.contains(second) && renderer.m_live.size() == 49);
		cards.begin_frame();
		check(thumbnail() == second && cards.large("latest", "new") == full && !cards.end_frame());
		check(!renderer.m_wakes.try_acquire());
		cards.begin_frame();
		check(!cards.large("blocked", "closing") && !cards.end_frame() && started.try_acquire_for(3s));
		cards.begin_frame();
		check(!cards.end_frame());
		resume_read.release();
	}
	check(!error && !renderer.m_error && renderer.m_live.empty() && !renderer.m_wakes.try_acquire() && reads == 57);
	std::puts("PASS cards: asynchronous WIC, retry, cancellation, DPI, LRU and shutdown");
}
