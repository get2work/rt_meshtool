// SPDX-License-Identifier: GPL-3.0-or-later
#include "demo/pretend.h"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <numbers>
#include <thread>

#include "core/version.h"
#include "system/files.h"
#include "core/manifest.h"
#include "system/scripts_folder.h"

using namespace rt_meshtool;
namespace fs = std::filesystem;

static int pace = 1; // the functions of a converter take nothing beside their request

static void pause(int milliseconds) {
	std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds / pace));
}

static void write(const fs::path& file, const std::string& content) {
	std::ofstream(file, std::ios::binary) << content;
}

// looks like a hash, that is all
static std::string pretended_hash(const std::string& content) {
	std::string text;
	for (uint64_t part = 0; part < 4; ++part) {
		char digits[17];
		std::snprintf(digits, sizeof(digits), "%016llx", static_cast<unsigned long long>(std::hash<std::string>()(content + std::to_string(part))));
		text += digits;
	}
	return text;
}

// a figure on a soft background, as a bitmap. windows looks at the content, not at the name
static std::string pretended_card(const std::string& seed) {
	constexpr int side = 128;
	const auto random = std::hash<std::string>()(seed);
	const int tint[3] = { 70 + static_cast<int>(random % 120), 70 + static_cast<int>(random / 128 % 120), 110 + static_cast<int>(random / 16384 % 120) };
	std::string file = "BM";
	const auto number = [&file](uint32_t value, int bytes) {
		for (int i = 0; i < bytes; ++i)
			file += static_cast<char>(value >> (8 * i) & 0xff);
	};
	number(54 + side * side * 4, 4);
	number(0, 4);
	number(54, 4);
	number(40, 4);
	number(side, 4);
	number(side, 4);
	number(1, 2);
	number(32, 2);
	for (int i = 0; i < 6; ++i)
		number(0, 4);
	for (int y = 0; y < side; ++y)
		for (int x = 0; x < side; ++x) {
			const int across = x - side / 2, head = y - 84;
			const bool figure = across * across + head * head < 20 * 20 || (y < 62 && across * across * 3 < (70 - y) * 40);
			for (int i = 3; i-- > 0;)
				number(static_cast<uint32_t>(figure ? (std::min)(tint[i] + 70, 255) : tint[i] * (side + y) / (4 * side)), 1);
			number(255, 1);
		}
	return file;
}

static void write_model(const fs::path& folder, s_manifest manifest) {
	fs::create_directories(folder);
	const auto card = pretended_card(manifest.m_name), block = std::string(40000, 'x') + manifest.m_name;
	manifest.m_app = version();
	manifest.m_index_sha256 = pretended_hash("game");
	manifest.m_files = { { "model.blk", block.size(), pretended_hash(block) }, { "card.png", card.size(), pretended_hash(card) } };
	manifest.m_bundles = { { 1, "mesh", 0, block.size(), 1, 1, 0, 1, {} } };
	write(folder / "model.blk", block);
	write(folder / "card.png", card);
	write(folder / manifest_name, manifest_text(manifest));
}

s_pretended_world make_pretended_world(const fs::path& folder) {
	const s_pretended_world world{ folder / "scripts", folder / "mods" };
	const auto models = models_folder(world.m_scripts);
	const auto add = [&](const char* where, const char* name, const char* version, const char* character, const char* outfit) {
		if (fs::exists(models / where))
			return;
		s_manifest manifest;
		manifest.m_name = name;
		manifest.m_version = version;
		manifest.m_character = character;
		manifest.m_character_id = fs::path(where).parent_path().string();
		manifest.m_outfit = outfit;
		manifest.m_outfit_id = "default";
		write_model(models / where, manifest);
	};
	add("shenhe/crimson_frost", "Crimson Frost", "7.3.0", "Shenhe", "Default");
	add("shenhe/by_the_beach", "By the beach", "7.2.0", "Shenhe", "Default");
	add("ganyu/model", "\xe7\x94\x98\xe9\x9b\xa8 \xe6\x98\xa5\xe8\x8a\x82\xe7\x89\xb9\xe5\x88\xab\xe7\x89\x88", "7.3.0", "Ganyu", "Default");
	add("ganyu/long", "A very long name that somebody gave to a model, with everything that is in it", "7.3.0", "Ganyu", "Twilight Blossom");
	for (const auto* const mod : { "Crimson Frost", "choices", "plain", "long names", "several/Outfit", "several/Face", "unknown", "unsupported", "incomplete", "full disk", "update", "strange" })
		fs::create_directories(world.m_mods / mod);
	write(world.m_mods / "Crimson Frost.zip", "not a zip, the demo does not look into it");
	write(world.m_mods / "Crimson Frost.7z", "not an archive either");
	return world;
}

