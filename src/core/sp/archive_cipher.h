// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>

#include "core/unity/bytes.h"

namespace rt_meshtool::sp {
	/*
	* @param file - absolute, used while RT_MESHTOOL_SP_KEYS is not set. Empty: none. It does not have to exist.
	* @brief For somebody who sets no environment variables. For all threads, from the next archive on. Same format and checks as the other.
	*/
	void use_key_file(const std::filesystem::path& file);

	class c_archive_cipher {
	public:
		/*
		* @param archive - only the filename is used for a zero guid, never opened.
		* @param guid - the 16 bytes in archive order.
		* @brief Opens a key supplied through RT_MESHTOOL_SP_KEYS, else through use_key_file, or throws c_data_error.
		* Set the variable to the absolute local path of a UTF-8 file (up to 1 MiB), one GUID|KEY or filename|GUID|KEY per line.
		* KEY: 64 hex digits, optional 0x prefix. GUID: 32 raw hex digits in archive order, or UE FGuid
		* AAAAAAAA-BBBB-BBBB-CCCC-CCCCDDDDDDDD or AAAAAAAA-BBBBBBBB-CCCCCCCC-DDDDDDDD (four little-endian words).
		* Only matching GUIDs qualify. Nonzero GUIDs ignore filenames. For zero, prefer a case-insensitive
		* filename match, then a same-stem .pak for .utoc, then an unnamed zero row. Tied keys must agree.
		*/
		c_archive_cipher(const std::filesystem::path& archive, byte_view guid);
		~c_archive_cipher();
		c_archive_cipher(const c_archive_cipher&) = delete;
		c_archive_cipher& operator=(const c_archive_cipher&) = delete;

		// in place, whole AES-256-ECB blocks only. the caller validates the plaintext
		void decrypt(std::span<uint8_t> data) const;

	private:
		void* m_key = nullptr;
	};
}
