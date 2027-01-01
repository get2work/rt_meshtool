// SPDX-License-Identifier: GPL-3.0-or-later
// the window with a converter that only pretends, to try it and to look at every state. it is no part of a release
#include <Windows.h>
#include <shellapi.h>
#include <flashgui.h>

#include <algorithm>
#include <cwchar>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "app/window.h"
#include "demo/pretend.h"
#include "demo/states.h"
#include "session/texts.h"
#include "session/worker.h"
#include "system/files.h"
#include "system/scripts_folder.h"

using namespace rt_meshtool;

static constexpr wchar_t usage[] =
	L"rt_meshtool_demo [--state NAME] [--samples FOLDER [--probe] [--editor MOD --game GAME [--first-options]]] [--scale 1.5] [--size 760x740] [--folder FOLDER] [--mod NAME] [--clean]\n\n"
	L"--state  shows a snapshot, e.g. \"studio sp\" or \"studio genshin\". Without it the converter only pretends.\n"
	L"--samples FOLDER  with a studio state, read saved previews from sp and genshin. F6: next view. F7: other game. F8: minimum or normal size.\n"
	L"Ctrl+1 to 9: one, up to 30, long name, Chinese, missing picture, converting, error, empty, 50 rows (copies as needed).\n"
	L"--probe  with --samples, F9 puts one frame's size and statistics in the window title.\n"
	L"--editor MOD --game GAME  with --samples, start in the Genshin editor. Both folders must be absolute. F5: toggle editor.\n"
	L"--first-options  with --editor, start with the first choice in each category.\n"
	L"--mod    opens one of the invented mods.\n"
	L"--clean  without the small window that switches the states.";

namespace {
	struct s_demo {
		int m_state = -1; // of demo_states, -1: the window works
		bool m_clean = false;
		bool m_probe = false;
		bool m_first_options = false;
		bool m_snapshot = false;
		std::vector<s_model> m_models;
		std::filesystem::path m_folder = program_folder() / "demo";
		std::filesystem::path m_mod;
		std::filesystem::path m_samples;
		std::filesystem::path m_editor;
		std::filesystem::path m_game;
	};
}

static bool parse_options(s_demo& demo, s_window_options& options) {
	int count = 0;
	wchar_t** const words = CommandLineToArgvW(GetCommandLineW(), &count);
	bool good = words != nullptr;
	bool pretend = false;
	for (int i = 1; good && i < count; ++i) {
		const std::wstring_view word = words[i];
		if (word == L"--clean") {
			demo.m_clean = true;
			continue;
		}
		if (word == L"--probe") {
			demo.m_probe = true;
			continue;
		}
		if (word == L"--first-options") {
			demo.m_first_options = true;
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
		} else if (word == L"--samples") {
			demo.m_samples = value;
			good = !demo.m_samples.empty();
		} else if (word == L"--editor") {
			demo.m_editor = value;
			good = demo.m_editor.is_absolute();
		} else if (word == L"--game") {
			demo.m_game = value;
			good = demo.m_game.is_absolute();
		} else if (word == L"--folder") {
			pretend = true;
			demo.m_folder = value;
		} else if (word == L"--mod") {
			pretend = true;
			demo.m_mod = value;
		} else {
			good = false;
		}
	}
	LocalFree(words);
	if (demo.m_probe && demo.m_samples.empty())
		return false;
	if (demo.m_first_options && demo.m_editor.empty())
		return false;
	if (demo.m_editor.empty() != demo.m_game.empty() || (!demo.m_editor.empty() && demo.m_samples.empty()))
		return false;
	if (good && !demo.m_samples.empty()) {
		if (pretend || demo.m_state < 0)
			return false;
		const std::string_view state = demo_states()[static_cast<size_t>(demo.m_state)].m_name;
		return state == "studio sp" || state == "studio genshin";
	}
	return good;
}

