// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <chrono>
#include <fstream>
#include <map>
#include <string_view>
#include <thread>

#include <miniz.h>

#include "core/sp/sp.h"
#include "session/session.h"
#include "sp_fixtures.h"
#include "system/files.h"
#include "system/scripts_folder.h"
#include "system/sp_package.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

namespace {
	constexpr auto package = "/Game/Hero/Unit/Dawn/SK_UnitDawn_C_Body01";
	constexpr auto source = "SK_UnitDawn_C_Body01.fbx";

	void model_zip(const fs::path& path) {
		constexpr std::string_view mesh = R"(; FBX 7.4.0
			Objects: {
				Geometry: 1,"Geometry::Triangle","Mesh" {
					Vertices: *9 { a: 0,0,0, 100,0,0, 0,100,0 }
					PolygonVertexIndex: *3 { a: 0,1,-3 }
				}
			})";
		const auto cooked = sp_fixture::zen(package);
		mz_zip_archive archive{};
		void* data = nullptr;
		size_t size = 0;
		const bool good = mz_zip_writer_init_heap(&archive, 0, 0) &&
			mz_zip_writer_add_mem(&archive, source, mesh.data(), mesh.size(), MZ_BEST_COMPRESSION) &&
			mz_zip_writer_add_mem(&archive, "SK_UnitDawn_C_Body01.uasset", cooked.data(), cooked.size(), MZ_BEST_COMPRESSION) &&
			mz_zip_writer_finalize_heap_archive(&archive, &data, &size);
		CHECK(good);
		if (good) {
			std::ofstream file(path, std::ios::binary);
			file.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
			file.close();
			CHECK(file.good());
		}
		mz_free(data);
		mz_zip_writer_end(&archive);
	}

	auto contents(const fs::path& root, const fs::path& unpacked = {}) {
		std::map<fs::path, std::optional<std::string>> result;
		for (fs::recursive_directory_iterator it(root), end; it != end; ++it) {
			if (it->path() == unpacked) {
				it.disable_recursion_pending();
				continue;
			}
			auto& bytes = result[it->path()];
			if (it->is_regular_file()) {
				bytes = read_file(it->path(), 4096);
				CHECK(bytes.has_value());
			}
		}
		return result;
	}
}

TEST(sp_flow_zip_preview) {
	const auto root = fs::absolute(work);
	const auto game = root / "sp", scripts = root / "scripts";
	const auto models = models_folder(scripts, game_id::silver_palace);
	const auto zip = root / "Triangle.zip";
	sp_fixture::game(game);
	fs::create_directories(models);
	model_zip(zip);
	if (const auto installed = read_game(game))
		remember_game(scripts, *installed); // what the session writes too

	const auto gi = root / "gi", gi_scripts = root / "other";
	const auto live = gi_scripts / "rt_genshin" / "models" / "_live";
	fs::create_directories(gi / "GenshinImpact_Data");
	std::ofstream(gi / "GenshinImpact.exe") << "invented";
	std::ofstream(gi / "config.ini") << "game_version=7.3.0\n";
	fs::create_directories(live);
	std::ofstream(live / "library.json") << "{}";
	CHECK(read_file(live / "library.json", 2) == "{}");
	const auto written = fs::last_write_time(live / "library.json");
	const auto before = contents(root);

	s_converter converter{ inspect, convert, unpack_zip, open_preview, {}, rebuild_library };
	converter.m_sp = { sp::inspect, sp::convert, unpack_zip, sp::open_preview, {}, sp::package_library };
	c_session session(converter, gi_scripts);
	const auto& status = session.status();
	session.choose_game(gi);
	CHECK(status.m_game_state == game_state::found && status.m_scripts.m_state == folder_state::good);
	session.choose_game(game);
	CHECK(status.m_game_state == game_state::found && status.m_scripts.m_state == folder_state::wrong);
	const auto selected = status.m_games.at(status.m_game);
	CHECK(selected.m_id == game_id::silver_palace && selected.m_folder == game);
	if (selected.m_id != game_id::silver_palace || selected.m_folder != game)
		return;
	session.drop({ scripts });
	CHECK(status.m_scripts.m_state == folder_state::good && status.m_scripts.m_path == scripts);
	session.drop({ zip });
	CHECK(status.m_mod_state == mod_state::reading);
	for (int i = 0; i < 2000 && session.busy(); ++i) {
		session.update();
		if (session.busy())
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	CHECK(!session.busy() && status.m_mod_state == mod_state::ready && status.m_mod_keep);
	if (session.busy() || status.m_mod_state != mod_state::ready)
		return;
	CHECK(status.m_mod == zip && session.form().m_name == "Triangle");
	const auto& info = status.m_inspection;
	CHECK(info.m_character_id == "unit" && info.m_outfit_id == "dawn" && info.m_parts.size() == 1);
	if (info.m_parts.empty())
		return;
	const auto& part = info.m_parts.front();
	CHECK(part.m_name == "c_body01" && part.m_asset_path == package && !part.m_matched);
	CHECK(part.m_skeleton == "/Game/Test/Unit_Skeleton");

	const auto extracted = status.m_mod_folder, temporary = extracted.parent_path();
	CHECK(temporary.parent_path() == models && fs::is_regular_file(extracted / source));
	if (temporary.parent_path() != models)
		return;
	const auto callbacks = converter.for_game(selected.m_id);
	CHECK(callbacks.m_open_preview == sp::open_preview && callbacks.ready());
	if (callbacks.m_open_preview != sp::open_preview)
		return;
	const auto inputs = contents(extracted);
	auto keep = status.m_mod_keep;
	auto preview = callbacks.m_open_preview(extracted, selected.m_folder);
	CHECK(preview);
	if (!preview)
		return;
	const auto picture = preview->draw({}, 32, {});
	CHECK(picture.m_width == 32 && picture.m_height == 32 && picture.m_rgba.size() == 32 * 32 * 4);
	size_t visible = 0;
	for (size_t i = 3; i < picture.m_rgba.size(); i += 4)
		visible += picture.m_rgba[i] != 0;
	CHECK(visible > 0 && visible < 32 * 32);

	CHECK(status.m_convert_off.find("Only a single rigged .glb") != std::string::npos);
	session.convert();
	session.update();
	CHECK(!session.busy() && !status.m_ask_replace && status.m_convert_state == convert_state::idle);
	CHECK(status.m_models.empty() && status.m_library_message.m_text.empty());
	CHECK(contents(root, temporary) == before);

	// The preview worker can still need its files after the session has switched titles.
	session.choose_game(gi);
	const auto restored = status.m_games.at(status.m_game);
	CHECK(restored.m_id == game_id::genshin && restored.m_folder == gi);
	CHECK(status.m_scripts.m_state == folder_state::wrong && status.m_mod_state == mod_state::none);
	CHECK(status.m_mod_folder.empty() && !status.m_mod_keep && status.m_inspection.m_parts.empty() && session.form().m_name.empty());
	CHECK(fs::is_directory(extracted) && contents(extracted) == inputs);
	preview.reset();
	keep.reset();
	CHECK(!fs::exists(temporary) && fs::is_empty(models));
	session.choose_scripts(gi_scripts);
	session.update();
	CHECK(status.m_scripts.m_state == folder_state::good && status.m_convert_off == "Choose a mod first");
	CHECK(converter.for_game(restored.m_id).m_open_preview == open_preview);
	CHECK(contents(root) == before);
	CHECK(fs::last_write_time(live / "library.json") == written);
}
