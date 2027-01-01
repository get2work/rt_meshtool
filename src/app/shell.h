// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <Windows.h>
#include <shellapi.h>

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

/*
* @brief Windows' own dialogs. They run a message loop, so never call them inside of a frame. Need COM on the calling thread.
* @return Empty if the user changed their mind.
*/
std::filesystem::path browse_folder(HWND owner, const wchar_t* title);
std::filesystem::path browse_mod_file(HWND owner, bool silver_palace);

std::vector<std::filesystem::path> dropped_paths(HDROP drop); // and frees drop

bool copy_text(HWND owner, std::string_view text);
void open_folder(HWND owner, const std::filesystem::path& folder); // in the explorer

/*
* @brief Then windows keeps everything that the explorer drags away from this window.
*/
bool runs_as_administrator();

std::string_view text_resource(int id); // of this program, valid as long as it runs
