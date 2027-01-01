// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/window.h"

#include <d3d11.h>
#include <flashgui_dx11.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cwchar>
#include <exception>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

#include "app/page.h"
#include "app/preview_target.h"
#include "app/resource.h"
#include "app/shell.h"
#include "app/widgets.h"
#include "session/session.h"
#include "system/sp_target.h"
#include "system/studio_settings.h"

using namespace rt_meshtool;
using steady_clock = std::chrono::steady_clock;

static constexpr int most_restarts = 3; // of a graphics device that was lost

static LPCWSTR cursor_id(fgui::ui_cursor cursor) {
	switch (cursor) {
	case fgui::ui_cursor::hand: return IDC_HAND;
	case fgui::ui_cursor::text: return IDC_IBEAM;
	case fgui::ui_cursor::resize: return IDC_SIZENWSE;
	default: return IDC_ARROW;
	}
}

namespace {
	// everything that outlives the graphics device
	struct s_app {
		explicit s_app(const s_window_options& options)
			: m_options(options), m_size(options.m_size) {
			if (options.m_snapshot)
				return;
			const auto saved = options.uses_settings() ? find_studio_settings(options.m_start) : std::nullopt;
			m_session.emplace(options.m_converter, options.m_start, options.m_self_update, options.m_updated,
				saved ? std::optional{ saved->m_settings.m_game } : std::nullopt);
			const auto& scripts = m_session->status().m_scripts;
			if (!saved || !options.uses_settings(scripts) || scripts.m_path != saved->m_scripts)
				return;
			const auto& settings = saved->m_settings;
			m_size = { static_cast<float>(settings.m_width), static_cast<float>(settings.m_height) };
			m_page.restore(settings, scripts.m_path);
		}

		void close() {
			m_size = fgui::window->desc().m_size; // normal client size in window units, also when maximized
			fgui::window->close();
		}

		void save() const {
			if (!m_session || !m_options.uses_settings(m_session->status().m_scripts))
				return;
			const auto& status = m_session->status();
			auto settings = m_page.preferences(status);
			settings.m_width = static_cast<int>(std::lround(m_size.m_x));
			settings.m_height = static_cast<int>(std::lround(m_size.m_y));
			if (!write_studio_settings(status.m_scripts.m_path, settings))
				OutputDebugStringW(L"Mesh Tool: could not save window preferences.\n");
		}

		const s_window_options& m_options;
		fgui::s_pointf m_size;
		std::optional<c_session> m_session;
		c_page m_page;
		std::vector<std::filesystem::path> m_dropped;
		bool m_hardware = false;
		bool m_closing = false;
		bool m_close_pending = false;
	};
}

static bool on_message(const fgui::s_window_message& message, LRESULT& result, void* user) {
	if (message.m_message == WM_CLOSE)
		static_cast<s_app*>(user)->m_close_pending = true;
	if (message.m_message != WM_DROPFILES)
		return false;
	try {
		static_cast<s_app*>(user)->m_dropped = dropped_paths(reinterpret_cast<HDROP>(message.m_wparam));
	} catch (const std::exception&) {
		// out of memory, then nothing was dropped
	}
	if (fgui::window)
		SetForegroundWindow(fgui::window->handle); // the explorer keeps the focus, and without it no preview is drawn
	if (fgui::render)
		fgui::render->wake(); // this message alone does not end the rest
	result = 0;
	return true;
}

