// SPDX-License-Identifier: GPL-3.0-or-later
#include "fixtures.h"
#include "graphics.h"
#include "../studio_ops/operations.h"

#include <shellapi.h>
#include <crtdbg.h>
#include <cstdlib>
#include <thread>

using namespace studio_run;

namespace {
	void wake() {
		++activity.m_wakes;
		fgui::render->wake();
	}

	struct s_view {
		c_page& m_page;
		fgui::c_ui_context m_ui;
		c_widgets m_widgets{ *fgui::render };
		c_preview_pictures m_source{ *fgui::render, nullptr, wake, std::make_unique<c_target>(*fgui::render) };
		c_preview_pictures m_saved{ *fgui::render, open_fixture, wake, std::make_unique<c_target>(*fgui::render) };
		steady_clock::time_point m_last = steady_clock::now();

		explicit s_view(c_page& page) : m_page(page) {
			m_widgets.style(m_ui);
			m_page.set_hardware(true);
			m_page.set_previews(&m_source, &m_saved);
		}
		~s_view() {
			fgui::render->abandon_frame();
			m_page.set_previews(nullptr);
		}

		void draw(c_graphics& graphics, const s_status& status, s_form& form) {
			graphics.frame([&] {
				m_source.prepare_view();
				graphics.healthy();
				m_saved.prepare_view();
			}, [&] {
				const auto now = steady_clock::now();
				const auto seconds = std::chrono::duration<float>(now - m_last).count();
				m_last = now;
				m_ui.begin_frame(*fgui::render, seconds);
				m_widgets.begin_frame(m_ui);
				m_source.begin_source(status.m_mod_folder.empty() ? nullptr : open_fixture, status.m_mod_folder, {}, status.m_mod_serial, {});
				const auto answer = m_page.draw(m_ui, m_widgets, status, form);
				m_source.end_frame();
				m_ui.end_frame();
				m_widgets.end_frame(*fgui::render, seconds);
				if (answer.m_kind != action::none)
					throw s_failure{ "unexpected_ui_action" };
			});
			if (activity.m_failed || activity.m_fallback)
				throw s_failure{ "preview_failed_or_cpu_requested" };
		}
	};

	s_status library(int game) {
		s_status status;
		status.m_game_state = game_state::found;
		status.m_scripts.m_state = folder_state::good;
		status.m_games.resize(2);
		status.m_games[0].m_folder = L"genshin";
		status.m_games[1].m_folder = L"sp";
		status.m_games[1].m_id = game_id::silver_palace;
		status.m_game = game;
		status.m_convert_off = "Read-only sample";
		return status;
	}

