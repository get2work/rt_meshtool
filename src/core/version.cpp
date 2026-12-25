// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/version.h"

namespace rt_meshtool {
	std::string_view version() noexcept {
		return RT_MESHTOOL_VERSION;
	}

	std::string_view commit() noexcept {
		return RT_MESHTOOL_COMMIT;
	}
}
