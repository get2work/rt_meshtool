// SPDX-License-Identifier: GPL-3.0-or-later
#include <Windows.h>

#include <string>

#include "app/window.h"
#include "core/version.h"
#include "system/scripts_folder.h"

int __stdcall WinMain(_In_ HINSTANCE, _In_opt_ HINSTANCE, _In_ LPSTR, _In_ int) {
	s_window_options options;
	options.m_title = "rt_meshtool " + std::string(rt_meshtool::version());
	options.m_start = rt_meshtool::program_folder();
	options.m_converter = { rt_meshtool::inspect, rt_meshtool::convert, rt_meshtool::unpack_zip, rt_meshtool::open_preview, {}, rt_meshtool::rebuild_library };
	return run_window(options);
}
