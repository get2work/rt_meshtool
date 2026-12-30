// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/sp.h"

#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <optional>
#include <set>

#include "core/build/guard.h"
#include "core/mod/ini.h"
#include "core/mod/mod_files.h"
#include "core/sp/catalog.h"
#include "core/sp/cooked_geometry.h"
#include "core/sp/geometry.h"
#include "core/sp/rig.h"
#include "system/files.h"
#include "system/game_folder.h"

namespace rt_meshtool::sp {
	namespace fs = std::filesystem;
	namespace {
		s_problem message(std::string text, bool blocks = true, problem_kind kind = problem_kind::not_supported) {
			return { kind, {}, 0, text, blocks, std::move(text) };
		}

		void check(bool ok, const char* text, problem_kind kind = problem_kind::not_supported) {
			if (!ok)
				throw s_refused{ message(text, true, kind) };
		}

		void check_stop(std::stop_token cancel) {
			if (cancel.stop_requested())
				throw s_cancelled{};
		}

		s_problem failure(s_problem problem) {
			if (problem.m_text.empty())
				problem.m_text = "Cannot inspect this Silver Palace model: " + problem.m_detail;
			return problem;
		}

		void check_entry(const fs::path& path) {
			const auto attributes = GetFileAttributesW(path.c_str());
			check(attributes != INVALID_FILE_ATTRIBUTES, "Cannot read the selected file or folder.", problem_kind::no_access);
			check(!(attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_OFFLINE)), "Choose local files without links or redirects.");
		}

		fs::path local_path(const fs::path& path) {
			check(!path.empty() && path.native().find(L'\0') == std::wstring::npos && !is_remote(path), "Choose a local file or folder.");
			const auto full = fs::absolute(path).lexically_normal();
			check(!is_remote(full) && full.root_name().native().size() == 2, "Choose a local drive.");
			auto parent = full.root_path();
			for (const auto& segment : full.relative_path()) {
				check(segment.native().find(L':') == std::wstring::npos, "File streams cannot be inspected.");
				parent /= segment;
				check_entry(parent);
			}
			return full;
		}

		struct s_input {
			fs::path m_source, m_cooked;
			std::string m_stem, m_slot;
			s_mod_mesh m_mesh;

			bool packaged() const { return !m_mesh.m_path.empty(); }
		};

		struct s_container {
			fs::path m_folder, m_toc;
			std::set<std::string> m_sidecars;

			void add(const fs::path& path, bool toc) {
				if (m_folder.empty())
					m_folder = path.parent_path();
				check(path.parent_path() == m_folder, "Keep the .utoc and its sidecars together in one folder.");
				if (toc) {
					check(m_toc.empty(), "Select just one .utoc/.ucas set.");
					m_toc = path;
				} else {
					check(m_sidecars.insert(lower_case(to_text(path.filename()))).second, "Duplicate Silver Palace sidecar.");
				}
			}

			std::vector<s_mod_mesh> read(std::stop_token cancel) const {
				check(!m_toc.empty(), "Select a folder with a .utoc and its matching .ucas file.");
				const auto stem = lower_case(to_text(m_toc.stem()));
				check(m_sidecars.contains(stem + ".ucas"), "The .utoc needs a matching .ucas file.");
				const auto partitions = m_sidecars.size() - m_sidecars.count(stem + ".pak");
				for (size_t i = 1; i < partitions; ++i)
					check(m_sidecars.contains(stem + "_s" + std::to_string(i) + ".ucas"), "Expected only matching .ucas partitions and an optional same-name .pak.");
				return read_mod_meshes(m_toc, cancel, static_cast<uint32_t>(partitions));
			}
		};

