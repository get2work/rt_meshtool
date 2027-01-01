// SPDX-License-Identifier: GPL-3.0-or-later
#include "measurements.h"

#include <dwmapi.h>
#include <flashgui_dx11.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <numbers>
#include <thread>
#include <utility>

#include "core/build/guard.h"
#include "core/build/saved_preview.h"
#include "gpu/figure_gpu.h"

using namespace proof;
using namespace rt_meshtool;
namespace fs = std::filesystem;

namespace {
	constexpr int width = 1240, height = 780, side = 560;
	constexpr float front = -20.f, pitch = 0.f, inspection_zoom = 1.5f;
	constexpr double turn_ms = 4000.;
	struct s_closed {};

	struct s_results {
		uint32_t m_side = side;
		bool m_once = false;
		double m_load = 0., m_upload = 0., m_first = 0., m_visibility_wait = 0.;
		double m_prepare = 0., m_load_cpu = 0., m_prepare_cpu = 0., m_upload_cpu = 0.;
		double m_submit = 0., m_longest_submit = 0.;
		s_interval m_reference, m_turn;
		s_memory m_memory;
		uint64_t m_payload = 0;
		unsigned m_samples = 0, m_calls = 0;
		int m_slots = 0;
		std::string m_model_ms, m_model_max;

		double calls_per_second() const { return m_calls * 1000. / m_turn.m_wall; }

		void report(HANDLE file) const {
			write(file, std::format("client_px={}x{}\nside_px={}\nyaw_deg={}\npitch_deg={}\nvsync=on\n"
				"load_wall_ms={:.3f}\nupload_call_wall_ms={:.3f}\nentry_to_first_gpu_present_ms={:.3f}\n"
				"startup_visibility_wait_ms={:.3f}\nfirst_gpu_present_excluding_visibility_wait_ms={:.3f}\n"
				"reference_draw_wall_ms={:.3f}\nreference_process_cpu_ms={:.3f}\n"
				"turn_present_ok_calls={}\nturn_wall_ms={:.3f}\nturn_present_ok_calls_per_s={:.3f}\nturn_wall_ms_per_call={:.3f}\n"
				"turn_process_cpu_ms={:.3f}\nturn_process_cpu_ms_per_call={:.3f}\nturn_cpu_cores={:.3f}\nmodel_gpu_mean_ms={}\nmodel_gpu_samples={}\n"
				"adapter={}\ndedicated_capacity_bytes={}\nprivate_bytes={}\ndxgi_local_bytes={}\ndxgi_nonlocal_bytes={}\n"
				"model_payload_estimate_bytes={}\n",
				width, height, m_side, front, pitch, m_load, m_upload, m_first, m_visibility_wait,
				m_first - m_visibility_wait, m_reference.m_wall, m_reference.m_cpu,
				m_calls, m_turn.m_wall, calls_per_second(), m_turn.m_wall / m_calls, m_turn.m_cpu, m_turn.m_cpu / m_calls, m_turn.m_cpu / m_turn.m_wall,
				m_model_ms, m_samples, m_memory.m_adapter, m_memory.m_dedicated, m_memory.m_private, m_memory.m_local,
				m_memory.m_nonlocal, m_payload));
			write(file, std::format("reference_side_px={}\nmodel_target={}x{}\nmodel_msaa=4\nload_process_cpu_ms={:.3f}\n"
				"prepare_worker_wall_ms={:.3f}\nprepare_process_cpu_ms={:.3f}\nupload_process_cpu_ms={:.3f}\n"
				"model_submit_wall_mean_ms={:.4f}\nmodel_submit_wall_max_ms={:.4f}\nmodel_gpu_max_ms={}\n"
				"memory_samples={}\npeak_commit_bytes={}\nsampled_peak_private_bytes={}\nsampled_peak_dxgi_local_bytes={}\n"
				"sampled_peak_dxgi_nonlocal_bytes={}\nsampled_peak_dxgi_combined_bytes={}\n",
				side, m_side, m_side, m_load_cpu, m_prepare, m_prepare_cpu, m_upload_cpu, m_submit / m_calls, m_longest_submit, m_model_max,
				m_memory.m_samples, m_memory.m_peak_commit, m_memory.m_peak_private, m_memory.m_peak_local, m_memory.m_peak_nonlocal, m_memory.m_peak_gpu));
		}
	};

