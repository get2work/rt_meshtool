// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/sp.h"

#include "core/game/hash.h"

namespace rt_meshtool::sp {
	std::string build_fingerprint(std::string_view pe_version) {
		if (pe_version.size() != 17 || pe_version[8] != '_')
			return {};
		std::string version(pe_version);
		for (size_t i = 0; i < version.size(); ++i) {
			char& c = version[i];
			if (i == 8 || (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'))
				continue;
			if (c < 'a' || c > 'f')
				return {};
			c -= 'a' - 'A';
		}
		return sha256(byte_view(reinterpret_cast<const uint8_t*>(version.data()), version.size())).substr(0, 40);
	}
}
