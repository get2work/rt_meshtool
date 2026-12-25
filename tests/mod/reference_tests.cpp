// SPDX-License-Identifier: GPL-3.0-or-later
// These read the two mods the converter was developed with, and compare with the hashes that the python converter wrote down.
//   RT_MESHTOOL_MODS     holds crimson_frost/source and by_the_beach/source
//   RT_MESHTOOL_VECTORS  holds mod_vectors.txt with lines "<mod> <what> <value>"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

#include "core/game/hash.h"
#include "core/image/atlas.h"
#include "core/image/texture.h"
#include "core/mod/mod.h"
#include "mod/made_mod.h"
#include "test.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

namespace {
	using references = std::map<std::string, std::string>;

	class c_stopwatch {
	public:
		explicit c_stopwatch(std::string what) : m_what(std::move(what)) {}
		~c_stopwatch() { std::printf("  %s: %lld ms\n", m_what.c_str(), static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - m_start).count())); }

	private:
		std::string m_what;
		std::chrono::steady_clock::time_point m_start = std::chrono::steady_clock::now();
	};

	references read_references(const fs::path& folder, const std::string& name) {
		references result;
		std::ifstream file(folder / "mod_vectors.txt");
		for (std::string line; std::getline(file, line);) {
			std::istringstream words(line);
			std::string mod, what, value;
			words >> mod >> what >> std::ws;
			std::getline(words, value);
			if (mod == name)
				result[what] = value;
			else if (name.empty() && mod == "levels")
				result[what + " " + value.substr(0, value.find(' '))] = value.substr(value.find(' ') + 1);
		}
		CHECK(!result.empty());
		return result;
	}

	// equal, and one changed bit is seen
	bool same_bytes(std::span<const uint8_t> bytes, const std::string& wanted) {
		if (sha256(bytes) != wanted)
			return false;
		std::vector<uint8_t> changed(bytes.begin(), bytes.end());
		if (!changed.empty())
			changed[changed.size() / 2] ^= 1;
		return changed.empty() || sha256(changed) != wanted;
	}

	bool same_indices(const std::vector<uint32_t>& indices, const std::string& wanted) {
		return same_bytes(made::view(std::vector<int64_t>(indices.begin(), indices.end())), wanted); // the reference counts in 64 bits
	}

	std::string name_of(const fs::path& path) { return path.filename().string(); }

	void compare_mod(const fs::path& folder, const references& wanted, const references& levels, const std::vector<uint32_t>& options, bool defaults) {
		s_problem problem;
		std::optional<s_mod> mod;
		{
			const c_stopwatch watch("read_mod");
			mod = read_mod(folder, options, {}, problem);
		}
		CHECK(mod && mod->m_meshes.size() == 1);
		if (!mod)
			return;
		const auto& mesh = mod->m_meshes[0];
		CHECK(same_bytes(made::view(mesh.m_positions), wanted.at("positions")));
		CHECK(same_bytes(made::view(mesh.m_blends), wanted.at("blends")));
		std::vector<uint8_t> texcoords;
		for (size_t i = 0; i < mesh.m_colors.size(); ++i) {
			const auto* const uvs = reinterpret_cast<const uint8_t*>(&mesh.m_uvs[i * mesh.m_uv_sets]);
			texcoords.insert(texcoords.end(), mesh.m_colors[i].begin(), mesh.m_colors[i].end());
			texcoords.insert(texcoords.end(), uvs, uvs + mesh.m_uv_sets * 8);
		}
		CHECK(same_bytes(texcoords, wanted.at("texcoords")));
		const auto hex = [](const std::optional<uint32_t>& hash) {
			char text[9];
			std::snprintf(text, sizeof(text), "%08x", hash.value_or(0));
			return std::string(text);
		};
		CHECK(hex(mesh.m_hashes.m_position) == wanted.at("hash_position") && hex(mesh.m_hashes.m_blend) == wanted.at("hash_blend"));
		CHECK(hex(mesh.m_hashes.m_texcoord) == wanted.at("hash_texcoord") && hex(mesh.m_hashes.m_index) == wanted.at("hash_ib"));

		CHECK(static_cast<size_t>(std::ranges::count_if(wanted, [](const auto& each) { return each.first.starts_with("part:"); })) == mesh.m_parts.size());
		for (const auto& part : mesh.m_parts) {
			const auto reference = wanted.find("part:" + part.m_name);
			CHECK(reference != wanted.end());
			if (reference == wanted.end())
				continue;
			std::istringstream words(reference->second);
			std::string first, count, hash, diffuse, light_map, drawn;
			words >> first >> count >> hash >> diffuse >> light_map >> drawn;
			CHECK(std::to_string(part.m_first_index) == first && std::to_string(part.m_indices.size()) == count);
			CHECK(same_indices(part.m_indices, hash));
			CHECK(name_of(part.m_textures[0]) == diffuse && name_of(part.m_textures[1]) == light_map);
			CHECK(!defaults || part.m_drawn == (drawn == "1"));
		}
		if (!defaults)
			return;
		CHECK(name_of(mod->m_face_diffuse) == wanted.at("face"));

		std::vector<uint32_t> firsts;
		for (const auto& part : mesh.m_parts)
			if (firsts.empty() || firsts.back() != part.m_first_index)
				firsts.push_back(part.m_first_index);
		auto drawn = drawn_mesh(mesh, firsts, problem);
		CHECK(drawn);
		if (!drawn)
			return;
		const auto load = [&](const fs::path& file, bool srgb) {
			const auto bytes = read_mod_file(folder, file, problem);
			CHECK(bytes);
			auto texture = bytes ? read_dds(*bytes, name_of(file), srgb, problem) : std::nullopt;
			CHECK(texture);
			if (const auto reference = wanted.find("dds:" + name_of(file)); texture && reference != wanted.end()) {
				std::istringstream words(reference->second);
				std::string is_srgb, width, height, levels, hash;
				words >> is_srgb >> width >> height >> levels >> hash;
				CHECK((is_srgb == "1") == srgb && std::to_string(texture->m_width) == width && std::to_string(texture->m_height) == height);
				CHECK(std::to_string(texture->m_levels.size()) == levels && same_bytes(texture->m_levels[0], hash));
			}
			return texture.value_or(s_texture{});
		};
		if (const auto bands = wanted.find("bands"); bands != wanted.end()) {
			const auto& body = drawn->m_sub_meshes[1].m_textures;
			const auto& dress = drawn->m_sub_meshes[2].m_textures;
			const auto shared = share_textures(*drawn, { 1, 2 }, { s_part_textures{ load(body[0], true), load(body[1], false) }, s_part_textures{ load(dress[0], true), load(dress[1], false) } }, problem);
			CHECK(shared);
			std::string text;
			for (const auto& each : shared ? shared->m_bands : std::vector<s_band>()) {
				for (const uint32_t number : { each.m_x, each.m_y, each.m_width, each.m_height, each.m_to_x, each.m_to_y })
					text += (text.empty() || text.back() == ';' ? "" : ",") + std::to_string(number);
				text += ';';
			}
			CHECK(text == bands->second + ";");
			CHECK(shared && same_bytes(shared->m_textures.m_diffuse.m_levels[0], wanted.at("atlas0")) && same_bytes(shared->m_textures.m_light_map.m_levels[0], wanted.at("atlas1")));
			for (auto texture : { shared ? shared->m_textures.m_diffuse : s_texture{}, shared ? shared->m_textures.m_light_map : s_texture{} }) {
				CHECK(complete_levels(texture, 0) && texture.m_levels.size() == 12);
				const auto key = sha256(texture.m_levels.empty() ? std::vector<uint8_t>() : texture.m_levels[0]) + (texture.m_srgb ? "-srgb " : "-linear ");
				for (size_t i = 1; i < texture.m_levels.size(); ++i) {
					const auto blocks = levels.find(key + "blocks" + std::to_string(i - 1));
					CHECK(blocks != levels.end() && same_bytes(texture.m_levels[i], blocks->second));
				}
			}
		} else {
			for (const auto& part : drawn->m_sub_meshes)
				if (!part.m_indices.empty()) {
					load(part.m_textures[0], true);
					load(part.m_textures[1], false);
				}
		}
		load(mod->m_face_diffuse, true);

		std::vector<std::array<float, 3>> positions;
		std::vector<std::array<float, 2>> uvs;
		for (size_t i = 0; i < drawn->m_positions.size(); ++i) {
			positions.push_back(drawn->m_positions[i].m_position);
			uvs.push_back(drawn->m_uvs[i * drawn->m_uv_sets]);
		}
		std::vector<uint32_t> indices;
		for (const auto& part : drawn->m_sub_meshes)
			indices.insert(indices.end(), part.m_indices.begin(), part.m_indices.end());
		CHECK(same_bytes(made::view(positions), wanted.at("drawn_positions")));
		CHECK(same_bytes(made::view(uvs), wanted.at("drawn_uvs")));
		CHECK(same_indices(indices, wanted.at("drawn_indices")));
	}
}