	struct s_panel {
		fgui::font_handle m_heading, m_body;
		fgui::image_handle m_cpu, m_gpu;
		s_results m_results;
		bool m_zoomed = false;

		void paint(int frame) const {
			auto& r = *fgui::render;
			const DirectX::XMFLOAT4 ink{ .945f, .973f, .988f, 1.f }, hint{ .69f, .76f, .8f, 1.f };
			const DirectX::XMFLOAT4 mint{ .502f, .902f, .835f, 1.f };
			const auto& data = m_results;
			const bool settled = !data.m_model_ms.empty();
			r.draw_quad({ 0, 0 }, { width, height }, { .047f, .075f, .098f, 1.f });
			for (int i = 0; i < 2; ++i) {
				const int x = i * (width / 2) + 30;
				const auto image = i ? m_gpu : m_cpu;
				r.draw_text(i ? "GPU" : "CPU", { x, 12 }, m_heading, i ? mint : ink);
				r.draw_text(std::format("{}  /  {} px", i ? "Direct3D 11" : "Static reference", i ? data.m_side : side), { x + 52, 16 }, m_body, hint);
				if (i && settled && !data.m_once)
					r.draw_text(m_zoomed ? "150%    Z to fit" : "100%    Z to zoom", { x + 444, 16 }, m_body, mint);
				if (image)
					r.draw_image(image, { x, 58 }, { side, side });
				else
					r.draw_text(m_gpu ? "Drawing reference..." : "Loading model...", { x + 220, 330 }, m_body, hint);
			}
			if (!settled) {
				if (m_gpu && m_cpu && data.m_slots)
					r.draw_text(std::format("Turning and zooming   {:.0f}%", 100. * frame / data.m_slots), { 650, 652 }, m_body, mint);
				return;
			}

			const auto stat = [&](int column, int row, std::string_view label, const std::string& value) {
				const int x = 30 + column / 3 * 620 + column % 3 * 190, y = 642 + row * 60;
				r.draw_text(label, { x, y }, m_body, hint);
				r.draw_text(value, { x, y + 18 }, m_heading, column == 3 && row == 0 ? mint : ink);
			};
			const auto ms = [](double value) { return std::format("{:.2f} ms", value); };
			const auto mib = [](uint64_t bytes) { return std::format("{:.1f} MiB", static_cast<double>(bytes) / (1 << 20)); };
			stat(0, 0, "Reference wall time", ms(data.m_reference.m_wall));
			stat(1, 0, "Reference process CPU", ms(data.m_reference.m_cpu));
			stat(2, 0, "First model Present*", ms(data.m_first - data.m_visibility_wait));
			stat(3, 0, "Successful Present calls", std::format("{:.1f} calls/s", data.calls_per_second()));
			stat(4, 0, "Turn / paced wall time", ms(data.m_turn.m_wall));
			stat(5, 0, "Turn / process CPU", std::format("{:.2f} cores", data.m_turn.m_cpu / data.m_turn.m_wall));
			stat(0, 1, "Model load", ms(data.m_load));
			stat(1, 1, "Process private", mib(data.m_memory.m_private));
			stat(2, 1, "Process GPU local", mib(data.m_memory.m_local));
			stat(3, 1, "GPU model pass (mean)", data.m_samples ? data.m_model_ms + " ms" : data.m_model_ms);
			stat(4, 1, "GPU upload call", ms(data.m_upload));
			stat(5, 1, "GPU payload estimate", mib(data.m_payload));
			r.draw_text(std::format("GPU {} px    /    Yaw {} deg    /    Pitch {} deg       * Excludes visibility waits", data.m_side, front, pitch), { 30, 752 }, m_body, hint);
			r.draw_text(std::format("{}    /    {} / {} Present calls    /    {} GPU samples", data.m_memory.m_adapter, data.m_calls, data.m_slots, data.m_samples), { 650, 752 }, m_body, hint);
		}
	};
}

