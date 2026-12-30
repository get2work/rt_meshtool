// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/window.h"

#include <flashgui_dx11.h>

#include <chrono>
#include <exception>
#include <utility>
#include <vector>

#include "app/page.h"
#include "app/resource.h"
#include "app/shell.h"
#include "app/widgets.h"
#include "session/session.h"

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
			: m_options(options), m_session(options.m_converter, options.m_start, options.m_self_update, options.m_updated) {}

		const s_window_options& m_options;
		c_session m_session;
		c_page m_page;
		std::vector<std::filesystem::path> m_dropped;
		bool m_closing = false;
	};
}

static bool on_message(const fgui::s_window_message& message, LRESULT& result, void* user) {
	if (message.m_message != WM_DROPFILES)
		return false;
	try {
		static_cast<s_app*>(user)->m_dropped = dropped_paths(reinterpret_cast<HDROP>(message.m_wparam));
	} catch (const std::exception&) {
		// out of memory, then nothing was dropped
	}
	if (fgui::render)
		fgui::render->wake(); // this message alone does not end the rest
	result = 0;
	return true;
}

static void act(s_app& app, const s_action& wanted) {
	auto& session = app.m_session;
	const auto* const game = page_game(session.status());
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
		session.open_mod(browse_folder(owner, sp ? L"Choose a folder with Silver Palace assets" : L"Choose the folder of the mod"));
		break;
	case action::browse_zip:
		session.open_mod(browse_mod_file(owner, sp));
		break;
	case action::select_game: session.select_game(wanted.m_index); break;
	case action::choose_mod: session.choose_mod(session.form().m_mod); break;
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
	case action::copy_details: copy_text(owner, session.status().m_details); break;
	case action::remove: session.remove(wanted.m_index); break;
	case action::remove_again: session.remove_again(); break;
	case action::toggle_update: session.toggle_update(); break;
	case action::convert_again: session.convert_again(wanted.m_index); break;
	case action::edit_model: session.edit_model(wanted.m_index); break;
	case action::edit_group: session.edit_group(wanted.m_index); break;
	case action::edit_model_folder:
	case action::edit_model_zip:
	case action::edit_group_folder:
	case action::edit_group_zip: {
		const bool folder = wanted.m_kind == action::edit_model_folder || wanted.m_kind == action::edit_group_folder;
		const auto source = folder ? browse_folder(owner, L"Choose the original mod folder") : browse_mod_file(owner, false);
		if (source.empty())
			break;
		if (wanted.m_kind == action::edit_group_folder || wanted.m_kind == action::edit_group_zip)
			session.edit_group(wanted.m_index, source);
		else
			session.edit_model(wanted.m_index, source);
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
	widgets.style(ui);
	const auto open_genshin = app.m_options.m_converter.m_open_preview;
	const auto open_sp = app.m_options.m_converter.m_sp.m_open_preview;
	c_preview_pictures previews(*fgui::render, nullptr, [] { fgui::render->wake(); });
	c_preview_pictures saved(*fgui::render, app.m_options.m_open_saved_preview, [] { fgui::render->wake(); });
	app.m_page.set_previews(&previews, &saved);
	const struct s_unset {
		c_page& m_page;
		~s_unset() { m_page.set_previews(nullptr); }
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
		if (!app.m_dropped.empty())
			session.drop(std::exchange(app.m_dropped, {}));
		session.update();
		if (session.status().m_update_restart)
			app.m_closing = true; // the new exe is started, this one goes

		fgui::render->begin_frame();
		ui.begin_frame(*fgui::render, seconds);
		widgets.begin_frame(ui);
		const auto& window = fgui::window->state();
		if (window.m_focus_changed && window.m_focused) {
			session.refresh();
			widgets.retry_failed_cards();
		}
		if (window.m_close_requested) {
			if (session.status().locked()) {
				app.m_page.ask_close();
			} else {
				session.cancel_for_close();
				app.m_closing = true;
			}
		}

		const auto show = [&](const s_status& status, s_form& form) {
			const auto* const game = page_game(status);
			open_preview_function* open = nullptr;
			if (game && status.m_mod_state == mod_state::ready) {
				switch (game->m_id) {
				case game_id::genshin: open = open_genshin; break;
				case game_id::silver_palace: open = open_sp; break;
				}
			}
			previews.begin_source(open, status.m_mod_folder, game ? game->m_folder : std::filesystem::path(), status.m_mod_serial, status.m_mod_keep);
			const bool focused = window.m_visible && window.m_focused && window.m_mode != fgui::window_mode::minimized;
			const auto answer = app.m_page.draw(ui, widgets, status, form, focused, window.m_covered);
			previews.end_frame();
			return answer;
		};
		s_action wanted;
		bool acts = true;
		if (app.m_options.m_instead) {
			auto status = session.status();
			auto form = session.form();
			acts = !app.m_options.m_instead(ui, status, form);
			wanted = acts ? show(session.status(), session.form()) : show(status, form);
		} else {
			wanted = show(session.status(), session.form());
		}
		ui.end_frame();

		const float tooltip = widgets.end_frame(*fgui::render, seconds);
		float rest = ui.output().m_redraw_after;
		if (tooltip >= 0.f)
			rest = rest < 0.f ? tooltip : (std::min)(rest, tooltip);
		const float turn = app.m_page.redraw_after();
		if (turn >= 0.f)
			rest = rest < 0.f ? turn : (std::min)(rest, turn);
		if (wanted.m_kind != action::none)
			rest = 0.f; // what it changes is seen in the next frame
		fgui::window->set_cursor(cursor_id(ui.output().m_cursor));
		fgui::render->redraw_after(rest);
		fgui::render->end_frame();

		// after the frame: some of it opens a dialog of windows
		if (acts)
			act(app, wanted);
		if (app.m_closing && !session.busy())
			fgui::window->close();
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

static bool open(s_app& app) {
	const auto& options = app.m_options;
	fgui::s_window_desc desc;
	desc.m_title = options.m_title;
	desc.m_size = options.m_size;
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
	fgui::set_max_fps(120.f);
	if (options.m_scale > 0.f)
		fgui::render->set_dpi_scale(options.m_scale);
	app.m_session.set_wake([] { fgui::render->wake(); });
	return true;
}

static int run_app(const s_window_options& options) {
	s_app app(options);
	app.m_page.set_no_drop(runs_as_administrator());
	app.m_session.open_mod(options.m_mod);
	for (int i = 0; i < most_restarts; ++i) {
		if (!open(app))
			return fail(L"The window could not be opened: Direct3D 11 is not available.");
		bool closed = false;
		try {
			closed = run(app);
		} catch (const std::exception&) {
			app.m_session.set_wake({});
			fgui::render->abandon_frame(); // it can still be open
			shut_down();
			return fail(L"rt_meshtool had to stop because of an unexpected error.");
		}
		app.m_session.set_wake({}); // the worker may go on, but not call a renderer that is gone
		shut_down();
		if (closed)
			return 0;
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