		std::map<std::string, s_input> inputs(const fs::path& selected, std::stop_token cancel) {
			std::map<std::string, s_input> files;
			s_container container;
			uintmax_t remaining = mod_files::largest_file;
			const auto add = [&](const fs::path& path) {
				check(fs::is_regular_file(path) && fs::hard_link_count(path) == 1, "Choose local files without hard links.");
				const auto ext = lower_case(to_text(path.extension()));
				if (ext == ".txt" || ext == ".md" || ext == ".png" || ext == ".jpg" || ext == ".jpeg" ||
					(ext.empty() && lower_case(to_text(path.filename())) == "readme"))
					return;
				const auto size = fs::file_size(path);
				check(size && size <= remaining, "Model files must be nonempty and total at most 512 MB.");
				remaining -= size;
				if (ext == ".utoc" || ext == ".ucas" || ext == ".pak") {
					container.add(path, ext == ".utoc");
					return;
				}
				const bool raw = ext == ".glb" || ext == ".fbx";
				check(raw || ext == ".uasset" || ext == ".zen", "Select one .utoc/.ucas set or loose GLB, FBX or complete UE 5.4 Zen meshes.");
				const auto stem = to_text(path.stem());
				auto& file = files[lower_case(stem)];
				check(files.size() <= 64, "Select at most 64 model parts.");
				auto& place = raw ? file.m_source : file.m_cooked;
				const auto& other = raw ? file.m_cooked : file.m_source;
				check(place.empty() && (other.empty() || other.parent_path() == path.parent_path()), "Two files compete for the same mesh part.");
				place = path;
				file.m_stem = stem;
			};
			if (!fs::is_directory(selected)) {
				add(selected);
			} else {
				size_t entries = 0;
				for (fs::recursive_directory_iterator it(selected), end; it != end; ++it) {
					check_stop(cancel);
					check(++entries <= 4096 && it.depth() <= 16, "Choose a smaller model folder.");
					check_entry(it->path());
					if (!it->is_directory())
						add(it->path());
				}
			}
			if (!container.m_folder.empty()) {
				check(files.empty(), "Select a packaged mod or loose meshes, not both.");
				for (auto& mesh : container.read(cancel)) {
					check_stop(cancel);
					const auto stem = to_text(fs::path(from_utf8(mesh.m_path)).stem());
					auto& file = files[lower_case(stem)];
					check(files.size() <= 64, "Select at most 64 model parts.");
					check(!file.packaged(), "Two files compete for the same mesh part.");
					file.m_stem = stem;
					file.m_mesh = std::move(mesh);
				}
				check_stop(cancel);
			}
			check(!files.empty(), "No GLB, FBX or cooked Silver Palace mesh was found.", problem_kind::no_mod);
			return files;
		}

		bool mesh_export(const s_zen_package& package, const std::string& stem) {
			const auto& name = package.m_package;
			return name.starts_with("/Game/") && lower_case(name.substr(name.rfind('/') + 1)) == stem &&
				package.m_skeletal_meshes.size() == 1 && lower_case(package.m_skeletal_meshes.front()) == stem &&
				std::ranges::count_if(package.m_exports, [&](const auto& item) { return lower_case(item) == stem; }) == 1;
		}

		s_zen_package cooked_part(const s_input& file, const std::string& stem) {
			s_zen_package package;
			if (file.packaged()) {
				package = read_zen(file.m_mesh.m_bytes);
			} else {
				s_problem problem;
				const auto& path = file.m_cooked;
				const auto bytes = mod_files::read(path.parent_path(), path.filename(), mod_files::largest_file, problem);
				if (!bytes)
					throw s_refused{ problem };
				package = read_zen(*bytes);
			}
			check(mesh_export(package, stem), "The Zen package and skeletal mesh export must match the file name.", problem_kind::file_damaged);
			if (file.packaged()) {
				const auto expected = "SilverPalace/Content/" + package.m_package.substr(std::string_view("/Game/").size()) + ".uasset";
				check(lower_case(expected) == lower_case(file.m_mesh.m_path), "The Zen package and its .utoc path disagree.", problem_kind::file_damaged);
			}
			return package;
		}