static void act(s_app& app, const s_action& wanted) {
	auto& session = *app.m_session;
	const auto& status = session.status();
	const auto* const game = page_game(status);
	if (app.m_options.m_instead && (wanted.m_kind == action::browse_scripts || wanted.m_kind == action::browse_game ||
		wanted.m_kind == action::select_game || wanted.m_kind == action::toggle_update))
		return; // never redirect the pretended converter into a real library
	const bool sp = game && game->m_id == game_id::silver_palace;
	const HWND owner = fgui::window->handle;
	switch (wanted.m_kind) {
	case action::none: break;
	case action::browse_scripts:
		if (const auto folder = browse_folder(owner, sp ? L"Choose the scripts folder containing rt_sp" : L"Choose the Perception folder your scripts are in"); !folder.empty())
			session.choose_scripts(folder);
		break;
	case action::browse_game:
		if (const auto folder = browse_folder(owner, L"Choose the Genshin Impact or Silver Palace installation folder"); !folder.empty())
			session.choose_game(folder);
		break;
	case action::browse_mod:
		session.open_mod(browse_folder(owner, sp ? L"Choose a folder with a Silver Palace model" : L"Choose the folder of the mod"));
		break;
	case action::browse_zip:
		session.open_mod(browse_mod_file(owner, sp));
		break;
	case action::select_game: session.select_game(wanted.m_index); break;
	case action::choose_mod: session.choose_mod(wanted.m_index); break;
	case action::convert: session.convert(); break;
	case action::preset_edit:
	case action::edit_apply:
	case action::edit_cancel:
	case action::preset_save:
	case action::preset_update:
	case action::preset_preview:
	case action::preset_remove:
	case action::wardrobe_save:
	case action::wardrobe_discard_draft:
	case action::wardrobe_prepare:
	case action::wardrobe_publish:
	case action::wardrobe_discard:
		session.wardrobe_action(wanted.m_kind, wanted.m_index);
		break;
	case action::replace: session.answer_replace(true); break;
	case action::keep: session.answer_replace(false); break;
	case action::cancel: session.cancel(); break;
	case action::save_again: session.save_again(); break;
	case action::copy_details: copy_text(owner, app.m_page.copy_details()); break;
	case action::make_preview:
		if (sp && !app.m_options.m_instead)
			session.make_preview(wanted.m_index);
		break;
	case action::uninstall:
	case action::open_target: {
		const auto index = static_cast<size_t>(wanted.m_index);
		if (!sp || app.m_options.m_instead || status.m_refreshing_models || status.m_managing || index >= status.m_models.size())
			break;
		const auto& row = status.m_models[index];
		const auto& install = row.m_install;
		if (row.m_model.m_manifest.m_game_id != game->m_id || install.m_folder.empty() || install.m_folder != row.m_model.m_folder)
			break;
		if (wanted.m_kind == action::open_target) {
			const auto folder = install.m_target.parent_path();
			if (folder == rt_meshtool::sp::target_folder(game->m_folder) && _wcsicmp(install.m_target.extension().c_str(), L".pak") == 0)
				open_folder(owner, folder);
		} else {
			session.uninstall(wanted.m_index);
		}
		break;
	}
	case action::uninstall_all:
		if (sp && !app.m_options.m_instead)
			session.uninstall_all();
		break;
	case action::refresh_models:
		if (sp)
			session.refresh_models();
		else
			session.refresh();
		break;
	case action::remove: session.remove(wanted.m_index); break;
	case action::remove_again: session.remove_again(); break;
	case action::toggle_update: session.toggle_update(); break;
	case action::convert_again: session.convert_again(wanted.m_index); break;
	case action::edit_model: session.edit_model(wanted.m_index); break;
	case action::edit_group: session.edit_group(wanted.m_index, {}, wanted.m_member); break;
	case action::edit_model_folder:
	case action::edit_model_zip:
	case action::edit_group_folder:
	case action::edit_group_zip: {
		const bool folder = wanted.m_kind == action::edit_model_folder || wanted.m_kind == action::edit_group_folder;
		const auto source = folder ? browse_folder(owner, L"Choose the original mod folder") : browse_mod_file(owner, false);
		if (source.empty())
			break;
		if (wanted.m_kind == action::edit_group_folder || wanted.m_kind == action::edit_group_zip)
			session.edit_group(wanted.m_index, source, wanted.m_member);
		else
			session.edit_model(wanted.m_index, source);
		break;
	}
	case action::open_folder: {
		const auto index = static_cast<size_t>(wanted.m_index);
		if (index < status.m_models.size())
			open_folder(owner, status.m_models[index].m_model.m_folder);
		else if (wanted.m_index == -1 && !status.m_done_folder.empty())
			open_folder(owner, status.m_done_folder);
		break;
	}
	case action::stop_and_close:
		session.cancel_for_close();
		app.m_closing = true;
		break;
	case action::stay: break;
	}
}

