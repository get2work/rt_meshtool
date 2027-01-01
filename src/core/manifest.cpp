// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/manifest.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <set>

#include "core/json.h"

namespace rt_meshtool {
	static constexpr uint64_t known_format = 3;
	static constexpr uint64_t known_format_sp = 4;
	static constexpr size_t most_files = 64, most_bundles = 256, most_parts = 256, most_prefabs = 256;
	static constexpr size_t longest_name = 200; // bytes

	static bool only(std::string_view text, std::string_view others) {
		return std::all_of(text.begin(), text.end(), [&](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || others.find(c) != others.npos; });
	}

	static std::string lower(std::string_view text) {
		std::string result(text);
		for (char& c : result)
			if (c >= 'A' && c <= 'Z')
				c += 'a' - 'A';
		return result;
	}

	bool is_id(std::string_view text) {
		return !text.empty() && text.size() <= longest_name && only(text, "_");
	}

	bool is_plain_name(std::string_view text) {
		const auto name = lower(text);
		if (name.empty() || name.size() > 100 || !only(name, "_-.") || name.front() == '.' || name.back() == '.')
			return false;
		// windows opens a device for these, with any extension
		const auto stem = name.substr(0, name.find('.'));
		const bool numbered = stem.size() == 4 && (stem.starts_with("com") || stem.starts_with("lpt")) && stem[3] >= '0' && stem[3] <= '9';
		return !numbered && stem != "con" && stem != "prn" && stem != "aux" && stem != "nul";
	}

