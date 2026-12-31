// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/mod/mod.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <limits>
#include <string>

#include "core/mod/buffer_hash.h"
#include "core/mod/mesh_reader.h"
#include "core/mod/recognise.h"
#include "mod/made_mod.h"
#include "test.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

namespace {
	constexpr auto diffuse = static_cast<size_t>(texture_kind::diffuse), light_map = static_cast<size_t>(texture_kind::light_map);

	std::optional<s_mod> read(const fs::path& folder, std::vector<uint32_t> options = {}) {
		s_problem problem;
		auto mod = read_mod(folder, options, {}, problem);
		if (!mod)
			std::printf("%s:%u: %s\n", problem.m_subject.c_str(), problem.m_line, problem.m_detail.c_str());
		return mod;
	}

	// the problem that inspect reports first and read gives too
	s_problem refusal(const fs::path& folder) {
		const auto info = inspect_mod(folder);
		CHECK(!info.m_problems.empty() && info.m_problems[0].m_blocks);
		CHECK(info.m_problems.empty() || info.m_problems[0].m_detail.find(folder.string()) == std::string::npos);
		return info.m_problems.empty() ? s_problem{} : info.m_problems[0];
	}

	uint32_t line_of(const std::string& text, std::string_view part) {
		return static_cast<uint32_t>(std::count(text.begin(), text.begin() + static_cast<ptrdiff_t>(text.find(part)), '\n') + 1);
	}
}

TEST(mod_whole) {
	made::write_files(work);
	made::write(work / "made.ini", made::ini());
	made::write(work / "DISABLED old.ini", "[A\n");
	made::write(work / "disabled" / "made.ini", made::ini());
	made::write(work / "desktop.ini", "\xff\xfe");
	made::write(work / "other" / "settings.ini", "no section = 1");

	const auto info = inspect_mod(work);
	CHECK(info.m_problems.empty() && info.m_mods.empty());
	CHECK((info.m_meshes == std::vector<s_replaced_mesh>{ { "Made", { 0x11111111, 0x22222222, 0x33333333, 0xabcdef01 }, { 0, 6 } } }));
	CHECK(info.m_variants.size() == 1 && info.m_variants[0].m_name == "Jacket" && info.m_variants[0].m_default == 1);
	CHECK((info.m_variants[0].m_options == std::vector<std::string>{ "Off", "On" }));

	const auto mod = read(work);
	CHECK(mod && mod->m_meshes.size() == 1 && mod->m_face_diffuse.empty());
	if (!mod)
		return;
	const auto& mesh = mod->m_meshes[0];
	CHECK(mesh.m_positions.size() == made::vertices && mesh.m_blends.size() == made::vertices && mesh.m_uv_sets == 2 && mesh.m_uvs.size() == 2 * made::vertices);
	CHECK((mesh.m_colors[7] == std::array<uint8_t, 4>{ 10, 20, 30, 7 }) && (mesh.m_uvs[7 * 2] == std::array{ 1.f, .75f }) && (mesh.m_uvs[7 * 2 + 1] == std::array{ .5f, .375f }));
	CHECK((mesh.m_positions[5].m_normal == std::array{ 0.f, 0.f, 1.f })); // from its triangles
	CHECK(mesh.m_parts.size() == 3 && mesh.m_hides_rest);
	CHECK(mesh.m_parts[0].m_name == "MadeHead" && mesh.m_parts[0].m_indices.size() == 6 && mesh.m_parts[0].m_textures[diffuse] == L"HeadDiffuse.dds" && mesh.m_parts[0].m_textures[light_map] == L"HeadLightMap.dds");
	CHECK((mesh.m_parts[1].m_indices == std::vector<uint32_t>{ 4, 5, 6 }) && mesh.m_parts[1].m_first_index == 6 && mesh.m_parts[1].m_condition.empty());
	CHECK((mesh.m_parts[2].m_indices == std::vector<uint32_t>{ 5, 7, 6 }) && mesh.m_parts[2].m_name == "MadeBody.jacket" && mesh.m_parts[2].m_condition == "$jacket == 1" && mesh.m_parts[2].m_drawn);

	const auto without = read(work, { 0 });
	CHECK(without && !without->m_meshes[0].m_parts[2].m_drawn && without->m_meshes[0].m_parts[1].m_drawn);
	s_problem problem;
	CHECK(!read_mod(work, std::vector<uint32_t>{ 2 }, {}, problem) && !read_mod(work, std::vector<uint32_t>{ 0, 0 }, {}, problem));

	std::stop_source stop;
	stop.request_stop();
	problem = {};
	CHECK(!read_mod(work, {}, stop.get_token(), problem) && problem.m_detail.empty());

	const auto file = read_mod_file(work, mesh.m_parts[0].m_textures[diffuse], problem);
	CHECK(file && file->size() == 164);
	CHECK(!read_mod_file(work, L"..\\x.dds", problem) && !read_mod_file(work, work / "made.ini", problem) && !read_mod_file(work, L"other", problem));
}

// a second mesh whose buffers are replaced, but not its triangles: the game draws its own with them
TEST(mod_without_index_section) {
	made::write_files(work);
	made::write(work / "Other.buf", made::view(std::vector<s_position_vertex>(3, { { 1.f, 2.f, 3.f }, { 0.f, 0.f, 1.f }, {} })));
	const std::string eyes = "\n[TextureOverrideMadeEyesPosition]\nhash = 44444444\nif $jacket == 1\nvb0 = ResourceMadePosition\nelse\nvb0 = ResourceOther\nendif\n[TextureOverrideMadeEyesBlend]\nhash = 55555555\nhandling = skip\nvb1 = ResourceMadeBlend\ndraw = 8, 0\n"
		"[TextureOverrideMadeEyesTexcoord]\nhash = 66666666\nvb1 = ResourceMadeTexcoord\n[ResourceOther]\nstride = 40\nfilename = Other.buf\n";
	made::write(work / "made.ini", made::ini() + eyes);
	const auto info = inspect_mod(work);
	CHECK(info.m_problems.empty() && info.m_meshes.size() == 2 && info.m_variants.size() == 1);
	CHECK(info.m_meshes.size() == 2 && (info.m_meshes[1] == s_replaced_mesh{ "MadeEyes", { 0x44444444, 0x55555555, 0x66666666, {} }, {} }));
	auto mod = read(work);
	CHECK(mod && mod->m_meshes.size() == 2 && !mod->m_meshes[0].m_game_triangles && mod->m_meshes[1].m_game_triangles && mod->m_meshes[1].m_parts.empty() && mod->m_meshes[1].m_positions.size() == made::vertices);
	mod = read(work, { 0 });
	CHECK(mod && mod->m_meshes[1].m_positions.size() == 3);

	// a choice that only moves these vertices can be seen
	auto text = made::replaced(made::ini(), "drawindexed = 3, 3, 4\nendif", "endif\ndrawindexed = 3, 3, 4");
	made::write(work / "made.ini", text + eyes);
	CHECK(inspect_mod(work).m_variants.size() == 1);

	// what else is missing is still said, and triangles without vertices too
	made::write(work / "made.ini", made::ini() + made::replaced(eyes, "MadeEyesTexcoord]", "MadeOtherTexcoord]"));
	CHECK(refusal(work).m_detail.find("[TextureOverrideMadeEyesTexcoord]") != std::string::npos);
	made::write(work / "made.ini", made::replaced(made::ini(), "[TextureOverrideMadeIB]", "[TextureOverrideMadeXB]"));
	CHECK(refusal(work).m_detail.find("replaces triangles") != std::string::npos);
}

