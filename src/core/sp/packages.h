// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>
#include <memory>
#include <span>
#include <stop_token>
#include <string_view>

#include "core/unity/bytes.h"

namespace rt_meshtool::sp {
	/*
	* @brief Every package of a mod and of the installed game by its name, as the game itself would find them: a mod goes before the game, a patch
	* before what it patches. Nothing but ids is read at first. Holds no file open. Several threads can read at once.
	*/
	class c_packages {
	public:
		/*
		* @param mods - .utoc files, the first one wins.
		* @param game - as in scan_game. Empty: none.
		* @brief What cannot be read at all is passed over. Throws c_data_error if the game's folder cannot be listed. After a cancel it is incomplete.
		*/
		c_packages(std::span<const std::filesystem::path> mods, const std::filesystem::path& game, std::stop_token cancel);
		~c_packages();

		/*
		* @param package - like "/Game/Folder/Name".
		* @brief True also for one that no key opens.
		*/
		bool has(std::string_view package) const;

		// throws c_data_error, not_supported if the key is missing. Cancellation returns nothing
		byte_buffer read(std::string_view package, std::stop_token cancel) const;
		byte_buffer read_streamed(std::string_view package, uint64_t offset, uint64_t size, std::stop_token cancel) const; // a part of its .ubulk

		struct s_index;

	private:
		std::unique_ptr<s_index> m_index;
	};
}
