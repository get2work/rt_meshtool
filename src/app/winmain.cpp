// SPDX-License-Identifier: GPL-3.0-or-later
#include <Windows.h>
#include <shellapi.h>

#include <string>
#include <string_view>

#include "app/window.h"
#include "core/sp/sp.h"
#include "core/version.h"
#include "system/files.h"
#include "system/library.h"
#include "system/scripts_folder.h"
#include "system/sp_import.h"
#include "system/sp_install.h"
#include "system/sp_package.h"
#include "system/sp_preview.h"
#include "system/update.h"

int __stdcall WinMain(_In_ HINSTANCE, _In_opt_ HINSTANCE, _In_ LPSTR, _In_ int) {
	bool no_update = false;
	std::string updated;
	int count = 0;
	wchar_t** const words = CommandLineToArgvW(GetCommandLineW(), &count);
	for (int i = 1; words && i < count; ++i) {
		const std::wstring_view word = words[i];
		if (word == L"--no-update")
			no_update = true;
		else if (word == L"--updated" && i + 1 < count)
			updated = rt_meshtool::to_utf8(words[++i]); // the restart after an update says so once
	}
	LocalFree(words);
	rt_meshtool::tidy_program(rt_meshtool::program_path()); // leftovers of an update, also with --no-update

	s_window_options options;
	options.m_title = "rt_meshtool " + std::string(rt_meshtool::version());
	options.m_start = rt_meshtool::program_folder();
	options.m_converter = { rt_meshtool::inspect, rt_meshtool::convert, rt_meshtool::unpack_archive, rt_meshtool::open_preview, {}, rt_meshtool::rebuild_library };
	options.m_converter.m_sp = { rt_meshtool::sp::inspect, rt_meshtool::sp::convert, rt_meshtool::unpack_archive, rt_meshtool::sp::open_preview, {}, rt_meshtool::sp::package_library };
	options.m_converter.m_sp.m_manage = &rt_meshtool::sp::manage;
	options.m_converter.m_sp.m_import = &rt_meshtool::sp::import_finished;
	options.m_converter.m_sp.m_make_preview = &rt_meshtool::sp::make_preview;
	options.m_open_saved_preview = rt_meshtool::open_saved_preview;
	options.m_self_update = !no_update;
	options.m_updated = updated;
	return run_window(options);
}