	static bool is_shown_text(std::string_view text) {
		return !text.empty() && text.size() <= longest_name && std::none_of(text.begin(), text.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; });
	}

	static bool is_hash(std::string_view text, size_t digits) {
		return text.size() == digits && std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
	}

	static bool read_files(const s_json& list, std::vector<s_manifest_file>& files) {
		if (list.m_list.empty() || list.m_list.size() > most_files)
			return false;
		for (const auto& entry : list.m_list) {
			const auto bytes = entry["bytes"].whole();
			s_manifest_file file{ entry["name"].m_text, bytes.value_or(0), entry["sha256"].m_text };
			const auto name = lower(file.m_name);
			const bool twice = std::any_of(files.begin(), files.end(), [&](const s_manifest_file& other) { return lower(other.m_name) == name; });
			if (!bytes || !is_hash(file.m_sha256, 64) || twice || !is_plain_name(name) || name == manifest_name)
				return false;
			files.push_back(std::move(file));
		}
		return true;
	}

	static bool read_number(const s_json& value, uint32_t& number) {
		const auto whole = value.whole();
		number = static_cast<uint32_t>(whole.value_or(0));
		return whole && *whole == number;
	}

	static bool is_asset_path(std::string_view text) {
		if (text.empty() || text.size() > longest_name || text.front() == '/' || text.back() == '/')
			return false;
		for (const char c : text) {
			if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f)
				return false;
			if (c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
				return false;
		}
		// reject empty, '.' and '..' segments
		size_t start = 0;
		while (start <= text.size()) {
			const size_t end = text.find('/', start);
			const auto segment = text.substr(start, end == std::string_view::npos ? text.size() - start : end - start);
			if (segment.empty() || segment == "." || segment == "..")
				return false;
			if (end == std::string_view::npos)
				break;
			start = end + 1;
		}
		return true;
	}

	static bool is_package(std::string_view name) {
		constexpr std::string_view root = "/Game/";
		if (!name.starts_with(root) || name.size() > 256)
			return false;
		name.remove_prefix(root.size());
		for (;;) {
			const auto slash = name.find('/');
			const auto part = name.substr(0, slash);
			if (part.empty() || part.find_first_of(". ") == 0 || part.find_last_of(". ") == part.size() - 1 || !only(lower(part), "_- ."))
				return false;
			if (slash == name.npos)
				return part.find('.') == part.npos;
			name.remove_prefix(slash + 1);
		}
	}

	static bool read_dependencies(const s_json& root, s_manifest& result) {
		// operator[] does not distinguish an absent member from an explicit null
		const auto count = [&](std::string_view key) {
			return std::ranges::count_if(root.m_members, [&](const auto& member) { return member.first == key; });
		};
		const auto finished = count("finished"), packages = count("packages");
		if (!finished && !packages)
			return true; // older conversion
		if (finished > 1 || (finished && root["finished"].m_kind != s_json::kind::boolean))
			return false;
		result.m_finished = root["finished"].m_boolean;
		const auto& list = root["packages"].m_list;
		if (packages != 1 || list.empty() || list.size() > 1024)
			return false;
		std::set<std::string> names;
		bool replaces = false;
		for (const auto& entry : list) {
			const auto &name = entry["package"], &hash = entry["sha256"], &replaced = entry["replaced"];
			if (entry.m_members.size() != 3 || name.m_kind != s_json::kind::text || hash.m_kind != s_json::kind::text || replaced.m_kind != s_json::kind::boolean)
				return false;
			if (!is_package(name.m_text) || !names.insert(lower(name.m_text)).second)
				return false;
			if (result.m_finished ? (!hash.m_text.empty() || !replaced.m_boolean) : !is_hash(hash.m_text, 64))
				return false;
			result.m_packages.push_back({ name.m_text, hash.m_text, replaced.m_boolean });
			replaces |= replaced.m_boolean;
		}
		return replaces;
	}

	static bool read_parts(const s_json& list, const std::vector<s_manifest_file>& files, std::vector<s_manifest_part>& parts) {
		if (list.m_list.empty() || list.m_list.size() > most_parts)
			return false;
		for (const auto& entry : list.m_list) {
			s_manifest_part part;
			part.m_name = entry["name"].m_text;
			part.m_file = entry["file"].m_text;
			part.m_asset_path = entry["asset_path"].m_text;
			part.m_skeleton = entry["skeleton"].m_text;
			const auto name = lower(part.m_name), file_name = lower(part.m_file);
			if (!is_id(name) || !is_plain_name(file_name) || file_name == manifest_name || !is_asset_path(part.m_asset_path))
				return false;
			if (!part.m_skeleton.empty() && !is_id(part.m_skeleton))
				return false;
			const bool twice = std::any_of(parts.begin(), parts.end(), [&](const s_manifest_part& other) { return lower(other.m_name) == name; });
			const bool file_twice = std::any_of(parts.begin(), parts.end(), [&](const s_manifest_part& other) { return lower(other.m_file) == file_name; });
			if (twice || file_twice)
				return false;
			const auto has_file = std::any_of(files.begin(), files.end(), [&](const s_manifest_file& f) { return lower(f.m_name) == file_name; });
			if (!has_file)
				return false;
			parts.push_back(std::move(part));
		}
		return true;
	}

	static bool read_bundles(const s_json& list, const std::vector<s_manifest_file>& files, std::vector<s_manifest_bundle>& bundles) {
		const auto model = std::find_if(files.begin(), files.end(), [](const s_manifest_file& file) { return file.m_name == model_name; });
		if (model == files.end() || list.m_list.empty() || list.m_list.size() > most_bundles)
			return false;
		uint64_t end = 0; // they lie one behind the other
		for (const auto& entry : list.m_list) {
			const auto offset = entry["offset"].whole(), bytes = entry["bytes"].whole();
			const auto& row = entry["game_row"];
			s_manifest_bundle bundle;
			bundle.m_role = entry["role"].m_text;
			bundle.m_offset = offset.value_or(0);
			bundle.m_bytes = bytes.value_or(0);
			if (!offset || !bytes || *offset < end || *offset > model->m_bytes || !*bytes || *bytes > model->m_bytes - *offset)
				return false;
			end = *offset + *bytes;
			if (!read_number(entry["id"], bundle.m_id) || !read_number(entry["first_read"], bundle.m_first_read) || bundle.m_first_read > *bytes ||
				!read_number(row["block"], bundle.m_game_block) || !read_number(row["offset"], bundle.m_game_offset) || !read_number(row["first_read"], bundle.m_game_first_read))
				return false;
			if (bundle.m_role != "mesh" && bundle.m_role != "texture" && bundle.m_role != "smoothing")
				return false;
			for (const auto& need : entry["needs"].m_list)
				if (!read_number(need, bundle.m_needs.emplace_back()))
					return false;
			const auto alternative = entry["alternative_of"].whole();
			if (alternative && *alternative != 0) {
				if (*alternative > UINT32_MAX)
					return false;
				bundle.m_alternative_of = static_cast<uint32_t>(*alternative);
			}
			if (std::any_of(bundles.begin(), bundles.end(), [&](const s_manifest_bundle& other) { return other.m_id == bundle.m_id; }))
				return false;
			bundles.push_back(std::move(bundle));
		}
		return std::all_of(bundles.begin(), bundles.end(), [&](const s_manifest_bundle& bundle) {
			const auto needs_ok = std::all_of(bundle.m_needs.begin(), bundle.m_needs.end(), [&](uint32_t need) {
				return std::any_of(bundles.begin(), bundles.end(), [&](const s_manifest_bundle& other) { return other.m_id == need; });
			});
			if (!needs_ok || bundle.m_alternative_of == 0)
				return needs_ok;
			// a form-alternative points at a root bundle of the same role that is not itself an alternative
			const auto root = std::find_if(bundles.begin(), bundles.end(), [&](const s_manifest_bundle& other) { return other.m_id == bundle.m_alternative_of; });
			return root != bundles.end() && root->m_alternative_of == 0 && root->m_role == bundle.m_role;
		});
	}

	std::optional<s_manifest> parse_manifest(std::string_view text) {
		const auto parsed = parse_json(text);
		if (!parsed)
			return std::nullopt;
		const auto format = (*parsed)["format"].whole();
		if (format != known_format && format != known_format_sp)
			return std::nullopt;

		const auto& root = *parsed;
		const auto &game = root["game"], &character = root["character"];
		s_manifest result;
		result.m_app = root["app"].m_text;
		result.m_name = root["name"].m_text;
		result.m_version = game["version"].m_text;
		result.m_character_id = character["id"].m_text;
		result.m_character = character["name"].m_text;
		result.m_outfit_id = character["outfit_id"].m_text;
		result.m_outfit = character["outfit"].m_text;

		if (format == known_format) {
			result.m_game_id = game_id::genshin;
			result.m_index_sha256 = game["index_sha256"].m_text;
			const auto& edition = game["edition"].m_text;
			result.m_edition = edition == "china" ? game_edition::china : game_edition::global;
			if (edition != "china" && edition != "global")
				return std::nullopt;
			if (game["id"].m_text == "silver_palace" || root["parts"].m_kind != s_json::kind::nothing)
				return std::nullopt;
		} else {
			result.m_game_id = game_id::silver_palace;
			result.m_build_fingerprint = game["build_fingerprint"].m_text;
			const auto& id_text = game["id"].m_text;
			if (id_text != "silver_palace")
				return std::nullopt;
			if (!is_hash(result.m_build_fingerprint, 40))
				return std::nullopt;
			const auto& edition = game["edition"].m_text;
			if (!edition.empty())
				return std::nullopt;
			if (character["prefab_hashes"].m_kind != s_json::kind::nothing)
				return std::nullopt;
			if (root["bundles"].m_kind != s_json::kind::nothing)
				return std::nullopt;
			if (game["index_sha256"].m_kind != s_json::kind::nothing)
				return std::nullopt;
		}
		if (!is_id(result.m_character_id) || !is_id(result.m_outfit_id))
			return std::nullopt;
		for (const auto* const shown : { &result.m_app, &result.m_name, &result.m_version, &result.m_character, &result.m_outfit })
			if (!is_shown_text(*shown))
				return std::nullopt;

		for (const auto& variant : root["variants"].m_list) {
			result.m_variants.emplace_back(variant["name"].m_text, variant["option"].m_text);
			if (!is_shown_text(result.m_variants.back().first) || !is_shown_text(result.m_variants.back().second))
				return std::nullopt;
		}
		if (format == known_format && !is_hash(result.m_index_sha256, 64))
			return std::nullopt;
		if (format == known_format) {
			const auto& hashes = character["prefab_hashes"].m_list;
			if (hashes.size() > most_prefabs)
				return std::nullopt;
			for (const auto& hash : hashes) {
				if (!is_hash(hash.m_text, 16))
					return std::nullopt;
				std::from_chars(hash.m_text.data(), hash.m_text.data() + hash.m_text.size(), result.m_prefab_hashes.emplace_back(), 16);
			}
		}
		if (!read_files(root["files"], result.m_files))
			return std::nullopt;
		if (format == known_format) {
			if (!read_bundles(root["bundles"], result.m_files, result.m_bundles) || !result.m_parts.empty())
				return std::nullopt;
		} else {
			if (!read_parts(root["parts"], result.m_files, result.m_parts) || !read_dependencies(root, result) || !result.m_bundles.empty())
				return std::nullopt;
		}
		return result;
	}

	template <typename list, typename fn>
	static std::string joined(const list& items, fn&& write) {
		std::string text;
		for (const auto& item : items)
			text += (text.empty() ? "" : ", ") + write(item);
		return "[" + text + "]";
	}

	static std::string hash_text(uint64_t hash) {
		char digits[17];
		std::snprintf(digits, sizeof(digits), "%016llx", static_cast<unsigned long long>(hash));
		return digits;
	}

	std::string manifest_text(const s_manifest& manifest) {
		const auto member = [](std::string_view name, std::string_view value) { return json_text(name) + ": " + json_text(value); };
		const auto list = [](const auto& items, const auto& write) {
			std::string text;
			for (const auto& item : items)
				text += (text.empty() ? "\n\t\t{ " : ",\n\t\t{ ") + write(item) + " }";
			return text.empty() ? "[]" : "[" + text + "\n\t]";
		};
		const auto number = [](std::string_view name, uint64_t value) { return json_text(name) + ": " + std::to_string(value); };
		std::string text;
		if (manifest.m_game_id == game_id::genshin) {
			text = "{\n\t\"format\": " + std::to_string(known_format);
			text += ",\n\t" + member("app", manifest.m_app) + ",\n\t" + member("name", manifest.m_name);
			text += ",\n\t\"game\": { " + member("edition", manifest.m_edition == game_edition::china ? "china" : "global") + ", " + member("version", manifest.m_version) + ", " +
				member("index_sha256", manifest.m_index_sha256) + " }";
		} else {
			text = "{\n\t\"format\": " + std::to_string(known_format_sp);
			text += ",\n\t" + member("app", manifest.m_app) + ",\n\t" + member("name", manifest.m_name);
			text += ",\n\t\"game\": { " + member("id", "silver_palace") + ", " + member("version", manifest.m_version) + ", " +
				member("build_fingerprint", manifest.m_build_fingerprint) + " }";
		}
		if (manifest.m_game_id == game_id::genshin) {
			text += ",\n\t\"character\": { " + member("id", manifest.m_character_id) + ", " + member("name", manifest.m_character) + ", " +
				member("outfit_id", manifest.m_outfit_id) + ", " + member("outfit", manifest.m_outfit) +
				", \"prefab_hashes\": " + joined(manifest.m_prefab_hashes, [](uint64_t hash) { return json_text(hash_text(hash)); }) + " }";
		} else {
			text += ",\n\t\"character\": { " + member("id", manifest.m_character_id) + ", " + member("name", manifest.m_character) + ", " +
				member("outfit_id", manifest.m_outfit_id) + ", " + member("outfit", manifest.m_outfit) + " }";
		}
		text += ",\n\t\"variants\": " + list(manifest.m_variants, [&](const auto& variant) { return member("name", variant.first) + ", " + member("option", variant.second); });
		text += ",\n\t\"files\": " + list(manifest.m_files, [&](const s_manifest_file& file) {
			return member("name", file.m_name) + ", \"bytes\": " + std::to_string(file.m_bytes) + ", " + member("sha256", file.m_sha256);
		});
		if (manifest.m_game_id == game_id::genshin) {
			text += ",\n\t\"bundles\": " + list(manifest.m_bundles, [&](const s_manifest_bundle& bundle) {
				return number("id", bundle.m_id) + ", " + member("role", bundle.m_role) + ", " + number("offset", bundle.m_offset) + ", " + number("bytes", bundle.m_bytes) + ", " +
					number("first_read", bundle.m_first_read) + ", \"game_row\": { " + number("block", bundle.m_game_block) + ", " + number("offset", bundle.m_game_offset) + ", " +
					number("first_read", bundle.m_game_first_read) + " }, \"needs\": " + joined(bundle.m_needs, [](uint32_t need) { return std::to_string(need); }) +
					(bundle.m_alternative_of != 0 ? ", " + number("alternative_of", bundle.m_alternative_of) : "");
			});
		} else {
			text += ",\n\t\"parts\": " + list(manifest.m_parts, [&](const s_manifest_part& part) {
				return member("name", part.m_name) + ", " + member("file", part.m_file) + ", " + member("asset_path", part.m_asset_path) +
					(part.m_skeleton.empty() ? "" : ", " + member("skeleton", part.m_skeleton));
			});
			if (manifest.m_finished || !manifest.m_packages.empty()) {
				text += manifest.m_finished ? ",\n\t\"finished\": true" : ",\n\t\"finished\": false";
				text += ",\n\t\"packages\": " + list(manifest.m_packages, [&](const s_package_dependency& dependency) {
					return member("package", dependency.m_package) + ", " + member("sha256", dependency.m_sha256) +
						", \"replaced\": " + (dependency.m_replaced ? "true" : "false");
				});
			}
		}
		return text + "\n}\n";
	}
}
