// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "metrics.h"
#include <d3d11sdklayers.h>
#include <dwmapi.h>
#include <dxgidebug.h>
#include <flashgui_dx11.h>

namespace studio_run {
	struct s_closed {};

	class c_graphics {
	public:
		c_graphics(const s_log& log, s_metrics& metrics) : m_log(log), m_metrics(metrics) {}
		~c_graphics() { shutdown(); }

		void open() {
			fgui::s_window_desc desc;
			desc.m_title = "Studio resource check  /  Esc to stop";
			desc.m_size = desc.m_min_size = { 680.f, 500.f };
			desc.m_center = true;
			desc.m_dpi = fgui::window_dpi::per_monitor;
			desc.m_theme.m_dark = true;
			desc.m_ask_before_close = true;
			desc.m_on_message = message;
			desc.m_user = this;
			m_log.line("stage=opening_dx11");
			if (!fgui::initialize_dx11(desc))
				throw s_failure{ "initialize_dx11" };
			fgui::set_vsync(true);
			auto pacing = fgui::render->frame_pacing();
			pacing.m_wait = fgui::frame_wait::manual;
			if (!fgui::render->set_frame_pacing(pacing))
				throw s_failure{ "frame_pacing" };
			fgui::render->set_frame_stats(true);
			m_device = fgui::dx11_device(*fgui::render);
			if (!m_device)
				throw s_failure{ "borrow_device" };
			ComPtr<IDXGIDevice> dxgi;
			ComPtr<IDXGIAdapter> adapter;
			check(m_device->QueryInterface(IID_PPV_ARGS(&dxgi)), "dxgi_device");
			check(dxgi->GetAdapter(&adapter), "adapter");
			check(adapter.As(&m_adapter), "adapter3");
			DXGI_ADAPTER_DESC1 id{};
			check(m_adapter->GetDesc1(&id), "adapter_desc");
			if (id.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
				throw s_failure{ "software_adapter_refused" };
			m_device->GetImmediateContext(&m_context);
			const D3D11_QUERY_DESC query{ D3D11_QUERY_EVENT, 0 };
			check(m_device->CreateQuery(&query, &m_done), "completion_query");
			m_device->QueryInterface(IID_PPV_ARGS(&m_debug));
			m_device->QueryInterface(IID_PPV_ARGS(&m_queue));
			DXGIGetDebugInterface1(0, IID_PPV_ARGS(&m_dxgi_debug));
			m_log.line(std::format("device=hardware vendor={:X} id={:X} d3d_debug={} info_queue={} dxgi_debug={}",
				id.VendorId, id.DeviceId, bool(m_debug), bool(m_queue), bool(m_dxgi_debug)));
			visible();
			m_initial = client();
			m_log.line(std::format("size=minimum client={}x{}", m_initial.right, m_initial.bottom));
		}

		void close() {
			healthy();
			shutdown();
			if (m_debug && m_queue) {
				messages(false);
				check(m_debug->ReportLiveDeviceObjects(static_cast<D3D11_RLDO_FLAGS>(D3D11_RLDO_DETAIL | D3D11_RLDO_IGNORE_INTERNAL)), "live_objects");
				messages(true);
			} else {
				m_log.line("d3d_live_objects=unavailable");
			}
			m_queue.Reset();
			m_debug.Reset();
			if (m_dxgi_debug) {
				check(m_dxgi_debug->ReportLiveObjects(DXGI_DEBUG_ALL,
					static_cast<DXGI_DEBUG_RLO_FLAGS>(DXGI_DEBUG_RLO_DETAIL | DXGI_DEBUG_RLO_IGNORE_INTERNAL)), "dxgi_report");
				m_log.line("dxgi_live_objects=sent_to_debug_output_review_required");
			} else {
				m_log.line("dxgi_live_objects=unavailable");
			}
		}

		void resize(bool full) {
			visible();
			const auto hwnd = fgui::window->handle;
			ShowWindow(hwnd, full ? SW_MAXIMIZE : SW_RESTORE);
			visible();
			const auto size = client();
			if ((IsZoomed(hwnd) != FALSE) != full || (full ? size.right <= m_initial.right || size.bottom <= m_initial.bottom :
				size.right != m_initial.right || size.bottom != m_initial.bottom))
				throw s_failure{ "unexpected_resize" };
			m_log.line(std::format("size={} client={}x{}", full ? "maximized" : "restored", size.right, size.bottom));
		}

		void healthy() {
			const auto status = fgui::get_context_status();
			if (fgui::is_device_lost() || status.m_failure != fgui::context_failure::none || status.m_recording_failed || status.m_uploads_stopped)
				throw s_failure{ "device_or_context_failure", status.m_error };
			check(m_device->GetDeviceRemovedReason(), "device_removed");
			messages(false);
			if (m_stop || !fgui::is_window_alive())
				throw s_closed{};
			if (steady_clock::now() - m_log.m_start >= 480s)
				throw s_failure{ "duration_limit" };
		}

		void frame(auto&& prepare, auto&& paint) {
			for (;;) {
				visible();
				const auto start = steady_clock::now();
				if (start < m_next) {
					wait(static_cast<DWORD>(std::chrono::ceil<std::chrono::milliseconds>(m_next - start).count()));
					continue;
				}
				m_next = start + 17ms;
				const bool resize_frame = fgui::window->needs_resize();
				if (!resize_frame) {
					prepare();
					healthy();
				}
				auto& renderer = *fgui::render;
				renderer.begin_frame();
				healthy();
				const auto target = renderer.target_size();
				if (!(target.m_x > 0.f && target.m_y > 0.f))
					throw s_failure{ "empty_target_or_resize_error" };
				if (!resize_frame) {
					paint();
					healthy();
				}
				renderer.end_frame();
				healthy();
				fgui::s_frame_stats stats{};
				if (!renderer.get_frame_stats(stats) || stats.m_abandoned || stats.m_dropped_instances ||
					(resize_frame ? !stats.m_skipped : !stats.m_presented || !stats.m_drawn_instances))
					throw s_failure{ "present_or_recording_failure" };
				if (!resize_frame) {
					m_metrics.m_delays.record(start, stats.m_present_ns);
					return;
				}
			}
		}

		s_sample sample(int round, bool census = false, size_t temp = 0) {
			return m_metrics.sample(m_adapter.Get(), round, census, temp);
		}

		void settle() {
			visible();
			m_context->End(m_done.Get());
			m_context->Flush();
			const auto begin = steady_clock::now();
			for (;;) {
				healthy();
				const auto hr = m_context->GetData(m_done.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
				check(hr, "gpu_drain");
				if (hr == S_OK)
					break;
				if (steady_clock::now() - begin > 2s)
					throw s_failure{ "gpu_drain_timeout" };
				wait(10);
				visible();
			}
			const auto until = steady_clock::now() + 300ms;
			do {
				wait(30);
				visible();
			} while (steady_clock::now() < until);
			const auto size = client();
			if (size.right != m_initial.right || size.bottom != m_initial.bottom || fgui::window->needs_resize())
				throw s_failure{ "milestone_size" };
			m_metrics.m_delays.m_last = {};
		}

	private:
		static bool message(const fgui::s_window_message& msg, LRESULT& result, void* user) {
			if (msg.m_message == WM_CLOSE || (msg.m_message == WM_KEYDOWN && msg.m_wparam == VK_ESCAPE))
				static_cast<c_graphics*>(user)->m_stop = true;
			const auto command = msg.m_message == WM_SYSCOMMAND ? msg.m_wparam & 0xfff0 : 0;
			if (command == SC_SIZE || command == SC_MOVE || command == SC_MOUSEMENU || command == SC_KEYMENU ||
				(msg.m_message >= WM_MOUSEFIRST && msg.m_message <= WM_MOUSELAST) || msg.m_message == WM_KEYDOWN ||
				msg.m_message == WM_KEYUP || msg.m_message == WM_CHAR || msg.m_message == WM_CLOSE) {
				result = 0;
				return true;
			}
			return false;
		}

		void shutdown() {
			m_done.Reset();
			m_context.Reset();
			m_adapter.Reset();
			fgui::render.reset();
			fgui::window.reset();
			m_device = nullptr;
		}

		void messages(bool live) {
			if (!m_queue)
				return;
			const auto count = m_queue->GetNumStoredMessagesAllowedByRetrievalFilter();
			if (m_queue->GetNumMessagesDiscardedByMessageCountLimit())
				throw s_failure{ "debug_messages_lost" };
			for (UINT64 i = 0; i < count; ++i) {
				alignas(D3D11_MESSAGE) std::byte storage[8192];
				SIZE_T bytes = sizeof(storage);
				auto* msg = reinterpret_cast<D3D11_MESSAGE*>(storage);
				check(m_queue->GetMessage(i, msg, &bytes), "debug_message");
				if (live || msg->Severity <= D3D11_MESSAGE_SEVERITY_WARNING)
					m_log.line(std::format("d3d_id={} severity={} live_report={}", static_cast<int>(msg->ID), static_cast<int>(msg->Severity), live));
				if (msg->Severity <= D3D11_MESSAGE_SEVERITY_ERROR)
					throw s_failure{ "debug_layer_error" };
			}
			if (live)
				m_log.line(std::format("d3d_live_messages={} review_required=true", count));
			if (count)
				m_queue->ClearStoredMessages();
		}

		static RECT client() {
			RECT size{};
			if (!GetClientRect(fgui::window->handle, &size))
				throw s_failure{ "client_size" };
			return size;
		}

		static void wait(DWORD ms) {
			if (MsgWaitForMultipleObjectsEx(0, nullptr, ms, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_FAILED)
				throw s_failure{ "message_wait" };
		}

		void visible() {
			const auto start = steady_clock::now();
			bool paused = false;
			for (;;) {
				MSG msg{};
				while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
					if (msg.message == WM_QUIT)
						throw s_closed{};
					TranslateMessage(&msg);
					DispatchMessageW(&msg);
					healthy();
				}
				healthy();
				const auto hwnd = fgui::window->handle;
				DWORD cloaked = 0;
				check(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked)), "cloaked");
				if (!cloaked && IsWindowVisible(hwnd) && !IsIconic(hwnd) && MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL) && !fgui::window->covered_now()) {
					if (paused)
						m_log.line("stage=resumed");
					return;
				}
				if (!paused) {
					m_log.line("stage=paused_visibility");
					paused = true;
					m_metrics.m_delays.m_last = {};
				}
				if (steady_clock::now() - start >= 15s)
					throw s_failure{ "visibility_timeout" };
				wait(100);
			}
		}

		const s_log& m_log;
		s_metrics& m_metrics;
		steady_clock::time_point m_next{};
		RECT m_initial{};
		bool m_stop = false;
		ID3D11Device* m_device = nullptr;
		ComPtr<IDXGIAdapter3> m_adapter;
		ComPtr<ID3D11DeviceContext> m_context;
		ComPtr<ID3D11Query> m_done;
		ComPtr<ID3D11Debug> m_debug;
		ComPtr<ID3D11InfoQueue> m_queue;
		ComPtr<IDXGIDebug1> m_dxgi_debug;
	};
}
