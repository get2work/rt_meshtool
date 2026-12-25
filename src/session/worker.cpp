// SPDX-License-Identifier: GPL-3.0-or-later
#include "session/worker.h"

#include <utility>

namespace rt_meshtool {
	static constexpr std::chrono::milliseconds wake_pause{ 100 };

	void c_worker::set_wake(std::function<void()> wake) {
		const std::lock_guard guard(m_wake_lock);
		m_wake = std::move(wake);
	}

	void c_worker::wake() const {
		const std::lock_guard guard(m_wake_lock);
		if (m_wake)
			m_wake();
	}

	bool c_worker::start(job work, finish failed) {
		if (busy())
			return false;
		{
			const std::lock_guard guard(m_lock);
			m_progress = {};
			m_last_wake = {};
		}
		m_thread = std::jthread([this, work = std::move(work), failed = std::move(failed)](std::stop_token cancel) mutable {
			finish last;
			try {
				last = work(cancel);
			} catch (...) {
				last = std::move(failed);
			}
			{
				const std::lock_guard guard(m_lock);
				m_finish.emplace(std::move(last));
			}
			wake();
		});
		return true;
	}

	void c_worker::report(const s_progress& progress) {
		const auto now = std::chrono::steady_clock::now();
		{
			const std::lock_guard guard(m_lock);
			m_progress = progress;
			if (now - m_last_wake < wake_pause)
				return;
			m_last_wake = now;
		}
		wake();
	}

	s_progress c_worker::progress() const {
		const std::lock_guard guard(m_lock);
		return m_progress;
	}

	bool c_worker::poll() {
		finish last;
		{
			const std::lock_guard guard(m_lock);
			if (!m_finish)
				return false;
			last = std::move(*m_finish);
			m_finish.reset();
		}
		m_thread.join();
		m_thread = {}; // free for the next job, which last can start already
		if (last)
			last();
		return true;
	}
}