namespace {
	// no TextureOverrideLayerBodyIB: each part names the game's index buffer itself
	constexpr char layer_body[] = R"([TextureOverrideLayerBodyPosition]
hash = 44444444
vb0 = ResourceMadePosition
$seen = 1
[TextureOverrideLayerBodyBlend]
hash = 55555555
vb1 = ResourceMadeBlend
handling = skip
draw = 8, 0
[TextureOverrideLayerBodyTexcoord]
hash = 66666666
vb1 = ResourceMadeTexcoord

[TextureOverrideLayerBodyB]
hash = abcdef02
match_first_index = 12
if $seen == 1
	handling = skip
	ib = ResourceMadeBodyIB
	ps-t0 = ResourceMadeBodyDiffuse
	drawindexed = 3, 0, 4
endif

[TextureOverrideLayerBodyD]
hash = abcdef02
match_first_index = 6
if $seen == 1
	handling = skip
	ib = ResourceMadeHeadIB
	ps-t0 = ResourceMadeHeadDiffuse
	drawindexed = 6, 0, 0
endif
)";

	std::string implicit_ini() {
		const auto whole = made::ini();
		return layer_body + whole.substr(whole.find("[ResourceMadePosition]"));
	}
}

TEST(mod_implicit_parts) {
	made::write_files(work);
	// the same hash also runs effects on other ranges, without replacing their triangles
	made::write(work / "made.ini", implicit_ini() +
		"[TextureOverrideHeightBodyA]\nhash = abcdef02\nmatch_first_index = 0\n$height = 1\n"
		"[TextureOverrideHeightBodyE]\nhash = abcdef02\nmatch_first_index = 30\n$height = 1\nif $height == 0\nhandling = skip\ndrawindexed = 3, 0, 0\nendif\n");
	const s_replaced_mesh expected{ "LayerBody", { 0x44444444, 0x55555555, 0x66666666, 0xabcdef02 }, { 6, 12 } };
	const auto info = inspect_mod(work);
	CHECK(info.m_problems.empty() && info.m_meshes == std::vector{ expected });
	const auto mod = read(work);
	CHECK(mod && mod->m_meshes.size() == 1);
	if (!mod || mod->m_meshes.size() != 1)
		return;
	const auto& mesh = mod->m_meshes[0];
	CHECK(mesh.m_hashes == expected.m_hashes && mesh.m_keep_unmatched && !mesh.m_game_triangles && !mesh.m_hides_rest);
	CHECK(mesh.m_parts.size() == 2);
	if (mesh.m_parts.size() != 2)
		return;
	const auto& d = mesh.m_parts[0];
	const auto& b = mesh.m_parts[1];
	CHECK(d.m_first_index == 6 && d.m_drawn && (d.m_indices == std::vector<uint32_t>{ 0, 1, 2, 1, 3, 2 }));
	CHECK(b.m_first_index == 12 && b.m_drawn && (b.m_indices == std::vector<uint32_t>{ 4, 5, 6 }));
	s_problem problem;
	const auto drawn = drawn_mesh(mesh, expected.m_first_indices, problem);
	CHECK(drawn && drawn->m_positions.size() == 7 && drawn->m_sub_meshes.size() == 2 && drawn->m_sub_meshes[1].m_indices == b.m_indices);
}

TEST(mod_compare_toggle) {
	made::write_files(work);
	const auto compare = [&](std::string name, uint32_t active) {
		const auto setting = "global persist $" + name + " = ";
		const auto gate = "if $" + name + " == " + std::to_string(active);
		const auto keys = "[Constants]\n" + setting + std::to_string(active) + "\nglobal persist $style = 1\n"
			"[KeySwap]\nkey = 5\ntype = cycle\n$" + name + " = 0,1\n[KeyStyle]\nkey = 6\ntype = cycle\n$style = 0,1\n";
		auto text = made::replaced(implicit_ini(), "vb0 = ResourceMadePosition\n$seen = 1", gate + "\nvb0 = ResourceMadePosition\nendif");
		text = made::replaced(text, "vb1 = ResourceMadeBlend", gate + "\nvb1 = ResourceMadeBlend");
		text = made::replaced(text, "draw = 8, 0", "draw = 8, 0\nendif");
		text = made::replaced(text, "vb1 = ResourceMadeTexcoord", gate + "\nvb1 = ResourceMadeTexcoord\nendif");
		text = made::replaced(text, "drawindexed = 3, 0, 4", "if $style == 0\n; Short\ndrawindexed = 3, 0, 4\nelse\n; Long\ndrawindexed = 3, 3, 4\nendif");
		text = keys + made::replaced(text, "if $seen == 1", gate);
		const auto partial = made::replaced(text, "if $seen == 1", "if 1");
		text = made::replaced(text, "if $seen == 1", gate);
		made::write(work / "made.ini", text);
		s_mod_cache files;
		for (s_mod_cache* cache : std::array<s_mod_cache*, 2>{ nullptr, &files }) {
			const auto info = inspect_mod(work, cache);
			CHECK(info.m_problems.empty() && info.m_variants.size() == 1);
			CHECK(!info.m_variants.empty() && info.m_variants[0].m_name == "Style" && info.m_variants[0].m_default == 1 && (info.m_variants[0].m_options == std::vector<std::string>{ "Short", "Long" }));
			const auto draw = [&](std::vector<uint32_t> options, std::vector<uint32_t> expected) {
				s_problem problem;
				const auto mod = read_mod(work, options, {}, problem, cache);
				CHECK(mod && mod->m_meshes.size() == 1);
				if (!mod || mod->m_meshes.size() != 1)
					return;
				const auto& parts = mod->m_meshes[0].m_parts;
				CHECK(std::ranges::count_if(parts, &s_mod_part::m_drawn) == 2);
				CHECK(std::ranges::any_of(parts, [&](const s_mod_part& part) { return part.m_drawn && part.m_first_index == 12 && part.m_indices == expected; }));
			};
			draw({ 0 }, { 4, 5, 6 });
			draw({ 1 }, { 5, 7, 6 });
			draw({}, { 5, 7, 6 });
			s_problem stale;
			CHECK(!read_mod(work, std::vector<uint32_t>{ active, 1 }, {}, stale, cache));
		}

		// a draw still active without its vertices is not a comparison with the original
		made::write(work / "made.ini", partial);
		const auto info = inspect_mod(work);
		CHECK(info.m_problems.empty() && info.m_variants.size() == 2);
		s_problem problem;
		CHECK(!read_mod(work, std::vector<uint32_t>{ 1 - active, 1 }, {}, problem));
		CHECK(problem.m_blocks && problem.m_line == line_of(partial, "[TextureOverrideLayerBodyPosition]") && problem.m_detail.find("sets no buffer with positions") != std::string::npos);

		made::write(work / "made.ini", made::replaced(text, setting + std::to_string(active), setting + std::to_string(1 - active)));
		const auto first = refusal(work);
		problem = {};
		CHECK(!read_mod(work, {}, {}, problem) && first.m_line == problem.m_line && first.m_detail == problem.m_detail);
	};
	compare("original", 1);
	compare("swapvar", 0);
}

TEST(mod_implicit_partial_skip) {
	made::write_files(work);
	made::write(work / "made.ini", implicit_ini() +
		"[TextureOverrideLayerBodyC]\nhash = abcdef02\nmatch_first_index = 9\nif $seen == 1\nhandling = skip\nendif\n"
		"[TextureOverrideLayerBodyE]\nhash = abcdef02\nmatch_first_index = 15\nif $seen == 0\nhandling = skip\nendif\n");
	const auto mod = read(work);
	CHECK(mod && mod->m_meshes.size() == 1);
	if (!mod || mod->m_meshes.size() != 1)
		return;
	const auto& mesh = mod->m_meshes[0];
	CHECK(mesh.m_keep_unmatched && !mesh.m_game_triangles && !mesh.m_hides_rest);
	// only the active skip contributes an empty part. the other keeps the original range
	CHECK(mesh.m_parts.size() == 3 && mesh.m_parts[0].m_first_index == 6 && mesh.m_parts[2].m_first_index == 12);
	CHECK(mesh.m_parts.size() == 3 && mesh.m_parts[1].m_first_index == 9 && mesh.m_parts[1].m_drawn && mesh.m_parts[1].m_indices.empty());
}

static std::string skirt_ini() {
	return implicit_ini() + R"([Constants]
global persist $skirt = 0
[KeySkirt]
key = 7
type = cycle
$skirt = 0,1
[TextureOverrideLayerBodyC]
hash = abcdef02
match_first_index = 4398
if $skirt == 0
	handling = skip
	drawindexed = 1629, 5364, 0
	drawindexed = 675, 7959, 0
endif
)";
}

