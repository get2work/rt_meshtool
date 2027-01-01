// SPDX-License-Identifier: GPL-3.0-or-later
#include <Windows.h>
#include <algorithm>
#include <array>
#include <bcrypt.h>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <miniz.h>

#include "core/build/saved_preview.h"
#include "core/sp/catalog.h"
#include "core/sp/sp.h"
#include "sp_fixtures.h"
#include "system/files.h"
#include "system/zip.h"
#include "test.h"

using namespace rt_meshtool;

namespace rt_meshtool::sp_fixture {
	byte_buffer cooked_mesh(std::string_view path);
	byte_buffer cooked_mesh(std::string_view path, float z_offset);
}

namespace {
	namespace fs = std::filesystem;
	constexpr std::string_view folder = "ArtRes/CharRes/Hero/Susan/Default/Role/Meshes/";
	constexpr std::string_view body = "SK_SusanDefault_C_Body01";
	const std::array<std::string, 1> selected = { "sk_susandefault_c_body01" };
	const fs::path content = "Content/Paks/nested";
	const fs::path saved = "Saved/PersistentDownloadDir/Paks/sub";

	struct s_store {
		byte_buffer m_toc;
		byte_buffer m_data;
		byte_buffer m_second;
		size_t m_index = 0;
		size_t m_root = 0;
		size_t m_file = 0;
		size_t m_block = 0;
	};

	void text(c_writer& out, std::string_view value) {
		out.write(static_cast<int32_t>(value.size() + 1));
		out.add(value);
		out.zeros(1);
	}

	void big40(c_writer& out, uint64_t value) {
		for (int shift = 32; shift >= 0; shift -= 8)
			out.write(static_cast<uint8_t>(value >> shift));
	}