static void pump() {
	MSG msg{};
	while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
		if (msg.message == WM_QUIT)
			throw s_closed{};
		TranslateMessage(&msg);
		DispatchMessageW(&msg);
	}
	if (!fgui::is_window_alive())
		throw s_closed{};
}

static void wait_messages(DWORD timeout, HANDLE worker = nullptr) {
	if (MsgWaitForMultipleObjectsEx(worker ? 1 : 0, worker ? &worker : nullptr, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_FAILED)
		throw s_failure{ "wait", HRESULT_FROM_WIN32(GetLastError()) };
}

static void healthy(ID3D11Device* device) {
	if (fgui::is_device_lost())
		throw s_failure{ "device_lost", fgui::get_context_status().m_error };
	check(device->GetDeviceRemovedReason(), "device_removed");
}

// Window state published at begin_frame would be too late for the model pass.
static bool visible(HWND window) {
	if (!IsWindowVisible(window) || IsIconic(window))
		return false;
	DWORD cloaked = 0;
	check(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked)), "visibility");
	return !cloaked && MonitorFromWindow(window, MONITOR_DEFAULTTONULL) && !fgui::window->covered_now();
}

static void prepare(ID3D11Device* device, s_results& data, HANDLE file) {
	const auto started = steady_clock::now();
	for (;;) {
		pump();
		healthy(device);
		if (data.m_once && since(started) > 10000.)
			throw s_failure{ "resize_timeout" };
		if (!visible(fgui::window->handle)) {
			data.m_turn.pause();
			const auto waiting = steady_clock::now();
			write(file, "stage=waiting_visibility\n");
			do {
				if (data.m_once && since(started) > 10000.)
					throw s_failure{ "visibility_timeout" };
				wait_messages(100);
				pump();
				healthy(device);
			} while (!visible(fgui::window->handle));
			if (!data.m_first)
				data.m_visibility_wait += since(waiting);
			write(file, "stage=visible\n");
		}
		if (!fgui::window->needs_resize())
			return;
		// FlashGUI consumes the size change by skipping one frame.
		data.m_turn.pause();
		fgui::render->begin_frame();
		healthy(device);
		fgui::render->end_frame();
		healthy(device);
	}
}

static void present(ID3D11Device* device, const s_panel& panel, int frame = 0) {
	auto& renderer = *fgui::render;
	renderer.begin_frame();
	healthy(device);
	const auto size = renderer.target_size();
	if (size.m_x != width || size.m_y != height)
		throw s_failure{ "client_size" };
	panel.paint(frame);
	renderer.end_frame();
	healthy(device);
	fgui::s_frame_stats stats{};
	if (!renderer.get_frame_stats(stats) || !stats.m_presented || stats.m_dropped_instances)
		throw s_failure{ "present_or_dropped_draws" };
}

template <typename fn>
static void on_worker(ID3D11Device* device, const char* step, fn work) {
	bool done = false;
	std::jthread worker([&](std::stop_token stop) {
		try {
			done = !guarded([&] { work(stop); });
		} catch (...) {
			// never copy exception text containing a path into the report
		}
	});
	for (;;) {
		pump();
		healthy(device);
		const auto state = WaitForSingleObject(worker.native_handle(), 0);
		if (state == WAIT_OBJECT_0)
			break;
		if (state != WAIT_TIMEOUT)
			throw s_failure{ "worker_wait" };
		wait_messages(100, worker.native_handle());
	}
	worker.join();
	if (!done)
		throw s_failure{ step };
}

// Desktop counters are not scanouts of this swapchain.
static DWM_TIMING_INFO desktop_timing() {
	DWM_TIMING_INFO timing{};
	timing.cbSize = sizeof(timing);
	if (DwmGetCompositionTimingInfo(nullptr, &timing) != S_OK)
		return {};
	return timing;
}

