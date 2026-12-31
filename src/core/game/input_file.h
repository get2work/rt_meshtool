// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>

#include "core/unity/bytes.h"

namespace rt_meshtool {
	/*
	* @brief A file that is only read. Everybody else can go on reading, writing and deleting it.
	*/
	class c_input_file {
	public:
		explicit c_input_file(const std::filesystem::path& path);
		~c_input_file();
		c_input_file(const c_input_file&) = delete;
		c_input_file& operator=(const c_input_file&) = delete;

		uint64_t size() const { return m_size; }
		byte_buffer read(uint64_t offset, size_t size) const; // refuses to read behind the end

	private:
		std::string m_name;
		void* m_handle = nullptr;
		uint64_t m_size = 0;
	};
}
