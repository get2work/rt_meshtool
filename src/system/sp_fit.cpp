// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/sp_fit.h"

#include <algorithm>
#include <map>
#include <set>
#include <string_view>
#include <utility>

#include "core/build/guard.h"
#include "core/game/hash.h"
#include "core/mod/ini.h"
#include "core/sp/catalog.h"
#include "core/sp/pack_model.h"
#include "system/game_folder.h"

namespace rt_meshtool::sp {
	std::vector<s_package_dependency> conversion_dependencies(const std::filesystem::path& game, std::span<const byte_buffer> shipped,
		const s_body_report& made, const s_dressed_model& dressed, std::stop_token stop) {
		const auto samples = sample_packages();
		require_data(shipped.size() == samples.size() + 1, "the samples from the game are not complete");
		std::map<std::string, s_package_dependency> needed;
		needed[lower_case(body_package)] = { std::string(body_package), sha256(shipped.front()), true };
		for (const auto& slot : made.m_slots)
			if (slot.m_material)
				needed[lower_case(slot.m_package)] = { slot.m_package, {}, true };
		for (size_t i = 0; i < samples.size(); ++i) {
			const auto key = lower_case(samples[i]);
			if (!needed.contains(key) && std::ranges::find(dressed.m_samples, i) == dressed.m_samples.end())
				continue;
			auto& dependency = needed[key]; // a sample can itself be replaced
			dependency.m_package = samples[i];
			dependency.m_sha256 = sha256(shipped[i + 1]);
		}

		// read all in one settled snapshot, including replaced materials that were not samples
		std::vector<std::string> names;
		std::vector<s_package_dependency> result;
		for (auto& [key, dependency] : needed) {
			names.push_back(dependency.m_package);
			result.push_back(std::move(dependency));
		}
		const auto current = read_packages(game, names, stop);
		if (stop.stop_requested())
			throw s_cancelled{};
		require_data(current.size() == names.size(), "the game's packages are incomplete");
		for (size_t i = 0; i < current.size(); ++i) {
			if (stop.stop_requested())
				throw s_cancelled{};
			auto& original = result[i].m_sha256;
			const auto hash = sha256(current[i]);
			require_data(original.empty() || original == hash, "the game's packages changed during conversion, try again");
			original = hash;
		}
		return result;
	}

	fit check_fit(const std::filesystem::path& game, const s_manifest& manifest, std::stop_token stop) {
		if (manifest.m_game_id != game_id::silver_palace)
			return fit::unchecked;
		if (manifest.m_finished)
			return fit::finished;
		if (manifest.m_packages.empty())
			return fit::unchecked;
		if (stop.stop_requested())
			return fit::unavailable;
		try {
			const auto installed = read_game(game);
			if (!installed || installed->m_id != game_id::silver_palace)
				return fit::unavailable;
			std::vector<std::string> names;
			for (const auto& dependency : manifest.m_packages)
				names.push_back(dependency.m_package);
			// the game can update its archives without changing the executable
			const auto current = read_packages(installed->m_folder, names, stop);
			if (current.size() != names.size())
				return fit::unavailable;
			for (size_t i = 0; i < current.size(); ++i) {
				if (stop.stop_requested())
					return fit::unavailable;
				if (sha256(current[i]) != manifest.m_packages[i].m_sha256)
					return stop.stop_requested() ? fit::unavailable : fit::changed;
			}
			return stop.stop_requested() ? fit::unavailable : fit::matches;
		} catch (const c_missing_package&) {
			return stop.stop_requested() ? fit::unavailable : fit::changed;
		} catch (const std::exception&) {
			return fit::unavailable;
		}
	}

	std::vector<std::string> replaced_packages(const s_manifest& manifest) {
		std::set<std::string> names;
		for (const auto& dependency : manifest.m_packages)
			if (dependency.m_replaced)
				names.insert(lower_case(dependency.m_package));
		if (manifest.m_packages.empty()) {
			constexpr std::string_view content = "silverpalace/content/";
			for (const auto& part : manifest.m_parts) {
				auto path = lower_case(part.m_asset_path);
				if (path.starts_with(content))
					path.erase(0, content.size());
				else if (path.starts_with("game/"))
					path.erase(0, 5);
				for (const std::string_view ending : { ".uasset", ".m.ubulk", ".ubulk", ".uptnl", ".uexp", ".umap" })
					if (path.ends_with(ending)) {
						path.resize(path.size() - ending.size());
						break;
					}
				if (!path.empty())
					names.insert(path.starts_with("/game/") ? path : "/game/" + path);
			}
		}
		return { names.begin(), names.end() };
	}
}
