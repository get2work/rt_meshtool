// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstdint>
#include <span>

namespace rt_meshtool {
	using container_nonce = std::array<uint8_t, 16>;

	// both change only the first 128 bytes, and nothing if there are less than 16
	void decrypt(const container_nonce& nonce, std::span<uint8_t> data);
	void encrypt(const container_nonce& nonce, std::span<uint8_t> data);
}