	void encrypt(byte_buffer& bytes) {
		std::array<uint8_t, 32> synthetic{};
		BCRYPT_KEY_HANDLE key = nullptr;
		require_data(BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(BCRYPT_AES_ECB_ALG_HANDLE, &key, nullptr, 0, synthetic.data(),
			static_cast<ULONG>(synthetic.size()), 0)), "cannot make test key");
		const auto size = static_cast<ULONG>(bytes.size());
		ULONG written = 0;
		const auto status = BCryptEncrypt(key, bytes.data(), size, nullptr, nullptr, 0, bytes.data(), size, &written, 0);
		BCryptDestroyKey(key);
		require_data(BCRYPT_SUCCESS(status) && written == size, "cannot encode test block");
	}

	struct s_mesh {
		std::string m_stem;
		byte_buffer m_package;
	};

	struct s_directory {
		std::string m_name;
		std::vector<s_mesh> m_meshes;
	};

	s_store store(std::string_view mount, std::initializer_list<s_directory> directories, bool encrypted = false, bool split = false) {
		s_store result;
		const uint32_t block_size = 65536;
		const uint32_t offset = split ? block_size - 3 : 5;
		const auto dirs = static_cast<uint32_t>(directories.size());
		c_writer index;
		text(index, "../../../SilverPalace\\Content/" + std::string(mount));
		index.write(dirs + 1);
		const auto root = index.size();
		index.write(std::array<uint32_t, 4>{ UINT32_MAX, 1, UINT32_MAX, UINT32_MAX });
		uint32_t row = 0, chunks = 0;
		for (const auto& dir : directories) {
			index.write(std::array<uint32_t, 4>{ row, UINT32_MAX, row + 1 < dirs ? row + 2 : UINT32_MAX, chunks });
			chunks += static_cast<uint32_t>(dir.m_meshes.size());
			++row;
		}
		index.write(chunks);
		const auto file = index.size();
		std::vector<const s_mesh*> meshes;
		for (const auto& dir : directories) {
			for (const auto& mesh : dir.m_meshes) {
				const auto chunk = static_cast<uint32_t>(meshes.size());
				index.write(std::array<uint32_t, 3>{ dirs + chunk, &mesh == &dir.m_meshes.back() ? UINT32_MAX : chunk + 1, chunk });
				meshes.push_back(&mesh);
			}
		}
		index.write(dirs + chunks);
		for (const auto& dir : directories) {
			const std::wstring name(dir.m_name.begin(), dir.m_name.end());
			index.write(-static_cast<int32_t>(name.size() + 1));
			index.add(byte_view(reinterpret_cast<const uint8_t*>(name.c_str()), (name.size() + 1) * sizeof(wchar_t)));
		}
		for (const auto* mesh : meshes)
			text(index, mesh->m_stem + ".uasset");
		if (encrypted)
			index.align(16);
		auto listing = index.take();
		if (encrypted)
			encrypt(listing);

		c_writer toc;
		toc.add("-==--==--==--==-");
		toc.write<uint32_t>(7);
		toc.write<uint32_t>(144);
		toc.write(chunks);
		toc.write<uint32_t>(split ? 2 : 1);
		toc.write<uint32_t>(12);
		toc.write<uint32_t>(1);
		toc.write<uint32_t>(32);
		toc.write(block_size);
		toc.write(static_cast<uint32_t>(listing.size()));
		toc.write<uint32_t>(split ? 2 : 1);
		toc.zeros(8);
		for (unsigned i = 0; i < 16; ++i)
			toc.write<uint8_t>(0xaa);
		toc.write<uint32_t>(encrypted ? 11 : 8);
		toc.write<uint32_t>(1); // one hash seed
		toc.write<uint64_t>(1u << 20);
		toc.write<uint32_t>(1); // one overflow row
		toc.zeros(144 - toc.size());
		for (uint32_t i = 0; i < chunks; ++i) {
			toc.write<uint64_t>(42 + i);
			toc.zeros(3);
			toc.write<uint8_t>(1);
		}
		byte_buffer raw(offset, 0);
		for (const auto* mesh : meshes) {
			const auto& package = mesh->m_package;
			big40(toc, raw.size());
			big40(toc, package.size());
			raw.insert(raw.end(), package.begin(), package.end());
		}
		toc.zeros(8);
		result.m_block = toc.size();
		const auto block = [&](byte_view payload, uint64_t physical) {
			c_writer data;
			if (encrypted)
				data.write(std::array<uint8_t, 2>{ 0xcc, 6 }); // stored Kraken quantum
			data.add(payload);
			toc.write<uint64_t>(physical | (static_cast<uint64_t>(data.size()) << 40));
			toc.write<uint32_t>(static_cast<uint32_t>(payload.size()) | (encrypted ? 1u << 24 : 0));
			if (encrypted)
				data.align(16);
			auto bytes = data.take();
			if (encrypted)
				encrypt(bytes);
			return bytes;
		};
		require_data(raw.size() <= (split ? 2 : 1) * block_size, "fixture exceeds IoStore block capacity");
		if (split) {
			result.m_data = block(byte_view(raw).first(block_size), 0);
			result.m_second = block(byte_view(raw).subspan(block_size), 1u << 20);
		} else {
			result.m_data = block(raw, 0);
		}
		toc.add("Oodle");
		toc.zeros(27);
		result.m_index = toc.size();
		result.m_root = toc.size() + root;
		result.m_file = toc.size() + file;
		toc.add(listing);
		toc.zeros(33 * chunks);
		result.m_toc = toc.take();
		return result;
	}

	s_store store(std::string_view name = body, bool encrypted = false, bool split = false,
		std::string_view mount = folder, byte_buffer package = {}) {
		if (package.empty())
			package = sp_fixture::zen("/Game/" + std::string(mount) + "Combat/" + std::string(name));
		return store(mount, { { "Combat", { { std::string(name), std::move(package) } } } }, encrypted, split);
	}

	// keep Zen name lengths intact
	void replace_name(byte_buffer& bytes, std::string_view original, std::string_view updated) {
		const auto found = std::ranges::search(bytes, original);
		require_data(!found.empty() && found.size() == updated.size(), "invalid fixture reference");
		std::memcpy(found.data(), updated.data(), updated.size());
	}

	void write_file(const fs::path& path, byte_view data) {
		std::ofstream out(path, std::ios::binary);
		out.exceptions(std::ios::badbit | std::ios::failbit);
		out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
		out.close();
	}

	void save(const fs::path& dir, const std::string& stem, const s_store& made) {
		fs::create_directories(dir);
		write_file(dir / (stem + ".utoc"), made.m_toc);
		write_file(dir / (stem + ".ucas"), made.m_data);
		if (!made.m_second.empty())
			write_file(dir / (stem + "_s1.ucas"), made.m_second);
	}

	constexpr auto unit = "ArtRes/CharRes/Hero/Unit/";
	constexpr std::array<uint8_t, 4> stub = { 's', 't', 'u', 'b' };

	s_directory outfit(const std::string& name, float body_z, float hat_z) {
		const auto mesh = [&](const char* slot, float z) {
			const auto stem = "SK_Unit" + name + "_C_" + slot;
			return s_mesh{ stem, sp_fixture::cooked_mesh(std::string("/Game/") + unit + name + "/" + stem, z) };
		};
		return { name, { mesh("Body01", body_z), mesh("Hat01", hat_z) } };
	}

	void zip_mod(const fs::path& path, const fs::path& mod) {
		mz_zip_archive archive{};
		void* data = nullptr;
		size_t size = 0;
		require_data(mz_zip_writer_init_heap(&archive, 0, 0) != 0, "cannot start synthetic mod ZIP");
		const std::unique_ptr<mz_zip_archive, decltype(&mz_zip_writer_end)> writer(&archive, &mz_zip_writer_end);
		for (const auto* name : { "Unit_P.pak", "Unit_P.ucas", "Unit_P.utoc", "README.txt", "README" }) {
			const auto bytes = read_file(mod / name, 65536);
			const auto entry = std::string("Wrapper/") + name;
			require_data(bytes && mz_zip_writer_add_mem(writer.get(), entry.c_str(), bytes->data(), bytes->size(), MZ_BEST_COMPRESSION),
				"cannot add synthetic mod file");
		}
		const bool good = mz_zip_writer_finalize_heap_archive(writer.get(), &data, &size) != 0;
		const std::unique_ptr<void, decltype(&mz_free)> owner(data, &mz_free);
		require_data(good, "cannot write synthetic mod ZIP");
		write_file(path, byte_view(static_cast<const uint8_t*>(data), size));
	}

	bool blocked(const std::vector<s_problem>& problems) {
		return std::ranges::any_of(problems, &s_problem::m_blocks);
	}

	bool refused(const s_preview& picture) {
		return !picture.m_width && !picture.m_height && picture.m_rgba.empty() && blocked(picture.m_problems);
	}

	bool refused_mod(const fs::path& mod) {
		const auto info = sp::inspect(mod, {}, {});
		const auto picture = sp::open_preview(mod, {})->draw({}, 64, {});
		return blocked(info.m_problems) && info.m_parts.empty() && refused(picture);
	}

	byte_buffer loose_picture(const fs::path& work, const s_directory& dir) {
		const auto mod = work / dir.m_name;
		fs::create_directories(mod);
		for (const auto& mesh : dir.m_meshes)
			write_file(mod / (mesh.m_stem + ".uasset"), mesh.m_package);
		auto picture = sp::open_preview(mod, {})->draw({}, 64, {});
		CHECK(!blocked(picture.m_problems) && picture.m_rgba.size() == 64 * 64 * 4);
		size_t visible = 0;
		for (size_t i = 3; i < picture.m_rgba.size(); i += 4)
			visible += picture.m_rgba[i] != 0;
		CHECK(visible > 0 && visible < 64 * 64);
		return std::move(picture.m_rgba);
	}

	bool rejected(const fs::path& root, problem_kind kind = problem_kind::game_unreadable) {
		try {
			sp::scan_game(root, {}, selected);
		} catch (const c_data_error& error) {
			return error.kind() == kind;
		}
		return false;
	}
}

