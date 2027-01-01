// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>
#include <stop_token>
#include <string>
#include <vector>

#include "core/convert.h"
#include "system/library.h"
#include "system/archive.h"
#include "system/sp_install.h"
#include "system/sp_preview.h"

namespace rt_meshtool {
	/*
	* @param models - the selected game's models folder. Whoever implements this writes only below it, and clears up there itself.
	*/
	using unpack_function = s_unpacked(const std::filesystem::path& archive, const std::filesystem::path& models, std::stop_token cancel);

	/*
	* @brief The converter as the window uses it. A part that is null does not exist yet, and the window says so.
	*/
	struct s_game_converter {
		inspect_function* m_inspect = nullptr;
		convert_function* m_convert = nullptr;
		unpack_function* m_unpack = nullptr;
		open_preview_function* m_open_preview = nullptr; // null: no pictures before converting
		std::vector<std::string> m_versions; // of the game that it knows, like "1.2.3". empty: it finds out when it reads the game
		library_function* m_library = nullptr; // null: no library is written (the demo)

		decltype(&sp::manage) m_manage = nullptr; // Silver Palace only
		convert_function* m_import = nullptr; // finished Silver Palace sets
		decltype(&sp::make_preview) m_make_preview = nullptr;

		bool ready() const { return m_inspect && m_convert; }
	};

	struct s_converter {
		inspect_function* m_inspect = nullptr;
		convert_function* m_convert = nullptr;
		unpack_function* m_unpack = nullptr;
		open_preview_function* m_open_preview = nullptr; // null: no pictures before converting
		std::vector<std::string> m_versions; // of the game that it knows, like "1.2.3". empty: it finds out when it reads the game
		library_function* m_library = nullptr; // null: no library is written (the demo)

		s_game_converter m_sp{};

		bool ready() const { return m_inspect && m_convert; }

		s_game_converter for_game(game_id id) const {
			switch (id) {
			case game_id::genshin: return { m_inspect, m_convert, m_unpack, m_open_preview, m_versions, m_library };
			case game_id::silver_palace: return m_sp;
			}
			return {};
		}
	};
}
