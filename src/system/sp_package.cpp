// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/sp_package.h"

#include "core/build/guard.h"
#include "system/model_store.h"
#include "system/scripts_folder.h"
#include "system/sp_import.h"

namespace rt_meshtool::sp {
	static bool is_whole(const s_model& model, const auto& report, std::stop_token cancel) {
		if (model.m_damaged)
			return false;
		bool good = true;
		const auto error = guarded([&] {
			uint64_t end = 0;
			for (const auto& file : model.m_manifest.m_files) {
				if (cancel.stop_requested())
					throw s_cancelled{};
				if (file.m_name == saved_preview_name)
					continue;
				end += file.m_bytes;
				if (!matches_model_file(model.m_folder, file, [&](uint64_t left) { report(end - left); }, cancel)) {
					good = false;
					break;
				}
			}
		});
		return good && !error;
	}

	s_library_result package_library(const s_library_request& request, const progress_callback& progress, std::stop_token cancel) {
		s_library_result result;
		try {
			const auto models = list_models(models_folder(request.m_scripts, game_id::silver_palace));
			for (size_t i = 0; i < models.size(); ++i) {
				if (cancel.stop_requested())
					throw s_cancelled{};
				const auto& model = models[i];
				if (model.m_manifest.m_game_id != game_id::silver_palace)
					continue;
				result.m_bytes += model.m_bytes;
				const auto report = [&](uint64_t checked) {
					if (!progress)
						return;
					const auto part = model.m_bytes ? static_cast<double>(checked) / static_cast<double>(model.m_bytes) : 1.;
					const auto fraction = (static_cast<double>(i) + part) / static_cast<double>(models.size());
					progress({ convert_stage::saving, static_cast<float>(fraction) });
				};
				if (!is_whole(model, report, cancel)) {
					const auto text = "The files of " + model.m_manifest.m_name + " are damaged. Convert it again.";
					result.m_problems.push_back({ problem_kind::file_damaged, model.m_manifest.m_name, 0, text, false, text });
				}
				if (cancel.stop_requested())
					throw s_cancelled{};
				report(model.m_bytes);
			}
		} catch (const s_cancelled&) {
			return { convert_status::cancelled };
		}
		if (cancel.stop_requested())
			return { convert_status::cancelled };
		result.m_status = convert_status::done;
		return result;
	}

	std::filesystem::path key_file(const std::filesystem::path& scripts) {
		return scripts / "rt_sp" / "archive_keys.txt";
	}
}