TEST(reference_mods) {
	const auto mods = path_from_environment("RT_MESHTOOL_MODS");
	const auto vectors = path_from_environment("RT_MESHTOOL_VECTORS");
	if (!mods || !vectors)
		return;
	const auto crimson = read_references(*vectors, "crimson_frost"), beach = read_references(*vectors, "by_the_beach"), levels = read_references(*vectors, {});
	compare_mod(*mods / "crimson_frost" / "source", crimson, levels, {}, true);
	compare_mod(*mods / "crimson_frost" / "source", crimson, levels, { 0, 0, 1 }, false);
	compare_mod(*mods / "by_the_beach" / "source", beach, levels, {}, true);
	compare_mod(*mods / "by_the_beach" / "source", beach, levels, { 1 }, false);
	compare_mod(*mods / "by_the_beach" / "source", beach, levels, { 2 }, false);

	const auto info = inspect_mod(*mods / "crimson_frost" / "source");
	CHECK(info.m_variants.size() == 3 && info.m_variants[0].m_name == "Skirt" && info.m_variants[1].m_name == "Top" && info.m_variants[2].m_name == "Face");
	CHECK(std::ranges::none_of(info.m_problems, &s_problem::m_blocks));
	CHECK(inspect_mod(*mods).m_mods.size() == 2);
}