static void report_upload(HANDLE file, std::string_view label, const s_figure_upload& stats) {
	const auto count = [&](std::string_view resource, const s_figure_upload::s_count& value) {
		write(file, std::format("{}_{}_created={}\n{}_{}_reused={}\n", label, resource, value.m_created, label, resource, value.m_reused));
	};
	count("vb", stats.m_vertices);
	count("ib", stats.m_indices);
	count("material", stats.m_materials);
	count("texture", stats.m_textures);
	write(file, std::format("{}_uploaded_bytes={}\n{}_bc_textures={}\n", label, stats.m_uploaded_bytes, label, stats.m_compressed));
}

// A copied part and a mutated part at the same address. Exercise the full mip tail, not only the top level.
static void prove_reuse(ID3D11Device* device, c_figure_gpu& figure, HANDLE file) {
	s_image fixed;
	fixed.m_width = fixed.m_height = 4;
	fixed.m_pixels.resize(16);
	auto incomplete = std::make_shared<s_bc_chain>(s_bc_chain{ 1, 4, 4, std::vector<uint8_t>(8) });
	fixed.m_bc = incomplete;
	s_image changed = fixed;
	auto bc = std::make_shared<s_bc_chain>(s_bc_chain{ 1, 4, 4, std::vector<uint8_t>(24) });
	changed.m_bc = bc;
	s_figure_shape first;
	first.m_positions = { { -1.f, 0.f, 0.f }, { 0.f, 0.f, 0.f }, { 0.f, 1.f, 0.f } };
	first.m_uvs.resize(3);
	first.m_arms.resize(3);
	first.m_arms[0] = { -.2f, .1f, 1.f, 0.f };
	auto& piece = first.m_pieces.emplace_back();
	piece.m_indices = { 0, 1, 2 };
	piece.m_picture = &fixed;
	piece.m_surface.emplace();
	auto second = first;
	second.m_positions[0][0] = 1.f;
	second.m_arms[0][0] = .2f;
	second.m_pieces[0].m_indices = { 1, 0, 2 };
	second.m_pieces[0].m_picture = &changed;
	second.m_pieces[0].m_surface->m_gain = .8f;
	const s_figure_shape* shapes[]{ &first, &second };
	const auto unsupported = figure.prepare(std::span(shapes).first(1), {});
	if (!unsupported || figure.can_pose(unsupported))
		throw s_failure{ "one_sided_pose" };
	second.m_arms[0][2] = 2.f;
	const auto invalid = figure.prepare(shapes, {});
	if (!invalid || figure.can_pose(invalid))
		throw s_failure{ "invalid_pose_weight" };
	second.m_arms[0][2] = 1.f;
	auto initial = figure.prepare(shapes, {});
	if (!figure.can_pose(initial) || !figure.upload_prepared(std::move(initial)))
		throw s_failure{ "fixture_upload: " + figure.error() };
	healthy(device);
	if (figure.last_upload().m_compressed != 1)
		throw s_failure{ "compressed_fallback" };
	auto copy = first;
	auto picture = fixed;
	copy.m_pieces[0].m_picture = &picture;
	shapes[0] = &copy;
	second.m_positions[0][1] = .25f;
	second.m_pieces[0].m_indices = { 2, 0, 1 };
	second.m_pieces[0].m_surface->m_gain = .6f;
	bc->m_blocks.back() = 1;
	if (!figure.upload(shapes))
		throw s_failure{ "fixture_replace: " + figure.error() };
	healthy(device);
	const auto stats = figure.last_upload();
	report_upload(file, "fixture_change", stats);
	const auto split = [](const s_figure_upload::s_count& value) { return value.m_created == 1 && value.m_reused == 1; };
	if (!split(stats.m_vertices) || !split(stats.m_indices) || !split(stats.m_materials) || !split(stats.m_textures) ||
		stats.m_compressed != 1 || stats.m_uploaded_bytes != 3 * 48 + 3 * 4 + 32 + 24)
		throw s_failure{ "resource_reuse" };
	const auto bytes = figure.bytes();
	if (!figure.draw(front, pitch, 1.f, 0.f, 0.f, 1) || !figure.draw(front, pitch, 1.f, 0.f, 0.f, 2))
		throw s_failure{ "pose_draw: " + figure.error() };
	healthy(device);
	if (figure.bytes() != bytes || !figure.view() || figure.last_upload().m_serial != stats.m_serial)
		throw s_failure{ "pose_payload" };
	figure.reset();
	if (figure.bytes() || figure.view() || figure.last_upload().m_uploaded_bytes)
		throw s_failure{ "model_release" };
	write(file, "resource_reuse=ok\npose_draw_calls=2\nmodel_reset=ok\n");
}

