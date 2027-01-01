// SPDX-License-Identifier: GPL-3.0-or-later
#include "test.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <optional>

#include "core/sp/model_body.h"
#include "core/sp/model_mesh.h"

using namespace rt_meshtool;
using namespace rt_meshtool::sp;

// against the python model of the converter, with files that only the user's pc has. RT_MESHTOOL_SP_VECTORS is a folder with body.uasset, the character's
// own body, and for each model a folder with model.glb, optional options.json, the expected body.uasset, and reference.uasset if it is for another character.
// a folder bodies can hold more of them, each gets the first model
namespace {
	byte_buffer content(const std::filesystem::path& path) {
		std::ifstream file(path, std::ios::binary);
		return { std::istreambuf_iterator<char>(file), {} };
	}

	// largest difference of a coordinate in centimetres. everything else has to be the same, or nothing comes back
	std::optional<double> distance(const s_mesh_lod& a, const s_mesh_lod& b) {
		bool same = a.m_positions.size() == b.m_positions.size();
		const auto compare = [&](const char* what, const auto& x, const auto& y) {
			size_t different = (std::max)(x.size(), y.size()) - (std::min)(x.size(), y.size());
			for (size_t i = 0; i < (std::min)(x.size(), y.size()); ++i)
				different += x[i] != y[i];
			if (different)
				std::printf("    %zu of %zu %s differ\n", different, x.size(), what);
			same &= !different;
		};
		compare("indices", a.m_indices, b.m_indices);
		compare("tangents", a.m_tangents, b.m_tangents);
		compare("uvs", a.m_uvs, b.m_uvs);
		compare("weights", a.m_weights, b.m_weights);
		compare("colours", a.m_colors, b.m_colors);
		compare("used bones", a.m_used_bones, b.m_used_bones);
		compare("needed bones", a.m_needed_bones, b.m_needed_bones);
		if (!same)
			return std::nullopt;
		double most = 0;
		for (size_t i = 0; i < a.m_positions.size(); ++i)
			for (size_t c = 0; c < 3; ++c)
				most = (std::max)(most, std::abs(double{ a.m_positions[i][c] } - b.m_positions[i][c]));
		return most;
	}
}

TEST(sp_model_reference) {
	const auto folder = path_from_environment("RT_MESHTOOL_SP_VECTORS");
	if (!folder)
		return;
	const auto reference = content(*folder / "body.uasset");
	// The engine adds up areas in another order: last digits of the chances in a sampling region and of the uv densities differ, and where a chance is
	// about 1 its partner can be another triangle. All of that lies before the first LOD.
	const auto same = c_cooked_mesh(reference).to_package();
	const c_cooked_mesh shipped(reference), again(same);
	CHECK(same.size() == reference.size() && shipped.m_lods.size() == again.m_lods.size());
	for (size_t i = 0; i < shipped.m_lods.size(); ++i)
		CHECK(distance(shipped.m_lods[i], again.m_lods[i]) == 0.);
	for (size_t i = 0; i < shipped.m_slots.size(); ++i)
		for (size_t k = 0; k < 4; ++k)
			CHECK(std::abs(shipped.m_slots[i].m_density[k] - again.m_slots[i].m_density[k]) <= 1e-4 * shipped.m_slots[i].m_density[k]);
	size_t different = 0;
	for (size_t i = 0; i < (std::min)(same.size(), reference.size()); ++i)
		different += same[i] != reference[i];
	CHECK(different < 5000);
	std::printf("  the game's own body put together again: %zu of %zu bytes differ\n", different, same.size());

	for (const auto& entry : std::filesystem::directory_iterator(*folder)) {
		if (!entry.is_directory() || entry.path().filename() == "bodies")
			continue;
		const auto other = entry.path() / "reference.uasset";
		const auto own = exists(other) ? content(other) : reference;
		const auto options = entry.path() / "options.json";
		const auto start = std::chrono::steady_clock::now();
		const auto source = read_model_source(entry.path() / "model.glb", exists(options) ? options : std::filesystem::path(), {});
		const auto read = std::chrono::steady_clock::now();
		s_body_report report;
		const auto made = build_body(source, own, {}, &report);
		const auto end = std::chrono::steady_clock::now();
		const auto expected = content(entry.path() / "body.uasset");
		const auto milliseconds = [](auto time) { return static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(time).count()); };
		std::printf("  %s: %u vertices, read %lld ms, built %lld ms, %zu bytes, weight lost %.4f at most %.4f\n", entry.path().filename().string().c_str(),
			report.m_lods.front().first, milliseconds(read - start), milliseconds(end - read), made.m_bytes.size(), report.m_weight_lost, report.m_most_weight_lost);
		CHECK(made.m_bytes.size() == expected.size());
		if (made.m_bytes == expected) {
			std::puts("    the same bytes");
			continue;
		}
		const c_cooked_mesh a(made.m_bytes), b(expected);
		CHECK(a.m_lods.size() == b.m_lods.size());
		for (size_t i = 0; i < (std::min)(a.m_lods.size(), b.m_lods.size()); ++i) {
			const auto far = distance(a.m_lods[i], b.m_lods[i]);
			CHECK(far && *far < 1e-9); // the python libraries round some products once where this program does it twice
			std::printf("    LOD%zu: positions at most %g cm apart, the rest %s\n", i, far.value_or(-1), far ? "the same" : "DIFFERENT");
		}
	}
}

TEST(sp_model_all_bodies) {
	const auto folder = path_from_environment("RT_MESHTOOL_SP_VECTORS");
	if (!folder || !exists(*folder / "bodies"))
		return;
	std::optional<s_model_source> source;
	for (const auto& entry : std::filesystem::directory_iterator(*folder))
		if (!source && exists(entry.path() / "model.glb"))
			source = read_model_source(entry.path() / "model.glb", {}, {});
	if (!source)
		return;
	size_t good = 0;
	for (const auto& entry : std::filesystem::directory_iterator(*folder / "bodies")) {
		const auto name = entry.path().stem().string();
		try {
			s_body_report report;
			build_body(*source, content(entry.path()), {}, &report);
			++good;
		} catch (const c_data_error& error) {
			std::printf("    %s: %s\n", name.c_str(), error.what());
		}
	}
	std::printf("  %zu bodies can be replaced\n", good);
	CHECK(good);
}
