// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../gpu_proof/measurements.h"
#include <tlhelp32.h>

#include <algorithm>
#include <memory>
#include <vector>

namespace studio_run {
	using namespace std::chrono_literals;
	using proof::steady_clock;
	using proof::s_failure;
	using proof::check;
	using proof::ComPtr;
	using unique_handle = std::unique_ptr<void, decltype(&CloseHandle)>;

	struct s_log {
		HANDLE m_file;
		steady_clock::time_point m_start;

		void line(std::string_view text) const {
			SYSTEMTIME t{};
			GetSystemTime(&t);
			proof::write(m_file, std::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z elapsed_ms={:.1f} {}\n",
				t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, proof::since(m_start), text));
		}
	};

	inline DWORD threads() {
		const auto raw = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
		if (raw == INVALID_HANDLE_VALUE)
			throw s_failure{ "snapshot" };
		unique_handle snapshot(raw, CloseHandle);
		THREADENTRY32 entry{};
		entry.dwSize = sizeof(entry);
		DWORD count = 0;
		if (!Thread32First(raw, &entry))
			throw s_failure{ "thread_first" };
		do {
			if (entry.th32OwnerProcessID == GetCurrentProcessId())
				++count;
			entry.dwSize = sizeof(entry);
		} while (Thread32Next(raw, &entry));
		if (GetLastError() != ERROR_NO_MORE_FILES || !count)
			throw s_failure{ "thread_next" };
		return count;
	}

	inline DWORD handles() {
		DWORD count = 0;
		if (!GetProcessHandleCount(GetCurrentProcess(), &count))
			throw s_failure{ "handle_count" };
		return count;
	}

	inline DWORD objects(DWORD flag) {
		SetLastError(ERROR_SUCCESS);
		const auto count = GetGuiResources(GetCurrentProcess(), flag);
		if (!count && GetLastError() != ERROR_SUCCESS)
			throw s_failure{ "gui_resources" };
		return count;
	}

	constexpr uint64_t mb = 1'000'000;
	struct s_sample {
		uint64_t m_private = 0, m_local = 0, m_nonlocal = 0, m_graphics = 0;
		DWORD m_handles = 0, m_gdi = 0, m_user = 0, m_threads = 0;
		size_t m_temp = 0;

		std::string text() const {
			return std::format("private={} local={} nonlocal={} gpu={} handles={} gdi={} user={} threads={} temp_extra={}",
				m_private, m_local, m_nonlocal, m_graphics, m_handles, m_gdi, m_user, m_threads, m_temp);
		}
	};

	inline std::string growth(const s_sample& baseline, const s_sample& end) {
		std::string errors;
		const auto apart = [](DWORD a, DWORD b) { return std::max(a, b) - std::min(a, b) > 5; };
		if (end.m_private > baseline.m_private + 5 * mb) errors += " private";
		if (end.m_graphics > baseline.m_graphics + 5 * mb) errors += " gpu";
		if (apart(end.m_handles, baseline.m_handles)) errors += " handles";
		if (apart(end.m_threads, baseline.m_threads)) errors += " threads";
		if (end.m_gdi > baseline.m_gdi + 5) errors += " gdi";
		if (end.m_user > baseline.m_user + 5) errors += " user";
		if (end.m_temp) errors += " files";
		return errors;
	}

	inline void negative_control(const s_log& log) {
		s_sample base, leaked, released;
		base.m_handles = handles();
		{
			std::vector<unique_handle> control;
			for (int i = 0; i < 12; ++i) {
				unique_handle event(CreateEventW(nullptr, FALSE, FALSE, nullptr), CloseHandle);
				if (!event)
					throw s_failure{ "control_event" };
				control.push_back(std::move(event));
			}
			leaked.m_handles = handles();
			if (growth(base, leaked) != " handles")
				throw s_failure{ "missed_deliberate_leak" };
		}
		released.m_handles = handles();
		log.line(std::format("negative_control=FAIL_as_expected metric=handles before={} held={} released={}",
			base.m_handles, leaked.m_handles, released.m_handles));
		if (!growth(base, released).empty() || released.m_handles != base.m_handles)
			throw s_failure{ "control_cleanup" };
		log.line("negative_control_after_release=PASS");
	}

	struct s_delays {
		uint64_t m_frames = 0, m_over = 0, m_slow = 0, m_long_gap = 0, m_steps = 0;
		double m_max = 0., m_gap_max = 0., m_present_max = 0.;
		steady_clock::time_point m_last{};

		void record(steady_clock::time_point start, uint64_t present_ns) {
			const auto elapsed = proof::since(start);
			++m_frames;
			m_over += elapsed > 16.;
			m_slow += elapsed > 50.;
			m_max = std::max(m_max, elapsed);
			m_present_max = std::max(m_present_max, static_cast<double>(present_ns) / 1.e6);
			if (m_last != steady_clock::time_point{}) {
				const auto gap = std::chrono::duration<double, std::milli>(start - m_last).count();
				m_gap_max = std::max(m_gap_max, gap);
				m_long_gap += gap > 34.;
				++m_steps;
			}
			m_last = start;
		}

		std::string text() const {
			return std::format("frames={} work_gt16ms={} work_gt50ms={} max_work_ms={:.2f} max_present_ms={:.2f} gaps={} gap_gt34ms={} max_gap_ms={:.2f}",
				m_frames, m_over, m_slow, m_max, m_present_max, m_steps, m_long_gap, m_gap_max);
		}
	};

	struct s_metrics {
		s_sample m_peak;
		s_delays m_delays;
		std::array<s_sample, 10> m_samples{};
		int m_private_round = 0, m_graphics_round = 0;

		s_sample sample(IDXGIAdapter3* adapter, int round, bool census = false, size_t temp = 0) {
			s_sample now;
			PROCESS_MEMORY_COUNTERS_EX memory{};
			if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory)))
				throw s_failure{ "private_bytes" };
			now.m_private = memory.PrivateUsage;
			DXGI_QUERY_VIDEO_MEMORY_INFO info{};
			check(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info), "local_memory");
			now.m_local = info.CurrentUsage;
			check(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &info), "nonlocal_memory");
			now.m_nonlocal = info.CurrentUsage;
			now.m_graphics = now.m_local + now.m_nonlocal;
			now.m_handles = handles();
			now.m_gdi = objects(GR_GDIOBJECTS);
			now.m_user = objects(GR_USEROBJECTS);
			if (census)
				now.m_threads = threads();
			now.m_temp = temp;
			if (memory.PeakPagefileUsage > m_peak.m_private) {
				m_private_round = round;
				m_peak.m_private = memory.PeakPagefileUsage;
			}
			if (now.m_graphics > m_peak.m_graphics)
				m_graphics_round = round;
			m_peak.m_graphics = std::max(m_peak.m_graphics, now.m_graphics);
			m_peak.m_local = std::max(m_peak.m_local, now.m_local);
			m_peak.m_nonlocal = std::max(m_peak.m_nonlocal, now.m_nonlocal);
			m_peak.m_handles = std::max(m_peak.m_handles, now.m_handles);
			m_peak.m_gdi = std::max(m_peak.m_gdi, now.m_gdi);
			m_peak.m_user = std::max(m_peak.m_user, now.m_user);
			m_peak.m_threads = std::max(m_peak.m_threads, now.m_threads);
			m_peak.m_temp = std::max(m_peak.m_temp, now.m_temp);
			return now;
		}

		std::string verdict() const {
			auto errors = growth(m_samples[1], m_samples.back());
			const auto rising = [&](auto member) {
				for (size_t i = 2; i < m_samples.size(); ++i)
					if (m_samples[i].*member <= m_samples[i - 1].*member)
						return false;
				return true;
			};
			if (rising(&s_sample::m_private)) errors += " rising_private";
			if (rising(&s_sample::m_graphics)) errors += " rising_gpu";
			if (rising(&s_sample::m_handles)) errors += " rising_handles";
			if (rising(&s_sample::m_threads)) errors += " rising_threads";
			if (rising(&s_sample::m_gdi)) errors += " rising_gdi";
			if (rising(&s_sample::m_user)) errors += " rising_user";
			if (m_peak.m_private >= 500 * mb) errors += " peak_private";
			if (m_peak.m_graphics >= 600 * mb) errors += " peak_gpu";
			return errors;
		}
	};
}
