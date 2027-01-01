// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <filesystem>
#include <optional>

/*
* TEST(name) { CHECK(..); } in any .cpp below tests/ is found and run by itself, in the order of the names.
* Inside, work is an empty folder that belongs to this test alone.
*/
#define TEST(name) \
	static void test_##name(const std::filesystem::path& work); \
	static const s_test_entry entry_##name(#name, test_##name); \
	static void test_##name([[maybe_unused]] const std::filesystem::path& work)

#define CHECK(expression) check(static_cast<bool>(expression), #expression, __FILE__, __LINE__)

// counts and prints a failure, and goes on
void check(bool passed, const char* expression, const char* file, int line);

/*
* @brief For tests that need the game or a mod.
* @param variable - RT_MESHTOOL_GAME, RT_MESHTOOL_MODS or RT_MESHTOOL_VECTORS, for Silver Palace RT_MESHTOOL_SP_GAME, RT_MESHTOOL_SP_VECTORS or RT_MESHTOOL_SP_PACKS.
* @return The path in it. Nothing if it is not set: the test then ends, and the output says that it was skipped.
*/
std::optional<std::filesystem::path> path_from_environment(const char* variable);

struct s_test_entry {
	using function = void(const std::filesystem::path& work);
	s_test_entry(const char* name, function* run);
};