	void rounds(const s_log& log, c_graphics& graphics, s_metrics& metrics, c_operations& operations, const s_fixtures& fixtures) {
		c_page page;
		std::optional<s_view> view(std::in_place, page);
		log.line("scope=scripted_status game_switch=page part=one_piece_material_gain session=synthetic_cancel_convert_remove");
		for (int round = 1; round <= 100; ++round) {
			const auto game = (round - 1) % 2;
			const auto& models = fixtures.m_games[game];
			const auto index = static_cast<size_t>((round - 1) % 10 / 2) % models.size();
			const auto& model = models[index];
			log.line(std::format("start_round={} game={} model={} saved_bytes={}", round, game ? "sp" : "genshin", index,
				picture(model, saved_preview_name).m_bytes));
			auto status = library(game);
			status.m_models.push_back({ model });
			s_form form;
			operations.start();
			bool busy = true;
			const auto draw = [&] {
				view->draw(graphics, status, form);
				if (busy)
					busy = !operations.poll();
				graphics.sample(round);
			};
			const auto until = [&](const char* step, auto complete) {
				const auto start = steady_clock::now();
				do {
					draw();
					if (steady_clock::now() - start > 30s)
						throw s_failure{ step };
				} while (!complete());
			};
			const auto upload = [&](const char* step) {
				const auto before = activity.m_uploads;
				until(step, [&] { return activity.m_uploads > before; });
			};

			upload("saved_open_timeout");
			const auto yaw = activity.m_camera.m_yaw;
			until("turn_timeout", [&] { return std::abs(activity.m_camera.m_yaw - yaw) >= 1.f; });
			if (round == 2) {
				const auto minimum = activity.m_camera.m_side;
				graphics.resize(true);
				until("full_target_timeout", [&] { return activity.m_camera.m_side > minimum; });
				graphics.resize(false);
				until("minimum_target_timeout", [&] { return activity.m_camera.m_side == minimum; });
			}
			if (round == 5) {
				log.line("loss=simulated invalidate=ui_widgets_preview_workers_targets device_unchanged=true");
				view.reset();
				graphics.healthy();
				view.emplace(page);
				upload("simulated_rebuild_timeout");
				log.line("simulation=rebuilt_gpu_picture");
			}

			// Drive another selection on the same live target, not a second device or a card.
			status.m_models.clear();
			status.m_mod = status.m_mod_folder = model.m_folder;
			status.m_mod_state = mod_state::ready;
			status.m_mod_serial = static_cast<uint32_t>(round);
			status.m_inspection.m_character = model.m_manifest.m_character;
			status.m_inspection.m_outfit = model.m_manifest.m_outfit;
			form.m_name = model.m_manifest.m_name;
			form.m_options = { 0 };
			upload("source_open_timeout");
			const auto variants = activity.m_variants.load();
			form.m_options.front() = 1;
			upload("part_swap_timeout");
			if (activity.m_variants != variants + 1)
				throw s_failure{ "part_not_swapped" };
			if (busy)
				until("session_timeout", [&] { return !busy; });
			if (const auto extra = operations.leftovers()) {
				log.line(std::format("temp_extra={}", extra));
				throw s_failure{ "temporary_entries" };
			}
			log.line(std::format("complete_round={} gpu_draws={} uploads={} prepared={} variants={} wakes={} fallback_requests={}",
				round, activity.m_draws, activity.m_uploads, activity.m_prepared.load(), activity.m_variants.load(),
				activity.m_wakes.load(), activity.m_fallback.load()));
			if (round % 10 == 0) {
				status = library(1);
				form = {};
				for (int i = 0; i < 4; ++i)
					draw();
				graphics.settle();
				if (activity.m_sources || view->m_saved.view_due() || view->m_source.view_due())
					throw s_failure{ "not_settled" };
				const auto sample = graphics.sample(round, true, operations.leftovers());
				metrics.m_samples[round / 10 - 1] = sample;
				log.line(std::format("milestone={} {}", round, sample.text()));
				log.line("peak " + metrics.m_peak.text());
				log.line(metrics.m_delays.text());
				if (sample.m_temp || !FlushFileBuffers(log.m_file))
					throw s_failure{ "milestone_cleanup_or_flush" };
			}
		}
		if (activity.m_variants != 100 || activity.m_uploads != 301 || activity.m_wakes < 301 || activity.m_prepared < 301)
			throw s_failure{ "incomplete_coverage" };
	}

	void preflight(const s_log& log, c_operations& operations, const s_fixtures& fixtures) {
		for (const auto& game : fixtures.m_games) {
			for (const auto& model : game) {
				c_source source(model.m_folder, activity);
				s_preview report;
				const std::array<uint32_t, 1> variant{ 1 };
				const auto original = source.figure({}, {}, report);
				const auto changed = source.figure(variant, {}, report);
				if (!original || !changed || changed->m_drawn.size() != original->m_drawn.size() ||
					original->m_drawn.front()->m_pieces.front().m_surface.value_or(s_surface{}).m_gain ==
					changed->m_drawn.front()->m_pieces.front().m_surface.value_or(s_surface{}).m_gain)
					throw s_failure{ "preflight_figure" };
				log.line(std::format("cpu_figure=verified shapes={} variant=one_material", original->m_drawn.size()));
			}
		}
		operations.start();
		while (!operations.poll()) {
			if (steady_clock::now() - log.m_start >= 90s)
				throw s_failure{ "preflight_timeout" };
			std::this_thread::sleep_for(10ms);
		}
		if (operations.leftovers())
			throw s_failure{ "preflight_temporary_entries" };
		log.line("cpu_session=one_round temp_extra=0");
	}