TEST(sp_iostore_hero_lookup) {
	save(work / content, "sample", store(body, false, true));
	const auto assets = sp::scan_game(work, {}, selected);
	CHECK(assets.size() == 1);
	if (assets.size() == 1) {
		const auto path = std::string(folder) + "Combat/" + std::string(body);
		CHECK(assets[0].m_path == "SilverPalace/Content/" + path + ".uasset");
		const auto& package = assets[0].m_package;
		CHECK(package.m_package == "/Game/" + path);
		CHECK(!package.m_exports.empty() && !package.m_imports.empty());
		CHECK(!package.m_materials.empty() && !package.m_skeletons.empty());
	}
}

TEST(sp_iostore_index_only) {
	auto bad = store();
	bad.m_data.resize(2);
	save(work / content, "body", bad);
	save(work / saved, "skeleton", store("SK_Susan_Skeleton"));
	save(work / saved, "material", store("MI_Cloth"));
	save(work / saved, "texture", store("T_Cloth"));
	const auto assets = sp::scan_game(work, {});
	CHECK(assets.size() == 3);
	if (assets.size() == 3) {
		CHECK(assets.front().m_path.ends_with("MI_Cloth.uasset"));
		CHECK(assets.back().m_package.m_package.ends_with(body));
		CHECK(assets.back().m_package.m_exports.empty());
	}
	const std::array<std::string, 1> other = { "SK_SusanDefault_C_Body" };
	CHECK(sp::scan_game(work, {}, other).empty());
	CHECK(rejected(work));
	std::stop_source stop;
	stop.request_stop();
	CHECK(sp::scan_game(work, stop.get_token(), selected).empty());
}

TEST(sp_iostore_patch_order) {
	save(work / content, "base", store());
	save(work / saved, "base_2_P", store());
	save(work / saved, "base_10_P", store("SK_SusanDefault_C_BODY01"));
	const auto assets = sp::scan_game(work, {}, selected);
	CHECK(assets.size() == 1 && assets.front().m_path.ends_with("_BODY01.uasset"));
	save(work / saved, "other_10_P", store());
	CHECK(rejected(work));
}

