// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/no_boxes.h"

#include <Windows.h>
#include <crtdbg.h>
#include <cstdlib>
#include <initializer_list>

namespace rt_meshtool {
	void open_no_boxes() {
		SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
		_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
		_set_error_mode(_OUT_TO_STDERR);
		// these three do nothing in a release build
		for ([[maybe_unused]] const int kind : { _CRT_WARN, _CRT_ERROR, _CRT_ASSERT }) {
			_CrtSetReportMode(kind, _CRTDBG_MODE_FILE);
			_CrtSetReportFile(kind, _CRTDBG_FILE_STDERR);
		}
	}
}