TEST(mod_slice_skirt) {
	made::write_files(work);
	const auto check_skirt = [&](const std::string& text, const std::vector<uint32_t>& firsts) {
		made::write(work / "made.ini", text);
		const auto info = inspect_mod(work);
		CHECK(std::ranges::none_of(info.m_problems, &s_problem::m_blocks) && info.m_variants.size() == 1);
		CHECK(info.m_meshes.size() == 1 && info.m_meshes[0].m_first_indices == firsts);
		const auto mod = read(work);
		CHECK(mod && mod->m_meshes.size() == 1);
		if (!mod || mod->m_meshes.size() != 1)
			return;
		const auto& mesh = mod->m_meshes[0];
		CHECK(mesh.m_keep_unmatched && !mesh.m_hides_rest && !mesh.m_game_triangles);
		const auto& parts = mesh.m_parts;
		CHECK(parts.size() == 3);
		if (parts.size() != 3)
			return;
		CHECK(parts[0].m_first_index == 6 && parts[0].m_game_slices.empty() && (parts[0].m_indices == std::vector<uint32_t>{ 0, 1, 2, 1, 3, 2 }));
		CHECK(parts[1].m_first_index == 12 && parts[1].m_game_slices.empty() && (parts[1].m_indices == std::vector<uint32_t>{ 4, 5, 6 }));
		const auto& skirt = parts[2];
		CHECK(skirt.m_first_index == 4398 && skirt.m_drawn && skirt.m_indices.empty() && skirt.m_textures == texture_files{});
		CHECK((skirt.m_game_slices == std::vector<std::array<uint32_t, 2>>{ { 5364, 1629 }, { 7959, 675 } }));

		// with the skirt visible there is no override, not even an empty one that would hide the range
		const auto whole = read(work, { 1 });
		CHECK(whole && whole->m_meshes.size() == 1 && whole->m_meshes[0].m_keep_unmatched && whole->m_meshes[0].m_parts.size() == 2);
		if (whole && whole->m_meshes.size() == 1 && whole->m_meshes[0].m_parts.size() == 2)
			for (size_t i = 0; i < 2; ++i)
				CHECK(whole->m_meshes[0].m_parts[i].m_first_index == parts[i].m_first_index && whole->m_meshes[0].m_parts[i].m_indices == parts[i].m_indices);
	};
	check_skirt(skirt_ini(), { 6, 12, 4398 });
	// auxiliary overrides do not identify the mesh, and a skip alone there is not a hidden part
	check_skirt(made::replaced(skirt_ini(), "LayerBodyC]", "HeightBodyC]") +
		"[TextureOverrideHeightBodyE]\nhash = abcdef02\nmatch_first_index = 8634\nhandling = skip\n", { 6, 12 });
}

TEST(mod_slice_refusals) {
	made::write_files(work);
	const auto refused = [&](const std::string& text, std::string_view draw) {
		made::write(work / "made.ini", text);
		const auto first = refusal(work);
		CHECK(first.m_kind == problem_kind::not_supported && first.m_subject == "made.ini" && first.m_line == line_of(text, draw) && !first.m_detail.empty());
		s_problem problem;
		CHECK(!read_mod(work, {}, {}, problem) && problem.m_blocks && problem.m_kind == first.m_kind && problem.m_line == first.m_line && problem.m_detail == first.m_detail);
	};
	refused(skirt_ini() + "[TextureOverrideLayerBodyIB]\nhash = abcdef02\nhandling = skip\n", "drawindexed = 1629");
	for (const char* const invalid : { "675, 7959, 1", "675, 4395, 0", "675, 7960, 0", "0, 7959, 0", "674, 7959, 0", "auto" })
		refused(made::replaced(skirt_ini(), "675, 7959, 0", invalid), std::string("drawindexed = ") + invalid);
}

TEST(mod_implicit_filtered_skin) {
	made::write_files(work);
	auto text = made::replaced(implicit_ini(), "drawindexed = 3, 0, 4",
		"run = CommandListSkin\ndrawindexed = 3, 0, 4\nrun = CommandListRestoreSkin\ndrawindexed = 3, 3, 4");
	text += "[ResourceSavedSkin0]\n[CommandListSkin]\nResourceSavedSkin0 = ref ps-t0\nif ps-t0 == 12345\nps-t0 = ResourceMadeHeadDiffuse\nendif\n"
		"[CommandListRestoreSkin]\nps-t0 = ResourceSavedSkin0\nResourceSavedSkin0 = null\n";
	made::write(work / "made.ini", text);
	const auto info = inspect_mod(work);
	CHECK(!info.m_problems.empty() && std::ranges::none_of(info.m_problems, &s_problem::m_blocks));
	const auto mod = read(work);
	CHECK(mod && mod->m_meshes.size() == 1);
	if (!mod || mod->m_meshes.size() != 1)
		return;
	CHECK(std::ranges::any_of(mod->m_warnings, [&](const s_problem& each) {
		return !each.m_blocks && each.m_subject == "made.ini" && each.m_line == line_of(text, "if ps-t0") && !each.m_detail.empty();
	}));
	const auto& parts = mod->m_meshes[0].m_parts;
	CHECK(parts.size() == 2 && parts[1].m_drawn && parts[1].m_textures[diffuse] == L"BodyDiffuse.dds");
	CHECK(parts.size() == 2 && (parts[1].m_indices == std::vector<uint32_t>{ 4, 5, 6, 5, 7, 6 }));
}

TEST(mod_implicit_command_list) {
	made::write_files(work);
	auto text = made::replaced(implicit_ini(), "ib = ResourceMadeBodyIB", "run = CommandListBody");
	text = made::replaced(text, "ib = ResourceMadeHeadIB", "run = CommandListHead");
	text += "[TextureOverrideLayerBodyC]\nhash = abcdef02\nmatch_first_index = 12\nrun = CommandListBody\nps-t0 = ResourceMadeBodyDiffuse\ndrawindexed = 3, 3, 4\n"
		"[CommandListBody]\nib = ResourceMadeBodyIB\n[CommandListHead]\nib = ResourceMadeHeadIB\n";
	made::write(work / "made.ini", text);
	const auto info = inspect_mod(work);
	CHECK(info.m_problems.empty() && info.m_meshes.size() == 1 && (info.m_meshes[0].m_first_indices == std::vector<uint32_t>{ 6, 12 }));
	const auto mod = read(work);
	CHECK(mod && mod->m_meshes.size() == 1 && mod->m_meshes[0].m_parts.size() == 3);
	if (!mod || mod->m_meshes.size() != 1 || mod->m_meshes[0].m_parts.size() != 3)
		return;
	const auto& parts = mod->m_meshes[0].m_parts;
	CHECK(parts[1].m_drawn && parts[2].m_drawn && parts[1].m_first_index == 12 && parts[2].m_first_index == 12);
	CHECK((parts[1].m_indices == std::vector<uint32_t>{ 4, 5, 6 }) && (parts[2].m_indices == std::vector<uint32_t>{ 5, 7, 6 }));
}

TEST(mod_implicit_mixed) {
	made::write_files(work);
	made::write(work / "made.ini", made::ini() + layer_body +
		"[TextureOverrideLayerEyesPosition]\nhash = 77777777\nvb0 = ResourceMadePosition\n"
		"[TextureOverrideLayerEyesBlend]\nhash = 88888888\nvb1 = ResourceMadeBlend\n"
		"[TextureOverrideLayerEyesTexcoord]\nhash = 99999999\nvb1 = ResourceMadeTexcoord\n");
	const auto info = inspect_mod(work);
	CHECK(info.m_problems.empty());
	CHECK((info.m_meshes == std::vector<s_replaced_mesh>{
		{ "Made", { 0x11111111, 0x22222222, 0x33333333, 0xabcdef01 }, { 0, 6 } },
		{ "LayerBody", { 0x44444444, 0x55555555, 0x66666666, 0xabcdef02 }, { 6, 12 } },
		{ "LayerEyes", { 0x77777777, 0x88888888, 0x99999999, {} }, {} } }));
	const auto mod = read(work);
	CHECK(mod && mod->m_meshes.size() == 3);
	if (!mod || mod->m_meshes.size() != 3)
		return;
	const auto& meshes = mod->m_meshes;
	CHECK(!meshes[0].m_keep_unmatched && meshes[0].m_hides_rest && !meshes[0].m_game_triangles && meshes[0].m_parts.size() == 3 && meshes[0].m_parts[0].m_indices.size() == 6);
	CHECK(meshes[1].m_keep_unmatched && !meshes[1].m_game_triangles && meshes[1].m_parts.size() == 2 && meshes[1].m_parts[1].m_indices.size() == 3);
	CHECK(!meshes[2].m_keep_unmatched && meshes[2].m_game_triangles && meshes[2].m_parts.empty() && meshes[2].m_positions.size() == made::vertices);
}