TEST(sp_iostore_inspect_raw_patch_match) {
	const auto game = work / "game", mod = work / "model";
	sp_fixture::game(game);
	save(game / content, "base", store());
	save(game / saved, "base_2_P", store());
	auto patch = store("SK_SusanDefault_C_BODY01");
	replace_name(patch.m_data, "MI_Cloth", "MI_Satin");
	replace_name(patch.m_data, "Unit_Skeleton", "Hero_Skeleton");
	save(game / saved, "base_10_P", patch);

	fs::create_directories(mod);
	c_writer mesh;
	mesh.add(R"(; FBX 7.4.0
		Objects: {
			Geometry: 1,"Geometry::Triangle","Mesh" {
				Vertices: *9 { a: 0,0,0, 100,0,0, 0,100,0 }
				PolygonVertexIndex: *3 { a: 0,1,-3 }
			}
		})");
	const auto triangle = mesh.take();
	write_file(mod / (std::string(body) + ".fbx"), triangle);
	write_file(mod / "SK_SusanDefault_C_Body02.fbx", triangle);

	const auto info = sp::inspect(mod, game, {});
	CHECK(std::ranges::none_of(info.m_problems, &s_problem::m_blocks));
	CHECK(info.m_character_id == "susan" && info.m_outfit_id == "default");
	CHECK(info.m_parts.size() == 2);
	const auto matched = std::ranges::find(info.m_parts, "c_body01", &s_inspected_part::m_name);
	const auto missing = std::ranges::find(info.m_parts, "c_body02", &s_inspected_part::m_name);
	CHECK(matched != info.m_parts.end() && missing != info.m_parts.end());
	if (matched == info.m_parts.end() || missing == info.m_parts.end())
		return;
	CHECK(matched->m_matched);
	CHECK(matched->m_asset_path == "SilverPalace/Content/" + std::string(folder) + "Combat/SK_SusanDefault_C_BODY01.uasset");
	CHECK(matched->m_skeleton == "/Game/Test/Hero_Skeleton");
	CHECK(matched->m_materials == std::vector<std::string>{ "/Game/Test/MI_Satin" });
	CHECK(!missing->m_matched && missing->m_asset_path.empty());
	CHECK(missing->m_skeleton.empty() && missing->m_materials.empty());
}

TEST(sp_iostore_inspect_cooked_rig) {
	constexpr std::string_view mount = "ArtRes/CharRes/Hero/Unit/Default/Role/Meshes/";
	const std::string mesh = "SK_UnitDefault_C_Body01";
	const auto path = std::string(mount) + "Combat/" + mesh;
	const auto game = work / "game", file = work / (mesh + ".uasset");
	sp_fixture::game(game);
	auto source = sp_fixture::cooked_mesh("/Game/" + path);
	write_file(file, source);

	const auto inspect_mesh = [&] {
		auto info = sp::inspect(file, game, {});
		CHECK(std::ranges::none_of(info.m_problems, &s_problem::m_blocks));
		CHECK(info.m_parts.size() == 1);
		if (info.m_parts.size() == 1) {
			const auto& part = info.m_parts.front();
			CHECK(part.m_name == "c_body01" && part.m_bones == 1);
			CHECK(part.m_material_slots == std::vector<std::string>{ "Cloth" });
		}
		return info;
	};
	const auto local = inspect_mesh();
	save(game / content, "base", store(mesh, false, false, mount, source));
	const auto equal = inspect_mesh();
	replace_name(source, "Root", "Base");
	write_file(file, source);
	const auto renamed = inspect_mesh();
	if (local.m_parts.empty() || equal.m_parts.empty() || renamed.m_parts.empty())
		return;

	const auto& missing = local.m_parts.front();
	CHECK(!missing.m_matched && missing.m_rig == rig_match::unknown && missing.m_target_bones == 0);
	const auto& matched = equal.m_parts.front();
	CHECK(matched.m_matched && matched.m_rig == rig_match::compatible && matched.m_target_bones == 1);
	CHECK(matched.m_asset_path == "SilverPalace/Content/" + path + ".uasset");
	const auto& part = renamed.m_parts.front();
	CHECK(part.m_matched && part.m_rig == rig_match::incompatible && part.m_target_bones == 1);
	CHECK(part.m_asset_path == matched.m_asset_path);
	CHECK(std::ranges::any_of(renamed.m_problems, [&](const s_problem& problem) {
		return !problem.m_blocks && !problem.m_text.empty() &&
			std::ranges::find(equal.m_problems, problem.m_text, &s_problem::m_text) == equal.m_problems.end();
	}));
}