		std::vector<s_asset> references(const std::map<std::string, s_input>& files, const fs::path& game,
			std::vector<s_problem>& problems, std::stop_token cancel) {
			std::vector<std::string> stems;
			for (const auto& [key, file] : files)
				if (!file.m_slot.empty())
					stems.push_back(file.m_stem);
			std::vector<s_asset> assets;
			if (stems.empty() || game.empty())
				return assets;
			std::vector<std::string> warnings;
			const auto error = guarded([&] {
				const auto installed = read_game(local_path(game));
				if (installed && installed->m_id == game_id::silver_palace && !build_fingerprint(installed->m_version).empty())
					assets = scan_game(local_path(installed->m_folder), cancel, stems, &warnings);
			});
			check_stop(cancel);
			if (error)
				problems.push_back(message("Silver Palace references could not be read. Only local metadata is available.", false));
			for (const auto& warning : warnings)
				problems.push_back(message(warning, false));
			return assets;
		}

		bool word(std::string_view text) {
			const auto letter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
			return !text.empty() && text.size() <= 64 && letter(text.front()) &&
				std::ranges::all_of(text, [&](char c) { return letter(c) || (c >= '0' && c <= '9'); });
		}

		struct s_identity {
			std::string m_hero, m_outfit;
		};

		void explicit_identity(s_identity& result, const fs::path& parent, std::string_view combined) {
			for (auto it = parent.begin(); it != parent.end(); ++it) {
				if (lower_case(to_text(*it)) != "hero")
					continue;
				check(++it != parent.end(), "Expected Hero/<hero>/<variant>.");
				const auto hero = to_text(*it);
				check(++it != parent.end(), "Expected Hero/<hero>/<variant>.");
				const auto variant = to_text(*it);
				check(word(hero) && word(variant) && lower_case(hero + variant) == combined, "The Hero folder and mesh name disagree.");
				if (result.m_hero.empty())
					result = { hero, variant };
				check(lower_case(result.m_hero) == lower_case(hero) && lower_case(result.m_outfit) == lower_case(variant), "The mesh paths disagree about the hero or outfit.");
			}
		}

		std::string slot_name(const std::string& key) {
			const auto sep = key.find('_', 3);
			if (!key.starts_with("sk_") || sep == key.npos || !word(std::string_view(key).substr(3, sep - 3)) ||
				(key.compare(sep, 3, "_c_") != 0 && key.compare(sep, 3, "_u_") != 0))
				return {};
			const auto piece = key.substr(sep + 3);
			if (piece != "weapon" && (piece.size() < 3 || !word(piece) ||
				std::ranges::find_if(piece, [](char c) { return c >= '0' && c <= '9'; }) != piece.end() - 2 ||
				piece.back() < '0' || piece.back() > '9'))
				return {};
			return key.substr(sep + 1);
		}

		const s_zen_package* match(s_inspected_part& part, const std::string& key, const std::vector<s_asset>& assets,
			std::vector<s_problem>& problems, std::stop_token cancel) {
			const s_asset* found = nullptr;
			const auto path = lower_case(part.m_asset_path);
			bool different_path = false;
			for (const auto& asset : assets) {
				check_stop(cancel);
				if (!mesh_export(asset.m_package, key))
					continue;
				if (!path.empty() && path != lower_case(asset.m_package.m_package)) {
					different_path = true;
					continue;
				}
				if (found) {
					problems.push_back(message(part.m_name + ": Multiple indexed meshes have this name. Check the target package path.", false));
					return nullptr;
				}
				found = &asset;
			}
			if (!found) {
				if (different_path) {
					part.m_rig = rig_match::incompatible;
					problems.push_back(message(part.m_name + ": Cooked and indexed paths differ. Select the package for the intended mesh.", false));
				}
				return nullptr;
			}
			const auto& package = found->m_package;
			if (path.empty()) {
				if (package.m_skeletons.size() == 1)
					part.m_skeleton = package.m_skeletons.front();
				part.m_materials = package.m_materials;
			}
			part.m_matched = true;
			part.m_asset_path = found->m_path;
			part.m_target_bones = static_cast<uint32_t>(package.m_rig.m_bones.size());
			return &package;
		}