TEST(mod_implicit_refusals) {
	made::write_files(work);
	const auto whole = implicit_ini();
	const auto refused = [&](const std::string& text, std::string_view section) {
		made::write(work / "made.ini", text);
		const auto first = refusal(work);
		CHECK(first.m_kind == problem_kind::not_supported && first.m_subject == "made.ini" && first.m_line == line_of(text, section) && !first.m_detail.empty());
		s_problem problem;
		CHECK(!read_mod(work, {}, {}, problem) && problem.m_kind == first.m_kind && problem.m_line == first.m_line && problem.m_detail == first.m_detail);
	};
	refused(made::replaced(whole, "hash = abcdef02\nmatch_first_index = 6", "hash = abcdef03\nmatch_first_index = 6"), "[TextureOverrideLayerBodyD]");
	refused(whole + "[TextureOverrideOtherBodyA]\nhash = abcdef02\nmatch_first_index = 0\nib = ResourceMadeHeadIB\n", "[TextureOverrideOtherBodyA]");
	refused(made::replaced(whole, "vb0 = ResourceMadePosition\n", ""), "[TextureOverrideLayerBodyB]");
	refused(made::replaced(whole, "drawindexed = 3, 0, 4", "if ps-t0 == 12345\ndrawindexed = 3, 0, 4\nendif"), "if ps-t0");
}

TEST(mod_shader_draw_order) {
	made::write_files(work);
	made::write(work / "HeadDiffuse.dds", made::dds(4, 4, 99, made::bytes(16, 9)));
	auto text = made::replaced(implicit_ini(), "drawindexed = 3, 0, 4", R"(ps-t1 = ResourceMadeBodyLightMap
	drawindexed = 3, 0, 4
	run = CommandListBind
	drawindexed = 3, 3, 4
	run = CommandListRestore
	drawindexed = 3, 0, 2)");
	text += R"([ResourceSaved]
[CommandListBind]
ResourceSaved = ref ps-t0
if ps-t0 == 12345
	ps-t0 = ResourceMadeBodyDiffuse
else
	ps-t0 = ResourceMadeHeadDiffuse
endif
[CommandListRestore]
ps-t0 = ResourceSaved
ResourceSaved = null
)";
	// an unknown filter takes the author's fallback, not the result of comparing zero
	const auto check_draws = [&](const std::string& ini) {
		made::write(work / "made.ini", ini);
		const auto warned = [line = line_of(ini, "if ps-t0")](const s_problem& each) {
			return !each.m_blocks && each.m_subject == "made.ini" && each.m_line == line && !each.m_detail.empty();
		};
		const auto info = inspect_mod(work);
		CHECK(info.m_meshes.size() == 1 && std::ranges::none_of(info.m_problems, &s_problem::m_blocks) && std::ranges::any_of(info.m_problems, warned));
		const auto mod = read(work);
		CHECK(mod && mod->m_meshes.size() == 1 && std::ranges::any_of(mod->m_warnings, warned));
		if (!mod || mod->m_meshes.size() != 1)
			return;
		const auto& parts = mod->m_meshes[0].m_parts;
		CHECK(parts.size() == 4);
		if (parts.size() != 4)
			return;
		for (size_t i = 1; i < 4; ++i)
			CHECK(parts[i].m_drawn && parts[i].m_first_index == 12 && parts[i].m_textures[light_map] == L"BodyLightMap.dds");
		CHECK(parts[1].m_textures[diffuse] == L"BodyDiffuse.dds" && (parts[1].m_indices == std::vector<uint32_t>{ 4, 5, 6 }));
		CHECK(parts[2].m_textures[diffuse] == L"HeadDiffuse.dds" && (parts[2].m_indices == std::vector<uint32_t>{ 5, 7, 6 }));
		CHECK(parts[3].m_textures[diffuse] == L"BodyDiffuse.dds" && (parts[3].m_indices == std::vector<uint32_t>{ 2, 3, 4 }));
	};
	check_draws(text);
	check_draws(made::replaced(text, "ps-t0 == 12345", "ps-t0 != 123"));
}

TEST(mod_optional_normal) {
	const auto folder = work / "DanicaMod";
	made::write_files(folder);
	made::write(folder / "HeadNormalMap.dds", made::dds(4, 4, 98, made::bytes(16, 3)));
	const auto check_slot = [&](const std::string& slot, const std::string& value, const std::string& section) {
		const auto assignment = slot + " = " + value;
		const auto text = made::replaced(made::ini(), "drawindexed = 6, 0, 0", slot + " = ResourceHeadNormalMap\ndrawindexed = 3, 0, 0\n"
			"run = CommandListBangs\nrun = CommandListBangs\ndrawindexed = 3, 3, 0") +
			"[ResourceHeadNormalMap]\nfilename = HeadNormalMap.dds\n[CommandListBangs]\n" + assignment + "\n" + section;
		made::write(folder / "Danica.ini", text);
		const auto warned = [line = line_of(text, assignment)](const std::vector<s_problem>& problems) {
			return problems.size() == 1 && !problems[0].m_blocks && problems[0].m_subject == "DanicaMod\\Danica.ini" &&
				problems[0].m_line == line && !problems[0].m_detail.empty();
		};
		const auto info = inspect_mod(work);
		CHECK(info.m_meshes.size() == 1 && warned(info.m_problems));
		const auto mod = read(work);
		CHECK(mod && warned(mod->m_warnings) && mod->m_meshes.size() == 1 && mod->m_meshes[0].m_parts.size() == 4);
		if (!mod || mod->m_meshes.size() != 1 || mod->m_meshes[0].m_parts.size() != 4)
			return;
		const auto& parts = mod->m_meshes[0].m_parts;
		constexpr auto normal = static_cast<size_t>(texture_kind::normal_map);
		CHECK(parts[0].m_drawn && parts[0].m_textures[normal] == L"DanicaMod\\HeadNormalMap.dds");
		CHECK(parts[1].m_drawn && (parts[1].m_indices == std::vector<uint32_t>{ 1, 3, 2 }) && parts[1].m_textures[normal].empty());
		CHECK(parts[1].m_textures[diffuse] == L"DanicaMod\\HeadDiffuse.dds" && parts[1].m_textures[light_map] == L"DanicaMod\\HeadLightMap.dds");
	};
	check_slot("ps-t2", "ResourceDanicaBangsANormalMap", "");
	check_slot("ps-t127", "ReF ResourceBangsNORMALMAP", "");
	check_slot("ps-t3", "COPY ResourceBangsNormalMap", "[ResourceBangsNormalMap]\nfilename = gone.dds\n");
	check_slot("Resource\\GIMI\\NormalMap", "ref ResourceBangs", "");
	check_slot("Resource\\GIMI\\NormalMap", "ResourceBangs", "[ResourceBangs]\nfilename = gone.dds\n");
}

