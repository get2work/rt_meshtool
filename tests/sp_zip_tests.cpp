// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <Windows.h>
#include <cstdlib>
#include <fstream>
#include <string>

#include "system/zip.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

TEST(sp_zip_local_source) {
	const auto root = fs::absolute(work);
	const auto folder = root / L"local models", zip = folder / L"sample.zip";
	fs::create_directory(folder);
	std::ofstream(zip) << "fixture";
	CHECK(is_local_sp_source(folder));
	CHECK(is_local_sp_source(folder / L""));
	CHECK(is_local_sp_source(zip));
	CHECK(is_local_sp_source(fs::path(zip.generic_wstring())));
	CHECK(!is_local_sp_source({}));
	CHECK(!is_local_sp_source(zip.filename()));
	CHECK(!is_local_sp_source(zip.root_name() / zip.relative_path()));
	CHECK(!is_local_sp_source(zip.root_directory() / zip.relative_path()));
	CHECK(!is_local_sp_source(LR"(\\nobody.invalid\share\sample.zip)"));
	CHECK(!is_local_sp_source(L"//nobody.invalid/share/sample.zip"));
	CHECK(!is_local_sp_source(LR"(\\?\UNC\nobody.invalid\share\sample.zip)"));
	CHECK(!is_local_sp_source(LR"(\\?\)" + zip.native()));
	CHECK(!is_local_sp_source(LR"(\\.\)" + zip.native()));
	CHECK(!is_local_sp_source(folder / L"missing.zip"));
	CHECK(!is_local_sp_source(zip / L"sample.zip"));
	CHECK(!is_local_sp_source(zip / L""));
	CHECK(!is_local_sp_source(folder / L"." / zip.filename()));
	CHECK(!is_local_sp_source(folder / L".." / folder.filename() / zip.filename()));
	CHECK(!is_local_sp_source(zip.native() + L"::$DATA"));
	CHECK(!is_local_sp_source(zip.native() + L'\0' + L"hidden.zip"));
	CHECK(!is_local_sp_source(zip.native() + L"."));
	CHECK(!is_local_sp_source(zip.native() + L" "));
	CHECK(!is_local_sp_source(folder.native() + LR"(\\sample.zip)"));
	for (const auto* name : { L"CONIN$", L"conout$.zip", L"NUL.zip", L"COM\u00b9.zip", L"LPT1 .zip", L"*.zip", L"bad\tname.zip" })
		CHECK(!is_local_sp_source(folder / name));
	fs::create_hard_link(zip, folder / L"second.zip");
	CHECK(!is_local_sp_source(zip));
}

TEST(sp_zip_rejects_junction) {
	const auto root = fs::absolute(work);
	const auto folder = root / "folder", junction = root / "alias";
	fs::create_directories(folder / "inside");
	std::ofstream(folder / "inside" / "mod.zip") << "fixture";
	CHECK(is_local_sp_source(folder / "inside" / "mod.zip"));
	const auto command = L"mklink /J \"" + junction.native() + L"\" \"" + folder.native() + L"\" >nul";
	if (root.native().find_first_of(L"%!") != std::wstring::npos || _wsystem(command.c_str()) != 0) {
		CHECK(!"the junction could not be made");
		return;
	}
	CHECK(!is_local_sp_source(junction));
	CHECK(!is_local_sp_source(junction / "inside"));
	CHECK(!is_local_sp_source(junction / "inside" / "mod.zip"));
	CHECK(RemoveDirectoryW(junction.c_str()));
}