static void compare(HANDLE file, const fs::path& model, steady_clock::time_point start, bool& ready, uint32_t target) {
	const auto milestone = [&](std::string_view phase) {
		write(file, std::format("entry_to_{}_ms={:.3f}\n", phase, since(start)));
	};
	bool zoom_requested = false;
	fgui::s_window_desc desc;
	desc.m_user = &zoom_requested;
	desc.m_on_message = [](const fgui::s_window_message& msg, LRESULT&, void* user) {
		if (msg.m_message == WM_KEYDOWN && msg.m_wparam == 'Z' && !(msg.m_lparam & (1L << 30))) {
			auto& zoom = *static_cast<bool*>(user);
			zoom = !zoom;
		}
		return false;
	};
	desc.m_title = "Mesh Tool  /  Saved model comparison";
	desc.m_size = { width, height };
	desc.m_center = true;
	desc.m_resizable = false;
	desc.m_buttons = fgui::window_button_close | fgui::window_button_minimize;
	desc.m_dpi = fgui::window_dpi::per_monitor;
	desc.m_scale_with_dpi = false;
	desc.m_theme.m_dark = true;
	milestone("dx11_begin");
	if (!fgui::initialize_dx11(desc))
		throw s_failure{ "initialize_dx11" };
	struct s_shutdown {
		~s_shutdown() {
			fgui::render.reset();
			fgui::window.reset();
		}
	} shutdown;
	struct s_window {
		c_figure_gpu m_figure;
		s_panel m_panel;
		~s_window() {
			fgui::render->abandon_frame();
			if (m_panel.m_gpu)
				fgui::render->unload_image(m_panel.m_gpu);
			if (m_panel.m_cpu)
				fgui::render->unload_image(m_panel.m_cpu);
		}
	} window;
	milestone("dx11_ready");
	fgui::set_vsync(true);
	auto& renderer = *fgui::render;
	renderer.set_frame_stats(true);
	auto* device = fgui::dx11_device(renderer);
	if (!device)
		throw s_failure{ "borrow_device" };
	auto& figure = window.m_figure;
	auto& panel = window.m_panel;
	auto& data = panel.m_results;
	data.m_once = target != 0;
	if (target)
		data.m_side = target;
	milestone("fonts_begin");
	panel.m_heading = renderer.get_font(L"Segoe UI", 18, DWRITE_FONT_WEIGHT_SEMI_BOLD);
	panel.m_body = renderer.get_font(L"Segoe UI", 13);
	if (!panel.m_heading || !panel.m_body)
		throw s_failure{ "fonts" };
	milestone("fonts_ready");
	write(file, "stage=checking_visibility\n");
	prepare(device, data, file);
	milestone("loading_ui_begin");
	present(device, panel);
	milestone("loading_ui_present_return");
	write(file, "stage=loading\n");
	std::shared_ptr<const s_saved_figure> scene;
	figure_plan plan;
	data.m_memory.measure(device);
	on_worker(device, "saved_model", [&](std::stop_token stop) {
		const auto cpu = process_ms();
		const auto loading = steady_clock::now();
		scene = load_saved_figure(model, stop);
		data.m_load = since(loading);
		data.m_load_cpu = process_ms() - cpu;
		if (scene) {
			const auto worker_cpu = process_ms();
			const auto preparing = steady_clock::now();
			plan = figure.prepare(scene->m_drawn, stop);
			data.m_prepare = since(preparing);
			data.m_prepare_cpu = process_ms() - worker_cpu;
		}
	});
	if (!scene || scene->m_drawn.empty())
		throw s_failure{ "empty_model" };

	if (!plan)
		throw s_failure{ "prepare_model" };
	data.m_memory.measure(device);
	milestone("load_join");
	write(file, "stage=upload\n");
	prepare(device, data, file);
	milestone("model_init_begin");
	if (!figure.initialize(device, data.m_side))
		throw s_failure{ "model_initialize: " + figure.error() };
	milestone("model_init_done");
	const auto cpu_upload = process_ms();
	const auto uploading = steady_clock::now();
	if (!figure.upload_prepared(std::move(plan)))
		throw s_failure{ "model_upload: " + figure.error() };
	data.m_upload = since(uploading);
	data.m_upload_cpu = process_ms() - cpu_upload;
	const auto cold = figure.last_upload();
	report_upload(file, "initial", cold);
	data.m_memory.measure(device);
	prepare(device, data, file);
	milestone("model_draw_begin");
	if (!figure.draw(front, pitch))
		throw s_failure{ "first_draw: " + figure.error() };
	healthy(device);
	milestone("model_draw_return");
	panel.m_gpu = fgui::import_dx11_image(renderer, figure.view());
	if (!panel.m_gpu)
		throw s_failure{ "import_image" };
	milestone("model_ui_begin");
	present(device, panel);
	data.m_first = since(start);

	write(file, "stage=reference\n");
	{
		// One trusted comparison fixture, same decoded shapes and camera on both sides.
		s_image reference;
		on_worker(device, "cpu_reference", [&](std::stop_token stop) {
			if (!stop.stop_requested()) {
				data.m_reference.resume();
				reference = draw_shapes(scene->m_drawn, side, front, pitch);
				data.m_reference.pause();
			}
		});
		if (reference.m_width != side || reference.m_height != side || reference.m_pixels.size() != side * side)
			throw s_failure{ "reference_size" };
		prepare(device, data, file);
		panel.m_cpu = renderer.load_image(reinterpret_cast<const uint8_t*>(reference.m_pixels.data()), side, side);
		if (!panel.m_cpu)
			throw s_failure{ "reference_image" };
	}
	data.m_memory.measure(device);
	if (data.m_once) {
		on_worker(device, "repeat_prepare", [&](std::stop_token stop) { plan = figure.prepare(scene->m_drawn, stop); });
		prepare(device, data, file);
		const auto repeat = steady_clock::now();
		if (!figure.upload_prepared(std::move(plan)))
			throw s_failure{ "repeat_upload: " + figure.error() };
		write(file, std::format("repeat_upload_call_wall_ms={:.3f}\n", since(repeat)));
		const auto warm = figure.last_upload();
		report_upload(file, "repeat", warm);
		if (warm.m_uploaded_bytes || warm.m_vertices.m_reused != cold.m_vertices.m_created || warm.m_indices.m_reused != cold.m_indices.m_created ||
			warm.m_materials.m_reused != cold.m_materials.m_created || warm.m_textures.m_reused != cold.m_textures.m_created)
			throw s_failure{ "warm_model_reuse" };
		if (!figure.draw(front, pitch))
			throw s_failure{ "repeat_draw: " + figure.error() };
	}
	scene.reset();
	prepare(device, data, file);
	present(device, panel);
	c_model_timer timer(device);
	write(file, "stage=turn\n");
	prepare(device, data, file);
	constexpr DWORD high_resolution = 0x02; // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, Windows 10 1803+
	std::unique_ptr<void, decltype(&CloseHandle)> wake(CreateWaitableTimerExW(nullptr, nullptr, high_resolution,
		SYNCHRONIZE | TIMER_MODIFY_STATE), CloseHandle);
	if (!wake)
		throw s_failure{ "create_pacing_timer", HRESULT_FROM_WIN32(GetLastError()) };
	MONITORINFOEXW monitor{};
	monitor.cbSize = sizeof(monitor);
	DEVMODEW mode{};
	mode.dmSize = sizeof(mode);
	const auto display = MonitorFromWindow(fgui::window->handle, MONITOR_DEFAULTTONEAREST);
	const bool known = GetMonitorInfoW(display, &monitor) && EnumDisplaySettingsW(monitor.szDevice, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1;
	const auto before = desktop_timing();
	const auto ratio = before.rateRefresh;
	const double hz = ratio.uiDenominator ? static_cast<double>(ratio.uiNumerator) / ratio.uiDenominator : 0.;
	// The desktop rate can belong to a faster monitor. Keep fractional rates when the two agree.
	const bool monitor_limit = known && (hz < 1. || hz > mode.dmDisplayFrequency + 1.);
	const double rate = monitor_limit ? static_cast<double>(mode.dmDisplayFrequency) : hz >= 1. ? hz : 60.;
	const double target_hz = (std::min)(rate, 240.);
	const double tick_ms = 1000. / target_hz;
	const int slots = static_cast<int>(turn_ms * target_hz / 1000.);
	data.m_slots = slots;
	const auto serial = figure.last_upload().m_serial;
	const auto desktop_start = steady_clock::now();
	auto measured = desktop_start;
	data.m_turn.resume();
	for (int slot = 1; slot <= slots; ++slot) {
		// Use whole refresh periods and skip missed slots rather than submitting a burst.
		const double deadline = tick_ms * slot;
		for (;;) {
			const double left = deadline - data.m_turn.m_wall - since(data.m_turn.m_start);
			if (left <= 0.)
				break;
			LARGE_INTEGER due{};
			due.QuadPart = -static_cast<LONGLONG>(std::ceil(left * 10000.));
			if (!SetWaitableTimer(wake.get(), &due, 0, nullptr, nullptr, FALSE))
				throw s_failure{ "arm_pacing_timer", HRESULT_FROM_WIN32(GetLastError()) };
			wait_messages(static_cast<DWORD>(std::ceil(left)) + 10, wake.get());
			pump();
			healthy(device);
		}
		prepare(device, data, file);
		data.m_turn.resume();
		const double elapsed = data.m_turn.m_wall + since(data.m_turn.m_start);
		if (elapsed >= deadline + tick_ms)
			slot = static_cast<int>((std::min)(elapsed / tick_ms, static_cast<double>(slots)));
		const double phase = std::numbers::pi * slot / slots;
		const float turn = slot == slots ? 0.f : static_cast<float>(std::sin(phase));
		const float yaw = front + 32.f * turn;
		const float zoom = 1.f + .25f * turn * turn;
		timer.begin();
		const auto submitting = steady_clock::now();
		if (!figure.draw(yaw, pitch, zoom))
			throw s_failure{ "turn_draw: " + figure.error() };
		const auto submit = since(submitting);
		timer.end();
		data.m_submit += submit;
		data.m_longest_submit = (std::max)(data.m_longest_submit, submit);
		healthy(device);
		present(device, panel, slot);
		++data.m_calls;
		if (since(measured) >= 250.) {
			data.m_memory.measure(device);
			measured = steady_clock::now();
		}
	}
	data.m_turn.pause();
	const auto after = desktop_timing();
	if (figure.last_upload().m_serial != serial)
		throw s_failure{ "camera_reupload" };
	write(file, "turn_model_uploads=0\n");
	write(file, std::format("turn_target_ms={}\nturn_peak_zoom_target=1.25\nturn_slots={}\nturn_target_hz={:.3f}\nturn_skipped_slots={}\npacing={}\ndesktop_elapsed_including_pauses_ms={:.3f}\n"
		"window_displayed_frames=unavailable\n", turn_ms, slots, target_hz, slots - static_cast<int>(data.m_calls),
		rate > 240. ? "capped_240" : monitor_limit ? "monitor_period" : hz >= 1. ? "dwm_refresh_period" : "fallback_60", since(desktop_start)));
	if (known)
		write(file, std::format("monitor_nominal_refresh_hz={}\n", mode.dmDisplayFrequency));
	if (hz >= 1.)
		write(file, std::format("dwm_nominal_refresh_hz={:.3f}\n", hz));
	if (before.cbSize && after.cbSize && after.cRefresh > before.cRefresh)
		write(file, std::format("desktop_dwm_refresh_delta={}\n", after.cRefresh - before.cRefresh));
	if (before.cbSize && after.cbSize && after.cFrameConfirmed > before.cFrameConfirmed)
		write(file, std::format("desktop_dwm_confirmed_frame_id_delta={}\n", after.cFrameConfirmed - before.cFrameConfirmed));
	data.m_memory.measure(device);
	data.m_payload = figure.bytes();
	timer.poll();
	data.m_samples = timer.valid();
	data.m_model_ms = timer.mean_ms();
	data.m_model_max = timer.max_ms();
	prepare(device, data, file);
	present(device, panel);
	data.report(file);
	if (data.m_once) {
		if (!data.m_samples)
			throw s_failure{ "missing_gpu_samples" };
		write(file, "stage=reuse_check\n");
		prepare(device, data, file);
		renderer.unload_image(panel.m_gpu);
		panel.m_gpu = {};
		prove_reuse(device, figure, file);
		healthy(device);
		write(file, "stage=ready\n");
		return;
	}
	write(file, "stage=ready\n");
	zoom_requested = false;
	ready = true;
	for (;;) {
		wait_messages(1000);
		pump();
		healthy(device);
		if (zoom_requested != panel.m_zoomed || fgui::window->needs_resize()) {
			prepare(device, data, file);
			if (zoom_requested != panel.m_zoomed) {
				panel.m_zoomed = zoom_requested;
				if (!figure.draw(front, pitch, panel.m_zoomed ? inspection_zoom : 1.f))
					throw s_failure{ "inspection_draw: " + figure.error() };
				healthy(device);
			}
			present(device, panel);
			write(file, panel.m_zoomed ? "inspection=zoomed\n" : "inspection=fitted\n");
		}
	}
}

static int run(HANDLE file, const fs::path& model, steady_clock::time_point start, uint32_t target) {
	bool ready = false;
	try {
		SYSTEMTIME now{};
		GetSystemTime(&now);
		write(file, std::format("started_utc={:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z\nstage=started\n",
			now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, now.wMilliseconds));
		if (!SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS) || !SetProcessAffinityMask(GetCurrentProcess(), 0xf0000))
			throw s_failure{ "scheduling", HRESULT_FROM_WIN32(GetLastError()) };
		compare(file, model, start, ready, target);
		write(file, "stage=closed\n");
		return 0;
	} catch (const s_closed&) {
		write(file, ready ? "stage=closed\n" : "stage=cancelled\n");
		return ready ? 0 : 3;
	} catch (const s_failure& error) {
		write(file, std::format("stage=error\nstep={}\n", error.m_step));
		if (error.m_hr)
			write(file, std::format("hr=0x{:08X}\n", static_cast<unsigned>(error.m_hr)));
	} catch (...) {
		write(file, "stage=error\nstep=exception\n");
	}
	return 1;
}

