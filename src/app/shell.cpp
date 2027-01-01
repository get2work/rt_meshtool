// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/shell.h"

#include <shobjidl.h>
#include <wrl/client.h>

#include <cstring>

#include "system/files.h"
#include "system/scripts_folder.h"

using Microsoft::WRL::ComPtr;

static std::filesystem::path browse(HWND owner, const wchar_t* title, FILEOPENDIALOGOPTIONS more, const COMDLG_FILTERSPEC* filter) {
	ComPtr<IFileOpenDialog> dialog;
	ComPtr<IShellItem> chosen;
	FILEOPENDIALOGOPTIONS options = 0;
	wchar_t* name = nullptr;
	if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))) || FAILED(dialog->GetOptions(&options)) ||
		FAILED(dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_DONTADDTORECENT | FOS_NOCHANGEDIR | more)))
		return {};
	dialog->SetTitle(title);
	if (filter)
		dialog->SetFileTypes(1, filter);
	if (FAILED(dialog->Show(owner)) || FAILED(dialog->GetResult(&chosen)) || FAILED(chosen->GetDisplayName(SIGDN_FILESYSPATH, &name)))
		return {};
	const std::filesystem::path path = name;
	CoTaskMemFree(name);
	return path;
}

std::filesystem::path browse_folder(HWND owner, const wchar_t* title) {
	return browse(owner, title, FOS_PICKFOLDERS, nullptr);
}

std::filesystem::path browse_mod_file(HWND owner, bool silver_palace) {
	static constexpr COMDLG_FILTERSPEC archives{ L"Archives (zip, 7z, rar)", L"*.zip;*.7z;*.rar" };
	static constexpr COMDLG_FILTERSPEC assets{ L"Silver Palace models and mods", L"*.glb;*.fbx;*.uasset;*.utoc;*.zip;*.7z;*.rar" };
	return silver_palace ? browse(owner, L"Choose a Silver Palace model, archive or finished set (.utoc)", FOS_FILEMUSTEXIST, &assets)
		: browse(owner, L"Choose the .zip, .7z or .rar of the mod", FOS_FILEMUSTEXIST, &archives);
}

std::vector<std::filesystem::path> dropped_paths(HDROP drop) {
	std::vector<std::filesystem::path> paths;
	const UINT count = DragQueryFileW(drop, 0xffffffff, nullptr, 0);
	for (UINT i = 0; i < count; ++i) {
		std::wstring name(DragQueryFileW(drop, i, nullptr, 0), L'\0');
		if (DragQueryFileW(drop, i, name.data(), static_cast<UINT>(name.size()) + 1))
			paths.emplace_back(std::move(name));
	}
	DragFinish(drop);
	return paths;
}

bool copy_text(HWND owner, std::string_view text) {
	std::wstring wide;
	for (const wchar_t c : rt_meshtool::from_utf8(text)) {
		if (c == L'\n')
			wide += L'\r';
		wide += c;
	}
	const size_t bytes = (wide.size() + 1) * sizeof(wchar_t);
	const HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
	void* const target = memory ? GlobalLock(memory) : nullptr;
	if (target) {
		std::memcpy(target, wide.c_str(), bytes);
		GlobalUnlock(memory);
		if (OpenClipboard(owner)) {
			const bool copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory);
			CloseClipboard();
			if (copied)
				return true; // it belongs to the clipboard now
		}
	}
	GlobalFree(memory);
	return false;
}

void open_folder(HWND owner, const std::filesystem::path& folder) {
	if (rt_meshtool::check_directory(folder) == rt_meshtool::folder_state::good)
		ShellExecuteW(owner, L"explore", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

bool runs_as_administrator() {
	HANDLE token = nullptr;
	if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
		return false;
	// "full" is the second token of somebody whose explorer runs with the limited one
	TOKEN_ELEVATION_TYPE type = TokenElevationTypeDefault;
	DWORD size = 0;
	const bool known = GetTokenInformation(token, TokenElevationType, &type, sizeof(type), &size) != FALSE;
	CloseHandle(token);
	return known && type == TokenElevationTypeFull;
}

std::string_view text_resource(int id) {
	const HRSRC found = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
	const HGLOBAL loaded = found ? LoadResource(nullptr, found) : nullptr;
	const void* const data = loaded ? LockResource(loaded) : nullptr;
	return data ? std::string_view(static_cast<const char*>(data), SizeofResource(nullptr, found)) : std::string_view();
}