TEST(sp_iostore_mod_outfits) {
	const auto root = fs::absolute(work);
	const auto mod = root / "mod", game = root / "game", models = root / "models", zip = root / "Unit.zip";
	sp_fixture::game(game);
	const auto another = outfit("Another", -100, 200), normal = outfit("Default", 0, 125);
	save(mod, "Unit_P", store(unit, { another, normal }));
	write_file(mod / "Unit_P.pak", stub);
	std::ofstream(mod / "README.txt") << "Synthetic outfit sample";
	write_file(mod / "README", stub);

	// Compare each selection to just those loose meshes, not the other outfit or their union.
	const auto expected = loose_picture(root, normal), other = loose_picture(root, another);
	CHECK(expected != other);
	const auto verify = [&](const fs::path& source) {
		const auto info = sp::inspect(source, game, {});
		CHECK(!blocked(info.m_problems) && info.m_mods.empty());
		CHECK(info.m_character_id == "unit" && info.m_character == "Unit");
		CHECK(info.m_outfit_id == "default" && info.m_outfit == "Default");
		CHECK(info.m_variants.size() == 1);
		if (info.m_variants.size() == 1) {
			const auto& variant = info.m_variants.front();
			CHECK(variant.m_name == "Outfit" && variant.m_default == 0);
			CHECK((variant.m_options == std::vector<std::string>{ "Default", "Another" }));
		}
		CHECK(info.m_parts.size() == 4);
		for (const auto* name : { "Default", "Another" }) {
			for (const auto* slot : { "c_body01", "c_hat01" }) {
				CHECK(std::ranges::count_if(info.m_parts, [&](const auto& part) {
					return part.m_outfit == name && part.m_name == slot && part.m_bones == 1 &&
						part.m_asset_path.find(std::string("/Unit/") + name + "/") != std::string::npos;
				}) == 1);
			}
		}

		auto preview = sp::open_preview(source, game);
		const auto compare = [&](std::span<const uint32_t> options, const byte_buffer& pixels) {
			const auto picture = preview->draw(options, 64, {});
			CHECK(!blocked(picture.m_problems) && picture.m_width == 64 && picture.m_height == 64);
			CHECK(picture.m_rgba == pixels);
			CHECK(picture.m_partial_warning.empty());
		};
		const uint32_t first[] = { 0 }, second[] = { 1 }, invalid[] = { 2 }, extra[] = { 0, 1 };
		s_preview report;
		const auto first_scene = preview->figure({}, {}, report);
		CHECK(first_scene && !blocked(report.m_problems) && report.m_partial_warning.empty() && report.m_rgba.empty());
		compare({}, expected);
		CHECK(preview->figure(first, {}, report) == first_scene);
		const auto next = preview->figure(second, {}, report);
		CHECK(next && next != first_scene && !blocked(report.m_problems));
		compare(second, other);
		CHECK(!preview->figure(invalid, {}, report) && refused(report));
		std::stop_source stop;
		stop.request_stop();
		CHECK(!preview->figure(second, stop.get_token(), report) && report.m_problems.empty());
		CHECK(preview->figure(second, {}, report) == next);
		CHECK(refused(preview->draw(invalid, 64, {})));
		CHECK(refused(preview->draw(extra, 64, {})));
		compare(first, expected);
		preview.reset();
		if (first_scene && next) {
			const auto first_image = draw_shapes(first_scene->m_drawn, 64), second_image = draw_shapes(next->m_drawn, 64);
			CHECK(first_image.m_pixels.size() * 4 == expected.size() && !std::memcmp(first_image.m_pixels.data(), expected.data(), expected.size()));
			CHECK(second_image.m_pixels.size() * 4 == other.size() && !std::memcmp(second_image.m_pixels.data(), other.data(), other.size()));
		}
	};
	verify(mod);
	zip_mod(zip, mod);
	fs::create_directory(models);
	const auto unpacked = unpack_zip(zip, models, {});
	CHECK(unpacked.m_status == unpack_status::done && unpacked.m_keep);
	if (unpacked.m_status == unpack_status::done)
		verify(unpacked.m_folder);

	write_file(mod / "unrelated", stub);
	CHECK(refused_mod(mod));
}