		s_identity describe(const std::string& key, const s_input& file, const s_inspected_part& part) {
			if (file.m_slot.empty())
				return {};
			const auto combined = key.substr(3, key.find('_', 3) - 3);
			s_identity result;
			if (file.packaged()) {
				explicit_identity(result, fs::path(from_utf8(file.m_mesh.m_path)).parent_path(), combined);
				check(!result.m_hero.empty(), "Expected Hero/<hero>/<variant> in the package.");
				return result;
			}
			const auto& path = file.m_cooked.empty() ? file.m_source : file.m_cooked;
			explicit_identity(result, path.parent_path(), combined);
			explicit_identity(result, fs::path(from_utf8(part.m_asset_path)).parent_path(), combined);
			if (!result.m_hero.empty())
				return result;
			constexpr std::string_view suffix = "default";
			if (combined.ends_with(suffix) && word(combined.substr(0, combined.size() - suffix.size())))
				return { file.m_stem.substr(3, combined.size() - suffix.size()), "Default" };
			check(file.m_cooked.empty(), "For a non-default mesh, specify Hero/<hero>/<variant> to identify the hero.");
			return {};
		}

		void set_outfits(s_inspection& info, const std::map<std::string, std::string>& outfits) {
			if (outfits.empty())
				return;
			const auto first = outfits.contains("default") ? outfits.find("default") : outfits.begin();
			info.m_outfit_id = first->first;
			info.m_outfit = first->second;
			if (outfits.size() == 1) {
				for (auto& part : info.m_parts)
					part.m_outfit = info.m_outfit;
				return;
			}
			s_variant variant{ "Outfit", { info.m_outfit } };
			for (const auto& [id, name] : outfits)
				if (id != info.m_outfit_id)
					variant.m_options.push_back(name);
			info.m_variants.push_back(std::move(variant));
		}

		struct s_outfit_preview {
			std::vector<s_figure_shape> m_shapes;
			std::vector<s_problem> m_missing;

			void unavailable(const std::string& slot, const std::string& why) {
				auto problem = message("No LOD0 preview for " + slot + ": " + why, false);
				problem.m_subject = slot;
				m_missing.push_back(std::move(problem));
			}
		};

		struct s_model {
			s_inspection m_info;
			std::map<std::string, s_outfit_preview> m_previews;
		};

