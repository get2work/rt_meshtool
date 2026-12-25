// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>

#include "core/game/container.h"
#include "core/unity/mesh.h"
#include "core/unity/serialized_file.h"
#include "core/unity/texture.h"

// data for the tests, all of it made here. the same call gives the same data

class c_random {
public:
	explicit c_random(uint32_t seed) : m_state(seed) {}
	uint32_t below(uint32_t limit) {
		m_state = m_state * 0x19660d + 0x3c6ef35f;
		return (m_state >> 8) % limit;
	}

private:
	uint32_t m_state;
};

// 0: words, 1: records, 2: a noisy ramp, 3: mostly zeros, 4: triangles, 5: small numbers, 6: pieces of all others that repeat
rt_meshtool::byte_buffer made_bytes(uint32_t kind, uint32_t seed, size_t size);
rt_meshtool::byte_buffer from_base64(std::string_view text);

rt_meshtool::container_nonce made_nonce();
rt_meshtool::s_mesh made_mesh(uint32_t vertices);
rt_meshtool::s_texture_object made_texture();
rt_meshtool::s_serialized_file made_file(); // with an asset bundle, a script, a mesh and a texture
rt_meshtool::s_container made_original();   // what pack_bundle takes nonce and block size from

// whether the call throws c_data_error. any other exception goes through
bool refuses(const std::function<void()>& call);

/*
* @param read - reads the data and may refuse it. Whatever it does besides, it must not crash.
* @brief Calls read with cut and changed copies of data.
*/
void damage(std::span<const uint8_t> data, uint32_t rounds, const std::function<void(std::span<const uint8_t> damaged)>& read);

void write_file(const std::filesystem::path& path, std::span<const uint8_t> content);