static s_inspection pretended_inspect(const fs::path& mod, const fs::path&, std::stop_token) {
	pause(700);
	const auto name = to_utf8(mod.filename().native());
	s_inspection result;
	if (name == "several") {
		result.m_mods = { mod / "Outfit", mod / "Face" };
		return result;
	}
	if (name == "unsupported")
		result.m_problems.push_back({ problem_kind::not_supported, "mod.ini", 42, "it changes the shape while the game runs" });
	else if (name == "incomplete")
		result.m_problems.push_back({ problem_kind::file_missing, "ShenheBodyDiffuse.dds" });
	if (name == "unknown")
		return result;
	result.m_character_id = "shenhe";
	result.m_character = "Shenhe";
	result.m_outfit_id = "default";
	result.m_outfit = "Default";
	result.m_name = name;
	result.m_variants = { { "Jacket", { "On", "Off" }, 0 } };
	if (name == "choices")
		result.m_variants = { { "Version", { "Aether", "Maskless", "Normal eyes", "Normal eyes, maskless" }, 0 }, { "Elemental", { "Pyro", "Hydro", "Electro", "Cryo" }, 0 },
			{ "Hair", { "Long", "Short" }, 0 } };
	else if (name == "plain")
		result.m_variants.clear();
	else if (name == "long names")
		result.m_variants = { { "A choice with a long name", { "An option whose name is much too long for its card", "\xe7\xba\xa2\xe9\x9c\x9c \xe6\x9c\x80\xe6\x96\xb0\xe7\x89\x88\xe6\x9c\xac",
			"Two", "Three", "Four", "Five", "Six", "Seven" }, 1 } };
	return result;
}

// a figure whose colours follow the options, so that a change can be seen. the last option of "Hair" has no picture
namespace {
	class c_pretended_source final : public c_preview_source {
	public:
		explicit c_pretended_source(std::string mod) : m_mod(std::move(mod)) {}

		s_preview draw(std::span<const uint32_t> options, uint32_t size, std::stop_token cancel) override {
			return draw_turned(options, size, cancel, 1.f);
		}

		s_preview draw(std::span<const uint32_t> options, uint32_t size, float yaw, float, std::stop_token cancel) override {
			// a flat figure turning: narrower toward the side, the same pixels at yaw 0
			const float width = (std::max)(std::abs(std::cos(yaw * std::numbers::pi_v<float> / 180.f)), 0.12f);
			return draw_turned(options, size, cancel, width);
		}