TEST(mod_optional_normal_refusals) {
	made::write_files(work);
	const auto refused = [&](const std::string& text, std::string_view at) {
		made::write(work / "made.ini", text);
		const auto first = refusal(work);
		CHECK(first.m_kind == problem_kind::not_supported && first.m_subject == "made.ini" && first.m_line == line_of(text, at));
		s_problem problem;
		CHECK(!read_mod(work, {}, {}, problem) && problem.m_blocks && problem.m_line == first.m_line && problem.m_detail == first.m_detail);
	};
	for (const auto from : { "ResourceMadeHeadIB", "ResourceMadePosition", "ResourceMadeHeadDiffuse" })
		refused(made::replaced(made::ini(), from, "ResourceMissingNormalMap"), "ResourceMissingNormalMap");
	const auto text = made::replaced(made::ini(), "drawindexed = 6, 0, 0", "ps-t2 = ResourceMissingNormalMap\ndrawindexed = 6, 0, 0");
	refused(made::replaced(text, "ps-t2", "ps-t128"), "ps-t128");
	refused(made::replaced(text, "ResourceMissingNormalMap", "MissingNormalMap"), "ps-t2");
	refused(made::replaced(text, "ResourceMissingNormalMap", "ResourceMissingDiffuse"), "ps-t2");
	refused(made::replaced(text, "ResourceMissingNormalMap", "ResourceMissingNormalMapDiffuse"), "ps-t2");
	refused(text + "[ResourceMissingNormalMap]\ntype = Texture2D\n", "[ResourceMissingNormalMap]");
	refused(text + "[ResourceMissingNormalMap]\nfilename = ..\\outside.dds\n", "filename = ..");
}

TEST(mod_shader_filter_role) {
	made::write_files(work);
	made::write(work / "Plain.dds", made::dds(4, 4, 99, made::bytes(16, 7)));
	auto text = made::replaced(implicit_ini(), "ps-t0 = ResourceMadeBodyDiffuse", "run = CommandListBind");
	text += R"([TextureOverrideLayerIdentifyTallDiffuse]
hash = 1234abcd
filter_index = 12345
[ResourcePlain]
filename = Plain.dds
[CommandListBind]
if ps-t0 == 12345 || ps-t2 == 12345
	if ps-t0 == 12345
		ps-t0 = ResourcePlain
	endif
else
	ps-t0 = ResourceMadeBodyLightMap
	ps-t2 = ResourcePlain
endif
)";
	// only a same-slot equality tells us what the otherwise unnamed texture replaces
	const auto check_role = [&](const std::string& ini, const fs::path& expected) {
		made::write(work / "made.ini", ini);
		const auto mod = read(work);
		CHECK(mod && mod->m_meshes.size() == 1 && mod->m_meshes[0].m_parts.size() == 2);
		if (!mod || mod->m_meshes.size() != 1 || mod->m_meshes[0].m_parts.size() != 2)
			return;
		const auto& part = mod->m_meshes[0].m_parts[1];
		CHECK(part.m_drawn && part.m_first_index == 12 && (part.m_indices == std::vector<uint32_t>{ 4, 5, 6 }));
		CHECK(part.m_textures[light_map] == L"BodyLightMap.dds" && part.m_textures[diffuse] == expected);
	};
	check_role(text, L"Plain.dds");
	check_role(made::replaced(text, "ps-t0 = ResourcePlain", "ps-t1 = ResourcePlain"), {});
	check_role(made::replaced(text, "if ps-t0 == 12345\n", "if ps-t0 != 12345\n"), {});
}

TEST(mod_shader_known_filter) {
	made::write_files(work);
	const auto text = made::replaced(implicit_ini(), "ps-t0 = ResourceMadeBodyDiffuse",
		"if ps-t0 == 12345\nps-t0 = ResourceMadeHeadDiffuse\nelse\nps-t0 = ResourceMadeBodyDiffuse\nendif");
	const fs::path file = "made.ini";
	s_problem problem;
	const auto ini = parse_ini(text, "made.ini", problem);
	CHECK(ini);
	if (!ini)
		return;
	for (const double filter : { 12345., 123. }) {
		c_mesh_reader reader(work, file, *ini, { { "ps-t0", filter } }, problem);
		s_mod mod;
		CHECK(reader.read({}, mod.m_meshes, mod.m_warnings) && mod.m_warnings.empty());
		CHECK(mod.m_meshes.size() == 1 && mod.m_meshes[0].m_parts.size() == 2);
		if (mod.m_meshes.size() != 1 || mod.m_meshes[0].m_parts.size() != 2)
			continue;
		const auto& part = mod.m_meshes[0].m_parts[1];
		CHECK(part.m_drawn && part.m_first_index == 12 && part.m_textures[diffuse] == (filter == 12345. ? L"HeadDiffuse.dds" : L"BodyDiffuse.dds"));
	}
}

TEST(mod_drawn_mesh) {
	made::write_files(work);
	made::write(work / "made.ini", made::ini());
	const auto mod = read(work, { 0 });
	CHECK(mod);
	if (!mod)
		return;
	const uint32_t firsts[] = { 0, 6, 30 };
	s_problem problem;
	const auto drawn = drawn_mesh(mod->m_meshes[0], firsts, problem);
	CHECK(drawn && drawn->m_sub_meshes.size() == 3 && drawn->m_positions.size() == 7 && drawn->m_uvs.size() == 14 && drawn->m_blends.size() == 7 && drawn->m_colors.size() == 7);
	if (!drawn)
		return;
	CHECK((drawn->m_sub_meshes[1].m_indices == std::vector<uint32_t>{ 4, 5, 6 }) && drawn->m_sub_meshes[2].m_indices.empty());
	CHECK(drawn->m_positions[6].m_position == mod->m_meshes[0].m_positions[6].m_position);

	auto other = mod->m_meshes[0];
	CHECK(!drawn_mesh(other, std::span(firsts, 1), problem) && problem.m_kind == problem_kind::not_supported);
	other.m_hides_rest = false;
	CHECK(!drawn_mesh(other, firsts, problem));
	CHECK(drawn_mesh(other, std::span(firsts, 2), problem));
	other.m_parts[2].m_drawn = true;
	other.m_parts[2].m_textures[diffuse] = L"another.dds";
	CHECK(!drawn_mesh(other, std::span(firsts, 2), problem));
	for (auto& part : other.m_parts)
		part.m_drawn = false;
	CHECK(!drawn_mesh(other, std::span(firsts, 2), problem));
	other.m_parts[0].m_drawn = true;
	other.m_parts[0].m_indices = { 0, 1, 8 };
	CHECK(!drawn_mesh(other, std::span(firsts, 2), problem));
}