TEST(sp_iostore_mod_partial_outfit) {
	const auto normal = outfit("Default", 0, 125);
	auto another = outfit("Another", -100, 200);
	const auto complete = loose_picture(work, normal);
	const auto body_only = loose_picture(work, { another.m_name, { another.m_meshes.front() } });
	CHECK(complete != body_only);

	const auto verify = [&](const fs::path& mod, bool external) {
		save(mod, "Unit_P", store(unit, { another, normal }));
		const auto info = sp::inspect(mod, {}, {});
		CHECK(!blocked(info.m_problems) && info.m_parts.size() == 4);
		const auto preview = sp::open_preview(mod, {});
		const auto compare = [&](uint32_t option, const byte_buffer& pixels, bool partial) {
			const uint32_t options[] = { option };
			const auto picture = preview->draw(options, 64, {});
			CHECK(!blocked(picture.m_problems) && picture.m_width == 64 && picture.m_height == 64);
			CHECK(picture.m_rgba == pixels);
			CHECK(!picture.m_partial_warning.empty() == partial);
			s_preview report;
			CHECK(preview->figure(options, {}, report) && report.m_rgba.empty() && report.m_partial_warning == picture.m_partial_warning);
			CHECK(std::ranges::equal(report.m_problems, picture.m_problems, {}, &s_problem::m_text, &s_problem::m_text));
			const auto reports = [&](std::string_view text) {
				return std::ranges::any_of(picture.m_problems, [&](const auto& problem) {
					return problem.m_text.find(text) != std::string::npos || problem.m_detail.find(text) != std::string::npos;
				});
			};
			CHECK(reports("c_hat01") == partial && !reports("c_body01"));
			CHECK(reports("No LOD0") == partial);
			CHECK(reports("external bulk") == (partial && external));
			CHECK(reports("invalid skin weight sum") == (partial && !external));
		};
		compare(0, complete, false);
		compare(1, body_only, true);
		compare(0, complete, false);
	};

	auto& hat = another.m_meshes.back().m_package;
	// Six fixed-weight vertices: change the first weight, not the Zen header or rig.
	constexpr uint32_t weights[] = { 1, 48, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255 };
	const auto found = std::ranges::search(hat, byte_view(reinterpret_cast<const uint8_t*>(weights), sizeof(weights)));
	require_data(!found.empty(), "missing synthetic skin weights");
	found[3 * sizeof(uint32_t)] = 128;
	const auto package = sp::read_zen(hat);
	CHECK(!package.m_external_bulk && package.m_rig.m_bones.size() == 1);
	verify(work / "weights", false);

	// External bulk skips LOD decoding entirely, but must still warn only for this outfit.
	hat = sp_fixture::zen(package.m_package);
	const auto bulk = c_reader(hat, 24).read<uint32_t>() - 32;
	hat.at(bulk + 16) = 4;
	hat.at(bulk + 25) = 1; // separate file (0x100)
	CHECK(sp::read_zen(hat).m_external_bulk);
	verify(work / "bulk", true);
}

TEST(sp_iostore_mod_single_outfit) {
	const auto mod = work / "mod";
	const auto only = outfit("Another", 0, 150);
	save(mod, "Unit_P", store(unit, { only }));
	const auto info = sp::inspect(mod, {}, {});
	CHECK(!blocked(info.m_problems) && info.m_variants.empty());
	CHECK(info.m_character_id == "unit" && info.m_outfit_id == "another" && info.m_outfit == "Another");
	CHECK(info.m_parts.size() == 2 && std::ranges::all_of(info.m_parts, [](const auto& part) { return part.m_outfit == "Another"; }));
	const auto preview = sp::open_preview(mod, {});
	const uint32_t unexpected[] = { 0 };
	CHECK(refused(preview->draw(unexpected, 64, {})));
	CHECK(preview->draw({}, 64, {}).m_rgba == loose_picture(work, only));
}

TEST(sp_iostore_mod_companions) {
	const auto made = store(unit, { outfit("Default", 0, 150) });
	const auto mod = work / "mod", detached = work / "detached";
	fs::create_directory(mod);
	write_file(mod / "Unit_P.pak", stub);
	CHECK(refused_mod(mod));
	write_file(mod / "Unit_P.utoc", made.m_toc);
	CHECK(refused_mod(mod));
	write_file(mod / "Other.ucas", made.m_data);
	CHECK(refused_mod(mod));
	fs::create_directories(detached / "nested");
	write_file(detached / "nested/Unit_P.ucas", made.m_data);
	CHECK(refused_mod(detached));
	write_file(detached / "Unit_P.utoc", made.m_toc);
	CHECK(refused_mod(detached));

	save(work / "wrong_pak", "Unit_P", made);
	write_file(work / "wrong_pak/Other.pak", stub);
	CHECK(refused_mod(work / "wrong_pak"));
	save(work / "extra", "Unit_P", made);
	write_file(work / "extra/Unit_P_s1.ucas", made.m_data);
	CHECK(refused_mod(work / "extra"));
}

