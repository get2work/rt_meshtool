// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "core/convert.h"
#include "core/unity/bytes.h"

namespace rt_meshtool {
	/*
	* @brief The files of one conversion. All of them are deleted again unless keep is called.
	*/
	class c_output {
	public:
		explicit c_output(std::filesystem::path folder) : m_folder(std::move(folder)) {}
		~c_output();
		c_output(const c_output&) = delete;
		c_output& operator=(const c_output&) = delete;

		/*
		* @param bytes - that will be written all together.
		* @return Why it would not work: the folder is not there or not empty, or the drive is full.
		*/
		std::optional<s_problem> prepare(uint64_t bytes) const;

		/*
		* @brief Writes a new file and waits until the drive has it.
		*/
		std::optional<s_problem> write(const std::string& name, byte_view data);

		void keep() { m_written.clear(); }

	private:
		std::filesystem::path m_folder;
		std::vector<std::filesystem::path> m_written;
	};
}
