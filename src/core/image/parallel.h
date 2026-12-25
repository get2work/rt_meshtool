// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <mutex>
#include <stop_token>
#include <system_error>
#include <thread>
#include <vector>

namespace rt_meshtool {
	/*
	* @param threads - 0: one for each processor.
	* @param work - called with every number below count once, in any order and from several threads. Must not depend on the order.
	* @brief Returns when all work is done. What work throws is thrown here.
	* @return False if it was cancelled before the end.
	*/
	template <typename function>
	bool in_parallel(size_t count, uint32_t threads, std::stop_token cancel, const function& work) {
		constexpr uint32_t most_threads = 64;
		if (!threads)
			threads = (std::max)(std::thread::hardware_concurrency(), 1u);
		threads = static_cast<uint32_t>((std::min)({ size_t{ threads }, size_t{ most_threads }, count }));

		std::atomic<size_t> next = 0;
		std::atomic<bool> stopped = false;
		std::exception_ptr thrown;
		std::mutex guard;
		const auto run = [&]() noexcept {
			try {
				for (size_t i = next++; i < count && !stopped; i = next++) {
					if (cancel.stop_requested())
						stopped = true;
					else
						work(i);
				}
			} catch (...) {
				stopped = true;
				const std::scoped_lock lock(guard);
				thrown = std::current_exception();
			}
		};
		{
			std::vector<std::jthread> helpers;
			helpers.reserve(threads);
			try {
				for (uint32_t i = 1; i < threads; ++i)
					helpers.emplace_back(run);
			} catch (const std::system_error&) {
				// the pc is short of threads, those that started and this one do it all
			}
			run();
		}
		if (thrown)
			std::rethrow_exception(thrown);
		return !stopped;
	}
}
