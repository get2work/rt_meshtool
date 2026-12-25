// SPDX-License-Identifier: GPL-3.0-or-later
// the window with a converter that only pretends, to try it and to look at every state. it is no part of a release
#include <Windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cwchar>
#include <string>
#include <string_view>

#include "app/window.h"
#include "demo/pretend.h"
#include "demo/states.h"
#include "system/files.h"
#include "system/scripts_folder.h"

using namespace rt_meshtool;

static constexpr wchar_t usage[] =
	L"rt_meshtool_demo [--state NAME] [--scale 1.5] [--size 760x740] [--folder FOLDER] [--mod NAME] [--clean]\n\n"
	L"--state  shows one state. Without it the window works, with a converter that only pretends.\n"
	L"--mod    opens one of the invented mods.\n"
	L"--clean  without the small window that switches the states.";

namespace {
	struct s_demo {
		int m_state = -1; // of demo_states, -1: the window works
		bool m_clean = false;
		std::vector<s_model> m_models;
		std::filesystem::path m_folder = program_folder() / "demo";
		std::filesystem::path m_mod;
	};
}

static bool parse_options(s_demo& demo, s_window_options& options) {
	int count = 0;
	wchar_t** const words = CommandLineToArgvW(GetCommandLineW(), &count);
	bool good = words != nullptr;
	for (int i = 1; good && i < count; ++i) {
		const std::wstring_view word = words[i];
		if (word == L"--clean") {
			demo.m_clean = true;
			continue;
		}
		good = i + 1 < count;
		if (!good)
			break;
		const wchar_t* const value = words[++i];
		if (word == L"--state") {
			const auto& states = demo_states();
			const auto name = to_utf8(value);
			const auto state = std::find_if(states.begin(), states.end(), [&](const s_demo_state& each) { return each.m_name == name; });
			demo.m_state = static_cast<int>(state - states.begin());
			good = state != states.end();
		} else if (word == L"--scale") {
			options.m_scale = static_cast<float>(std::wcstod(value, nullptr));
			good = options.m_scale >= 0.5f && options.m_scale <= 4.f;
		} else if (word == L"--size") {
			good = swscanf_s(value, L"%fx%f", &options.m_size.m_x, &options.m_size.m_y) == 2;
		} else if (word == L"--folder") {
			demo.m_folder = value;
		} else if (word == L"--mod") {
			demo.m_mod = value;
		} else {
			good = false;
		}
	}
	LocalFree(words);
	return good;
}

static void draw_switch(fgui::c_ui_context& ui, s_demo& demo) {
	const auto& states = demo_states();
	const int count = static_cast<int>(states.size());
	static fgui::s_rectf place = fgui::s_rectf::from_extent({ 330.f, 620.f }, { 410.f, 100.f });
	fgui::s_ui_window_desc desc;
	desc.m_placement = &place;
	if (const auto window = ui.window("demo", "Demo", desc)) {
		std::vector<std::string_view> names{ "Works, with a pretended converter" };
		for (const auto& state : states)
			names.push_back(state.m_name);
		int shown = demo.m_state + 1;
		const auto row = ui.row("states", { fgui::s_ui_track::flex(), fgui::s_ui_track::fixed(40.f), fgui::s_ui_track::fixed(40.f) });
		ui.combo("state", {}, shown, names);
		if (ui.button("back", "<").m_activated)
			shown = shown ? shown - 1 : count;
		if (ui.button("next", ">").m_activated)
			shown = shown < count ? shown + 1 : 0;
		demo.m_state = shown - 1;
	}
}

int __stdcall WinMain(_In_ HINSTANCE, _In_opt_ HINSTANCE, _In_ LPSTR, _In_ int) {
	s_demo demo;
	s_window_options options;
	options.m_title = "rt_meshtool demo, nothing is really converted";
	if (!parse_options(demo, options)) {
		MessageBoxW(nullptr, usage, L"rt_meshtool demo", MB_OK);
		return 2;
	}
	try {
		const auto world = make_pretended_world(demo.m_folder);
		options.m_converter = pretended_converter(true);
		options.m_start = world.m_scripts;
		if (!demo.m_mod.empty())
			options.m_mod = world.m_mods / demo.m_mod;
		demo.m_models = list_models(models_folder(world.m_scripts));
	} catch (const std::exception&) {
		MessageBoxW(nullptr, L"The folder for the invented files could not be made.", L"rt_meshtool demo", MB_OK | MB_ICONERROR);
		return 1;
	}

	options.m_instead = [&demo](fgui::c_ui_context& ui, s_status& status, s_form& form) {
		if (!demo.m_clean)
			draw_switch(ui, demo);
		if (demo.m_state < 0)
			return false;
		ready_state(status, form, demo.m_models);
		demo_states()[static_cast<size_t>(demo.m_state)].m_set(status, form);
		return true;
	};
	return run_window(options);
}
