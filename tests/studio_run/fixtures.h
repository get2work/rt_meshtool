// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../gpu_proof/measurements.h"
#include "app/page.h"
#include "app/preview_target.h"
#include "core/build/saved_preview.h"
#include "system/files.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <filesystem>
#include <memory>
#include <set>

namespace studio_run {
	using namespace rt_meshtool;
	using proof::s_failure;
	namespace fs = std::filesystem;

	inline void plain(const fs::path& path, bool directory) {
		const DWORD flags = GetFileAttributesW(path.c_str());
		if (flags == INVALID_FILE_ATTRIBUTES || (flags & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) ||
			bool(flags & FILE_ATTRIBUTE_DIRECTORY) != directory)
			throw s_failure{ "not_plain" };
	}

	inline void local(const fs::path& path, bool scratch) {
		if (!path.is_absolute() || path.root_name().native().size() != 2 || path.native()[1] != L':' ||
			GetDriveTypeW(path.root_path().c_str()) != DRIVE_FIXED || path.relative_path().empty())
			throw s_failure{ "local_drive_required" };
		wchar_t device[1024]{};
		constexpr std::wstring_view prefix = LR"(\Device\)";
		if (!QueryDosDeviceW(path.root_name().c_str(), device, 1024) || !std::wstring_view(device).starts_with(prefix) ||
			std::wstring_view(device).find(L'\\', prefix.size()) != prefix.npos)
			throw s_failure{ "local_volume_required" };
		auto folder = path.root_path();
		bool isolated = false;
		for (const auto& part : path.relative_path()) {
			const auto& name = part.native();
			if (name.empty() || name.back() == L'.' || name.back() == L' ' || name.find_first_of(L":~") != name.npos)
				throw s_failure{ "path_alias" };
			for (const auto* blocked : { L"Games", L"Genshin Impact game", L"GenshinImpact_Data", L"SilverPalace", L"Saved", L"Paks", L"rt_sp" })
				if (!_wcsicmp(name.c_str(), blocked))
					throw s_failure{ "not_staging" };
			folder /= part;
			plain(folder, true);
			isolated |= !_wcsicmp(name.c_str(), L"_scratch");
		}
		if (scratch) {
			const auto leaf = path.filename().native();
			if (!isolated || !leaf.starts_with(L"studio_qa_") || leaf.size() <= 10 || find_scripts_folder(path) ||
				leaf.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ01234_-56789") != leaf.npos || !fs::is_empty(path))
				throw s_failure{ "empty_studio_scratch_required" };
		}
	}

	inline const s_manifest_file& picture(const s_model& model, std::string_view name) {
		const auto& files = model.m_manifest.m_files;
		const auto entry = std::ranges::find(files, name, &s_manifest_file::m_name);
		if (entry == files.end() || !entry->m_bytes)
			throw s_failure{ "missing_picture" };
		return *entry;
	}

	struct s_fixtures {
		std::array<std::vector<s_model>, 2> m_games;

		explicit s_fixtures(const fs::path& root) {
			std::set<std::string> hashes;
			for (size_t i = 0; i < m_games.size(); ++i) {
				auto& models = m_games[i];
				const auto library = root / (i ? L"sp" : L"genshin");
				plain(library, true);
				for (const auto& character : fs::directory_iterator(library)) {
					plain(character.path(), true);
					for (const auto& entry : fs::directory_iterator(character.path())) {
						const auto& folder = entry.path();
						plain(folder, true);
						plain(folder / manifest_name, false);
						const auto text = read_file(folder / manifest_name, 1 << 20);
						auto manifest = text ? parse_manifest(*text) : std::nullopt;
						if (!manifest || manifest->m_game_id != (i ? game_id::silver_palace : game_id::genshin))
							throw s_failure{ "staged_manifest" };
						s_model model{ folder, std::move(*manifest) };
						for (const auto name : { saved_preview_name, card_name }) {
							plain(folder / name, false);
							const auto size = fs::file_size(folder / name);
							if (size != picture(model, name).m_bytes || size > (name == card_name ? 16u : 64u) << 20)
								throw s_failure{ "staged_size" };
							model.m_bytes += size;
						}
						if (hashes.insert(picture(model, saved_preview_name).m_sha256).second)
							models.push_back(std::move(model));
					}
				}
				if (models.empty())
					throw s_failure{ "both_games_required" };
				std::ranges::sort(models, std::greater{}, [](const auto& model) { return picture(model, saved_preview_name).m_bytes; });
			}
			if (hashes.size() < 5)
				throw s_failure{ "five_distinct_previews_required" };
			const auto silver = std::min(size_t{ 3 }, m_games[1].size());
			const size_t count = std::max(silver, 5 - std::min(size_t{ 4 }, m_games[0].size()));
			m_games[0].resize(5 - count);
			m_games[1].resize(count);
		}
	};

	struct s_activity {
		std::atomic_uint m_sources = 0, m_wakes = 0, m_fallback = 0, m_failed = 0, m_variants = 0, m_prepared = 0;
		unsigned m_uploads = 0, m_draws = 0;
		s_preview_camera m_camera;
	};

	// Saved previews have no option catalogue. Keep the scene immutable and change one piece's gain only.
	struct s_material_variant : s_saved_figure {
		std::shared_ptr<const s_saved_figure> m_original;

		explicit s_material_variant(std::shared_ptr<const s_saved_figure> scene) : m_original(std::move(scene)) {
			m_drawn = m_original->m_drawn;
			m_shapes.push_back(*m_drawn.front());
			m_drawn.front() = &m_shapes.front();
			auto& surface = m_shapes.front().m_pieces.front().m_surface;
			if (!surface)
				surface.emplace();
			surface->m_gain = surface->m_gain < 1.1f ? 1.3f : .8f;
		}
	};

	class c_source final : public c_preview_source {
	public:
		c_source(const fs::path& mod, s_activity& activity) : m_saved(open_saved_preview(mod, {})), m_activity(activity) { ++m_activity.m_sources; }
		~c_source() override {
			m_saved.reset();
			--m_activity.m_sources;
		}

		std::shared_ptr<const s_saved_figure> figure(std::span<const uint32_t> options, std::stop_token stop, s_preview& report) override {
			auto scene = m_saved->figure({}, stop, report);
			if (stop.stop_requested())
				return {};
			if (!scene || scene->m_drawn.empty() || scene->m_drawn.front()->m_pieces.empty() || options.size() > 1) {
				++m_activity.m_failed;
				return {};
			}
			if (!options.empty() && options.front()) {
				++m_activity.m_variants;
				return std::make_shared<s_material_variant>(std::move(scene));
			}
			return scene;
		}

		s_preview draw(std::span<const uint32_t>, uint32_t, std::stop_token) override {
			++m_activity.m_fallback;
			return {}; // never substitute a CPU picture for missing GPU evidence
		}

	private:
		std::unique_ptr<c_preview_source> m_saved;
		s_activity& m_activity;
	};

	// The production opener is a function pointer. One run per process, workers joined before counters are read at shutdown.
	inline s_activity activity;
	inline std::unique_ptr<c_preview_source> open_fixture(const fs::path& mod, const fs::path&) {
		return std::make_unique<c_source>(mod, activity);
	}

	class c_target final : public c_preview_target {
	public:
		explicit c_target(fgui::c_renderer& renderer) : m_target(renderer) {}
		void reset() override { m_target.reset(); }
		std::shared_ptr<const s_prepared> prepare(const s_saved_figure& scene, std::stop_token stop) override {
			auto plan = m_target.prepare(scene, stop);
			if (plan)
				++activity.m_prepared;
			return plan;
		}

		fgui::image_handle draw_prepared(const s_saved_figure& scene, const s_prepared* plan, const s_preview_camera& camera) override {
			if (!plan)
				throw s_failure{ "missing_worker_plan" };
			auto image = record(m_target.draw_prepared(scene, plan, camera), camera);
			++activity.m_uploads;
			return image;
		}

		fgui::image_handle draw(const s_saved_figure* scene, const s_preview_camera& camera) override {
			if (scene)
				throw s_failure{ "unexpected_synchronous_upload" };
			return record(m_target.draw(nullptr, camera), camera);
		}

	private:
		static fgui::image_handle record(fgui::image_handle image, const s_preview_camera& camera) {
			if (!image)
				throw s_failure{ "gpu_preview_draw_or_import" };
			++activity.m_draws;
			activity.m_camera = camera;
			return image;
		}

		c_dx11_preview_target m_target;
	};
}