		s_model load(const fs::path& mod, const fs::path& game, bool preview, std::stop_token cancel) {
			check_stop(cancel);
			const auto selected = local_path(mod);
			auto files = inputs(selected, cancel);
			s_model model;
			auto& info = model.m_info;
			info.m_name = to_text(fs::is_directory(selected) ? selected.filename() : selected.stem());
			std::string combined;
			for (auto& [key, file] : files) {
				file.m_slot = slot_name(key);
				check(!file.m_slot.empty() || (files.size() == 1 && !file.m_source.empty() && file.m_cooked.empty()), "Expected SK_<Hero><Variant>_{C|U}_<Part><NN> or a single GLB or FBX.");
				if (!file.m_slot.empty() && !file.packaged()) {
					const auto token = key.substr(3, key.find('_', 3) - 3);
					check(combined.empty() || combined == token, "Select parts for one hero and one variant.");
					combined = token;
				}
			}
			check_stop(cancel);
			const auto assets = references(files, game, info.m_problems, cancel);
			size_t vertices = 0, indices = 0, shape_count = 0;
			bool cooked = false, companion = false;
			std::map<std::string, std::string> outfits;
			for (const auto& [key, file] : files) {
				check_stop(cancel);
				s_inspected_part part;
				part.m_name = file.m_slot.empty() ? "source" : file.m_slot;
				s_rig source;
				std::vector<std::string> skeletons;
				bool external = false;
				if (file.packaged() || !file.m_cooked.empty()) {
					auto package = cooked_part(file, key);
					external = package.m_external_bulk;
					if (external && (!preview || !file.m_source.empty()))
						info.m_problems.push_back(message("A cooked mesh uses external bulk data. Only package metadata was read.", false));
					part.m_asset_path = std::move(package.m_package);
					part.m_materials = std::move(package.m_materials);
					skeletons = std::move(package.m_skeletons);
					if (skeletons.size() == 1)
						part.m_skeleton = skeletons.front();
					// Never substitute the cooked hierarchy for an unskinned preview companion.
					if (file.m_source.empty())
						source = std::move(package.m_rig);
					cooked = true;
					companion = companion || !file.m_source.empty();
				}
				const auto* target = match(part, key, assets, info.m_problems, cancel);
				const auto identity = describe(key, file, part);
				if (!identity.m_hero.empty()) {
					if (info.m_character_id.empty()) {
						info.m_character = identity.m_hero;
						info.m_character_id = lower_case(identity.m_hero);
					}
					check(info.m_character_id == lower_case(identity.m_hero), "Select parts for one hero.");
					part.m_outfit = outfits.try_emplace(lower_case(identity.m_outfit), identity.m_outfit).first->second;
					check(file.packaged() || outfits.size() == 1, "Select parts for one hero and one variant.");
				}
				check(std::ranges::none_of(info.m_parts, [&](const auto& other) {
					return other.m_name == part.m_name && (!file.packaged() || other.m_outfit == part.m_outfit);
				}), "Duplicate model slot. Select just one source for each part.");
				std::vector<s_figure_shape> shapes;
				if (!file.m_source.empty())
					shapes = read_geometry(file.m_source, cancel, preview ? nullptr : &source);
				if (target) {
					const auto comparison = compare_rigs(source, target->m_rig, skeletons, target->m_skeletons);
					part.m_rig = comparison.m_match;
					if (!comparison.m_warning.empty())
						info.m_problems.push_back(message(part.m_name + ": " + std::string(comparison.m_warning), false));
				} else if (skeletons.size() > 1) {
					info.m_problems.push_back(message(part.m_name + ": Multiple skeleton references. Check which skeleton the mesh uses.", false));
				}
				part.m_bones = static_cast<uint32_t>(source.m_bones.size());
				part.m_material_slots = std::move(source.m_slots);
				auto* outfit = preview ? &model.m_previews[file.packaged() ? part.m_outfit : std::string()] : nullptr;
				info.m_parts.push_back(std::move(part));
				if (file.m_source.empty()) {
					if (!outfit)
						continue;
					if (external) {
						outfit->unavailable(file.m_slot, "external bulk data");
						continue;
					}
					const auto error = guarded([&] {
						shapes = file.packaged() ? read_cooked_geometry(file.m_mesh.m_bytes, cancel) : read_cooked_geometry(file.m_cooked, cancel);
					});
					check_stop(cancel);
					if (error || shapes.empty()) {
						const auto why = error ? error->m_detail : "no inline geometry";
						outfit->unavailable(file.m_slot, why);
						continue;
					}
				}
				check_stop(cancel);
				check(!shapes.empty(), "No usable preview geometry was found.");
				for (auto& shape : shapes) {
					vertices += shape.m_positions.size();
					for (const auto& piece : shape.m_pieces)
						indices += piece.m_indices.size();
					check(vertices <= 1'048'576 && indices <= 3'145'728 && ++shape_count <= 1024, "The combined geometry is too large for preview.");
					if (outfit)
						outfit->m_shapes.push_back(std::move(shape));
				}
			}
			check_stop(cancel);
			set_outfits(info, outfits);
			if (!preview && info.m_character_id.empty())
				info.m_problems.push_back(message("No hero could be identified. The source geometry can still be previewed.", false));
			if (!preview && std::ranges::any_of(info.m_parts, [](const auto& p) { return !p.m_matched; }))
				info.m_problems.push_back(message("Some parts have no confirmed Silver Palace reference. Check the mesh names and the selected installation.", false));
			if (cooked && !preview)
				info.m_problems.push_back(message("Cooked mesh metadata does not guarantee a preview. Only supported inline LOD0 geometry can be drawn.", false));
			if (companion)
				info.m_problems.push_back(message("Preview and rig inspection use the same-name GLB or FBX instead of the cooked geometry.", false));
			info.m_problems.push_back(message("Offline preview only. Rig checks cover bone names and parents, not bind poses, skin weights or mount compatibility. Conversion is disabled.", false));
			return model;
		}