/*
* The levels are equal to the bit to those of the reference with one difference: when it ranks the 64 partitions, numpy
* leaves the order of equally good ones to the processor. "blocks" are its results with the first one winning, as here.
* "ran" are those of its real runs, where a few blocks have another partition.
*/
TEST(reference_levels) {
	const auto mods = path_from_environment("RT_MESHTOOL_MODS");
	const auto vectors = path_from_environment("RT_MESHTOOL_VECTORS");
	if (!mods || !vectors)
		return;
	const auto wanted = read_references(*vectors, {});
	const auto crimson = *mods / "crimson_frost" / "source", beach = *mods / "by_the_beach" / "source" / "ShenheSwim";
	const std::pair<fs::path, bool> files[] = {
		{ crimson / "Outfit" / "ShenheHeadDiffuse.dds", true }, { crimson / "Outfit" / "ShenheHeadLightMap.dds", false }, { crimson / "Face" / "Face Texture" / "ShenheFaceHeadDiffuse.dds", true },
		{ beach / "ShenheHeadDiffuse.dds", true }, { beach / "ShenheHeadLightMap.dds", false }, { beach / "ShenheBodyDiffuse.dds", true }, { beach / "ShenheBodyLightMap.dds", false }, { beach / "ShenheFaceHeadDiffuse.dds", true },
	};
	size_t levels = 0, equal_to_run = 0, compared_with_run = 0;
	for (const auto& [file, srgb] : files) {
		s_problem problem;
		const auto bytes = read_mod_file(file.parent_path(), file.filename(), problem);
		auto texture = bytes ? read_dds(*bytes, name_of(file), srgb, problem) : std::nullopt;
		CHECK(texture);
		if (!texture)
			continue;
		const auto key = sha256(texture->m_levels[0]) + (srgb ? "-srgb " : "-linear ");
		const auto pictures = smaller_levels(decode_bc7(texture->m_levels[0], texture->m_width, texture->m_height), srgb);
		{
			const c_stopwatch watch(name_of(file));
			CHECK(complete_levels(*texture, 0));
		}
		CHECK(wanted.contains(key + "pixels0") && texture->m_levels.size() == pictures.size() + 1);
		for (size_t i = 0; i < pictures.size(); ++i) {
			const auto number = std::to_string(i);
			const auto pixels = wanted.find(key + "pixels" + number), blocks = wanted.find(key + "blocks" + number), ran = wanted.find(key + "ran" + number);
			CHECK(pixels != wanted.end() && same_bytes(made::view(pictures[i].m_pixels), pixels->second));
			CHECK(blocks != wanted.end() && same_bytes(texture->m_levels[i + 1], blocks->second));
			++levels;
			compared_with_run += ran != wanted.end();
			equal_to_run += ran != wanted.end() && sha256(texture->m_levels[i + 1]) == ran->second;
		}
	}
	std::printf("  %zu levels compared, %zu of %zu also equal to the run of the reference\n", levels, equal_to_run, compared_with_run);
}
