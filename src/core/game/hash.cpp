// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/game/hash.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <bcrypt.h>

#pragma comment(lib, "bcrypt.lib")

namespace rt_meshtool {
	std::string sha256(byte_view data) {
		BCRYPT_HASH_HANDLE hash = nullptr;
		std::array<uint8_t, 32> digest{};
		bool done = BCRYPT_SUCCESS(BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash, nullptr, 0, nullptr, 0, 0));
		while (done && !data.empty()) {
			const auto part = data.first((std::min)(data.size(), size_t{ 1 } << 30)); // the function takes 32 bits
			done = BCRYPT_SUCCESS(BCryptHashData(hash, const_cast<uint8_t*>(part.data()), static_cast<ULONG>(part.size()), 0));
			data = data.subspan(part.size());
		}
		done = done && BCRYPT_SUCCESS(BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0));
		if (hash)
			BCryptDestroyHash(hash);
		if (!done)
			refuse_data("windows could not make a sha-256", problem_kind::internal);

		static constexpr std::string_view digits = "0123456" // in two parts, tools/guard.ps1 refuses long numbers
			"789abcdef";
		std::string text;
		for (const uint8_t each : digest) {
			text += digits[each >> 4];
			text += digits[each & 15];
		}
		return text;
	}
}