		class c_source final : public c_preview_source {
		public:
			explicit c_source(const fs::path& mod) : m_mod(mod) {}

			s_preview draw(std::span<const uint32_t> options, uint32_t size, std::stop_token cancel) override {
				return draw(options, size, 0.f, 0.f, cancel);
			}

			s_preview draw(std::span<const uint32_t> options, uint32_t size, float yaw, float pitch, std::stop_token cancel) override {
				s_preview result;
				try {
					const auto error = guarded([&] {
						check_stop(cancel);
						check(options.size() <= 1 && std::isfinite(yaw) && std::isfinite(pitch), "Invalid Silver Palace preview options.");
						// only inspection needs the catalog; keep the geometry for every angle
						if (!m_model || std::ranges::all_of(m_model->m_previews, [](const auto& item) { return item.second.m_shapes.empty(); }))
							m_model = load(m_mod, {}, true, cancel);
						const auto& variants = m_model->m_info.m_variants;
						auto selected = m_model->m_previews.begin();
						if (variants.empty()) {
							check(options.empty(), "Invalid Silver Palace preview options.");
						} else {
							const auto& outfit = variants.front();
							const auto index = options.empty() ? outfit.m_default : options.front();
							check(index < outfit.m_options.size(), "Invalid Silver Palace preview options.");
							selected = m_model->m_previews.find(outfit.m_options[index]);
						}
						check(selected != m_model->m_previews.end(), "Invalid Silver Palace preview options.");
						const auto& missing = selected->second.m_missing;
						result.m_problems = missing;
						const auto& common = m_model->m_info.m_problems;
						result.m_problems.insert(result.m_problems.end(), common.begin(), common.end());
						check(!selected->second.m_shapes.empty(), "No supported inline LOD0 geometry. Select a GLB or FBX, or a folder with a same-name companion.");
						std::vector<const s_figure_shape*> shapes;
						for (const auto& shape : selected->second.m_shapes)
							shapes.push_back(&shape);
						const auto image = draw_shapes(shapes, std::clamp(size, 16u, 1024u), yaw, pitch);
						check_stop(cancel);
						check(std::ranges::any_of(image.m_pixels, [](const auto& pixel) { return pixel[3] != 0; }), "No triangles are visible at this angle.");
						result.m_width = image.m_width;
						result.m_height = image.m_height;
						result.m_rgba.resize(4 * image.m_pixels.size());
						std::memcpy(result.m_rgba.data(), image.m_pixels.data(), result.m_rgba.size());
						if (!missing.empty()) {
							const auto more = missing.size() == 1 ? "" : " and " + std::to_string(missing.size() - 1) + " more";
							result.m_partial_warning = "Partial preview: " + missing.front().m_subject + more + " unavailable.";
						}
					});
					if (error)
						result.m_problems.insert(result.m_problems.begin(), failure(*error));
				} catch (const s_cancelled&) {
					return {};
				}
				if (cancel.stop_requested())
					return {};
				return result;
			}

		private:
			fs::path m_mod;
			std::optional<s_model> m_model;
		};
	}

	s_inspection inspect(const fs::path& mod, const fs::path& game, std::stop_token cancel) {
		s_inspection result;
		try {
			if (auto error = guarded([&] { result = load(mod, game, false, cancel).m_info; }))
				result.m_problems.push_back(failure(std::move(*error)));
		} catch (const s_cancelled&) {
			return {};
		}
		if (cancel.stop_requested())
			return {};
		return result;
	}

	std::unique_ptr<c_preview_source> open_preview(const fs::path& mod, const fs::path&) {
		return std::make_unique<c_source>(mod);
	}
}
