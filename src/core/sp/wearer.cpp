// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/wearer.h"

#include <array>
#include <iterator>

#include "core/build/guard.h"
#include "core/mod/ini.h"
#include "core/sp/cooked_geometry.h"

namespace rt_meshtool::sp {
	// everything that one of the game's characters is put together from. some have a Hair02 too, for the moments without their hat.
	// fur lies exactly on the cloth: of two things at the same place the first is seen
	static constexpr std::array<std::string_view, 5> usual_parts{ "Fur01", "Body01", "Face01", "Hair01", "Hat01" };

	std::string wearer_of(std::string_view mesh) {
		const auto leaf = mesh.rfind('/') + 1;
		const auto mark = mesh.find("_C_", leaf);
		if (mark == mesh.npos || !mesh.substr(leaf).starts_with("SK_"))
			return {};
		const auto part = lower_case(mesh.substr(mark + 3));
		for (const std::string_view kind : { "body", "face", "hair", "hat", "fur" })
			if (part.starts_with(kind))
				return std::string(mesh.substr(0, mark + 3));
		return {};
	}

	static std::string shown(std::string_view part) { // "Face01" is a face
		auto name = lower_case(part);
		name.erase(name.find_last_not_of("01234" "56789") + 1);
		return name;
	}

	s_dressed dress(std::vector<s_figure_shape> shapes, std::vector<std::string> materials, std::string_view wearer, const std::set<std::string>& own,
		const c_packages& packages, std::stop_token cancel) {
		s_dressed result;
		materials.resize(shapes.size());
		for (const auto part : usual_parts) {
			const auto package = std::string(wearer) + std::string(part);
			if (wearer.empty() || own.contains(lower_case(part)) || !packages.has(package))
				continue;
			try {
				const auto bytes = packages.read(package, cancel);
				if (cancel.stop_requested())
					throw s_cancelled{};
				auto model = read_cooked_model(bytes, cancel);
				const auto at = static_cast<ptrdiff_t>(part == usual_parts.front() ? size_t{ 0 } : shapes.size());
				shapes.insert(shapes.begin() + at, std::make_move_iterator(model.m_shapes.begin()), std::make_move_iterator(model.m_shapes.end()));
				materials.insert(materials.begin() + at, std::make_move_iterator(model.m_materials.begin()), std::make_move_iterator(model.m_materials.end()));
			} catch (const c_data_error& error) {
				result.m_missing.push_back(shown(part));
				result.m_locked |= error.kind() == problem_kind::not_supported;
			}
		}
		result.m_looks = read_looks(packages, materials, cancel);
		for (size_t i = 0; i < shapes.size(); ++i) {
			const auto& look = result.m_looks[i];
			// the same eye once more for far away
			if (materials[i].ends_with("_LOD"))
				continue;
			if (look.m_hidden) {
				result.m_effects = true;
				continue;
			}
			auto& shape = result.m_shapes.emplace_back(std::move(shapes[i]));
			if (!materials[i].empty())
				for (auto& piece : shape.m_pieces) {
					piece.m_picture = look.m_color.get();
					piece.m_surface = look.m_surface;
				}
		}
		return result;
	}
}