// each change to the ini has one reason, at one line
TEST(mod_refusals) {
	made::write_files(work);
	const auto whole = made::ini();
	const auto numbers = std::numeric_limits<float>::quiet_NaN();
	std::vector<float> no_number(made::vertices * 10, 1.f), no_weight(made::vertices * 8, 0.f);
	no_number[13] = numbers;
	made::write(work / "nan.buf", made::view(no_number));
	made::write(work / "zero.buf", made::view(no_weight));
	made::write(work / "cut.buf", made::bytes(101, 1));
	made::write(work / "empty.buf", std::string_view());
	made::write(work / "short.buf", made::bytes(40, 1));
	made::write(work / "far.ib", made::view(std::vector<uint32_t>{ 0, 1, 8, 1, 3, 2 }));
	made::write(work / "text.dds", "this is no picture");

	const struct {
		const char* m_from;
		const char* m_to;
		problem_kind m_kind;
		const char* m_subject;
		const char* m_at; // the line, in the changed text. empty: no line
	} cases[] = {
		{ "drawindexed = 6, 0, 0", "drawindexed = 6, 0, 6", problem_kind::not_supported, "made.ini", "drawindexed = 6" },
		{ "drawindexed = 6, 0, 0", "drawindexed = 6, 0, 99999999", problem_kind::not_supported, "made.ini", "drawindexed = 6" },
		{ "drawindexed = 6, 0, 0", "drawindexed = 99999999, 99999999, 0", problem_kind::not_supported, "made.ini", "drawindexed = 9" },
		{ "drawindexed = 6, 0, 0", "drawindexed = 6, 0", problem_kind::not_supported, "made.ini", "drawindexed = 6" },
		{ "drawindexed = 6, 0, 0", "drawindexed = 6, 0, 0, 0", problem_kind::not_supported, "made.ini", "drawindexed = 6" },
		{ "drawindexed = 6, 0, 0", "vb2 = ResourceMadeHeadIB", problem_kind::not_supported, "made.ini", "vb2 =" },
		{ "drawindexed = 6, 0, 0", "draw = from_caller\ndispatch = 1, 1, 1", problem_kind::not_supported, "made.ini", "dispatch" },
		{ "ib = ResourceMadeHeadIB\n", "", problem_kind::not_supported, "made.ini", "drawindexed = 6" },
		{ "ib = ResourceMadeHeadIB", "ib = ResourceNowhere", problem_kind::not_supported, "made.ini", "ib = ResourceNowhere" },
		{ "ib = ResourceMadeHeadIB", "vb0 = ResourceMadeHeadIB\nib = null", problem_kind::not_supported, "made.ini", "drawindexed = 6" },
		{ "draw = 8, 0", "draw = 8, 1", problem_kind::not_supported, "made.ini", "draw = 8, 1" },
		{ "draw = 8, 0", "draw = all", problem_kind::not_supported, "made.ini", "draw = all" },
		{ "stride = 40", "stride = 44", problem_kind::not_supported, "made.ini", "filename = Position.buf" },
		{ "stride = 20", "stride = 0", problem_kind::not_supported, "made.ini", "filename = Texcoord.buf" },
		{ "stride = 32\n", "", problem_kind::not_supported, "made.ini", "filename = Blend.buf" },
		{ "R16_UINT", "R8_UINT", problem_kind::not_supported, "made.ini", "filename = parts" },
		{ "Position.buf", "cut.buf", problem_kind::not_supported, "made.ini", "drawindexed = 6" }, // two whole vertices, the head needs four
		{ "Position.buf", "empty.buf", problem_kind::file_damaged, "empty.buf", "" },
		{ "Position.buf", "nan.buf", problem_kind::file_damaged, "made.ini", "[TextureOverrideMadePosition]" },
		{ "Blend.buf", "zero.buf", problem_kind::file_damaged, "made.ini", "[TextureOverrideMadePosition]" },
		{ "Texcoord.buf", "short.buf", problem_kind::not_supported, "made.ini", "drawindexed = 6" },
		{ "Head.ib", "far.ib", problem_kind::not_supported, "made.ini", "drawindexed = 6" },
		{ "Head.ib", "gone.ib", problem_kind::file_missing, "gone.ib", "" },
		{ "HeadDiffuse.dds", "gone.dds", problem_kind::file_missing, "gone.dds", "" },
		{ "HeadDiffuse.dds", "text.dds", problem_kind::file_damaged, "text.dds", "" },
		{ "HeadDiffuse.dds", "parts", problem_kind::file_missing, "parts", "" },
		{ "Head.ib", "..\\Head.ib", problem_kind::not_supported, "made.ini", "filename = ..\\Head.ib" },
		{ "Head.ib", "parts\\..\\..\\Head.ib", problem_kind::not_supported, "made.ini", "filename = parts\\..\\..\\Head.ib" },
		{ "Head.ib", "\\\\server\\share\\Head.ib", problem_kind::not_supported, "made.ini", "filename = \\\\server" },
		{ "Head.ib", "\\Head.ib", problem_kind::not_supported, "made.ini", "filename = \\Head.ib" },
		{ "Head.ib", "Head.ib:stream", problem_kind::not_supported, "made.ini", "filename = Head.ib:stream" },
		{ "hash = 11111111", "hash = 11111111a", problem_kind::not_supported, "made.ini", "hash = 11111111a" },
		{ "hash = 22222222\n", "", problem_kind::not_supported, "made.ini", "[TextureOverrideMadeBlend]" },
		{ "match_first_index = 6", "match_first_index = six", problem_kind::not_supported, "made.ini", "match_first_index = six" },
		{ "[TextureOverrideMadeBlend]", "[TextureOverrideOtherBlend]", problem_kind::not_supported, "made.ini", "[TextureOverrideMadePosition]" },
		{ "hash = abcdef01\nmatch_first_index = 6", "hash = abcdef02\nmatch_first_index = 6", problem_kind::not_supported, "made.ini", "[TextureOverrideMadeBody]" },
		{ "if $jacket == 1", "if $jacket == $other", problem_kind::not_supported, "made.ini", "if $jacket == $other" },
	};
	for (const auto& each : cases) {
		const auto text = made::replaced(whole, each.m_from, each.m_to);
		made::write(work / "made.ini", text);
		const auto problem = refusal(work);
		const uint32_t line = *each.m_at ? line_of(text, each.m_at) : 0;
		const bool same = problem.m_kind == each.m_kind && problem.m_subject == each.m_subject && problem.m_line == line && !problem.m_detail.empty();
		if (!same)
			std::printf("%s -> %s:%u kind %d: %s\n", each.m_to, problem.m_subject.c_str(), problem.m_line, static_cast<int>(problem.m_kind), problem.m_detail.c_str());
		CHECK(same);
	}
	fs::remove(work / "made.ini");
	CHECK(refusal(work).m_kind == problem_kind::no_mod);
	CHECK(refusal(work / "nowhere").m_kind == problem_kind::no_mod);
}

TEST(mod_links_are_not_followed) {
	made::write_files(work / "mod");
	made::write(work / "outside.ib", made::view(std::vector<uint32_t>{ 0, 1, 2, 1, 3, 2 }));
	made::write(work / "mod" / "made.ini", made::ini());
	CHECK(inspect_mod(work / "mod").m_problems.empty());
	std::error_code error;
	fs::remove(work / "mod" / "Head.ib");
	fs::create_symlink(work / "outside.ib", work / "mod" / "Head.ib", error);
	if (error) {
		std::puts("mod_links_are_not_followed: skipped, this account must not create links");
		return;
	}
	CHECK(refusal(work / "mod").m_kind == problem_kind::not_supported);
}

TEST(mod_ways_to_draw) {
	made::write_files(work);
	const auto whole = made::ini();
	const auto change = [&](std::string_view from, std::string_view to) { made::write(work / "made.ini", made::replaced(whole, from, to)); };

	change("drawindexed = 6, 0, 0", "drawindexedinstanced = 6, INSTANCE_COUNT, 0, 0, FIRST_INSTANCE");
	auto mod = read(work);
	CHECK(mod && mod->m_meshes[0].m_parts[0].m_indices.size() == 6);
	change("drawindexed = 6, 0, 0", "drawindexed = auto");
	mod = read(work);
	CHECK(mod && mod->m_meshes[0].m_parts[0].m_indices.size() == 6);

	change("ib = ResourceMadeHeadIB\n", "ib = null\n");
	CHECK(refusal(work).m_line); // still draws
	made::write(work / "made.ini", made::replaced(made::replaced(whole, "ib = ResourceMadeHeadIB\n", "ib = null\n"), "drawindexed = 6, 0, 0\n", ""));
	mod = read(work);
	CHECK(mod && mod->m_meshes[0].m_parts[0].m_indices.empty() && mod->m_meshes[0].m_parts[0].m_drawn);

	change("drawindexed = 6, 0, 0\n", "run = CommandListHead\n[CommandListHead]\nif $jacket == 0\ndrawindexed = 3, 0, 0\nelse\ndrawindexed = 3, 3, 0\nendif\n");
	mod = read(work);
	CHECK(mod && mod->m_meshes[0].m_parts.size() == 4 && !mod->m_meshes[0].m_parts[0].m_drawn && mod->m_meshes[0].m_parts[1].m_drawn);

	// calls that never end, and calls that multiply
	change("drawindexed = 6, 0, 0\n", "run = CommandListA\n[CommandListA]\nrun = CommandListA\n");
	CHECK(refusal(work).m_kind == problem_kind::not_supported);
	std::string many = "run = CommandList0\n";
	for (int i = 0; i < 8; ++i) {
		many += "[CommandList" + std::to_string(i) + "]\n";
		for (int j = 0; j < 200; ++j)
			many += i < 7 ? "run = CommandList" + std::to_string(i + 1) + "\n" : "$x = 1\n";
	}
	change("drawindexed = 6, 0, 0\n", many);
	CHECK(refusal(work).m_detail == "it runs too many commands");

	change("ps-t0 = ResourceMadeBodyDiffuse", "ps-t0 = ResourceMadeBodyDiffuse\nps-t5 = ResourceMadeRamp\n");
	CHECK(refusal(work).m_subject == "made.ini");
	made::write(work / "made.ini", made::replaced(whole, "ps-t0 = ResourceMadeBodyDiffuse", "ps-t0 = ResourceMadeBodyDiffuse\nps-t5 = ResourceMadeRamp") + "[ResourceMadeRamp]\nfilename = Head.ib\n");
	mod = read(work);
	CHECK(mod && mod->m_meshes[0].m_parts[1].m_textures[diffuse] == L"BodyDiffuse.dds" && mod->m_warnings.empty());

	change("ps-t0 = ResourceMadeBodyDiffuse\n", "");
	const auto bare = inspect_mod(work);
	CHECK(bare.m_problems.size() == 1 && !bare.m_problems[0].m_blocks && bare.m_problems[0].m_line == line_of(whole, "[TextureOverrideMadeBody]"));
}

