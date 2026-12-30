// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/rig.h"

#include <Windows.h>
#include <climits>
#include <map>
#include <utility>

#include "core/mod/ini.h"

namespace rt_meshtool::sp {
	namespace {
		std::wstring wide_name(std::string_view text) {
			if (text.empty() || text.size() > INT_MAX || text.find('\0') != text.npos)
				return {};
			const auto length = static_cast<int>(text.size());
			std::wstring name(text.size(), L'\0');
			const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), length, name.data(), length);
			name.resize(static_cast<size_t>(size));
			return name;
		}

		int compare_names(const wchar_t* a, const wchar_t* b) {
			return CompareStringOrdinal(a, -1, b, -1, TRUE);
		}

		struct s_name_less {
			bool operator()(const std::wstring& a, const std::wstring& b) const {
				return compare_names(a.c_str(), b.c_str()) == CSTR_LESS_THAN;
			}
		};
		using bone_index = std::map<std::wstring, size_t, s_name_less>;

		bool index_bones(const s_rig& rig, bone_index& names) {
			const auto& bones = rig.m_bones;
			size_t roots = 0;
			for (size_t i = 0; i < bones.size(); ++i) {
				const auto& bone = bones[i];
				if (bone.m_parent == -1)
					++roots;
				else if (static_cast<size_t>(bone.m_parent) >= bones.size())
					return false;
				auto name = wide_name(bone.m_name);
				if (name.empty() || trimmed(bone.m_name).empty() || compare_names(name.c_str(), L"none") == CSTR_EQUAL ||
					!names.emplace(std::move(name), i).second)
					return false;
			}
			if (roots != 1)
				return false;

			// Parents may follow children. A second visit on the same walk is a cycle.
			std::vector<size_t> seen(bones.size(), bones.size());
			for (size_t i = 0; i < bones.size(); ++i) {
				for (size_t j = i; bones[j].m_parent != -1; j = static_cast<size_t>(bones[j].m_parent)) {
					if (seen[j] == i)
						return false;
					if (seen[j] != bones.size())
						break;
					seen[j] = i;
				}
			}
			return true;
		}
	}

	s_rig_comparison compare_rigs(const s_rig& source, const s_rig& target,
		std::span<const std::string> source_skeletons, std::span<const std::string> target_skeletons) {
		const auto source_ref = source_skeletons.size() == 1 ? std::string_view(source_skeletons.front()) : std::string_view{};
		const auto target_ref = target_skeletons.size() == 1 ? std::string_view(target_skeletons.front()) : std::string_view{};
		const auto source_name = wide_name(source_ref);
		const auto target_name = wide_name(target_ref);
		if ((!source_ref.empty() && source_name.empty()) || (!target_ref.empty() && target_name.empty()))
			return { rig_match::unknown, "Invalid skeleton reference. Check the skeleton path encoding." };
		if (!source_name.empty() && !target_name.empty() &&
			compare_names(source_name.c_str(), target_name.c_str()) != CSTR_EQUAL)
			return { rig_match::incompatible, "Skeleton references differ. Use the skeleton of the indexed mesh." };
		if (source.m_bones.empty())
			return { rig_match::unknown, "No source rig to compare. Export one skin with named bones and their parents." };
		if (target.m_bones.empty())
			return { rig_match::unknown, "No rig in the indexed metadata. Check that the target mesh is complete and supported." };

		bone_index from, to;
		if (!index_bones(source, from) || !index_bones(target, to))
			return { rig_match::unknown, "Cannot compare rigs. Check for valid, unique UTF-8 bone names and a single rooted hierarchy." };
		if (from.size() != to.size())
			return { rig_match::incompatible, "Bone counts differ. Export the full target skeleton without extra bones." };
		std::vector<size_t> mapped(from.size());
		for (const auto& [name, index] : from) {
			const auto found = to.find(name);
			if (found == to.end())
				return { rig_match::incompatible, "Bone names differ. Restore the names of the indexed skeleton." };
			mapped[index] = found->second;
		}
		for (size_t i = 0; i < mapped.size(); ++i) {
			const auto parent = source.m_bones[i].m_parent;
			const auto expected = target.m_bones[mapped[i]].m_parent;
			if (parent == -1 ? expected != -1 : mapped[static_cast<size_t>(parent)] != static_cast<size_t>(expected))
				return { rig_match::incompatible, "Bone parents differ. Restore the hierarchy of the indexed skeleton." };
		}
		if (source_skeletons.size() > 1 || target_skeletons.size() > 1)
			return { rig_match::unknown, "Ambiguous skeleton references. Check that each mesh references just one skeleton." };
		return { rig_match::compatible, {} };
	}
}