	void run(const s_log& log, const fs::path& root, const fs::path& work, bool cpu) {
		log.line(cpu ? "mode=cpu_preflight" : "mode=manual rounds=100 seconds_limit=480 visibility_limit=15 min_interval_ms=17");
		if (!FlushFileBuffers(log.m_file) || !SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS) ||
			!SetProcessAffinityMask(GetCurrentProcess(), 0xf0000))
			throw s_failure{ "progress_or_scheduling" };
		negative_control(log);
		const s_fixtures fixtures(root);
		log.line(std::format("distinct_saved_previews=5 genshin={} sp={} memory_units=bytes MB={}",
			fixtures.m_games[0].size(), fixtures.m_games[1].size(), mb));
		s_metrics metrics;
#ifdef _DEBUG
		_CrtMemState before{}, after{}, diff{};
		_CrtMemCheckpoint(&before);
#endif
		{
			c_operations operations(work);
			if (cpu) {
				preflight(log, operations, fixtures);
			} else {
				check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE), "com");
				struct s_com { ~s_com() { CoUninitialize(); } } com;
				c_graphics graphics(log, metrics);
				graphics.open();
				rounds(log, graphics, metrics, operations, fixtures);
				graphics.close();
			}
			operations.finish();
		}
#ifdef _DEBUG
		_CrtMemCheckpoint(&after);
		_CrtMemDifference(&diff, &before, &after);
		const int heap_ok = _CrtCheckMemory();
		log.line(std::format("crt_normal_delta={} normal_bytes={} client_delta={} client_bytes={} heap_ok={} review_required=true",
			static_cast<ptrdiff_t>(diff.lCounts[_NORMAL_BLOCK]), static_cast<ptrdiff_t>(diff.lSizes[_NORMAL_BLOCK]),
			static_cast<ptrdiff_t>(diff.lCounts[_CLIENT_BLOCK]), static_cast<ptrdiff_t>(diff.lSizes[_CLIENT_BLOCK]), heap_ok));
		if (!heap_ok)
			throw s_failure{ "crt_heap" };
#else
		log.line("crt_debug=unavailable");
#endif
		if (fs::exists(work))
			throw s_failure{ "operations_not_removed" };
		if (!cpu) {
			log.line(std::format("peak_private_round={} peak_gpu_round={}", metrics.m_private_round, metrics.m_graphics_round));
			const auto errors = metrics.verdict();
			if (!errors.empty())
				throw s_failure{ "resource_limits:" + errors };
		}
		log.line(cpu ? "result=cpu_preflight_pass operations_removed=true" : "result=resource_limits_pass operations_removed=true");
	}
}

int WINAPI wWinMain(_In_ HINSTANCE, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int) {
	const auto start = steady_clock::now();
	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
	_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#ifdef _DEBUG
	for (int type : { _CRT_WARN, _CRT_ERROR, _CRT_ASSERT })
		_CrtSetReportMode(type, _CRTDBG_MODE_DEBUG);
	_CrtSetDbgFlag(_CrtSetDbgFlag(_CRTDBG_REPORT_FLAG) | _CRTDBG_LEAK_CHECK_DF);
#endif
	try {
		int argc = 0;
		std::unique_ptr<wchar_t*, decltype(&LocalFree)> argv(CommandLineToArgvW(GetCommandLineW(), &argc), LocalFree);
		if (!argv || argc != 4)
			return 2;
		const std::wstring_view mode = argv.get()[1];
		const bool cpu = mode == L"--preflight";
		const fs::path root(argv.get()[2]), output(argv.get()[3]);
		if ((!cpu && mode != L"--manual") || output.filename() != L"run.log")
			return 2;
		const auto parent = output.parent_path();
		local(root, false);
		local(parent, true);
		for (auto path = parent; path.has_relative_path(); path = path.parent_path())
			if (fs::equivalent(path, root))
				return 2;
		const auto file = CreateFileW(output.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (file == INVALID_HANDLE_VALUE)
			return 2;
		unique_handle close(file, CloseHandle);
		const s_log log{ file, start };
		const auto work = parent / L"operations";
		int result = 1;
		try {
			run(log, root, work, cpu);
			return 0;
		} catch (const s_closed&) {
			result = 3;
			log.line("result=cancelled");
		} catch (const s_failure& error) {
			log.line(std::format("result=failed step={} hr=0x{:08X}", error.m_step, static_cast<unsigned>(error.m_hr)));
		} catch (...) {
			log.line("result=failed step=exception"); // paths from third-party errors must not enter the log
		}
		log.line(std::format("operations_removed={} fallback_requests={} failed_sources={}", !fs::exists(work),
			activity.m_fallback.load(), activity.m_failed.load()));
		return result;
	} catch (...) {
		return 1;
	}
}