TEST(sp_iostore_mod_rejects_ambiguous_or_damaged) {
	auto normal = outfit("Default", 0, 150);
	auto made = store(unit, { normal });
	save(work / "multiple", "Unit_P", made);
	save(work / "multiple", "Other", made);
	CHECK(sp::inspect(work / "multiple", {}, {}).m_mods.size() == 2 && refused(sp::open_preview(work / "multiple", {})->draw({}, 64, {})));
	write_file(work / "multiple" / "Lonely.ucas", made.m_data); // belongs to none
	CHECK(refused_mod(work / "multiple"));
	save(work / "mixed", "Unit_P", made);
	const auto& loose = normal.m_meshes.front();
	write_file(work / "mixed" / (loose.m_stem + ".uasset"), loose.m_package);
	CHECK(refused_mod(work / "mixed"));
	normal.m_meshes.push_back(normal.m_meshes.front());
	save(work / "duplicate", "Unit_P", store(unit, { normal }));
	CHECK(refused_mod(work / "duplicate"));
	made.m_toc[80] |= 4;
	save(work / "signed", "Unit_P", made);
	CHECK(refused_mod(work / "signed"));
	made.m_toc[80] = 8;
	made.m_data.pop_back();
	save(work / "truncated", "Unit_P", made);
	CHECK(refused_mod(work / "truncated"));
}

// what somebody else has finished: said so, its sets listed, and each can be looked at
TEST(sp_iostore_finished_sets) {
	const auto root = fs::absolute(work), mod = root / "mod";
	auto dress = store(unit, { outfit("Default", 0, 150) });
	dress.m_toc[16] = 6; // as other tools write it
	save(mod / "Dress", "Dress_100_P", dress);
	write_file(mod / "Dress" / "Dress_100_P.pak", stub);
	save(mod / "Other", "Another_100_P", store(body, false, true));
	save(mod / "Other", "Shine_100_P", store("MI_Cloth"));
	const auto says = [](const s_inspection& info, std::string_view text) {
		return std::ranges::any_of(info.m_problems, [&](const s_problem& problem) { return !problem.m_blocks && problem.m_text.find(text) != std::string::npos; });
	};
	const auto info = sp::inspect(mod, {}, {});
	CHECK(!blocked(info.m_problems) && says(info, sp::finished_text) && !info.m_convertible && info.m_parts.empty());
	CHECK((info.m_mods == std::vector<fs::path>{ mod / "Dress" / "Dress_100_P.utoc", mod / "Other" / "Another_100_P.utoc", mod / "Other" / "Shine_100_P.utoc" }));
	CHECK(info.m_finished.size() == 3);
	if (info.m_finished.size() != 3)
		return;
	CHECK(info.m_finished[0].m_name == "Dress_100_P" && info.m_finished[0].m_replaces == "Unit, Default: body, hat");
	CHECK(info.m_finished[0].m_bytes == dress.m_toc.size() + dress.m_data.size() + stub.size());
	CHECK(info.m_finished[1].m_replaces == "Susan, Default: body" && info.m_finished[2].m_replaces == "Susan, Default: materials or textures only");

	// one of them, by any of its files
	for (const auto* file : { "Dress_100_P.utoc", "Dress_100_P.ucas", "Dress_100_P.pak" }) {
		const auto one = sp::inspect(mod / "Dress" / file, {}, {});
		CHECK(!blocked(one.m_problems) && one.m_mods.empty() && one.m_finished.size() == 1 && one.m_character == "Unit" && one.m_parts.size() == 2 && says(one, sp::finished_text));
		CHECK(!blocked(sp::open_preview(mod / "Dress" / file, {})->draw({}, 64, {}).m_problems));
	}
	CHECK(sp::inspect(mod / "Other" / "Another_100_P_s1.ucas", {}, {}).m_finished.size() == 1);
	const auto shine = sp::inspect(info.m_mods[2], {}, {});
	CHECK(!blocked(shine.m_problems) && shine.m_finished.size() == 1 && shine.m_parts.size() == 1 && says(shine, "has no mesh"));
	const auto picture = sp::open_preview(info.m_mods[2], {})->draw({}, 64, {});
	CHECK(refused(picture) && picture.m_problems.front().m_text.find("Only materials or textures are changed") != std::string::npos); // no game here to show them on
	s_convert_request request;
	request.m_mod = mod / "Dress";
	const auto result = sp::convert(request, {}, {});
	CHECK(result.m_status == convert_status::failed && result.m_problems.size() == 1 && result.m_problems[0].m_text == sp::finished_text);

	// a set that cannot be read is listed without a description
	dress.m_toc[16] = 9;
	save(mod / "Dress", "Dress_100_P", dress);
	const auto unread = sp::inspect(mod, {}, {});
	CHECK(unread.m_finished.size() == 3 && unread.m_finished[0].m_replaces.empty() && refused_mod(mod / "Dress"));
	fs::remove(mod / "Other" / "Another_100_P.ucas");
	CHECK(refused_mod(mod / "Other" / "Another_100_P.utoc"));
}

