// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <chrono>
#include <functional>
#include <mutex>
#include <optional>
#include <stop_token>
#include <thread>

#include "core/convert.h"

namespace rt_meshtool {
	/*
	* @brief One thread for one job at a time. All calls but report belong to the thread of the window.
	*/
	class c_worker {
	public:
		using finish = std::function<void()>;                  // runs in poll, on the thread of the window
		using job = std::function<finish(std::stop_token cancel)>; // runs on the worker. what it throws ends in failed

		/*
		* @param wake - tells the window that there is something new, from any thread. Empty: nobody has to know.
		* @brief After it returns the old one is not called any more.
		*/
		void set_wake(std::function<void()> wake);

		/*
		* @param failed - runs in poll instead of what the job returns, if that threw.
		* @return false while another job is running.
		*/
		bool start(job work, finish failed);

		bool busy() const { return m_thread.joinable(); }
		void cancel() { m_thread.request_stop(); }

		void report(const s_progress& progress); // from the job. wakes the window ten times a second at most
		s_progress progress() const;

		/*
		* @return true if a job has ended and its last part was run just now.
		*/
		bool poll();

	private:
		void wake() const;

		mutable std::mutex m_lock;
		s_progress m_progress;
		std::chrono::steady_clock::time_point m_last_wake;
		std::optional<finish> m_finish;

		mutable std::mutex m_wake_lock; // held during the call, so set_wake can wait for its end
		std::function<void()> m_wake;

		std::jthread m_thread; // the last member: it stops and ends before the others go
	};
}
