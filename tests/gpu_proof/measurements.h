// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <Windows.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#include <psapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

namespace proof {
	using Microsoft::WRL::ComPtr;
	using steady_clock = std::chrono::steady_clock;

	struct s_failure {
		std::string m_step;
		HRESULT m_hr = S_OK;
	};

	inline void check(HRESULT hr, const char* step) {
		if (FAILED(hr))
			throw s_failure{ step, hr };
	}

	inline void write(HANDLE file, std::string_view text) {
		DWORD count = 0;
		if (!WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &count, nullptr) || count != text.size())
			throw s_failure{ "metrics_write" };
	}

	inline double since(steady_clock::time_point start) {
		return std::chrono::duration<double, std::milli>(steady_clock::now() - start).count();
	}

	inline double process_ms() {
		FILETIME created{}, exited{}, kernel{}, user{};
		if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
			throw s_failure{ "process_times", HRESULT_FROM_WIN32(GetLastError()) };
		const auto ticks = [](FILETIME t) { return (uint64_t{ t.dwHighDateTime } << 32) | t.dwLowDateTime; };
		return static_cast<double>(ticks(kernel) + ticks(user)) / 10000.;
	}

	struct s_interval {
		steady_clock::time_point m_start;
		double m_start_cpu = 0., m_wall = 0., m_cpu = 0.;
		bool m_running = false;

		void resume() {
			if (!m_running) {
				m_start_cpu = process_ms();
				m_start = steady_clock::now();
				m_running = true;
			}
		}

		void pause() {
			if (m_running) {
				m_wall += since(m_start);
				m_cpu += process_ms() - m_start_cpu;
				m_running = false;
			}
		}
	};

	struct s_memory {
		uint64_t m_private = 0, m_local = 0, m_nonlocal = 0, m_dedicated = 0;
		uint64_t m_peak_private = 0, m_peak_commit = 0, m_peak_local = 0, m_peak_nonlocal = 0, m_peak_gpu = 0;
		unsigned m_samples = 0;
		std::string m_adapter;
		ComPtr<IDXGIAdapter3> m_budget;

		void measure(ID3D11Device* device) {
			PROCESS_MEMORY_COUNTERS_EX memory{};
			if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory)))
				throw s_failure{ "private_bytes", HRESULT_FROM_WIN32(GetLastError()) };
			m_private = memory.PrivateUsage;

			m_peak_private = (std::max)(m_peak_private, m_private);
			m_peak_commit = memory.PeakPagefileUsage;
			if (!m_budget) {
				ComPtr<IDXGIDevice> dxgi;
				ComPtr<IDXGIAdapter> adapter;
				check(device->QueryInterface(IID_PPV_ARGS(&dxgi)), "dxgi_device");
				check(dxgi->GetAdapter(&adapter), "adapter");
				check(adapter.As(&m_budget), "adapter3");
				DXGI_ADAPTER_DESC desc{};
				check(adapter->GetDesc(&desc), "adapter_desc");
				for (wchar_t ch : desc.Description) {
					if (!ch)
						break;
					m_adapter += ch >= 32 && ch < 127 ? static_cast<char>(ch) : '?';
				}
				m_dedicated = desc.DedicatedVideoMemory;
			}
			DXGI_QUERY_VIDEO_MEMORY_INFO info{};
			check(m_budget->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info), "local_memory");
			m_local = info.CurrentUsage;
			check(m_budget->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &info), "nonlocal_memory");
			m_nonlocal = info.CurrentUsage;
			m_peak_local = (std::max)(m_peak_local, m_local);
			m_peak_nonlocal = (std::max)(m_peak_nonlocal, m_nonlocal);
			m_peak_gpu = (std::max)(m_peak_gpu, m_local + m_nonlocal);
			++m_samples;
		}
	};

	// The UI has its own timestamps. These bracket only the model pass on the shared immediate context.
	class c_model_timer {
	public:
		explicit c_model_timer(ID3D11Device* device) {
			device->GetImmediateContext(&m_context);
			const D3D11_QUERY_DESC disjoint{ D3D11_QUERY_TIMESTAMP_DISJOINT, 0 }, stamp{ D3D11_QUERY_TIMESTAMP, 0 };
			for (auto& slot : m_slots) {
				check(device->CreateQuery(&disjoint, &slot.m_clock), "disjoint_query");
				check(device->CreateQuery(&stamp, &slot.m_start), "start_query");
				check(device->CreateQuery(&stamp, &slot.m_end), "end_query");
			}
		}

		void begin() {
			poll();
			if (m_pending == m_slots.size())
				return;
			const auto& slot = next();
			m_context->Begin(slot.m_clock.Get());
			m_context->End(slot.m_start.Get());
		}

		void end() {
			if (m_pending == m_slots.size())
				return;
			const auto& slot = next();
			m_context->End(slot.m_end.Get());
			m_context->End(slot.m_clock.Get());
			++m_pending;
		}

		void poll() {
			while (m_pending) {
				const auto& slot = m_slots[m_first];
				D3D11_QUERY_DATA_TIMESTAMP_DISJOINT clock{};
				UINT64 start = 0, end_stamp = 0;
				if (!ready(slot.m_clock.Get(), clock) || !ready(slot.m_start.Get(), start) || !ready(slot.m_end.Get(), end_stamp))
					return; // never wait for a sample or recycle a pending one
				if (!clock.Disjoint && clock.Frequency && end_stamp >= start) {
					const double ms = 1000. * static_cast<double>(end_stamp - start) / static_cast<double>(clock.Frequency);
					m_ms += ms;
					m_max = (std::max)(m_max, ms);
					++m_valid;
				}
				--m_pending;
				m_first = (m_first + 1) % m_slots.size();
			}
		}

		std::string max_ms() const { return m_valid ? std::format("{:.4f}", m_max) : "unavailable"; }
		unsigned valid() const { return m_valid; }
		std::string mean_ms() const { return m_valid ? std::format("{:.4f}", m_ms / m_valid) : "unavailable"; }

	private:
		struct s_slot { ComPtr<ID3D11Query> m_clock, m_start, m_end; };
		const s_slot& next() const { return m_slots[(m_first + m_pending) % m_slots.size()]; }

		template <typename type>
		bool ready(ID3D11Query* query, type& data) {
			const auto hr = m_context->GetData(query, &data, sizeof(data), D3D11_ASYNC_GETDATA_DONOTFLUSH);
			check(hr, "timestamp_read");
			return hr == S_OK;
		}

		ComPtr<ID3D11DeviceContext> m_context;
		std::array<s_slot, 8> m_slots;
		size_t m_first = 0, m_pending = 0;
		unsigned m_valid = 0;
		double m_ms = 0., m_max = 0.;
	};
}