TEST(sp_iostore_unsupported_patch) {
	save(work / content, "base", store());
	auto patch = store();
	patch.m_toc[80] |= 4;
	save(work / saved, "base_2_P", patch);
	CHECK(rejected(work, problem_kind::not_supported));
	save(work / content, "cloth", store("MI_Cloth"));
	std::vector<std::string> warnings;
	const auto assets = sp::scan_game(work, {}, {}, &warnings);
	CHECK(assets.size() == 1 && assets.front().m_path.ends_with("MI_Cloth.uasset"));
	CHECK(warnings.size() == 1 && warnings.front().find("signed") != std::string::npos);
}

TEST(sp_iostore_bad_ranges) {
	const auto good = store();
	const size_t damaged[] = { 0, 20, 24, 28, 32, 36, 40, 47, 48, 55, 84, 96, 155, 156, 161,
		good.m_block + 4, good.m_block + 7, good.m_block + 10, good.m_block + 11,
		good.m_index + 3, good.m_root - 1, good.m_root + 4, good.m_root + 16, good.m_file, good.m_file + 8 };
	for (const auto offset : damaged) {
		auto made = good;
		made.m_toc[offset] ^= 0x80;
		save(work / content, "sample", made);
		CHECK(rejected(work));
	}
	auto made = good;
	std::memset(made.m_toc.data() + 44, 0, 4);
	save(work / content, "sample", made);
	CHECK(rejected(work));
	made = good;
	made.m_toc[good.m_root + 4] = 0; // child points to the root
	save(work / content, "sample", made);
	CHECK(rejected(work));
	made = good;
	std::memset(made.m_toc.data() + good.m_file + 4, 0, 4); // file points to itself
	save(work / content, "sample", made);
	CHECK(rejected(work));
	made = good;
	made.m_toc.pop_back();
	save(work / content, "sample", made);
	CHECK(rejected(work));
	made = good;
	made.m_data.pop_back();
	save(work / content, "sample", made);
	CHECK(rejected(work));
}

TEST(sp_iostore_paths_and_flags) {
	auto made = store();
	made.m_data = store("SK_SusanDefault_C_Body02").m_data;
	save(work / content, "sample", made);
	CHECK(rejected(work));
	save(work / content, "sample", store("../SK_Body"));
	CHECK(rejected(work));
	for (const uint8_t flag : std::array<uint8_t, 4>{ 0, 12, 24, 136 }) {
		made = store();
		made.m_toc[80] = flag;
		save(work / content, "sample", made);
		CHECK(rejected(work, problem_kind::not_supported));
	}
	made = store();
	made.m_toc[16] = 8;
	save(work / content, "sample", made);
	CHECK(rejected(work, problem_kind::not_supported));
}

TEST(sp_iostore_opt_in_oodle) {
	struct s_setting {
		const wchar_t* m_variable = L"RT_MESHTOOL_SP_KEYS";
		std::wstring m_previous;
		explicit s_setting(const fs::path& path) {
			const auto size = GetEnvironmentVariableW(m_variable, nullptr, 0);
			if (size) {
				m_previous.resize(size);
				require_data(GetEnvironmentVariableW(m_variable, m_previous.data(), size) == size - 1, "cannot save test setting");
			} else {
				require_data(GetLastError() == ERROR_ENVVAR_NOT_FOUND, "cannot query test setting");
			}
			require_data(SetEnvironmentVariableW(m_variable, path.c_str()) != 0, "cannot set test key path");
		}
		~s_setting() {
			CHECK(SetEnvironmentVariableW(m_variable, m_previous.empty() ? nullptr : m_previous.c_str()));
		}
	};
	const auto path = fs::absolute(work / "synthetic.txt");
	const s_setting setting(path);
	save(work / saved, "sample", store(body, true, true));
	CHECK(rejected(work, problem_kind::not_supported));
	std::ofstream rows(path, std::ios::binary);
	rows << std::string(32, 'a') << '|' << std::string(64, '0') << '\n';
	rows.close();
	CHECK(rows.good());
	const auto assets = sp::scan_game(work, {}, selected);
	CHECK(assets.size() == 1 && !assets.front().m_package.m_skeletal_meshes.empty());

	// the key of another version: what it gives is noise, and it must not read as damage alone
	std::ofstream(path, std::ios::binary | std::ios::trunc) << std::string(32, 'a') << '|' << std::string(63, '0') << "1\n";
	std::string reason;
	try {
		sp::scan_game(work, {}, selected);
	} catch (const c_data_error& error) {
		reason = error.what();
	}
	CHECK(reason.find("keys do not fit this version of the game") != std::string::npos);
}