// false: the graphics device is lost
static bool run(s_app& app) {
	fgui::c_ui_context ui;
	c_widgets widgets(*fgui::render);
	int ui_size = app.m_page.ui_size();
	widgets.style(ui, ui_size);
	const auto open_genshin = app.m_options.m_converter.m_open_preview;
	const auto open_sp = app.m_options.m_converter.m_sp.m_open_preview;
	const auto wake = [] { fgui::render->wake(); };
	const auto make_target = [&app]() -> std::unique_ptr<c_preview_target> {
		if (!app.m_hardware)
			return {};
		return std::make_unique<c_dx11_preview_target>(*fgui::render);
	};
	c_preview_pictures previews(*fgui::render, nullptr, wake, make_target());
	c_preview_pictures saved(*fgui::render, app.m_options.m_open_saved_preview, wake, make_target());
	app.m_page.set_previews(&previews, &saved);
	const struct s_unset {
		c_page& m_page;
		~s_unset() {
			fgui::render->abandon_frame(); // on exceptions, drop queued draws before their images
			m_page.set_previews(nullptr);
		}
	} unset{ app.m_page };
	auto& session = app.m_session;
	auto last_frame = steady_clock::now();
	for (;;) {
		MSG msg{};
		while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
			if (msg.message == WM_QUIT)
				return true;
			TranslateMessage(&msg);
			DispatchMessageW(&msg);
		}
		if (!fgui::is_window_alive())
			return true;
		if (fgui::is_device_lost())
			return false;

		const auto start = steady_clock::now();
		const float seconds = std::chrono::duration<float>(start - last_frame).count();
		last_frame = start;
		if (session) {
			if (!app.m_dropped.empty() && !app.m_options.m_instead)
				session->drop(std::exchange(app.m_dropped, {}));
			session->update();
			if (session->status().m_update_restart)
				app.m_closing = true; // the new exe is started, this one goes
		}

		const bool covered = fgui::window->covered_now();
		if (app.m_closing || (covered && !app.m_close_pending)) {
			app.m_page.pause_views();
			if (app.m_closing && (!session || !session->busy()))
				app.close();
			else if (MsgWaitForMultipleObjectsEx(0, nullptr, 100, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_FAILED)
				throw std::runtime_error("Cannot wait for window messages");
			continue;
		}
		if (!covered && !fgui::window->needs_resize()) {
			previews.prepare_view();
			saved.prepare_view();
		}
		fgui::render->begin_frame();
		const auto& window = fgui::window->state();
		if (window.m_focus_changed && window.m_focused) {
			if (session)
				session->refresh();
			widgets.retry_failed_cards();
		}
		if (window.m_close_requested) {
			app.m_close_pending = false;
			if (session && session->status().locked()) {
				app.m_page.ask_close();
			} else {
				if (session)
					session->cancel_for_close();
				app.m_closing = true;
			}
		}

		if (covered || app.m_closing) {
			fgui::render->abandon_frame();
			continue;
		}
		if (ui_size != app.m_page.ui_size()) {
			ui_size = app.m_page.ui_size();
			widgets.style(ui, ui_size);
		}
		ui.begin_frame(*fgui::render, seconds);
		widgets.begin_frame(ui);
		const auto show = [&](const s_status& status, s_form& form) {
			const auto* const game = page_game(status);
			open_preview_function* open = nullptr;
			if (game && (status.m_mod_state == mod_state::ready || (status.m_mod_state == mod_state::several && !status.m_mod_folder.empty()))) {
				switch (game->m_id) {
				case game_id::genshin: open = open_genshin; break;
				case game_id::silver_palace: open = open_sp; break;
				}
			}
			previews.begin_source(open, status.m_mod_folder, game ? game->m_folder : std::filesystem::path(), status.m_mod_serial, status.m_mod_keep);
			const bool focused = window.m_visible && window.m_focused && window.m_mode != fgui::window_mode::minimized;
			const auto answer = app.m_page.draw(ui, widgets, status, form, focused, covered);
			previews.end_frame();
			return answer;
		};
		s_action wanted;
		bool acts = session.has_value();
		if (app.m_options.m_instead) {
			s_status status;
			s_form local;
			auto& form = app.m_options.m_snapshot && app.m_options.m_snapshot_form ? *app.m_options.m_snapshot_form : local;
			if ((!session || !session->status().locked()) && app.m_options.m_instead(ui, status, form)) {
				acts = false;
				wanted = show(status, form);
			} else if (session && app.m_dropped.size() == 1) {
				session->open_mod(app.m_dropped.front()); // never choose a scripts folder in the demo
			}
			app.m_dropped.clear();
		}
		if (acts)
			wanted = show(session->status(), session->form());
		ui.end_frame();

		const float tooltip = widgets.end_frame(*fgui::render, seconds);
		float rest = ui.output().m_redraw_after;
		if (tooltip >= 0.f)
			rest = rest < 0.f ? tooltip : (std::min)(rest, tooltip);
		const float turn = app.m_page.redraw_after();
		if (turn >= 0.f)
			rest = rest < 0.f ? turn : (std::min)(rest, turn);
		if (wanted.m_kind != action::none || previews.view_due() || saved.view_due())
			rest = 0.f; // the next frame applies actions and pending camera changes
		fgui::window->set_cursor(cursor_id(ui.output().m_cursor));
		fgui::render->redraw_after(rest);
		fgui::render->end_frame();

		// after the frame: some of it opens a dialog of windows
		if (acts && !app.m_closing)
			act(app, wanted);
	}
}