TEST(mod_toggles) {
	made::write_files(work);
	const auto whole = made::ini();
	const auto variants = [&](const std::string& text) {
		made::write(work / "made.ini", text);
		return inspect_mod(work).m_variants;
	};

	// two variables that one key moves together are one choice
	auto text = made::replaced(whole, "$jacket = 0,1\n", "$jacket = 0,1,1\n$color = 0,0,1\n");
	text = made::replaced(text, "global $active", "global $active\nglobal $color = 0");
	text = made::replaced(text, "endif\n", "endif\nif $color == 1\ndrawindexed = 3, 3, 4\nendif\n");
	auto found = variants(text);
	CHECK(found.size() == 1 && found[0].m_name == "Jacket" && found[0].m_options.size() == 3 && found[0].m_default == 1);
	auto mod = read(work, { 2 });
	CHECK(mod && mod->m_meshes[0].m_parts.size() == 4 && mod->m_meshes[0].m_parts[3].m_drawn);
	mod = read(work, { 0 });
	CHECK(mod && !mod->m_meshes[0].m_parts[2].m_drawn && !mod->m_meshes[0].m_parts[3].m_drawn);

	// names from comments, a default that the key does not have, a name that says nothing
	text = made::replaced(whole, "$jacket = 0,1", "$swapvar = 1,2");
	text = made::replaced(text, "$jacket = 1", "$swapvar = 0");
	text = made::replaced(text, "[KeyJacket]", "[KeySwap]");
	text = made::replaced(text, "if $jacket == 1\n\t; Jacket (3)", "if $swapvar == 1\n; long_Coat (3)\ndrawindexed = 3, 0, 4\nelse if $swapvar == 2\n; SHORT\ndrawindexed = 3, 0, 4\nelse\n; MadeBody\n");
	found = variants(text);
	CHECK(found.size() == 1 && found[0].m_name == "Variant" && found[0].m_default == 0);
	CHECK(!found.empty() && (found[0].m_options == std::vector<std::string>{ "Option 1", "Long Coat", "SHORT" }));

	// nothing to choose: no key, or a key for something else
	CHECK(variants(made::replaced(whole, "$jacket = 0,1", "$other = 0,1")).empty());
	CHECK(variants(made::replaced(whole, "[KeyJacket]", "[Something]")).empty());

	// a toggle key that goes back to the default
	found = variants(made::replaced(made::replaced(whole, "type = cycle", "type = toggle"), "$jacket = 0,1", "$jacket = 0"));
	CHECK(found.size() == 1 && found[0].m_options.size() == 2 && found[0].m_default == 1);
}

// the merge script of many mods switches whole buffers in command lists
TEST(mod_switched_buffers) {
	made::write_files(work);
	made::write(work / "Other.buf", made::bytes(0, 1));
	std::vector<s_position_vertex> three(3, { { 1.f, 2.f, 3.f }, { 0.f, 0.f, 1.f }, {} });
	made::write(work / "Other.buf", made::view(three));
	auto text = made::replaced(made::ini(), "vb0 = ResourceMadePosition", "run = CommandListMadePosition");
	text += "[CommandListMadePosition]\nif $jacket == 1\nvb0 = ResourceMadePosition\nelse\nvb0 = ResourceOther\nendif\n[ResourceOther]\nstride = 40\nfilename = Other.buf\n";
	made::write(work / "made.ini", text);
	CHECK(inspect_mod(work).m_meshes.size() == 1);
	CHECK(read(work, { 1 }));
	s_problem problem;
	// only three vertices: the shorter buffer counts, and the head draws vertex 3
	CHECK(!read_mod(work, std::vector<uint32_t>{ 0 }, {}, problem) && problem.m_detail.find("vertex 3 of 3") != std::string::npos);
}

TEST(mod_several) {
	for (const char* const name : { "red", "blue" }) {
		made::write_files(work / "all" / name / "files");
		made::write(work / "all" / name / "files" / "made.ini", made::ini());
	}
	const auto info = inspect_mod(work);
	CHECK(info.m_meshes.empty() && info.m_problems.empty());
	CHECK((info.m_mods == std::vector<fs::path>{ work / "all" / "blue", work / "all" / "red" }));
	CHECK(!info.m_mods.empty() && inspect_mod(info.m_mods[0]).m_meshes.size() == 1);
	s_problem problem;
	CHECK(!read_mod(work, {}, {}, problem) && !problem.m_detail.empty());

	made::write(work / "all" / "red" / "files" / "again.ini", made::ini());
	CHECK(refusal(work / "all" / "red").m_kind == problem_kind::not_supported);
}

TEST(mod_face) {
	made::write_files(work);
	made::write(work / "made.ini", made::ini());
	made::write(work / "face" / "a.dds", made::dds(4, 4, 99, made::bytes(16, 1)));
	made::write(work / "face" / "b.dds", made::dds(4, 4, 99, made::bytes(16, 1)));
	made::write(work / "face" / "face.ini", "[Constants]\nglobal $look = 0\n[KeyLook]\n$look = 0,1\n[TextureOverrideAnyFaceHeadDiffuse]\nhash = 12345678\nif $look == 0\nthis = ResourceA\nelse\nthis = ResourceB\nendif\n[ResourceA]\nfilename = a.dds\n[ResourceB]\nfilename = b.dds\n");
	made::write(work / "shape" / "shape.ini", "[TextureOverrideFaceHeadDiffuse]\nhash = 1\n\n[CustomShaderShape]\ncs = x.hlsl\n");
	const auto info = inspect_mod(work);
	CHECK(info.m_variants.size() == 2 && info.m_variants[1].m_name == "Look");
	CHECK(info.m_problems.size() == 1 && !info.m_problems[0].m_blocks && info.m_problems[0].m_line == 4 && info.m_problems[0].m_subject == "shape\\shape.ini");
	auto mod = read(work, { 1, 1 });
	CHECK(mod && mod->m_face_diffuse == fs::path(L"face") / L"b.dds");
	mod = read(work);
	CHECK(mod && mod->m_face_diffuse == fs::path(L"face") / L"a.dds");
}

