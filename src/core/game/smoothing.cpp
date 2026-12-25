// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/game/smoothing.h"

#include <algorithm>

#include "core/unity/object_fields.h"

namespace rt_meshtool {
	using namespace object_fields;

	static constexpr size_t offsets_size = 48; // of positions, edges, normals and faces in the packed triangles
	static constexpr int32_t most_sub_meshes = 64;

	s_smoothing parse_smoothing(byte_view object) {
		c_reader in(object);
		s_smoothing smoothing;
		smoothing.m_name = read_text(in);
		smoothing.m_count_offset = in.position();
		smoothing.m_sub_meshes = in.read<int32_t>();
		require_data(smoothing.m_sub_meshes >= 0 && smoothing.m_sub_meshes <= most_sub_meshes, "the smoothing data of a mesh is of an unknown kind");
		in.skip(offsets_size);
		in.skip(in.read<uint32_t>());
		in.align(4);
		smoothing.m_mesh_offset = in.position();
		return smoothing;
	}

	static bool names(byte_view data, int32_t file, int64_t id) {
		c_writer out;
		out.write(file);
		out.write(id);
		const auto reference = out.take();
		return std::search(data.begin(), data.end(), reference.begin(), reference.end()) != data.end();
	}

	std::vector<s_emptied_smoothing> empty_smoothing(const c_game& game, uint32_t mesh_bundle, std::span<const int64_t> replaced) {
		std::vector<s_emptied_smoothing> emptied;
		for (const uint32_t bundle : game.dependents(mesh_bundle)) {
			if (game.dependencies(bundle).size() != 1 || !game.row(bundle))
				continue; // the smoothing of a mesh needs nothing but the mesh
			const auto table = game.objects(bundle);
			const auto count = std::count_if(table.m_objects.begin(), table.m_objects.end(), [](const s_object_place& each) { return each.m_class == class_id::smoothing; });
			if (!count)
				continue;

			auto content = game.load(bundle);
			require_data(count == 1 && content.m_files.size() == 1, "a bundle with smoothing data is of an unknown kind");
			auto file = parse_serialized_file(content.m_files[0].m_data);
			const auto cab = game.cab(mesh_bundle);
			const auto external = std::find_if(file.m_externals.begin(), file.m_externals.end(), [&](const s_external_file& each) { return each.cab() == cab; });
			if (external == file.m_externals.end())
				continue;

			auto& object = file.m_objects[file.first_of(class_id::smoothing) - file.m_objects.data()];
			const auto smoothing = parse_smoothing(object.m_data);
			const auto behind = byte_view(object.m_data).subspan(smoothing.m_mesh_offset);
			const auto reference = static_cast<int32_t>(external - file.m_externals.begin()) + 1;
			const auto mesh = std::find_if(replaced.begin(), replaced.end(), [&](int64_t each) { return names(behind, reference, each); });
			if (mesh == replaced.end() || !smoothing.m_sub_meshes)
				continue;

			std::fill_n(object.m_data.begin() + smoothing.m_count_offset, sizeof(int32_t), uint8_t{ 0 });
			content.m_files[0].m_data = build_serialized_file(file);
			emptied.push_back({ bundle, smoothing.m_name, *mesh, smoothing.m_sub_meshes, std::move(content) });
		}
		return emptied;
	}
}