// the renderer has to go before its window
static void shut_down() {
	fgui::render->wait_for_gpu();
	fgui::render.reset();
	fgui::window.reset();
}

static int fail(const wchar_t* text) {
	MessageBoxW(nullptr, text, L"rt_meshtool", MB_OK | MB_ICONERROR);
	return 1;
}

static bool hardware_adapter() {
	using Microsoft::WRL::ComPtr;
	auto* const device = fgui::dx11_device(*fgui::render);
	ComPtr<IDXGIDevice> dxgi;
	ComPtr<IDXGIAdapter> adapter;
	ComPtr<IDXGIAdapter1> info;
	DXGI_ADAPTER_DESC1 desc{};
	return device && SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) && SUCCEEDED(dxgi->GetAdapter(&adapter)) &&
		SUCCEEDED(adapter.As(&info)) && SUCCEEDED(info->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE);
}

static bool open(s_app& app) {
	const auto& options = app.m_options;
	fgui::s_window_desc desc;
	desc.m_title = options.m_title;
	desc.m_size = app.m_size;
	desc.m_min_size = { 680.f, 500.f };
	desc.m_center = true;
	desc.m_icon_resource = resource_icon;
	desc.m_dpi = fgui::window_dpi::per_monitor;
	desc.m_theme.m_dark = true; // like the page below it
	desc.m_ask_before_close = true;
	desc.m_extra_ex_style = WS_EX_ACCEPTFILES;
	desc.m_on_message = on_message;
	desc.m_user = &app;
	if (options.m_scale > 0.f) {
		desc.m_scale_with_dpi = false;
		for (float* const size : { &desc.m_size.m_x, &desc.m_size.m_y, &desc.m_min_size.m_x, &desc.m_min_size.m_y })
			*size *= options.m_scale;
	}
	if (!fgui::initialize_dx11(desc))
		return false;
	app.m_hardware = hardware_adapter();
	app.m_page.set_hardware(app.m_hardware);
	fgui::set_vsync(true);
	fgui::set_max_fps(app.m_hardware ? 1000.f : 60.f); // one millisecond safety floor even if Present stops blocking
	if (options.m_scale > 0.f)
		fgui::render->set_dpi_scale(options.m_scale);
	if (app.m_session)
		app.m_session->set_wake([] { fgui::render->wake(); });
	return true;
}

static int run_app(const s_window_options& options) {
	s_app app(options);
	app.m_page.set_no_drop(runs_as_administrator());
	if (app.m_session)
		app.m_session->open_mod(options.m_mod);
	for (int i = 0; i < most_restarts; ++i) {
		if (!open(app))
			return fail(L"The window could not be opened: Direct3D 11 is not available.");
		bool closed = false;
		try {
			closed = run(app);
		} catch (const std::exception&) {
			if (app.m_session)
				app.m_session->set_wake({});
			fgui::render->abandon_frame(); // it can still be open
			shut_down();
			return fail(L"rt_meshtool had to stop because of an unexpected error.");
		}
		if (app.m_session)
			app.m_session->set_wake({}); // the worker may go on, but not call a renderer that is gone
		shut_down();
		if (closed) {
			app.save();
			return 0;
		}
		if (options.m_snapshot)
			return 1;
	}
	return fail(L"The graphics card was reset several times. Start rt_meshtool again.");
}

int run_window(const s_window_options& options) {
	// for the dialogs of windows and its decoder of pictures
	const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
	int result = 1;
	try {
		result = run_app(options);
	} catch (const std::exception&) {
		fail(L"rt_meshtool had to stop because of an unexpected error.");
	}
	if (SUCCEEDED(com))
		CoUninitialize();
	return result;
}