	private:
		s_preview draw_turned(std::span<const uint32_t> options, uint32_t size, std::stop_token cancel, float width) {
			for (int waited = 0; waited < (m_first ? 900 : 160); waited += 20) {
				if (cancel.stop_requested())
					return {};
				pause(20);
			}
			m_first = false;
			s_preview result;
			if (m_mod == "choices" && options.size() > 2 && options[2] == 1) {
				result.m_problems.push_back({ problem_kind::not_supported, {}, 0, "invented by the demo", true, "This choice cannot be shown." });
				return result;
			}
			uint32_t seed = 7;
			for (const auto option : options)
				seed = seed * 31 + option + 1;
			const float hue[3] = { 0.45f + 0.5f * static_cast<float>(seed % 7) / 7.f, 0.45f + 0.5f * static_cast<float>(seed / 7 % 5) / 5.f, 0.5f + 0.5f * static_cast<float>(seed / 35 % 3) / 3.f };
			const float hair = options.size() > 2 && options[2] ? 0.62f : 0.95f;
			result.m_width = result.m_height = size;
			result.m_rgba.assign(size_t{ size } * size * 4, 0);
			for (uint32_t y = 0; y < size; ++y)
				for (uint32_t x = 0; x < size; ++x) {
					const float u = ((static_cast<float>(x) + 0.5f) / static_cast<float>(size) - 0.5f) / width, v = (static_cast<float>(y) + 0.5f) / static_cast<float>(size);
					const float head = u * u + (v - 0.2f) * (v - 0.2f);
					const bool hair_part = head < 0.012f && v < 0.2f + 0.1f * hair && (v < 0.18f || std::abs(u) > 0.07f);
					const bool body = v > 0.3f && v < 0.92f && std::abs(u) < 0.08f + 0.18f * (v - 0.3f);
					if (!(head < 0.01f || hair_part || body))
						continue;
					auto* const pixel = &result.m_rgba[(size_t{ y } * size + x) * 4];
					const float shade = 0.75f + 0.25f * (0.5f - std::abs(u));
					for (int c = 0; c < 3; ++c)
						pixel[c] = static_cast<uint8_t>(255.f * shade * (body ? hue[c] : hair_part ? hue[(c + 1) % 3] * 0.6f : 0.95f - 0.15f * static_cast<float>(c)));
					pixel[3] = 255;
				}
			return result;
		}

		std::string m_mod;
		bool m_first = true;
	};
}

static std::unique_ptr<c_preview_source> pretended_open_preview(const fs::path& mod, const fs::path&) {
	return std::make_unique<c_pretended_source>(to_utf8(mod.filename().native()));
}

static s_convert_result pretended_convert(const s_convert_request& request, const progress_callback& progress, std::stop_token cancel) {
	constexpr int steps = 120;
	const auto name = to_utf8(request.m_mod.filename().native());
	s_convert_result result;
	for (int i = 0; i < steps; ++i) {
		if (cancel.stop_requested()) {
			result.m_status = convert_status::cancelled;
			return result;
		}
		progress({ static_cast<convert_stage>(i * 5 / steps), static_cast<float>(i) / steps });
		pause(40);
		if (i == steps / 2 && name == "full disk")
			result.m_problems.push_back({ problem_kind::disk_full, "70 MB" });
		if (i == steps / 2 && name == "update")
			result.m_problems.push_back({ problem_kind::game_unreadable });
		if (i == steps / 2 && name == "strange")
			result.m_problems.push_back({ problem_kind::internal, "model.blk", 0, "invented by the demo" });
		if (!result.m_problems.empty())
			return result;
	}

	s_manifest manifest;
	manifest.m_name = request.m_name;
	manifest.m_edition = request.m_edition;
	manifest.m_version = request.m_game_version;
	manifest.m_character_id = "shenhe";
	manifest.m_character = "Shenhe";
	manifest.m_outfit_id = "default";
	manifest.m_outfit = "Default";
	if (!request.m_options.empty())
		manifest.m_variants = { { "Jacket", request.m_options[0] ? "Off" : "On" } };
	write_model(request.m_output, manifest);
	if (name == "Face")
		result.m_problems.push_back({ problem_kind::not_supported, "mod.ini", 7, "invented by the demo", false });
	if (name == "choices")
		for (const auto* const text : { "The cape moves stiffly, its bones are not in the game's model.", "The normal map of the hair is left out, the game's character has none there.",
				"At a large distance the original is shown.", "The glow of the eyes is left out.", "Two textures were made smaller to fit." })
			result.m_problems.push_back({ problem_kind::not_supported, {}, 0, "invented by the demo", false, text });
	result.m_status = convert_status::done;
	return result;
}

static s_unpacked pretended_unpack(const fs::path& zip, const fs::path&, std::stop_token) {
	pause(500);
	return { unpack_status::done, zip.parent_path() / zip.stem(), nullptr };
}

s_converter pretended_converter(bool slow) {
	pace = slow ? 1 : 20;
	return { pretended_inspect, pretended_convert, pretended_unpack, pretended_open_preview, { "7.3.0" } };
}
