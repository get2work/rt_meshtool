// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/game/lz4.h"

#include <algorithm>

namespace rt_meshtool {
	static size_t read_length(c_reader& in, size_t length) {
		if (length != 15)
			return length;
		uint8_t more = 0;
		do {
			more = in.read<uint8_t>();
			length += more;
		} while (more == 255);
		return length;
	}

	void unpack_lz4(byte_view packed, std::span<uint8_t> raw) {
		c_reader in(packed);
		size_t done = 0;
		while (in.left()) {
			const auto token = in.read<uint8_t>();
			const auto literals = in.view(read_length(in, token >> 4));
			require_data(literals.size() <= raw.size() - done, "a packed block holds more than it says");
			std::copy(literals.begin(), literals.end(), raw.begin() + done);
			done += literals.size();
			if (!in.left())
				break; // the last run has no match

			const size_t distance = in.read<uint16_t>();
			const size_t length = read_length(in, token & 15) + 4;
			require_data(distance && distance <= done && length <= raw.size() - done, "a packed block is damaged");
			for (size_t i = 0; i < length; ++i, ++done) // the match can reach into itself
				raw[done] = raw[done - distance];
		}
		require_data(done == raw.size(), "a packed block holds less than it says");
	}
}