static std::vector<s_model> samples(const std::filesystem::path& folder, game_id id) {
	if (check_directory(folder) != folder_state::good)
		return {};
	auto models = list_models(folder);
	std::erase_if(models, [&](const s_model& model) {
		const auto& files = model.m_manifest.m_files;
		const auto missing = [&](std::string_view name) {
			const auto file = std::ranges::find(files, name, &s_manifest_file::m_name);
			if (file == files.end())
				return true;
			const auto path = model.m_folder / file->m_name;
			std::error_code error;
			return (GetFileAttributesW(path.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
				std::filesystem::file_size(path, error) != file->m_bytes || error;
		};
		return model.m_manifest.m_game_id != id || missing(saved_preview_name) || missing(card_name);
	});
	for (auto& model : models) {
		// A staged library omits the game packages and blocks, but keeps the manifest and both pictures.
		model.m_damaged = false;
		model.m_bytes = 0;
		for (const auto& file : model.m_manifest.m_files)
			model.m_bytes += file.m_bytes;
	}
	return models;
}

static void inspect_editor(s_status& status, std::stop_token cancel) {
	status.m_mod_state = mod_state::refused;
	const auto& folder = status.m_games.front().m_folder;
	const auto game = check_directory(folder) == folder_state::good ? read_game(folder) : std::nullopt;
	if (!game || game->m_id != game_id::genshin) {
		status.m_mod_message = { message_level::error, "Choose the Genshin Impact installation folder with --game." };
		return;
	}
	status.m_games.front() = *game;
	if (check_directory(status.m_mod) != folder_state::good) {
		status.m_mod_message = mod_message({ problem_kind::no_access });
		return;
	}
	auto& found = status.m_inspection;
	found = rt_meshtool::inspect(status.m_mod, game->m_folder, cancel);
	for (const auto& problem : found.m_problems) {
		if (problem.m_blocks) {
			status.m_mod_message = mod_message(problem);
			status.m_mod_place = place_text(problem);
			return;
		}
	}
	if (!found.m_mods.empty()) {
		status.m_mod_message = { message_level::warning, "Choose one extracted mod folder with --editor." };
		return;
	}
	if (found.m_character_id.empty()) {
		status.m_mod_message = mod_message({ problem_kind::unknown_character });
		return;
	}
	status.m_mod_state = mod_state::ready;
	status.m_mod_folder = status.m_mod;
	status.m_mod_serial = 1;
}

static void start_editor(const s_demo& demo, c_worker& worker, s_status& editor) {
	editor.m_mod = demo.m_editor;
	editor.m_mod_state = mod_state::reading;
	editor.m_games = { { demo.m_game } };
	editor.m_game = 0;
	editor.m_game_state = game_state::found;
	editor.m_scripts.m_state = folder_state::good;
	editor.m_convert_off = "Read-only preview";
	// Wake the message loop, not a renderer that may already be gone.
	worker.set_wake([thread = GetCurrentThreadId()] { PostThreadMessageW(thread, WM_NULL, 0, 0); });
	worker.start([&editor, result = editor](std::stop_token cancel) mutable -> c_worker::finish {
		inspect_editor(result, cancel);
		return [&editor, inspected = std::move(result)]() mutable { editor = std::move(inspected); };
	}, [&editor] {
		editor.m_mod_state = mod_state::refused;
		editor.m_mod_message = mod_message({ problem_kind::internal });
	});
}

static std::optional<sample_view> sample_shortcut(const fgui::s_input_events& events) {
	const auto key = std::ranges::find_if(events, [](const auto& event) {
		return event.m_type == fgui::input_event_type::key_down && !event.m_repeat && event.m_modifiers == fgui::modifier_ctrl &&
			event.m_key >= '1' && event.m_key <= '9';
	});
	if (key == events.end())
		return {};
	return static_cast<sample_view>(key->m_key - '1');
}

static void toggle_size(fgui::c_renderer& renderer, float scale) {
	const auto target = renderer.target_size();
	const bool at_minimum_size = target.m_x <= 681.f && target.m_y <= 501.f;
	const float units = scale > 0.f ? scale : 1.f; // only --scale puts the window in pixel units
	const fgui::s_pointf size = at_minimum_size ? fgui::s_pointf{ 1120.f, 750.f } : fgui::s_pointf{ 680.f, 500.f };
	auto& window = *fgui::window;
	const auto& state = window.state();
	if (((state.m_fullscreen || state.m_mode != fgui::window_mode::normal) && !window.set_mode(fgui::window_mode::normal)) ||
		!window.set_client_size({ size.m_x * units, size.m_y * units }) || !window.center())
		window.set_title("rt_meshtool demo: could not resize or center the window");
	renderer.wake();
}

namespace {
	struct s_sample_probe {
		bool m_requested = false;
		std::string m_label;

		void update(fgui::c_renderer& renderer, const s_status& status, sample_view view, bool editing) {
			// Profiling starts at the next begin_frame. Pair that target with its finished stats, even when idle.
			if (!m_label.empty()) {
				renderer.set_frame_stats(false);
				fgui::s_frame_stats frame{};
				if (renderer.get_frame_stats(frame) && !frame.m_abandoned) {
					m_label += std::format(" #{}: {} draws, {:.2f} ms CPU, Present {}", frame.m_frame_id, frame.m_draw_calls,
						static_cast<double>(frame.m_cpu_ns) / 1.e6, frame.m_presented ? "OK" : "not confirmed");
				} else {
					m_label += ": no completed frame";
				}
				fgui::window->set_title(m_label);
				m_label.clear();
			} else if (m_requested) {
				m_requested = false;
				const auto size = renderer.target_size();
				const auto game = status.m_games.front().m_id == game_id::silver_palace ? "SP" : "Genshin";
				m_label = std::format("rt_meshtool demo | last probe: {} {}, {} rows, {:.0f}x{:.0f} at {:.2f}x", game,
					editing ? "editor" : "view " + std::to_string(static_cast<int>(view) + 1), status.m_models.size(), size.m_x, size.m_y, renderer.dpi_scale());
				renderer.wake();
			} else if (renderer.input().state().key_pressed[VK_F9]) {
				m_requested = true;
				renderer.set_frame_stats(true);
				renderer.wake();
			}
		}
	};
}

static int run_samples(const s_demo& demo, s_window_options options) {
	const auto root = std::filesystem::absolute(demo.m_samples);
	const auto silver = samples(root / "sp", game_id::silver_palace);
	const auto genshin = samples(root / "genshin", game_id::genshin);
	if (silver.empty() || genshin.empty()) {
		MessageBoxW(nullptr, L"Choose a local folder with saved previews under both sp and genshin.", L"rt_meshtool demo", MB_OK | MB_ICONERROR);
		return 1;
	}
	bool show_silver = std::string_view(demo_states()[static_cast<size_t>(demo.m_state)].m_name) == "studio sp";
	auto view = sample_view::one;
	s_sample_probe probe;
	bool editing = !demo.m_editor.empty();
	s_form current, other;
	s_status editor;
	c_worker worker;
	if (editing) {
		options.m_snapshot_form = &current;
		options.m_converter.m_open_preview = rt_meshtool::open_preview;
	}
	options.m_open_saved_preview = rt_meshtool::open_saved_preview;
	options.m_instead = [&](fgui::c_ui_context& ui, s_status& status, s_form& form) {
		if (!demo.m_editor.empty() && editor.m_mod_state == mod_state::none) {
			start_editor(demo, worker, editor);
			ui.renderer().wake();
		}
		if (worker.poll()) {
			if (editor.m_mod_state == mod_state::ready) {
				auto& draft = editing ? form : other;
				const auto& found = editor.m_inspection;
				draft.m_name = found.m_name.empty() ? to_text(editor.m_mod.filename()) : found.m_name;
				for (const auto& variant : found.m_variants)
					draft.m_options.push_back(demo.m_first_options ? 0 : static_cast<int>(variant.m_default));
			}
			ui.renderer().wake();
		}
		const auto& keys = ui.renderer().input().state().key_pressed;
		const auto shortcut = sample_shortcut(ui.renderer().input().events());
		if (keys[VK_F8])
			toggle_size(ui.renderer(), options.m_scale);
		if (!demo.m_editor.empty() && (keys[VK_F5] || (editing && (keys[VK_F6] || keys[VK_F7] || shortcut)))) {
			std::swap(form, other);
			editing = !editing;
		}
		if (editing) {
			status = editor;
		} else {
			if (keys[VK_F7])
				show_silver = !show_silver;
			if (shortcut)
				view = *shortcut;
			else if (keys[VK_F6])
				view = view == sample_view::fifty ? sample_view::one : static_cast<sample_view>(static_cast<int>(view) + 1);
			sample_state(status, form, show_silver ? silver : genshin, view);
		}
		if (demo.m_probe)
			probe.update(ui.renderer(), status, view, editing);
		return true;
	};
	return run_window(options);
}

static bool demo_folder(const std::filesystem::path& folder) {
	const auto scripts = folder / "scripts";
	for (const auto& path : { scripts, models_folder(scripts), folder / "mods" }) {
		const auto state = check_directory(path);
		if (state != folder_state::good && state != folder_state::gone)
			return false;
	}
	if (find_scripts_folder(scripts, game_id::silver_palace) || find_scripts_folder(folder))
		return false;
	// Only reuse the world made by the demo, not somebody's scripts folder.
	return (check_directory(scripts) == folder_state::gone && check_directory(folder / "mods") == folder_state::gone) ||
		read_file(folder / "mods" / "Crimson Frost.zip", 128) == "not a zip, the demo does not look into it";
}

static void draw_switch(fgui::c_ui_context& ui, s_demo& demo) {
	const auto& states = demo_states();
	const int count = static_cast<int>(states.size());
	const auto target = ui.renderer().target_size();
	static fgui::s_rectf place = fgui::s_rectf::from_extent({ (target.m_x - 410.f) * .5f, (std::max)(0.f, target.m_y - 130.f) }, { 410.f, 100.f });
	fgui::s_ui_window_desc desc;
	desc.m_placement = &place;
	if (const auto window = ui.window("demo", "Demo", desc)) {
		std::vector<std::string_view> names;
		const int offset = demo.m_snapshot ? 0 : 1;
		if (!demo.m_snapshot)
			names.push_back("Works, with a pretended converter");
		for (const auto& state : states)
			names.push_back(state.m_name);
		int shown = demo.m_state + offset;
		const auto row = ui.row("states", { fgui::s_ui_track::flex(), fgui::s_ui_track::fixed(40.f), fgui::s_ui_track::fixed(40.f) });
		ui.combo("state", {}, shown, names);
		if (ui.button("back", "<").m_activated)
			shown = shown ? shown - 1 : count + offset - 1;
		if (ui.button("next", ">").m_activated)
			shown = (shown + 1) % (count + offset);
		demo.m_state = shown - offset;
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
		demo.m_snapshot = options.m_snapshot = demo.m_state >= 0;
		if (!demo.m_samples.empty())
			return run_samples(demo, options);
		demo.m_models = demo_models();
		const auto converter = pretended_converter(true);
		if (demo.m_snapshot) {
			options.m_converter.m_open_preview = converter.m_open_preview;
		} else {
			const auto folder = std::filesystem::absolute(demo.m_folder);
			if (!demo_folder(folder)) {
				MessageBoxW(nullptr, L"Choose an empty local demo folder outside your scripts.", L"rt_meshtool demo", MB_OK | MB_ICONERROR);
				return 1;
			}
			const auto world = make_pretended_world(folder);
			options.m_converter = converter;
			options.m_start = world.m_scripts;
			if (!demo.m_mod.empty())
				options.m_mod = world.m_mods / demo.m_mod;
		}
		options.m_converter.m_sp.m_open_preview = converter.m_open_preview;
	} catch (const std::exception&) {
		MessageBoxW(nullptr, demo.m_samples.empty() ? L"The folder for the invented files could not be made." : L"The samples could not be read.",
			L"rt_meshtool demo", MB_OK | MB_ICONERROR);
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