int WINAPI wWinMain(_In_ HINSTANCE, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int) {
	const auto start = steady_clock::now();
	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
	try {
		int count = 0;
		std::unique_ptr<wchar_t*, decltype(&LocalFree)> args(CommandLineToArgvW(GetCommandLineW(), &count), LocalFree);
		if (!args || (count != 3 && count != 5))
			return 2;
		// --side selects one bounded offscreen benchmark; the default stays interactive for visual comparison.
		uint32_t target = 0;
		if (count == 5) {
			if (std::wstring_view(args.get()[3]) != L"--side")
				return 2;
			for (const auto digit : std::wstring_view(args.get()[4])) {
				if (digit < L'0' || digit > L'9')
					return 2;
				target = target * 10 + static_cast<uint32_t>(digit - L'0');
				if (target > preview_side_limit)
					return 2;
			}
			if (target < 16)
				return 2;
		}
		const fs::path model(args.get()[1]), output(args.get()[2]);
		if (!model.is_absolute() || !output.is_absolute())
			return 2;
		const HANDLE file = CreateFileW(output.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (file == INVALID_HANDLE_VALUE)
			return 2;
		std::unique_ptr<void, decltype(&CloseHandle)> close(file, CloseHandle);
		return run(file, model, start, target);
	} catch (...) {
		return 1;
	}
}
