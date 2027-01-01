// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "core/sp/sp.h"
#include "system/library.h"

namespace rt_meshtool::sp {
	/*
	* @brief Every model has a container of its own, so there is no common library to write. Compares the files of all models with their
	* manifests and reports the damaged ones. Needs only m_scripts, writes nothing.
	*/
	library_function package_library;

	std::filesystem::path key_file(const std::filesystem::path& scripts); // <scripts>\rt_sp\archive_keys.txt, for use_key_file of core/sp/archive_cipher.h
}
