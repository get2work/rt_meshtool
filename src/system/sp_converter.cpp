// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/sp/sp.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <set>

#include "core/build/guard.h"
#include "core/build/output.h"
#include "core/build/saved_preview.h"
#include "core/game/hash.h"
#include "core/game/input_file.h"
#include "core/image/card.h"
#include "core/image/parallel.h"
#include "core/image/texture.h"
#include "core/manifest.h"
#include "core/mod/ini.h"
#include "core/mod/mod_files.h"
#include "core/sp/catalog.h"
#include "core/sp/cooked_geometry.h"
#include "core/sp/geometry.h"
#include "core/sp/model_body.h"
#include "core/sp/model_source.h"
#include "core/sp/pack_container.h"
#include "core/sp/pack_model.h"
#include "core/sp/pack_texture.h"
#include "core/sp/packages.h"
#include "core/sp/rig.h"
#include "core/sp/wearer.h"
#include "core/version.h"
#include "system/files.h"
#include "system/game_folder.h"
#include "system/scripts_folder.h"
#include "system/sp_fit.h"
#include "system/sp_preview.h"
#include "system/sp_target.h"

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

		// one .utoc and what belongs to it, a mod as the game takes it
		struct s_container {
			fs::path m_toc;
			uint32_t m_partitions = 0;
			bool m_pak = false;
			uint64_t m_bytes = 0;
		};

		// all packed files of the folders below the chosen one
		class c_containers {
		public:
			void add(const fs::path& path, uint64_t bytes) { m_files.push_back({ path, lower_case(to_text(path.stem())), lower_case(to_text(path.extension())), bytes }); }
			bool empty() const { return m_files.empty(); }

			std::vector<s_container> sets() const {
				std::vector<s_container> result;
				std::set<fs::path> used;
				for (const auto& toc : m_files) {
					if (toc.m_ending != ".utoc")
						continue;
					check(result.size() < 64, "Select at most 64 .utoc/.ucas sets.");
					s_container set{ toc.m_path, 0, false, toc.m_bytes };
					used.insert(toc.m_path);
					const auto take = [&](const std::string& stem, const char* ending) {
						for (const auto& file : m_files)
							if (file.m_stem == stem && file.m_ending == ending && file.m_path.parent_path() == toc.m_path.parent_path()) {
								set.m_bytes += file.m_bytes;
								return used.insert(file.m_path).second;
							}
						return false;
					};
					while (take(toc.m_stem + (set.m_partitions ? "_s" + std::to_string(set.m_partitions) : ""), ".ucas"))
						++set.m_partitions;
					check(set.m_partitions, "The .utoc needs a matching .ucas file.");
					set.m_pak = take(toc.m_stem, ".pak");
					result.push_back(std::move(set));
				}
				check(!result.empty(), "Select a folder with a .utoc and its matching .ucas file.");
				check(used.size() == m_files.size(), "Every .ucas and .pak needs the .utoc of the same name beside it.");
				std::ranges::sort(result, {}, &s_container::m_toc);
				return result;
			}

		private:
			struct s_file {
				fs::path m_path;
				std::string m_stem, m_ending;
				uint64_t m_bytes = 0;
			};
			std::vector<s_file> m_files;
		};

		bool is_packed(const fs::path& path) {
			const auto ending = lower_case(to_text(path.extension()));
			return ending == ".utoc" || ending == ".ucas" || ending == ".pak";
		}

		struct s_inputs {
			std::map<std::string, s_input> m_files;
			std::vector<s_container> m_sets; // several: m_files is empty, one of them has to be chosen
		};

		// the name that all files of one set share, without the number of a partition
		std::string set_name(const fs::path& path) {
			auto stem = lower_case(to_text(path.stem()));
			if (lower_case(to_text(path.extension())) != ".ucas")
				return stem;
			const auto at = stem.rfind("_s");
			if (at == stem.npos || at + 2 == stem.size() || stem.find_first_not_of("01234" "56789", at + 2) != stem.npos)
				return stem;
			auto toc = path.parent_path() / from_utf8(stem.substr(0, at));
			toc += L".utoc";
			return GetFileAttributesW(toc.c_str()) == INVALID_FILE_ATTRIBUTES ? stem : stem.substr(0, at);
		}

		// together: several sets are read as one mod, as long as no two of them bring the same mesh
		s_inputs inputs(const fs::path& selected, std::stop_token cancel, bool together = false) {
			s_inputs result;
			auto& files = result.m_files;
			c_containers containers;
			uintmax_t remaining = mod_files::largest_file, packed = uintmax_t{ 4 } << 30; // of a packed mod only parts are read
			const auto add = [&](const fs::path& path) {
				check(fs::is_regular_file(path) && fs::hard_link_count(path) == 1, "Choose local files without hard links.");
				const auto ext = lower_case(to_text(path.extension()));
				if (ext == ".json" || ext == ".txt" || ext == ".md" || ext == ".png" || ext == ".jpg" || ext == ".jpeg" ||
					(ext.empty() && lower_case(to_text(path.filename())) == "readme"))
					return;
				const auto size = fs::file_size(path);
				if (is_packed(path)) {
					check(size && size <= packed, "Packed mods must be nonempty and total at most 4 GB.");
					packed -= size;
					containers.add(path, size);
					return;
				}
				check(size && size <= remaining, "Model files must be nonempty and total at most 512 MB.");
				remaining -= size;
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
			if (!fs::is_directory(selected) && is_packed(selected)) {
				// one file of a set stands for all of it
				const auto wanted = set_name(selected);
				size_t entries = 0;
				for (const auto& entry : fs::directory_iterator(selected.parent_path())) {
					check_stop(cancel);
					check(++entries <= 4096, "Choose a smaller model folder.");
					if (!is_packed(entry.path()) || set_name(entry.path()) != wanted)
						continue;
					check_entry(entry.path());
					add(entry.path());
				}
			} else if (!fs::is_directory(selected)) {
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
			if (!containers.empty()) {
				check(files.empty(), "Select a packaged mod or loose meshes, not both.");
				result.m_sets = containers.sets();
				if (result.m_sets.size() > 1 && !together)
					return result;
				for (const auto& set : result.m_sets) {
					for (auto& mesh : read_mod_meshes(set.m_toc, cancel, set.m_partitions)) {
						check_stop(cancel);
						const auto stem = to_text(fs::path(from_utf8(mesh.m_path)).stem());
						auto& file = files[lower_case(stem)];
						check(files.size() <= 64, "Select at most 64 model parts.");
						if (file.packaged() && result.m_sets.size() > 1) { // one or the other, so one has to be chosen
							files.clear();
							return result;
						}
						check(!file.packaged(), "Two files compete for the same mesh part.");
						file.m_stem = stem;
						file.m_mesh = std::move(mesh);
					}
				}
				check_stop(cancel);
				return result; // without a mesh it changes only materials or pictures
			}
			check(!files.empty(), "No GLB, FBX or cooked Silver Palace mesh was found.", problem_kind::no_mod);
			return result;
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
			std::map<std::string, size_t> counts; // dozens of archives can have the same
			for (const auto& warning : warnings)
				++counts[warning];
			for (const auto& [text, count] : counts)
				problems.push_back(message(count == 1 ? text : text + " (" + std::to_string(count) + " times)", false));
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
			std::vector<std::string> m_materials; // package for each shape, empty: none
			std::vector<s_problem> m_missing;
			std::string m_wearer;                 // whose parts of the game are added
			std::set<std::string> m_own;          // parts that are not taken from the game, like "body01"
			std::optional<s_dressed> m_dressed;   // what is drawn. only one outfit at a time has it, the pictures are large

			void unavailable(const std::string& slot, const std::string& why) {
				auto problem = message("No LOD0 preview for " + slot + ": " + why, false);
				problem.m_subject = slot;
				m_missing.push_back(std::move(problem));
			}
		};

		// "Hero, Outfit: body, hat" for a set of packed files
		std::string replaced_by(const std::vector<std::string>& files) {
			constexpr std::string_view heroes = "SilverPalace/Content/ArtRes/CharRes/Hero/";
			std::set<std::string> owners, pieces;
			bool looks = false;
			for (const auto& file : files) {
				if (!lower_case(file).starts_with(lower_case(heroes)))
					continue;
				const std::string_view rest = std::string_view(file).substr(heroes.size());
				const auto hero = rest.find('/'), outfit = hero == rest.npos ? hero : rest.find('/', hero + 1);
				if (outfit == rest.npos)
					continue;
				owners.insert(std::string(rest.substr(0, hero)) + ", " + std::string(rest.substr(hero + 1, outfit - hero - 1)));
				const auto leaf = lower_case(file.substr(file.rfind('/') + 1));
				auto slot = leaf.ends_with(".uasset") ? slot_name(leaf.substr(0, leaf.size() - 7)) : std::string();
				if (slot.empty()) {
					looks = true;
					continue;
				}
				slot.erase(0, slot.find('_') + 1);
				slot.erase(slot.find_last_not_of("01234" "56789") + 1);
				pieces.insert(std::move(slot));
			}
			if (pieces.empty() && looks)
				pieces.insert("materials or textures only");
			const auto joined = [](const std::set<std::string>& all, const char* between) {
				std::string text;
				for (const auto& each : all)
					text += (text.empty() ? "" : between) + each;
				return text;
			};
			return owners.empty() ? std::string() : joined(owners, " and ") + ": " + joined(pieces, ", ");
		}

		// outfits whose materials or textures are changed: the name, and the wearer as in wearer_of. only those of one hero
		std::map<std::string, std::string> painted_outfits(const std::vector<fs::path>& containers, std::stop_token cancel) {
			constexpr std::string_view heroes = "SilverPalace/Content/ArtRes/CharRes/Hero/";
			std::map<std::string, std::string> result;
			std::string only;
			for (const auto& toc : containers)
				guarded([&] {
					for (const auto& file : list_mod_files(toc, cancel)) {
						if (!file.starts_with(heroes))
							continue;
						const auto rest = file.substr(heroes.size());
						const auto hero = rest.find('/'), outfit = hero == rest.npos ? hero : rest.find('/', hero + 1);
						if (outfit == rest.npos || !rest.substr(outfit).starts_with("/Role/"))
							continue;
						const auto who = rest.substr(0, hero), name = rest.substr(hero + 1, outfit - hero - 1);
						if (only.empty())
							only = who;
						if (who == only)
							result.emplace(name, "/Game/ArtRes/CharRes/Hero/" + who + "/" + name + "/Role/Meshes/Combat/SK_" + who + name + "_C_");
					}
				});
			check_stop(cancel);
			return result;
		}

		s_finished_set describe(const s_container& set, std::stop_token cancel) {
			s_finished_set result{ to_text(set.m_toc.stem()), set.m_bytes, {} };
			guarded([&] { result.m_replaces = shortened(replaced_by(list_mod_files(set.m_toc, cancel)), 120); }); // what cannot be read has just no description
			check_stop(cancel);
			return result;
		}

		struct s_model {
			s_inspection m_info;
			std::map<std::string, s_outfit_preview> m_previews;
			std::vector<fs::path> m_containers;     // of the mod, the one that wins first
			std::optional<s_model_source> m_source; // of a file that can be converted, only for its preview
		};

		bool is_body(const s_input& file) { return file.m_slot.empty() || lower_case(file.m_stem) == lower_case(body_package.substr(body_package.rfind('/') + 1)); }

		// why these files are nothing to convert, whatever is in them
		std::string objection(const s_inputs& chosen) {
			if (!chosen.m_sets.empty())
				return std::string(finished_text);
			const auto& files = chosen.m_files;
			const auto& file = files.begin()->second;
			if (files.size() != 1 || !file.m_cooked.empty() || lower_case(to_text(file.m_source.extension())) != ".glb")
				return "Only a single rigged .glb can be converted for Silver Palace. Other files can be inspected and previewed.";
			if (!is_body(file))
				return "Only Susan's default body can be replaced so far. Give the .glb another name if it should take her place.";
			return {};
		}

		// the body, then the samples of dress_body
		std::vector<byte_buffer> shipped_packages(const fs::path& game, std::stop_token cancel) {
			std::vector<std::string> wanted{ std::string(body_package) };
			wanted.insert(wanted.end(), sample_packages().begin(), sample_packages().end());
			auto shipped = read_packages(local_path(game), wanted, cancel);
			check_stop(cancel);
			return shipped;
		}

		/*
		* @param game - can be empty or without readable archives: then the file alone is checked, and a note says so if there is a game.
		* @brief Why converting would refuse this model. Nothing is built.
		*/
		std::optional<s_problem> objection(const s_model_source& source, const fs::path& game, std::vector<s_problem>& notes, std::stop_token cancel) {
			std::vector<byte_buffer> shipped;
			if (!game.empty()) {
				const auto error = guarded([&] {
					const auto installed = read_game(local_path(game));
					check(installed && installed->m_id == game_id::silver_palace, "The selected folder is not a Silver Palace installation.", problem_kind::game_unknown);
					shipped = shipped_packages(installed->m_folder, cancel);
				});
				if (error)
					notes.push_back(message("Not compared with the game's body yet: " + (error->m_text.empty() ? error->m_detail : error->m_text), false));
			}
			return guarded([&] { // the pictures were checked while reading the file
				s_body_report report;
				check_body(source, shipped.empty() ? byte_view{} : byte_view(shipped.front()), cancel, &report);
				if (!shipped.empty())
					check_dress(source, report, std::span(shipped).subspan(1), cancel);
			});
		}

		// the options of somebody who wants to say more than the file does
		fs::path options_of(const fs::path& glb) {
			auto options = glb;
			options.replace_extension(L".json");
			std::error_code error;
			if (!fs::exists(fs::symlink_status(options, error)))
				return {};
			check_entry(options);
			return options;
		}

		void wear(s_figure_shape& shape, const s_look& look) {
			for (auto& piece : shape.m_pieces) {
				piece.m_picture = look.m_color.get();
				piece.m_surface = look.m_surface;
			}
		}

		std::vector<s_look> looks_of(const s_model_source& source, std::stop_token cancel) {
			std::vector<s_look> looks(source.m_materials.size());
			in_parallel(looks.size(), 0, cancel, [&](size_t i) { looks[i] = look_of(source.m_materials[i]); });
			check_stop(cancel);
			return looks;
		}

		std::vector<s_figure_shape> shapes_of(const s_model_source& source, std::stop_token cancel) {
			std::vector<s_figure_shape> shapes;
			for (const auto& part : source.m_parts) {
				check_stop(cancel);
				auto& shape = shapes.emplace_back();
				const auto single = [](const vec3& v) { return std::array{ static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2]) }; };
				for (const auto& each : part.m_positions)
					shape.m_positions.push_back(single(each));
				for (const auto& each : part.m_normals)
					shape.m_normals.push_back(single(each));
				if (!part.m_uvs.empty())
					for (const auto& each : part.m_uvs.front())
						shape.m_uvs.push_back({ static_cast<float>(each[0]), static_cast<float>(each[1]) });
				auto& piece = shape.m_pieces.emplace_back();
				for (const auto& face : part.m_triangles)
					piece.m_indices.insert(piece.m_indices.end(), face.begin(), face.end());
			}
			return shapes;
		}

		// the file as it is, in its own pose
		s_dressed undressed(const s_model_source& source, std::stop_token cancel) {
			s_dressed result{ shapes_of(source, cancel), looks_of(source, cancel) };
			for (size_t i = 0; i < result.m_shapes.size(); ++i) {
				wear(result.m_shapes[i], result.m_looks.at(source.m_parts[i].m_material));
				result.m_shapes[i].m_pieces.at(0).m_surface->m_one_sided = false; // many tools do not care
			}
			return result;
		}

		/*
		* @param body - the finished package, so that what is wrong in it shows.
		* @brief A converted model on its character, with her own head and hair from the game.
		*/
		s_dressed dressed_body(byte_view body, const s_model_source& source, const s_body_report& report, const c_packages& packages, std::stop_token cancel) {
			std::vector<uint32_t> slots;
			auto shapes = read_cooked_geometry(body, cancel, &slots);
			auto looks = looks_of(source, cancel);
			auto result = dress({}, {}, wearer_of(body_package), { "body01" }, packages, cancel);
			for (size_t i = 0; i < shapes.size(); ++i) {
				if (const auto material = report.m_slots.at(slots.at(i)).m_material)
					wear(shapes[i], looks.at(*material));
				result.m_shapes.push_back(std::move(shapes[i]));
			}
			std::ranges::move(looks, std::back_inserter(result.m_looks));
			return result;
		}

		// the installation's folder with its archives. empty: there is none that can be used
		fs::path archives_of(const fs::path& game) {
			fs::path result;
			if (!game.empty())
				guarded([&] {
					const auto installed = read_game(local_path(game));
					if (installed && installed->m_id == game_id::silver_palace)
						result = local_path(installed->m_folder);
				});
			return result;
		}

		std::string listed(const std::vector<std::string>& names) {
			std::string text;
			for (size_t i = 0; i < names.size(); ++i)
				text += (i == 0 ? "" : i + 1 == names.size() ? " and " : ", ") + names[i];
			return text;
		}

		// scenes have meshes of their own, next to those of the game itself
		std::string worn_in_combat(std::string package) {
			for (const auto& [scene, combat] : { std::pair{ "/Show/", "/Combat/" }, std::pair{ "_U_", "_C_" } })
				if (const auto at = package.rfind(scene); at != package.npos)
					package.replace(at, std::string_view(scene).size(), combat);
			return package;
		}

		s_model load(const fs::path& mod, const fs::path& game, bool preview, std::stop_token cancel) {
			check_stop(cancel);
			const auto selected = local_path(mod);
			auto chosen = inputs(selected, cancel, preview);
			auto& files = chosen.m_files;
			s_model model;
			// the last in the order of their names wins
			for (const auto& set : chosen.m_sets)
				model.m_containers.push_back(set.m_toc);
			std::ranges::sort(model.m_containers, std::greater{}, [](const fs::path& toc) { return lower_case(to_text(toc.filename())); });
			auto& info = model.m_info;
			for (const auto& set : chosen.m_sets)
				if (!preview)
					info.m_finished.push_back(describe(set, cancel));
			if (chosen.m_sets.size() > 1 && preview && files.empty()) {
				info.m_problems.push_back(message("These sets cannot be shown together. Choose one of them.", false));
				return model;
			}
			if (chosen.m_sets.size() > 1 && !preview) {
				for (const auto& set : chosen.m_sets)
					info.m_mods.push_back(set.m_toc);
				info.m_preview_only = finished_text;
				info.m_problems.push_back(message(std::string(finished_text), false));
				return model;
			}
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
			const auto unfit = objection(chosen);
			size_t vertices = 0, indices = 0, shape_count = 0;
			bool cooked = false, companion = false, whole_model = false;
			std::map<std::string, std::string> outfits;
			for (const auto& [key, file] : files) {
				check_stop(cancel);
				s_inspected_part part;
				part.m_name = file.m_slot.empty() ? "source" : file.m_slot;
				s_rig source;
				std::vector<std::string> skeletons;
				std::string wearer;
				bool external = false;
				if (file.packaged() || !file.m_cooked.empty()) {
					auto package = cooked_part(file, key);
					external = package.m_external_bulk;
					if (external && (!preview || !file.m_source.empty()))
						info.m_problems.push_back(message("A cooked mesh uses external bulk data. Only package metadata was read.", false));
					part.m_asset_path = std::move(package.m_package);
					wearer = wearer_of(worn_in_combat(part.m_asset_path));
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
				std::vector<std::string> materials;
				if (!file.m_source.empty()) {
					// one that can be converted is shown with its textures, and by the same rules as it is converted
					std::optional<s_model_source> whole;
					std::optional<s_problem> why_not, error;
					if (unfit.empty())
						why_not = guarded([&] { whole = read_model_source(file.m_source, options_of(file.m_source), cancel, preview ? SIZE_MAX : body_slots); });
					if (!whole || !preview)
						error = guarded([&] { shapes = read_geometry(file.m_source, cancel, preview ? nullptr : &source); });
					if (error && !whole)
						throw s_refused{ why_not ? *why_not : *error }; // as converting would say it
					if (whole) {
						if (!preview)
							why_not = objection(*whole, game, info.m_problems, cancel);
						info.m_convertible = !preview && !why_not;
						whole_model = true;
						if (error)
							for (const auto& bone : whole->m_bones)
								source.m_bones.push_back({ bone.m_name, bone.m_parent });
						if (source.m_slots.empty())
							for (const auto& material : whole->m_materials)
								source.m_slots.push_back(material.m_name);
						for (const auto& note : whole->m_notes)
							info.m_problems.push_back(message(note, false));
						if (preview || error)
							shapes = shapes_of(*whole, cancel);
						if (info.m_character_id.empty()) {
							info.m_character = "Susan";
							info.m_character_id = "susan";
							outfits.emplace("default", "Default");
						}
						if (preview)
							model.m_source = std::move(whole);
					}
					if (why_not) {
						info.m_preview_only = why_not->m_text.empty() ? why_not->m_detail : why_not->m_text;
						info.m_problems.push_back(message("This model can be previewed but not converted: " + info.m_preview_only, false));
					}
				}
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
					// the same part for scenes and for the game itself: one is enough
					const auto piece = file.m_slot.substr(2);
					if (!outfit->m_own.insert(piece).second)
						continue;
					// worn without the hat, so never together with the usual one
					if (piece == "hair02" && (!outfit->m_own.insert("hair01").second || !outfit->m_own.insert("hat01").second))
						continue;
					if (!wearer.empty())
						outfit->m_wearer = wearer;
					if (external) {
						outfit->unavailable(file.m_slot, "external bulk data");
						continue;
					}
					const auto error = guarded([&] {
						s_problem problem;
						const auto& path = file.m_cooked;
						const auto loose = file.packaged() ? std::nullopt : mod_files::read(path.parent_path(), path.filename(), mod_files::largest_file, problem);
						if (!file.packaged() && !loose)
							throw s_refused{ problem };
						auto made = read_cooked_model(file.packaged() ? byte_view(file.m_mesh.m_bytes) : byte_view(*loose), cancel);
						shapes = std::move(made.m_shapes);
						materials = std::move(made.m_materials);
					});
					check_stop(cancel);
					if (error) {
						outfit->unavailable(file.m_slot, error->m_detail);
						continue;
					}
					if (shapes.empty()) // its author takes this part away
						continue;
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
				if (outfit) {
					materials.resize(shapes.size());
					std::ranges::move(materials, std::back_inserter(outfit->m_materials));
				}
			}
			check_stop(cancel);
			if (files.empty()) {
				info.m_problems.push_back(message("This set has no mesh: it changes only materials or textures.", false));
				if (!preview)
					info.m_parts.push_back({ "materials or textures" });
				for (const auto& [name, wearer] : painted_outfits(model.m_containers, cancel)) {
					outfits.emplace(lower_case(name), name);
					model.m_previews[name].m_wearer = wearer;
				}
			}
			set_outfits(info, outfits);
			if (!preview && info.m_character_id.empty() && !files.empty())
				info.m_problems.push_back(message("No hero could be identified. The source geometry can still be previewed.", false));
			if (!preview && !info.m_convertible && !files.empty() && std::ranges::any_of(info.m_parts, [](const auto& p) { return !p.m_matched; }))
				info.m_problems.push_back(message("Some parts have no confirmed Silver Palace reference. Check the mesh names and the selected installation.", false));
			if (cooked && !preview)
				info.m_problems.push_back(message("Cooked mesh metadata does not guarantee a preview. Only supported inline LOD0 geometry can be drawn.", false));
			if (companion)
				info.m_problems.push_back(message("Preview and rig inspection use the same-name GLB or FBX instead of the cooked geometry.", false));
			if (info.m_preview_only.empty())
				info.m_preview_only = unfit;
			if (!preview && !unfit.empty())
				info.m_problems.push_back(message(chosen.m_sets.empty() ? "This can be inspected but not converted: " + unfit : unfit, false));
			if (info.m_convertible)
				info.m_problems.push_back(message("Conversion creates a replacement for Susan's default body with her own face and hair. The game does not load added models yet.", false));
			else if (!whole_model)
				info.m_problems.push_back(message("Offline preview only. Rig checks cover bone names and parents, not bind poses, skin weights or mount compatibility.", false));
			return model;
		}

		byte_buffer save_figure(s_dressed dressed, std::stop_token cancel, byte_buffer* card = nullptr) {
			std::vector<const s_figure_shape*> drawn;
			for (const auto& shape : dressed.m_shapes)
				drawn.push_back(&shape);
			if (card)
				*card = write_png(draw_shapes(drawn, card_side));
			check_stop(cancel);
			auto data = encode_preview(drawn, cancel);
			check_stop(cancel);
			if (data.empty()) {
				// keep every mesh when the full outfit's pictures exceed the saved pixel budget
				std::map<const s_image*, s_image> reduced;
				const auto shrink = [&](const s_image*& picture, bool color) {
					if (!picture || (std::max)(picture->m_width, picture->m_height) <= 256)
						return;
					auto [it, added] = reduced.try_emplace(picture);
					if (added) {
						auto& reduced_picture = it->second;
						do {
							check_stop(cancel);
							reduced_picture = halved(*picture, color);
							picture = &reduced_picture;
						} while ((std::max)(reduced_picture.m_width, reduced_picture.m_height) > 256);
					}
					picture = &it->second;
				};
				for (auto& shape : dressed.m_shapes)
					for (auto& piece : shape.m_pieces) {
						shrink(piece.m_picture, true);
						if (piece.m_surface)
							shrink(piece.m_surface->m_normal, false);
					}
				if (!reduced.empty())
					data = encode_preview(drawn, cancel);
			}
			if (data.empty() || !preview_drawable(data, cancel))
				return {};
			return data;
		}

		class c_source final : public c_preview_source {
		public:
			c_source(const fs::path& mod, const fs::path& game) : m_mod(mod), m_game(game) {}

			s_preview draw(std::span<const uint32_t> options, uint32_t size, std::stop_token cancel) override {
				return draw(options, size, 0.f, 0.f, cancel);
			}

			s_preview draw(std::span<const uint32_t> options, uint32_t size, float yaw, float pitch, std::stop_token cancel) override {
				return with_scene(options, yaw, pitch, cancel, [&](const auto& shapes, s_preview& result) {
					const auto image = draw_shapes(shapes, std::clamp(size, 16u, 1024u), yaw, pitch);
					check_stop(cancel);
					check(std::ranges::any_of(image.m_pixels, [](const auto& pixel) { return pixel[3] != 0; }), "No triangles are visible at this angle.");
					result.m_width = image.m_width;
					result.m_height = image.m_height;
					result.m_rgba.resize(4 * image.m_pixels.size());
					std::memcpy(result.m_rgba.data(), image.m_pixels.data(), result.m_rgba.size());
				});
			}

			std::shared_ptr<const s_saved_figure> figure(std::span<const uint32_t> options, std::stop_token cancel, s_preview& report) override {
				std::shared_ptr<const s_saved_figure> scene;
				report = with_scene(options, 0.f, 0.f, cancel, [&](const auto& shapes, s_preview&) {
					if (!m_scene)
						m_scene = snapshot_figure(shapes, cancel);
					scene = m_scene;
				});
				return cancel.stop_requested() ? nullptr : scene;
			}

		private:
			s_preview with_scene(std::span<const uint32_t> options, float yaw, float pitch, std::stop_token cancel, auto&& use) {
				s_preview result;
				try {
					const auto error = guarded([&] {
						check_stop(cancel);
						check(options.size() <= 1 && std::isfinite(yaw) && std::isfinite(pitch), "Invalid Silver Palace preview options.");
						// only inspection needs the catalog; keep the geometry for every angle
						if (!m_model || std::ranges::all_of(m_model->m_previews, [](const auto& item) { return item.second.m_shapes.empty() && !item.second.m_dressed; }))
							m_model = load(m_mod, {}, true, cancel);
						const auto& variants = m_model->m_info.m_variants;
						check(!m_model->m_previews.empty(), m_model->m_info.m_problems.empty() ? "Choose one of the sets first." : m_model->m_info.m_problems.front().m_text.c_str());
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
						auto& outfit = selected->second;
						const auto& missing = outfit.m_missing;
						result.m_problems = missing;
						const auto& common = m_model->m_info.m_problems;
						result.m_problems.insert(result.m_problems.end(), common.begin(), common.end());
						check(!outfit.m_shapes.empty() || (missing.empty() && !outfit.m_wearer.empty()), "No supported inline LOD0 geometry. Select a GLB or FBX, or a folder with a same-name companion.");
						if (!outfit.m_dressed) {
							m_scene.reset();
							for (auto& [name, other] : m_model->m_previews)
								other.m_dressed.reset();
							outfit.m_dressed = prepared(outfit, cancel);
						}
						check(!outfit.m_dressed->m_shapes.empty(), "Only materials or textures are changed, and the game's own model could not be read to show them.");
						std::vector<const s_figure_shape*> shapes;
						for (const auto& shape : outfit.m_dressed->m_shapes)
							shapes.push_back(&shape);
						check_stop(cancel);
						use(shapes, result);
						if (!missing.empty()) {
							const auto more = missing.size() == 1 ? "" : " and " + std::to_string(missing.size() - 1) + " more";
							result.m_partial_warning = "Partial preview: " + missing.front().m_subject + more + " unavailable.";
						} else {
							result.m_partial_warning = left_out(*outfit.m_dressed);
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

			// the slow part, once for each outfit
			s_dressed prepared(const s_outfit_preview& outfit, std::stop_token cancel) const {
				const auto archives = archives_of(m_game);
				std::optional<c_packages> packages;
				if (guarded([&] { packages.emplace(m_model->m_containers, archives, cancel); }))
					packages.emplace(m_model->m_containers, fs::path(), cancel);
				check_stop(cancel);
				if (!m_model->m_source)
					return dress(outfit.m_shapes, outfit.m_materials, outfit.m_wearer, outfit.m_own, *packages, cancel);

				// as it will stand in the game: on her skeleton, with her head
				auto source = *m_model->m_source;
				source.m_options.m_lods = { 1. };
				std::optional<s_dressed> result;
				guarded([&] {
					s_body_report report;
					const auto body = build_body(source, packages->read(body_package, cancel), cancel, &report);
					result = dressed_body(body.m_bytes, source, report, *packages, cancel);
				});
				check_stop(cancel);
				return result ? std::move(*result) : undressed(source, cancel);
			}

			static std::string left_out(const s_dressed& dressed) {
				if (!dressed.m_missing.empty())
					return "Without the " + listed(dressed.m_missing) + (dressed.m_locked ? ": the game's key file is needed." : ": the game's files could not be read.");
				return dressed.m_effects ? "Glowing effects like fire are left out." : "";
			}

			fs::path m_mod, m_game;
			std::optional<s_model> m_model;
			std::shared_ptr<const s_saved_figure> m_scene; // of the one dressed outfit
		};
	}

	byte_buffer preview_from_pack(const fs::path& toc, const fs::path& game, std::stop_token cancel) {
		auto model = load(toc, {}, true, cancel);
		auto found = model.m_previews.find(model.m_info.m_outfit);
		check(model.m_containers.size() == 1 && found != model.m_previews.end(), "This pack has no supported outfit to preview.");
		auto& outfit = found->second;
		check(outfit.m_missing.empty() && (!outfit.m_shapes.empty() || !outfit.m_wearer.empty()), "This pack has no complete supported mesh to preview.");
		const c_packages packages(model.m_containers, game, cancel);
		check_stop(cancel);
		auto dressed = dress(std::move(outfit.m_shapes), std::move(outfit.m_materials), outfit.m_wearer, outfit.m_own, packages, cancel);
		check_stop(cancel);
		check(!dressed.m_shapes.empty() && dressed.m_missing.empty(), "The character's other parts could not be read from the game folder.", problem_kind::game_unreadable);
		auto data = save_figure(std::move(dressed), cancel);
		check_stop(cancel);
		check(!data.empty(), "This model exceeds the limits for a saved 3D preview.");
		return data;
	}

	static s_input convertible_source(const fs::path& mod, std::stop_token cancel) {
		const auto selected = local_path(mod);
		auto chosen = inputs(selected, cancel);
		for (auto& [key, file] : chosen.m_files)
			file.m_slot = slot_name(key);
		const auto unfit = objection(chosen);
		check(unfit.empty(), unfit.c_str());
		return std::move(chosen.m_files.begin()->second);
	}

	// what no other model has: the id of the container and the names of the textures come from it
	static std::string word_of(std::string_view name, const fs::path& glb, std::stop_token cancel) {
		constexpr size_t longest = 32;
		std::string word;
		for (const char c : name.substr(0, longest)) {
			if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
				word += c;
			else if (!word.empty() && word.back() != '_')
				word += '_';
		}
		while (!word.empty() && word.back() == '_')
			word.pop_back();
		byte_buffer all;
		for (const auto& file : { glb, options_of(glb) }) {
			check_stop(cancel);
			if (file.empty())
				continue;
			s_problem problem;
			const auto bytes = mod_files::read(file.parent_path(), file.filename(), mod_files::largest_file, problem);
			if (!bytes)
				throw s_refused{ problem };
			all.insert(all.end(), bytes->begin(), bytes->end());
		}
		return (word.empty() ? "Model" : word) + "_" + sha256(all).substr(0, 8);
	}

	namespace {
		class c_conversion {
		public:
			c_conversion(const s_convert_request& request, const progress_callback& progress, std::stop_token cancel) : m_request(request), m_progress(progress), m_cancel(cancel) {}

			std::vector<s_problem> run() {
				check_stop(m_cancel);
				check(m_request.m_options.empty(), "This model has no options.");
				const auto file = convertible_source(m_request.m_mod, m_cancel);
				check(!m_request.m_game.empty(), "Choose the Silver Palace folder first.", problem_kind::game_unknown);
				const auto game = read_game(local_path(m_request.m_game));
				check(game && game->m_id == game_id::silver_palace, "The selected folder is not a Silver Palace installation.", problem_kind::game_unknown);
				m_fingerprint = build_fingerprint(game->m_version);
				check(!m_fingerprint.empty() && game->m_version == m_request.m_game_version, "The game was updated. Choose its folder again.", problem_kind::game_unreadable);
				check(is_sp_output(m_request.m_output, game->m_folder), "Models can only be written below rt_sp\\assets\\models outside the game.", problem_kind::no_access);

				report(convert_stage::reading_game, 0.f);
				const auto source = read_model_source(file.m_source, options_of(file.m_source), m_cancel, body_slots);
				for (const auto& note : source.m_notes)
					m_warnings.push_back(message(note, false));
				report(convert_stage::reading_game, 0.1f);
				m_game = local_path(game->m_folder);
				const auto shipped = shipped_packages(m_game, m_cancel);

				report(convert_stage::building_model, 0.15f);
				s_body_report made;
				auto body = build_body(source, shipped.front(), m_cancel, &made);
				report(convert_stage::textures, 0.4f);
				const auto word = word_of(m_request.m_name, file.m_source, m_cancel);
				const auto dressed = dress_body(std::move(body), source, made, word, std::span(shipped).subspan(1), m_cancel,
					[&](float part) { report(convert_stage::textures, 0.4f + 0.45f * part); });
				draw(dressed.m_packages.front(), source, made);
				report(convert_stage::saving, 0.92f);
				m_stem = pack_stem(word);
				const auto container = make_container(m_stem, dressed.m_packages, m_cancel);
				check_stop(m_cancel);
				save(container, dressed.m_packages.front(), conversion_dependencies(m_game, shipped, made, dressed, m_cancel));
				m_warnings.push_back(message("The model was saved and checked offline. The game does not load added models yet.", false));
				m_warnings.back().m_note = problem_note::unproven;
				return std::move(m_warnings);
			}

		private:
			void report(convert_stage stage, float fraction) {
				check_stop(m_cancel);
				if (m_progress)
					m_progress({ stage, fraction });
			}

			// from the finished package, not from the user's file: what is wrong in it shows
			void draw(const s_cooked_package& body, const s_model_source& source, const s_body_report& made) {
				report(convert_stage::picture, 0.86f);
				m_preview = save_figure(dressed_body(body.m_bytes, source, made, c_packages({}, m_game, m_cancel), m_cancel), m_cancel, &m_card);
				check_stop(m_cancel);
				if (m_preview.empty())
					m_warnings.push_back(message("Only the front picture could be saved for this model.", false));
			}

			// what lies on the drive now, read again. a wrong model that looks finished would be worse than none
			void check_written(const s_manifest& manifest, const s_cooked_package& body) const {
				constexpr auto wrong = "The finished files differ from what was written. Nothing was kept. If this happens again, check the drive and the memory of this PC.";
				for (const auto& file : manifest.m_files) {
					check_stop(m_cancel);
					const c_input_file written(m_request.m_output / file.m_name);
					check(written.size() == file.m_bytes && sha256(written.read(0, static_cast<size_t>(file.m_bytes))) == file.m_sha256, wrong, problem_kind::internal);
				}
				// and as somebody who knows only the container
				const auto meshes = read_mod_meshes(m_request.m_output / manifest.m_parts.front().m_file, m_cancel);
				check_stop(m_cancel);
				check(meshes.size() == 1 && meshes.front().m_path == manifest.m_parts.front().m_asset_path && meshes.front().m_bytes == body.m_bytes, wrong, problem_kind::internal);
			}

			void save(const s_container_files& container, const s_cooked_package& body, std::vector<s_package_dependency> dependencies) {
				s_manifest manifest;
				manifest.m_app = version();
				manifest.m_name = m_request.m_name;
				manifest.m_game_id = game_id::silver_palace;
				manifest.m_version = m_request.m_game_version;
				manifest.m_build_fingerprint = m_fingerprint;
				manifest.m_packages = std::move(dependencies);
				manifest.m_character_id = "susan";
				manifest.m_character = "Susan";
				manifest.m_outfit_id = "default";
				manifest.m_outfit = "Default";
				const std::string toc = m_stem + ".utoc";
				std::vector<std::pair<std::string, byte_view>> files{ { m_stem + ".pak", container.m_pak }, { m_stem + ".ucas", container.m_data }, { toc, container.m_toc }, { std::string(card_name), m_card } };
				if (!m_preview.empty())
					files.emplace_back(saved_preview_name, m_preview);
				uint64_t bytes = 0;
				for (const auto& [name, data] : files) {
					check_stop(m_cancel);
					manifest.m_files.push_back({ name, data.size(), sha256(data) });
					bytes += data.size();
				}
				manifest.m_parts.push_back({ "c_body01", toc, file_of_package(body_package) + ".uasset", {} });
				const auto text = manifest_text(manifest);
				check(parse_manifest(text).has_value(), "The description of the model cannot be read back. Choose another name.", problem_kind::internal);

				c_output output(m_request.m_output);
				const auto good = [](const std::optional<s_problem>& problem) {
					if (problem)
						throw s_refused{ *problem };
				};
				good(output.prepare(bytes + text.size()));
				for (size_t i = 0; i < files.size(); ++i) {
					good(output.write(files[i].first, files[i].second));
					report(convert_stage::saving, 0.95f + 0.04f * static_cast<float>(i + 1) / static_cast<float>(files.size()));
				}
				check_written(manifest, body);
				// the last one: without it nobody takes the folder for a model
				good(output.write(std::string(manifest_name), byte_view(reinterpret_cast<const uint8_t*>(text.data()), text.size())));
				report(convert_stage::saving, 1.f);
				output.keep();
			}

			const s_convert_request& m_request;
			const progress_callback& m_progress;
			const std::stop_token m_cancel;
			fs::path m_game;
			std::string m_fingerprint, m_stem;
			byte_buffer m_card, m_preview;
			std::vector<s_problem> m_warnings;
		};
	}

	s_convert_result convert(const s_convert_request& request, const progress_callback& progress, std::stop_token cancel) {
		s_convert_result result;
		try {
			if (auto error = guarded([&] { result.m_problems = c_conversion(request, progress, cancel).run(); })) {
				const auto kind = error->m_kind;
				const bool about_files = kind == problem_kind::disk_full || kind == problem_kind::no_access || kind == problem_kind::file_missing;
				if (error->m_text.empty() && kind == problem_kind::game_unreadable)
					error->m_text = "Silver Palace's files could not be read: " + error->m_detail;
				else if (error->m_text.empty() && !about_files)
					error->m_text = "This model cannot be converted: " + error->m_detail;
				result.m_problems = { std::move(*error) };
				explain(result.m_problems);
			} else {
				result.m_status = convert_status::done;
			}
		} catch (const s_cancelled&) {
			return { convert_status::cancelled };
		}
		return result;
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

	std::unique_ptr<c_preview_source> open_preview(const fs::path& mod, const fs::path& game) {
		return std::make_unique<c_source>(mod, game);
	}
}