// small files that ask for endless work
TEST(mod_hostile) {
	made::write_files(work);
	const auto whole = made::ini();
	const auto start = std::chrono::steady_clock::now();
	std::string sections = whole, lists = whole, conditions = made::replaced(whole, "$jacket = 0,1", "$jacket = 0,1,2,3,4,5,6,7,8,9");
	for (int i = 0; i < 15'000; ++i)
		sections += "[TextureOverrideX" + std::to_string(i) + "]\nrun = CommandListLong\n";
	sections += "[CommandListLong]\n";
	for (int i = 0; i < 100'000; ++i)
		sections += "$x = 1\n";
	for (int i = 0; i < 15'000; ++i)
		lists += "[TextureOverrideY" + std::to_string(i) + "]\nrun = CommandList" + std::to_string(i) + "\n[CommandList" + std::to_string(i) + "]\nrun = CommandList" + std::to_string(i + 1) + "\n";
	std::string long_condition = "$jacket";
	while (long_condition.size() < 4000)
		long_condition += " + $jacket";
	conditions = made::replaced(conditions, "[ResourceMadePosition]", "[TextureOverrideZ]\nhash = 1\n@[ResourceMadePosition]");
	std::string ifs;
	for (int i = 0; i < 900; ++i)
		ifs += "if " + long_condition + "\nendif\n";
	conditions = made::replaced(conditions, "@", ifs);
	for (const auto* const text : { &sections, &lists, &conditions }) {
		made::write(work / "made.ini", *text);
		inspect_mod(work);
	}
	CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(60)); // a second or two, more in a debug build
}

// whole mods with random damage. there must be no crash, no hang, and always a reason
TEST(mod_damaged) {
	made::write_files(work);
	const auto whole = made::ini();
	made::c_random random(9);
	const char* const words[] = { "\nif $jacket == 1\n", "\nendif\n", "\nelse\n", "null", "auto", "99999999", "-1", "\nrun = CommandListA\n", "\n[CommandListA]\n", "..\\", "ResourceMadeBodyIB", "vb0", "ib", "0" };
	for (int round = 0; round < 1500; ++round) {
		auto text = whole;
		for (uint32_t i = 1 + random.next(5); i-- > 0 && !text.empty();) {
			const size_t at = random.next(static_cast<uint32_t>(text.size()));
			switch (random.next(4)) {
			case 0: text[at] = static_cast<char>(random.byte()); break;
			case 1: text.erase(at, random.next(30)); break;
			case 2: text.insert(at, words[random.next(std::size(words))]); break;
			default: text.insert(at, text.substr(random.next(static_cast<uint32_t>(text.size())), random.next(200))); break;
			}
		}
		made::write(work / "made.ini", text);
		const auto info = inspect_mod(work);
		if (info.m_meshes.empty() && info.m_mods.empty() && info.m_problems.empty())
			CHECK(!"nothing found and no reason");
	}
	made::write(work / "made.ini", whole);
	const char* const files[] = { "Position.buf", "Blend.buf", "Texcoord.buf", "Head.ib", "HeadDiffuse.dds" };
	for (int round = 0; round < 500; ++round) {
		const auto* const file = files[random.next(std::size(files))];
		made::write_files(work);
		s_problem problem;
		auto content = *read_mod_file(work, file, problem);
		if (random.next(2))
			content.resize(random.next(static_cast<uint32_t>(content.size())));
		else
			for (int i = 0; i < 4; ++i)
				content[random.next(static_cast<uint32_t>(content.size()))] = random.byte();
		made::write(work / file, content);
		inspect_mod(work);
	}
}

TEST(buffer_hashes) {
	const std::string_view text = "1234" "56789";
	const std::span bytes(reinterpret_cast<const uint8_t*>(text.data()), text.size());
	CHECK(crc32c(bytes) == 0xe3069283); // the published check value
	CHECK(crc32c(bytes.subspan(4), crc32c(bytes.first(4))) == 0xe3069283);
	CHECK(crc32c({}) == 0);
	auto content = made::bytes(4000, 3);
	const uint32_t hash = buffer_hash(content);
	content[1234] ^= 1;
	CHECK(buffer_hash(content) != hash);
}

namespace {
	class c_made_source : public c_model_source {
	public:
		std::optional<s_game_model> find(const s_replaced_mesh& mesh, std::stop_token, s_problem& problem) override {
			m_asked.push_back(mesh.m_name);
			if (m_broken) {
				problem = { problem_kind::game_unreadable, {}, 0, "made" };
				return std::nullopt;
			}
			for (const auto& each : m_model.m_meshes)
				if (each.m_hashes.m_position == mesh.m_hashes.m_position)
					return m_model;
			return std::nullopt;
		}

		s_game_model m_model{ "someone", "Someone", "default", "Default", 5, { { "Body", { 1, 2, 3, {} } }, { "Hair", { 4, 5, 6, {} } }, { "Eyes", { 7, 8, {}, {} } } } };
		std::vector<std::string> m_asked;
		bool m_broken = false;
	};

	// two characters show the same bow; only the second has the body and hair too
	class c_shared_source : public c_model_source {
	public:
		std::optional<s_game_model> find(const s_replaced_mesh& mesh, std::stop_token, s_problem&) override {
			for (const auto& model : m_models)
				for (const auto& each : model.m_meshes)
					if (each.m_hashes.m_position == mesh.m_hashes.m_position)
						return model;
			return std::nullopt;
		}

		std::vector<s_game_model> m_models{
			{ "first", "First", "default", "Default", 1, { { "Bow", { 1, 2, 3, {} } }, { "Arrow", { 10, 11, 12, {} } } } },
			{ "second", "Second", "default", "Default", 2, { { "Bow", { 1, 2, 3, {} } }, { "Body", { 4, 5, 6, {} } }, { "Hair", { 7, 8, 9, {} } }, { "Quiver", { 13, 14, 15, {} } } } },
		};
	};
}

TEST(recognise_meshes) {
	c_made_source source;
	s_problem problem;
	const s_replaced_mesh hair{ "A", { 4, 5, 6, 99 }, { 0 } }, body{ "B", { 1, {}, 3, 98 }, { 0, 10 } }, stranger{ "C", { 11, 12, 13, 97 }, { 0 } }, eyes{ "D", { 7, 8, 9, {} }, { 0 } };
	auto result = recognise(std::vector{ hair, body }, source, {}, problem);
	CHECK(result && result->m_model.m_character_id == "someone" && (result->m_meshes == std::vector<size_t>{ 1, 0 }));
	CHECK((source.m_asked == std::vector<std::string>{ "B", "A" })); // the most parts first, but every mesh is asked

	CHECK(!recognise(std::vector{ stranger }, source, {}, problem) && problem.m_kind == problem_kind::unknown_character);
	result = recognise(std::vector{ body, stranger }, source, {}, problem); // the stranger is left out with a note
	CHECK(result && (result->m_meshes == std::vector<size_t>{ 0, left_out }) && result->m_warnings.size() == 1 && result->m_warnings[0].m_subject == "C" && !result->m_warnings[0].m_blocks);
	CHECK(!recognise(std::vector{ body, body }, source, {}, problem) && problem.m_kind == problem_kind::not_supported);
	CHECK(!recognise(std::vector{ eyes }, source, {}, problem)); // the game's mesh has no such buffer
	CHECK(!recognise({}, source, {}, problem));

	// without an index section: any mesh but the body
	const s_replaced_mesh bare_hair{ "A", { 4, 5, 6, {} }, {} }, bare_body{ "B", { 1, 2, 3, {} }, {} };
	result = recognise(std::vector{ bare_hair, body }, source, {}, problem);
	CHECK(result && (result->m_meshes == std::vector<size_t>{ 1, 0 }) && result->m_warnings.empty());
	CHECK(!recognise(std::vector{ hair, bare_body }, source, {}, problem) && problem.m_kind == problem_kind::not_supported && problem.m_detail.find("incomplete") != std::string::npos);
	source.m_broken = true;
	CHECK(!recognise(std::vector{ body }, source, {}, problem) && problem.m_kind == problem_kind::game_unreadable);
}

// a shared mesh must not pick the character that fits the least of the mod
TEST(recognise_best_coverage) {
	c_shared_source source;
	s_problem problem;
	const s_replaced_mesh bow{ "Bow", { 1, 2, 3, 90 }, { 0, 10, 20 } }, body{ "Body", { 4, 5, 6, 91 }, { 0 } }, hair{ "Hair", { 7, 8, 9, 92 }, { 0 } };
	const auto result = recognise(std::vector{ bow, body, hair }, source, {}, problem);
	CHECK(result && result->m_model.m_character_id == "second");
	CHECK(result && (result->m_meshes == std::vector<size_t>{ 0, 1, 2 }) && result->m_warnings.empty());

	// equal coverage: both characters fit two of these three meshes, and the first found wins
	const s_replaced_mesh arrow{ "Arrow", { 10, 11, 12, 93 }, { 0 } }, quiver{ "Quiver", { 13, 14, 15, 94 }, { 0 } };
	const auto tie = recognise(std::vector{ bow, arrow, quiver }, source, {}, problem);
	CHECK(tie && tie->m_model.m_character_id == "first");
	CHECK(tie && (tie->m_meshes == std::vector<size_t>{ 0, 1, left_out }) && tie->m_warnings.size() == 1);
}
